#include "CrashLog.h"

#include "Log.h"

#include <Windows.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

namespace {
    void* g_Handler = nullptr;

    // ZHMModLoader.log starts empty with every game start, so faults are also
    // appended to mods/coop/crashes.log next to the core, which is kept.
    FILE* g_File = nullptr;

    template <typename... Args>
    void Record(spdlog::format_string_t<Args...> p_Format, const Args&... p_Args) {
        const std::string s_Line = fmt::format(p_Format, p_Args...);
        Log("{}", s_Line);
        if (g_File) {
            fprintf(g_File, "%s\n", s_Line.c_str());
            fflush(g_File);
        }
    }

    void OpenFile() {
        HMODULE s_Self = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&OpenFile), &s_Self);
        char s_Path[MAX_PATH] = {};
        if (!s_Self || !GetModuleFileNameA(s_Self, s_Path, MAX_PATH)) {
            return;
        }
        char* s_Slash = strrchr(s_Path, '\\');
        if (!s_Slash) {
            return;
        }
        strcpy_s(s_Slash + 1, MAX_PATH - (s_Slash + 1 - s_Path), "crashes.log");
        if (fopen_s(&g_File, s_Path, "a") == 0 && g_File) {
            const time_t s_Now = time(nullptr);
            char s_Time[32] = {};
            tm s_Local {};
            localtime_s(&s_Local, &s_Now);
            strftime(s_Time, sizeof(s_Time), "%Y-%m-%d %H:%M:%S", &s_Local);
            fprintf(g_File, "== core loaded %s\n", s_Time);
            fflush(g_File);
        }
    }

    // Logs one stack frame as module+offset.
    void LogFrame(int p_Index, uintptr_t p_Address) {
        HMODULE s_Module = nullptr;
        GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(p_Address), &s_Module
        );

        char s_Name[MAX_PATH] = "?";
        if (s_Module) {
            GetModuleFileNameA(s_Module, s_Name, MAX_PATH);
        }

        const char* s_Base = strrchr(s_Name, '\\');
        Record("[CoopProbe]   #{} {}+{:#x}", p_Index, s_Base ? s_Base + 1 : s_Name, p_Address - reinterpret_cast<uintptr_t>(s_Module));
    }

    // Logs the call stack from a thread context.
    void LogStack(CONTEXT s_Context) {
        for (int i = 0; i < 24 && s_Context.Rip; ++i) {
            LogFrame(i, s_Context.Rip);

            DWORD64 s_ImageBase;
            const auto s_Function = RtlLookupFunctionEntry(s_Context.Rip, &s_ImageBase, nullptr);

            if (!s_Function) {
                // A leaf function: the return address is on top of the stack.
                s_Context.Rip = *reinterpret_cast<DWORD64*>(s_Context.Rsp);
                s_Context.Rsp += 8;
                continue;
            }

            PVOID s_HandlerData;
            DWORD64 s_EstablisherFrame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, s_ImageBase, s_Context.Rip, s_Function, &s_Context, &s_HandlerData,
                             &s_EstablisherFrame, nullptr);
        }
    }

    // The game handles a few access violations itself, and guarded calls fault
    // every frame, so each faulting address is logged once; the last one
    // before a crash matters.
    LONG CALLBACK OnException(PEXCEPTION_POINTERS p_Info) {
        static void* s_Seen[64] = {};
        static int s_SeenCount = 0;

        // Exceptions that are part of normal operation: C++ throws, debug output,
        // thread names, and single steps (watchpoints).
        const DWORD s_Code = p_Info->ExceptionRecord->ExceptionCode;
        if (s_Code == 0xE06D7363 || s_Code == 0x40010006 || s_Code == 0x4001000A || s_Code == 0x406D1388 ||
            s_Code == EXCEPTION_SINGLE_STEP) {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        if (s_Code != EXCEPTION_ACCESS_VIOLATION) {
            // Other exceptions are rare; log each code once.
            static DWORD s_SeenCodes[32] = {};
            static int s_SeenCodeCount = 0;

            for (int i = 0; i < s_SeenCodeCount; ++i) {
                if (s_SeenCodes[i] == s_Code) {
                    return EXCEPTION_CONTINUE_SEARCH;
                }
            }

            if (s_SeenCodeCount == 32) {
                return EXCEPTION_CONTINUE_SEARCH;
            }

            s_SeenCodes[s_SeenCodeCount++] = s_Code;
            Record("[CoopProbe] exception {:#x}, stack:", s_Code);
            LogStack(*p_Info->ContextRecord);
            return EXCEPTION_CONTINUE_SEARCH;
        }

        void* s_Address = p_Info->ExceptionRecord->ExceptionAddress;
        for (int i = 0; i < s_SeenCount; ++i) {
            if (s_Seen[i] == s_Address) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
        }

        if (s_SeenCount == 64) {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        s_Seen[s_SeenCount++] = s_Address;
        const auto* s_Record = p_Info->ExceptionRecord;
        const auto s_Access = s_Record->ExceptionInformation[0];
        Record("[CoopProbe] access violation {} address {:#x}, stack:",
            s_Access == 1 ? "writing" : s_Access == 8 ? "executing" : "reading", s_Record->ExceptionInformation[1]);

        LogStack(*p_Info->ContextRecord);

        return EXCEPTION_CONTINUE_SEARCH;
    }
}

void CrashLog::Install() {
    OpenFile();
    g_Handler = AddVectoredExceptionHandler(1, OnException);
}

void CrashLog::Uninstall() {
    if (g_Handler) {
        RemoveVectoredExceptionHandler(g_Handler);
        g_Handler = nullptr;
    }
    if (g_File) {
        fclose(g_File);
        g_File = nullptr;
    }
}
