#include "Actions.h"

#include "Logging.h"
#include "Memory.h"
#include "Players.h"

#include <MinHook.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <intrin.h>
#include <map>
#include <mutex>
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
    // instead. Those pins (hide in a closet, get out of it) fire after the
    // animation, seconds later. The host performs every action, so there
    // they run as the player who last performed one. A client does not
    // perform them (ZSubaction's activation returns early there); the pins
    // arrive with the host's replicated entity state, before the host's
    // message, so there they run as the local player if it asked for an
    // action just before, otherwise as the other player.
    constexpr uintptr_t c_PerformRva = 0x1C4400;
    constexpr uintptr_t c_ClosetHideRva = 0x4F9090;
    constexpr uintptr_t c_ClosetLeaveRva = 0x4F91E0;
    // HITMAN3.exe 3.290.1: ZHeroOutfitModifier changes "its hero's" outfit:
    // pin 0x58f18a91 (0x140626ED0) drops the hero's outfit as a bundle and
    // puts the new one on (ZHitman5::SetOutfit), pin 0x26fc050f
    // (0x1406270A0) reads the hero's current outfit. The hero is a template
    // property (TEntityRef<ZHitman5>: entity +0x18, ZHitman5* +0x20) that
    // points at the scene's one Hitman, so a client's disguise action
    // changed the host's outfit. The pins act on the player the action was
    // for instead, like the closet pins.
    constexpr uintptr_t c_OutfitApplyRva = 0x626ED0;
    constexpr uintptr_t c_OutfitReadRva = 0x6270A0;
    constexpr ULONGLONG c_ActorMemoryMs = 15000;
    constexpr ULONGLONG c_RequestMemoryMs = 6000;

    // HITMAN3.exe 3.290.1: ZNetworkComponent, its byte +0x11 is 1 on the host
    // and 2 on a client.
    constexpr uintptr_t c_NetworkRva = 0x3194FD0;
    constexpr uintptr_t c_MyGuidRva = 0x11416C0;
    constexpr size_t c_NetPlayerGuidOffset = 0x58;

    using Update_t = void(__fastcall*)(void* p_Hitman, void* p_A);
    Update_t g_Schedule = nullptr;
    Update_t g_Collect = nullptr;

    using Pin_t = void(__fastcall*)(void* p_Entity, void* p_Data);
    Pin_t g_ClosetHide = nullptr;
    Pin_t g_ClosetLeave = nullptr;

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

    // The player slot that last performed an action, and when; when the
    // local player last asked for one.
    int g_LastActor = -1;
    ULONGLONG g_LastActedAt = 0;
    ULONGLONG g_LastRequestAt = 0;

    bool IsClient() {
        uintptr_t s_Network = 0;
        uint8_t s_Role = 0;
        Memory::Read(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + c_NetworkRva, s_Network);
        return s_Network && Memory::Read(s_Network + 0x11, s_Role) && s_Role == 2;
    }

    // The player a closet pin acts for.
    int PinActor() {
        const ULONGLONG s_Now = GetTickCount64();

        if (!IsClient()) {
            return s_Now - g_LastActedAt < c_ActorMemoryMs ? g_LastActor : -1;
        }

        const int s_Local = Players::LocalMultiplayerSlot();
        if (s_Now - g_LastRequestAt < c_RequestMemoryMs) {
            return s_Local;
        }

        for (int i = 0; i < 4; ++i) {
            if (i != s_Local && Players::Hitman(i)) {
                return i;
            }
        }

        return -1;
    }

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

    bool IsHiding(int p_Slot) {
        bool s_Current = false;
        return Players::MovementIndex(p_Slot, "ZHM5MovementHideInCloset", &s_Current) >= 0 && s_Current;
    }

    bool Position(int p_Slot, float (&p_Position)[3]) {
        const auto s_Spatial = reinterpret_cast<uintptr_t>(Players::Spatial(p_Slot));
        return s_Spatial && Memory::Read(s_Spatial + 0x44, p_Position);
    }

    // A closet's subactions (hide, get out) show for every player near it, so
    // one not hiding could make the player inside get out. Refuses a
    // subaction from a player not hiding while another one hides close by.
    constexpr float c_ClosetReach = 3.f;

    bool IsOthersCloset(void* p_Action, int p_Slot) {
        if (p_Slot < 0 || IsHiding(p_Slot) || Memory::ClassName(reinterpret_cast<uintptr_t>(p_Action)) != ".?AVZSubaction@@") {
            return false;
        }

        float s_Actor[3];
        if (!Position(p_Slot, s_Actor)) {
            return false;
        }

        for (int i = 0; i < 4; ++i) {
            float s_Other[3];
            if (i == p_Slot || !IsHiding(i) || !Position(i, s_Other)) {
                continue;
            }

            const float s_Dx = s_Other[0] - s_Actor[0], s_Dy = s_Other[1] - s_Actor[1], s_Dz = s_Other[2] - s_Actor[2];
            if (s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz < c_ClosetReach * c_ClosetReach) {
                return true;
            }
        }

        return false;
    }

    // HITMAN3.exe 3.290.1: the local player asks to perform an action,
    // (?, ZEntityRef* hitman, ?, {?, action}*): a client sends the request to
    // the host (0x2A), the host performs it and tells everyone (0x2B).
    constexpr uintptr_t c_RequestRva = 0x35F020;

    using Request_t = void(__fastcall*)(void* p_A, void** p_Hitman, uintptr_t p_C, void** p_Action);
    Request_t g_Request = nullptr;

    void __fastcall OnRequest(void* p_A, void** p_Hitman, uintptr_t p_C, void** p_Action) {
        const int s_Slot = Players::SlotOfEntityRef(p_Hitman ? *p_Hitman : nullptr);

        if (p_Action && IsOthersCloset(p_Action[1], s_Slot)) {
            Logger::Info("[CoopProbe] refused subaction {} from slot {}: another player hides there", p_Action[1], s_Slot);
            p_Action[0] = nullptr; // the request is handled, as the game does after sending it
            return;
        }

        if (s_Slot >= 0 && s_Slot == Players::LocalMultiplayerSlot()) {
            g_LastRequestAt = GetTickCount64();
        }

        g_Request(p_A, p_Hitman, p_C, p_Action);
    }

    void* __fastcall OnPerform(void* p_Action, void** p_Hitman, uintptr_t p_C, uintptr_t p_D) {
        const int s_Slot = Players::SlotOfEntityRef(p_Hitman ? *p_Hitman : nullptr);

        // The host performs what clients ask for. A client sees some actions
        // the host has switched off (ZHM5Action::m_bVisible, +0x88), such as
        // picking up the weapon a living guard holds: those are refused.
        uint8_t s_Visible = 1;
        if (!IsClient() && s_Slot >= 0 && s_Slot != Players::LocalMultiplayerSlot() && p_Action &&
            Memory::Read(reinterpret_cast<uintptr_t>(p_Action) + 0x88, s_Visible) && !s_Visible) {
            Logger::Info("[CoopProbe] refused action {} from slot {}: not available on the host", p_Action, s_Slot);
            return nullptr;
        }

        if (s_Slot >= 0) {
            g_LastActor = s_Slot;
            g_LastActedAt = GetTickCount64();
        }

        return RunAs(s_Slot, [&] { return g_Perform(p_Action, p_Hitman, p_C, p_D); });
    }

    void RunAsPinActor(Pin_t p_Pin, void* p_Entity, void* p_Data) {
        RunAs(PinActor(), [&] {
            p_Pin(p_Entity, p_Data);
            return 0;
        });
    }

    void __fastcall OnClosetHide(void* p_Closet, void* p_Data) {
        RunAsPinActor(g_ClosetHide, p_Closet, p_Data);
    }

    void __fastcall OnClosetLeave(void* p_Closet, void* p_Data) {
        RunAsPinActor(g_ClosetLeave, p_Closet, p_Data);
    }

    Pin_t g_OutfitApply = nullptr;
    Pin_t g_OutfitRead = nullptr;

    // Runs an outfit modifier pin with the pin actor's Hitman as its hero.
    void RunAsOutfitHero(Pin_t p_Pin, void* p_Modifier, void* p_Data) {
        const int s_Slot = PinActor();
        auto* s_Hero = reinterpret_cast<void**>(static_cast<uint8_t*>(p_Modifier) + 0x18);
        void* const s_Original[2] = { s_Hero[0], s_Hero[1] };
        void* const s_Hitman = s_Slot >= 0 ? Players::Hitman(s_Slot) : nullptr;
        void* const s_Entity = s_Slot >= 0 ? Players::EntityRef(s_Slot) : nullptr;
        if (!s_Original[1] || !s_Hitman || !s_Entity || s_Hitman == s_Original[1]) {
            RunAsPinActor(p_Pin, p_Modifier, p_Data);
            return;
        }
        s_Hero[0] = s_Entity;
        s_Hero[1] = s_Hitman;
        RunAsPinActor(p_Pin, p_Modifier, p_Data);
        if (s_Hero[1] == s_Hitman) {
            s_Hero[0] = s_Original[0];
            s_Hero[1] = s_Original[1];
        }
    }

    void __fastcall OnOutfitApply(void* p_Modifier, void* p_Data) {
        RunAsOutfitHero(g_OutfitApply, p_Modifier, p_Data);
    }

    void __fastcall OnOutfitRead(void* p_Modifier, void* p_Data) {
        RunAsOutfitHero(g_OutfitRead, p_Modifier, p_Data);
    }

    // Debugging: who asks for "the local player", by return address.
    std::atomic<bool> g_CountCallers { false };
    std::mutex g_CallersMutex;
    std::map<uintptr_t, int> g_Callers;

    Guid* __fastcall OnMyGuid(void* p_Peer, Guid* p_Out) {
        Guid* s_Result = g_MyGuid(p_Peer, p_Out);

        if (g_CountCallers) {
            // Calls from the local player helpers (0x140D43B30,
            // 0x140D43CA0) count for whoever called the helper.
            void* s_Frames[2] = {};
            RtlCaptureStackBackTrace(1, 2, s_Frames, nullptr);
            const uintptr_t s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            uintptr_t s_Caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
            if (s_Caller - s_Game >= 0xD43B30 && s_Caller - s_Game < 0xD43E00 && s_Frames[1]) {
                s_Caller = reinterpret_cast<uintptr_t>(s_Frames[1]);
            }
            std::lock_guard s_Lock(g_CallersMutex);
            ++g_Callers[s_Caller];
        }

        if (t_Acting && s_Result) {
            s_Result->m_Value = t_ActingGuid;
        }

        return s_Result;
    }
}

void Actions::RunAsPlayer(int p_Slot, void (*p_Call)(void*), void* p_Context) {
    RunAs(p_Slot, [&] {
        p_Call(p_Context);
        return 0;
    });
}

void Actions::CountGuidCallers(bool p_On) {
    std::lock_guard s_Lock(g_CallersMutex);
    if (p_On) {
        g_Callers.clear();
    }
    g_CountCallers = p_On;
}

std::vector<std::pair<uintptr_t, int>> Actions::GuidCallers() {
    std::lock_guard s_Lock(g_CallersMutex);
    std::vector<std::pair<uintptr_t, int>> s_Callers(g_Callers.begin(), g_Callers.end());
    std::sort(s_Callers.begin(), s_Callers.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return s_Callers;
}

void Actions::Install() {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));

    for (const auto [s_Rva, s_Detour, s_Original] : {
             std::tuple { c_ScheduleRva, reinterpret_cast<void*>(&OnSchedule), reinterpret_cast<void**>(&g_Schedule) },
             std::tuple { c_CollectRva, reinterpret_cast<void*>(&OnCollect), reinterpret_cast<void**>(&g_Collect) },
             std::tuple { c_RequestRva, reinterpret_cast<void*>(&OnRequest), reinterpret_cast<void**>(&g_Request) },
             std::tuple { c_PerformRva, reinterpret_cast<void*>(&OnPerform), reinterpret_cast<void**>(&g_Perform) },
             std::tuple { c_ClosetHideRva, reinterpret_cast<void*>(&OnClosetHide), reinterpret_cast<void**>(&g_ClosetHide) },
             std::tuple { c_ClosetLeaveRva, reinterpret_cast<void*>(&OnClosetLeave), reinterpret_cast<void**>(&g_ClosetLeave) },
             std::tuple { c_OutfitApplyRva, reinterpret_cast<void*>(&OnOutfitApply), reinterpret_cast<void**>(&g_OutfitApply) },
             std::tuple { c_OutfitReadRva, reinterpret_cast<void*>(&OnOutfitRead), reinterpret_cast<void**>(&g_OutfitRead) },
             std::tuple { c_MyGuidRva, reinterpret_cast<void*>(&OnMyGuid), reinterpret_cast<void**>(&g_MyGuid) },
         }) {
        const auto s_Target = reinterpret_cast<void*>(s_Game + s_Rva);
        if (MH_CreateHook(s_Target, s_Detour, s_Original) != MH_OK || MH_QueueEnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook action function {:#x}", s_Rva);
        }
    }
}
