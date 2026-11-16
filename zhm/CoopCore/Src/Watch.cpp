#include "Watch.h"

#include <Windows.h>
#include <TlHelp32.h>

#include <cstdio>
#include <cstring>
#include <mutex>

namespace {
    constexpr int c_MaxWriters = 32;
    constexpr int c_MaxFrames = 12;

    struct Writer {
        uintptr_t m_Address; // the instruction after the write
        int m_Hits;
        int m_Frames;
        uintptr_t m_Stack[c_MaxFrames];
    };

    Writer g_Writers[c_MaxWriters];
    volatile LONG g_WriterCount = 0;
    void* g_Handler = nullptr;
    uintptr_t g_Watched = 0;

    // Debug register 7 for a write watch of a size on register 0.
    DWORD64 Control(int p_Size) {
        const DWORD64 s_Length = p_Size == 1 ? 0 : p_Size == 2 ? 1 : p_Size == 8 ? 2 : 3;
        return 1 | (1ull << 16) | (s_Length << 18);
    }

    void Capture(Writer& p_Writer, CONTEXT p_Context) {
        p_Writer.m_Frames = 0;

        for (int i = 0; i < c_MaxFrames && p_Context.Rip; ++i) {
            p_Writer.m_Stack[p_Writer.m_Frames++] = p_Context.Rip;

            DWORD64 s_ImageBase;
            const auto s_Function = RtlLookupFunctionEntry(p_Context.Rip, &s_ImageBase, nullptr);

            if (!s_Function) {
                p_Context.Rip = *reinterpret_cast<DWORD64*>(p_Context.Rsp);
                p_Context.Rsp += 8;
                continue;
            }

            PVOID s_HandlerData;
            DWORD64 s_EstablisherFrame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, s_ImageBase, p_Context.Rip, s_Function, &p_Context, &s_HandlerData,
                             &s_EstablisherFrame, nullptr);
        }
    }

    LONG CALLBACK OnException(PEXCEPTION_POINTERS p_Info) {
        if (p_Info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(p_Info->ContextRecord->Dr6 & 1)) {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        p_Info->ContextRecord->Dr6 = 0;
        const auto s_Address = p_Info->ContextRecord->Rip;
        const LONG s_Count = g_WriterCount;

        for (LONG i = 0; i < s_Count && i < c_MaxWriters; ++i) {
            if (g_Writers[i].m_Address == s_Address) {
                InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_Writers[i].m_Hits));
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }

        const LONG s_Index = InterlockedIncrement(&g_WriterCount) - 1;
        if (s_Index < c_MaxWriters) {
            g_Writers[s_Index].m_Hits = 1;
            Capture(g_Writers[s_Index], *p_Info->ContextRecord);
            g_Writers[s_Index].m_Address = s_Address;
        }

        return EXCEPTION_CONTINUE_EXECUTION;
    }

    struct SetArgs {
        DWORD64 m_Dr0;
        DWORD64 m_Dr7;
        int m_Threads;
    };

    // Sets the debug registers of every other thread; runs on its own thread so
    // the game's threads, the calling one included, can be suspended.
    DWORD WINAPI SetAll(void* p_Args) {
        auto* s_Args = static_cast<SetArgs*>(p_Args);
        const DWORD s_Process = GetCurrentProcessId(), s_Self = GetCurrentThreadId();
        const HANDLE s_Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 s_Entry { sizeof(s_Entry) };

        for (BOOL s_More = Thread32First(s_Snapshot, &s_Entry); s_More; s_More = Thread32Next(s_Snapshot, &s_Entry)) {
            if (s_Entry.th32OwnerProcessID != s_Process || s_Entry.th32ThreadID == s_Self) {
                continue;
            }

            const HANDLE s_Thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, s_Entry.th32ThreadID);
            if (!s_Thread) {
                continue;
            }

            if (SuspendThread(s_Thread) != static_cast<DWORD>(-1)) {
                CONTEXT s_Context {};
                s_Context.ContextFlags = CONTEXT_DEBUG_REGISTERS;

                if (GetThreadContext(s_Thread, &s_Context)) {
                    s_Context.Dr0 = s_Args->m_Dr0;
                    s_Context.Dr6 = 0;
                    s_Context.Dr7 = (s_Context.Dr7 & ~0xF0003ull) | s_Args->m_Dr7;
                    s_Args->m_Threads += SetThreadContext(s_Thread, &s_Context) ? 1 : 0;
                }

                ResumeThread(s_Thread);
            }

            CloseHandle(s_Thread);
        }

        CloseHandle(s_Snapshot);
        return 0;
    }

    int SetEverywhere(DWORD64 p_Dr0, DWORD64 p_Dr7) {
        SetArgs s_Args { p_Dr0, p_Dr7, 0 };
        const HANDLE s_Thread = CreateThread(nullptr, 0, SetAll, &s_Args, 0, nullptr);
        WaitForSingleObject(s_Thread, INFINITE);
        CloseHandle(s_Thread);
        return s_Args.m_Threads;
    }

    std::string Where(uintptr_t p_Address) {
        HMODULE s_Module = nullptr;
        char s_Name[MAX_PATH] = "?";
        GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(p_Address), &s_Module
        );

        if (s_Module) {
            GetModuleFileNameA(s_Module, s_Name, MAX_PATH);
        }

        const char* s_Base = strrchr(s_Name, '\\');
        char s_Text[MAX_PATH + 32];
        snprintf(s_Text, sizeof(s_Text), "%s+%#llx", s_Base ? s_Base + 1 : s_Name,
                 static_cast<unsigned long long>(p_Address - reinterpret_cast<uintptr_t>(s_Module)));
        return s_Text;
    }
}

std::string Watch::Start(uintptr_t p_Address, int p_Size) {
    if (p_Size != 1 && p_Size != 2 && p_Size != 4 && p_Size != 8) {
        return "error: size must be 1, 2, 4 or 8";
    }

    if (p_Address % p_Size) {
        return "error: address must be aligned to the size";
    }

    Stop();
    g_WriterCount = 0;
    g_Watched = p_Address;
    g_Handler = AddVectoredExceptionHandler(1, OnException);
    const int s_Threads = SetEverywhere(p_Address, Control(p_Size));

    char s_Text[96];
    snprintf(s_Text, sizeof(s_Text), "watching %#llx on %d threads", static_cast<unsigned long long>(p_Address), s_Threads);
    return s_Text;
}

std::vector<std::string> Watch::Stop() {
    std::vector<std::string> s_Lines;

    if (!g_Handler) {
        return s_Lines;
    }

    SetEverywhere(0, 0);
    RemoveVectoredExceptionHandler(g_Handler);
    g_Handler = nullptr;

    const LONG s_Count = g_WriterCount < c_MaxWriters ? g_WriterCount : c_MaxWriters;
    char s_Text[64];
    snprintf(s_Text, sizeof(s_Text), "%ld writers of %#llx", s_Count, static_cast<unsigned long long>(g_Watched));
    s_Lines.emplace_back(s_Text);

    for (LONG i = 0; i < s_Count; ++i) {
        const auto& s_Writer = g_Writers[i];
        std::string s_Line = Where(s_Writer.m_Address) + " x" + std::to_string(s_Writer.m_Hits) + ":";

        for (int j = 1; j < s_Writer.m_Frames; ++j) {
            s_Line += " " + Where(s_Writer.m_Stack[j]);
        }

        s_Lines.push_back(std::move(s_Line));
    }

    return s_Lines;
}
