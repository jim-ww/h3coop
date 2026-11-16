#include "Probe.h"

#include "Memory.h"

#include <MinHook.h>
#include <Windows.h>

#include <array>
#include <atomic>
#include <cstring>
#include <cstdio>
#include <intrin.h>
#include <mutex>
#include <utility>

namespace {
    using Function_t = uintptr_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);

    constexpr int c_MaxHooks = 16;
    constexpr int c_MaxSeen = 8;
    constexpr int c_MaxObjects = 256;

    struct Seen {
        std::atomic<uintptr_t> m_Value;
        std::atomic<int> m_Hits;
    };

    constexpr int c_StackFrames = 8;

    struct Stack {
        void* m_Frames[c_StackFrames];
        int m_Count;
        std::atomic<int> m_Hits;
    };

    struct Slot {
        uintptr_t m_Target;
        Function_t m_Original;
        std::atomic<int> m_Calls;
        Seen m_Objects[c_MaxObjects];
        Stack m_Stacks[c_MaxSeen];
        std::atomic<int> m_StackCount;
    };

    Slot g_Slots[c_MaxHooks];
    std::mutex g_Mutex;

    // Counts a value among the first ones seen; later new ones are dropped.
    template <size_t N>
    void Count(Seen (&p_Seen)[N], uintptr_t p_Value) {
        for (auto& s_Seen : p_Seen) {
            uintptr_t s_Empty = 0;

            if (s_Seen.m_Value == p_Value || s_Seen.m_Value.compare_exchange_strong(s_Empty, p_Value) || s_Seen.m_Value == p_Value) {
                ++s_Seen.m_Hits;
                return;
            }
        }
    }

    // Counts a call stack among the first distinct ones seen.
    void CountStack(Slot& p_Slot) {
        void* s_Frames[c_StackFrames];
        const int s_Count = RtlCaptureStackBackTrace(2, c_StackFrames, s_Frames, nullptr);
        const int s_Known = p_Slot.m_StackCount < c_MaxSeen ? p_Slot.m_StackCount.load() : c_MaxSeen;

        for (int i = 0; i < s_Known; ++i) {
            auto& s_Stack = p_Slot.m_Stacks[i];
            if (s_Stack.m_Count == s_Count && !memcmp(s_Stack.m_Frames, s_Frames, s_Count * sizeof(void*))) {
                ++s_Stack.m_Hits;
                return;
            }
        }

        const int s_New = p_Slot.m_StackCount++;
        if (s_New < c_MaxSeen) {
            auto& s_Stack = p_Slot.m_Stacks[s_New];
            memcpy(s_Stack.m_Frames, s_Frames, sizeof(s_Frames));
            s_Stack.m_Count = s_Count;
            s_Stack.m_Hits = 1;
        }
    }

    template <int N>
    uintptr_t __fastcall Detour(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f, uintptr_t g, uintptr_t h) {
        auto& s_Slot = g_Slots[N];
        ++s_Slot.m_Calls;
        Count(s_Slot.m_Objects, a);
        CountStack(s_Slot);
        return s_Slot.m_Original(a, b, c, d, e, f, g, h);
    }

    template <int... N>
    constexpr auto MakeDetours(std::integer_sequence<int, N...>) {
        return std::array<void*, sizeof...(N)> { reinterpret_cast<void*>(&Detour<N>)... };
    }

    const auto g_Detours = MakeDetours(std::make_integer_sequence<int, c_MaxHooks> {});

    std::string Hex(uintptr_t p_Value) {
        char s_Text[32];
        snprintf(s_Text, sizeof(s_Text), "%#llx", static_cast<unsigned long long>(p_Value));
        return s_Text;
    }

    std::string Describe(uintptr_t p_Value) {
        const auto s_Class = Memory::ClassName(p_Value);
        return Hex(p_Value) + (s_Class.empty() ? "" : " " + s_Class);
    }

    std::string Caller(uintptr_t p_Address) {
        const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        return "exe+" + Hex(p_Address - s_Game);
    }
}

std::string Probe::Hook(uintptr_t p_Function) {
    std::lock_guard s_Lock(g_Mutex);

    for (int i = 0; i < c_MaxHooks; ++i) {
        if (g_Slots[i].m_Target == p_Function) {
            return "already hooked";
        }
    }

    for (int i = 0; i < c_MaxHooks; ++i) {
        auto& s_Slot = g_Slots[i];

        if (s_Slot.m_Target) {
            continue;
        }

        s_Slot.m_Calls = 0;
        for (auto& s_Seen : s_Slot.m_Objects) {
            s_Seen.m_Value = 0;
            s_Seen.m_Hits = 0;
        }
        s_Slot.m_StackCount = 0;

        const auto s_Target = reinterpret_cast<void*>(p_Function);
        if (MH_CreateHook(s_Target, g_Detours[i], reinterpret_cast<void**>(&s_Slot.m_Original)) != MH_OK) {
            return "error: cannot hook";
        }

        if (MH_EnableHook(s_Target) != MH_OK) {
            MH_RemoveHook(s_Target);
            return "error: cannot enable the hook";
        }

        s_Slot.m_Target = p_Function;
        return "hooked";
    }

    return "error: all hooks in use";
}

std::string Probe::Unhook(uintptr_t p_Function) {
    std::lock_guard s_Lock(g_Mutex);

    for (auto& s_Slot : g_Slots) {
        if (s_Slot.m_Target == p_Function) {
            const auto s_Target = reinterpret_cast<void*>(p_Function);
            MH_DisableHook(s_Target);
            MH_RemoveHook(s_Target);
            s_Slot.m_Target = 0;
            return "unhooked";
        }
    }

    return "error: not hooked";
}

void Probe::UnhookAll() {
    std::lock_guard s_Lock(g_Mutex);

    for (auto& s_Slot : g_Slots) {
        if (s_Slot.m_Target) {
            const auto s_Target = reinterpret_cast<void*>(s_Slot.m_Target);
            MH_DisableHook(s_Target);
            MH_RemoveHook(s_Target);
            s_Slot.m_Target = 0;
        }
    }
}

std::vector<std::string> Probe::Report() {
    std::lock_guard s_Lock(g_Mutex);
    std::vector<std::string> s_Lines;

    for (auto& s_Slot : g_Slots) {
        if (!s_Slot.m_Target) {
            continue;
        }

        s_Lines.push_back(Caller(s_Slot.m_Target) + ": " + std::to_string(s_Slot.m_Calls.exchange(0)) + " calls");

        for (auto& s_Seen : s_Slot.m_Objects) {
            if (const auto s_Hits = s_Seen.m_Hits.exchange(0)) {
                s_Lines.push_back("  on " + Describe(s_Seen.m_Value) + " x" + std::to_string(s_Hits));
            }
            s_Seen.m_Value = 0;
        }

        const int s_Stacks = s_Slot.m_StackCount < c_MaxSeen ? s_Slot.m_StackCount.load() : c_MaxSeen;
        for (int i = 0; i < s_Stacks; ++i) {
            const auto& s_Stack = s_Slot.m_Stacks[i];
            std::string s_Line = "  x" + std::to_string(s_Stack.m_Hits.load()) + " from";
            for (int j = 0; j < s_Stack.m_Count; ++j) {
                s_Line += " " + Caller(reinterpret_cast<uintptr_t>(s_Stack.m_Frames[j]));
            }
            s_Lines.push_back(std::move(s_Line));
        }
        s_Slot.m_StackCount = 0;
    }

    if (s_Lines.empty()) {
        s_Lines.emplace_back("no hooks");
    }

    return s_Lines;
}
