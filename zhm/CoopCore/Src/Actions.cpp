#include "Actions.h"

#include "Logging.h"
#include "Players.h"

#include <MinHook.h>
#include <Windows.h>

#include <tuple>

namespace {
    // HITMAN3.exe 3.290.1: every Hitman registers two per-frame updates that
    // drive the one global ZHM5ActionManager: the first places the viewer and
    // starts occlusion raycasts, the second collects them and schedules more.
    // They are called with the Hitman (ZHitman5, its entity's +0x3B0). With two
    // Hitmen the second collection drops raycasts still in flight, so every
    // action near a player stays occluded (+0x192) and never gets a prompt.
    constexpr uintptr_t c_ScheduleRva = 0x2E5640;
    constexpr uintptr_t c_CollectRva = 0x2E5670;

    using Update_t = void(__fastcall*)(void* p_Hitman, void* p_A);
    Update_t g_Schedule = nullptr;
    Update_t g_Collect = nullptr;

    bool IsLocal(void* p_Hitman) {
        const int s_Slot = Players::LocalMultiplayerSlot();
        if (s_Slot < 0) {
            return true;
        }

        return p_Hitman == Players::Hitman(s_Slot);
    }

    void __fastcall OnSchedule(void* p_Hitman, void* p_A) {
        if (IsLocal(p_Hitman)) {
            g_Schedule(p_Hitman, p_A);
        }
    }

    void __fastcall OnCollect(void* p_Hitman, void* p_A) {
        if (IsLocal(p_Hitman)) {
            g_Collect(p_Hitman, p_A);
        }
    }
}

void Actions::Install() {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));

    for (const auto [s_Rva, s_Detour, s_Original] : {
             std::tuple { c_ScheduleRva, reinterpret_cast<void*>(&OnSchedule), &g_Schedule },
             std::tuple { c_CollectRva, reinterpret_cast<void*>(&OnCollect), &g_Collect },
         }) {
        const auto s_Target = reinterpret_cast<void*>(s_Game + s_Rva);
        if (MH_CreateHook(s_Target, s_Detour, reinterpret_cast<void**>(s_Original)) != MH_OK || MH_EnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook the action occlusion pass");
        }
    }
}
