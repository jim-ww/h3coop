#include "GuardedCalls.h"

#include "Logging.h"

#include <MinHook.h>
#include <Windows.h>

namespace {
    // HITMAN3.exe 3.290.1: keeps a Hitman in a type 4 movement mode apart
    // from up to five NPCs, reading that mode's entity through [this+0x320]
    // vf65. It faulted on remote Hitmen whose replicated flags described
    // another mode; HitmanUpdate.cpp now re-derives those bits, and these
    // guards stay until that is confirmed live.
    constexpr uintptr_t c_CharacterOverlapRva = 0x2ED580;

    // ZMovementAgility (vaulting, climbing) reads the same empty entity when the
    // host runs the other player's Hitman; the check returns false on a fault.
    constexpr uintptr_t c_AgilityCheckRva = 0x76E110;

    using Guarded_t = char(__fastcall*)(void* p_Self, void* p_A, void* p_B, void* p_C);
    Guarded_t g_CharacterOverlap = nullptr;
    Guarded_t g_AgilityCheck = nullptr;

    char Call(Guarded_t p_Function, void* p_Self, void* p_A, void* p_B, void* p_C, bool& p_Faulted) {
        __try {
            return p_Function(p_Self, p_A, p_B, p_C);
        }
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            p_Faulted = true;
            return 0;
        }
    }

    char __fastcall OnCharacterOverlap(void* p_Self, void* p_A, void* p_B, void* p_C) {
        bool s_Faulted = false;
        const char s_Result = Call(g_CharacterOverlap, p_Self, p_A, p_B, p_C, s_Faulted);

        static bool s_Logged = false;
        if (s_Faulted && !s_Logged) {
            s_Logged = true;
            Logger::Warn("[CoopProbe] character overlap check faulted (this {}), treating it as no overlap", p_Self);
        }

        return s_Result;
    }

    char __fastcall OnAgilityCheck(void* p_Self, void* p_A, void* p_B, void* p_C) {
        bool s_Faulted = false;
        const char s_Result = Call(g_AgilityCheck, p_Self, p_A, p_B, p_C, s_Faulted);

        static bool s_Logged = false;
        if (s_Faulted && !s_Logged) {
            s_Logged = true;
            Logger::Warn("[CoopProbe] agility check faulted (this {}), treating it as not possible", p_Self);
        }

        return s_Faulted ? 0 : s_Result;
    }

    void Guard(uintptr_t p_Rva, void* p_Detour, Guarded_t* p_Original, const char* p_Name) {
        const auto s_Target = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + p_Rva);

        if (MH_CreateHook(s_Target, p_Detour, reinterpret_cast<void**>(p_Original)) != MH_OK ||
            MH_QueueEnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not guard the {}", p_Name);
        }
    }
}

void GuardedCalls::Install() {
    Guard(c_CharacterOverlapRva, reinterpret_cast<void*>(&OnCharacterOverlap), &g_CharacterOverlap, "character overlap check");
    Guard(c_AgilityCheckRva, reinterpret_cast<void*>(&OnAgilityCheck), &g_AgilityCheck, "agility check");
}
