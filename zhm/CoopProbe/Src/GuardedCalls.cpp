#include "GuardedCalls.h"

#include "Logging.h"

#include <MinHook.h>
#include <Windows.h>

namespace {
    // HITMAN3.exe 3.290.1: keeps a moving character apart from up to five
    // others. With two walking Hitmen, an entity it reads through [this+0x320]
    // is empty and the call faults reading +0x100.
    constexpr uintptr_t c_CharacterOverlapRva = 0x2ED580;

    using CharacterOverlap_t = char(__fastcall*)(void* p_Self, void* p_A, void* p_B, void* p_C);
    CharacterOverlap_t g_CharacterOverlap = nullptr;

    char Call(void* p_Self, void* p_A, void* p_B, void* p_C, bool& p_Faulted) {
        __try {
            return g_CharacterOverlap(p_Self, p_A, p_B, p_C);
        }
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            p_Faulted = true;
            return 0;
        }
    }

    char __fastcall OnCharacterOverlap(void* p_Self, void* p_A, void* p_B, void* p_C) {
        bool s_Faulted = false;
        const char s_Result = Call(p_Self, p_A, p_B, p_C, s_Faulted);

        static bool s_Logged = false;
        if (s_Faulted && !s_Logged) {
            s_Logged = true;
            Logger::Warn("[CoopProbe] character overlap check faulted (this {}), treating it as no overlap", p_Self);
        }

        return s_Result;
    }
}

void GuardedCalls::Install() {
    const auto s_Target = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + c_CharacterOverlapRva);

    MH_Initialize();

    if (MH_CreateHook(s_Target, reinterpret_cast<void*>(&OnCharacterOverlap), reinterpret_cast<void**>(&g_CharacterOverlap)) != MH_OK ||
        MH_EnableHook(s_Target) != MH_OK) {
        Logger::Warn("[CoopProbe] could not guard the character overlap check");
    }
}
