#include "Actions.h"

#include "Logging.h"
#include "Players.h"

#include <MinHook.h>
#include <Windows.h>

#include <cstdint>
#include <cstring>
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

    // HITMAN3.exe 3.290.1: performs an action for a Hitman, (action,
    // ZEntityRef* hitman, ?). The host calls it for a client's request
    // (message 0x2A) and every machine for the host's broadcast (0x2B), with
    // the acting player's Hitman. What the action triggers later, after its
    // animation (ZClosetEntity's hide pin, for one), looks up "the local
    // player" by comparing each player's ZNetPlayer GUID (+0x58) with
    // RakPeer's own GUID (vtable slot 50), so the local Hitman would act
    // instead. Those pins run as the player who last performed an action
    // (the pin fires after the animation, seconds later).
    constexpr uintptr_t c_PerformRva = 0x1C4400;
    constexpr uintptr_t c_ClosetHideRva = 0x4F9090;
    constexpr ULONGLONG c_ActorMemoryMs = 15000;
    constexpr uintptr_t c_MyGuidRva = 0x11416C0;
    constexpr size_t c_NetPlayerGuidOffset = 0x58;

    using Update_t = void(__fastcall*)(void* p_Hitman, void* p_A);
    Update_t g_Schedule = nullptr;
    Update_t g_Collect = nullptr;

    using Pin_t = void(__fastcall*)(void* p_Entity, void* p_Data);
    Pin_t g_ClosetHide = nullptr;

    using Perform_t = void*(__fastcall*)(void* p_Action, void** p_Hitman, uintptr_t p_C, uintptr_t p_D);
    Perform_t g_Perform = nullptr;

    struct Guid {
        uint64_t m_Value;
        uint16_t m_SystemIndex;
    };

    using MyGuid_t = Guid*(__fastcall*)(void* p_Peer, Guid* p_Out);
    MyGuid_t g_MyGuid = nullptr;

    // While a remote player's action runs, the GUID that counts as ours.
    thread_local bool t_Acting = false;
    thread_local uint64_t t_ActingGuid = 0;

    // The player slot that last performed an action, and when.
    int g_LastActor = -1;
    ULONGLONG g_LastActedAt = 0;

    // Runs a call as a player slot when it is a remote one.
    template <typename F>
    auto RunAs(int p_Slot, F p_Call) {
        const auto* s_NetPlayer = static_cast<const char*>(Players::NetPlayer(p_Slot));

        if (p_Slot < 0 || p_Slot == Players::LocalMultiplayerSlot() || !s_NetPlayer || t_Acting) {
            return p_Call();
        }

        memcpy(&t_ActingGuid, s_NetPlayer + c_NetPlayerGuidOffset, sizeof(t_ActingGuid));
        t_Acting = true;
        auto s_Result = p_Call();
        t_Acting = false;
        return s_Result;
    }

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

    void* __fastcall OnPerform(void* p_Action, void** p_Hitman, uintptr_t p_C, uintptr_t p_D) {
        const int s_Slot = Players::SlotOfEntityRef(p_Hitman ? *p_Hitman : nullptr);

        if (s_Slot >= 0) {
            g_LastActor = s_Slot;
            g_LastActedAt = GetTickCount64();
        }

        return RunAs(s_Slot, [&] { return g_Perform(p_Action, p_Hitman, p_C, p_D); });
    }

    void __fastcall OnClosetHide(void* p_Closet, void* p_Data) {
        const int s_Slot = GetTickCount64() - g_LastActedAt < c_ActorMemoryMs ? g_LastActor : -1;
        g_LastActor = -1;
        RunAs(s_Slot, [&] {
            g_ClosetHide(p_Closet, p_Data);
            return 0;
        });
    }

    Guid* __fastcall OnMyGuid(void* p_Peer, Guid* p_Out) {
        Guid* s_Result = g_MyGuid(p_Peer, p_Out);

        if (t_Acting && s_Result) {
            s_Result->m_Value = t_ActingGuid;
        }

        return s_Result;
    }
}

void Actions::Install() {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));

    for (const auto [s_Rva, s_Detour, s_Original] : {
             std::tuple { c_ScheduleRva, reinterpret_cast<void*>(&OnSchedule), reinterpret_cast<void**>(&g_Schedule) },
             std::tuple { c_CollectRva, reinterpret_cast<void*>(&OnCollect), reinterpret_cast<void**>(&g_Collect) },
             std::tuple { c_PerformRva, reinterpret_cast<void*>(&OnPerform), reinterpret_cast<void**>(&g_Perform) },
             std::tuple { c_ClosetHideRva, reinterpret_cast<void*>(&OnClosetHide), reinterpret_cast<void**>(&g_ClosetHide) },
             std::tuple { c_MyGuidRva, reinterpret_cast<void*>(&OnMyGuid), reinterpret_cast<void**>(&g_MyGuid) },
         }) {
        const auto s_Target = reinterpret_cast<void*>(s_Game + s_Rva);
        if (MH_CreateHook(s_Target, s_Detour, s_Original) != MH_OK || MH_EnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook action function {:#x}", s_Rva);
        }
    }
}
