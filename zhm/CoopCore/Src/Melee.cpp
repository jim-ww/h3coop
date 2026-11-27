#include "Melee.h"

#include "Entities.h"
#include "Log.h"
#include "Logging.h"
#include "Memory.h"
#include "Net.h"
#include "Players.h"

#include <Glacier/ZActor.h>
#include <Globals.h>

#include <MinHook.h>
#include <Windows.h>

#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace {
    // HITMAN3.exe 3.290.1: every machine simulates every Hitman from its
    // player's input, but two steps of it look at this machine's camera
    // (ZCameraManager::GetActiveRenderDestinationEntity, 0x14119CF10, then
    // IRenderDestinationEntity::GetSource, slot 5) instead of the Hitman's:
    // - 0x1400F1190 picks the melee victim each update (the struct at
    //   ZHitman5+0xE90: victim at +0x90/+0x98, its Hitman at +0xD8), which
    //   every melee mode (takedowns, snap neck, push, kick, close combat)
    //   acts on;
    // - 0x14066A3A0 checks whether a takedown can start (ZMovementTakeDown
    //   vf5; the mode's Hitman at +0x38).
    // The host's copy of another player's Hitman then picked victims from
    // where the host looked. While these run for a Hitman controlled
    // elsewhere, the lookup answers with a stand-in whose GetSource is that
    // Hitman's own camera (TEntityRef<ZHM5MainCamera> at ZHitman5+0x13A8;
    // the camera's +0x780 is set where the Hitman is controlled) and whose
    // other slots forward to the real render destination.
    constexpr uintptr_t c_ActiveRenderDestinationRva = 0x119CF10;
    constexpr uintptr_t c_SelectVictimRva = 0xF1190;
    constexpr uintptr_t c_TakedownStartRva = 0x66A3A0;
    constexpr uintptr_t c_VictimHitman = 0xD8;
    constexpr uintptr_t c_ModeHitman = 0x38;
    constexpr uintptr_t c_CameraRef = 0x13A8;
    constexpr uintptr_t c_Camera = 0x13B0;
    constexpr uintptr_t c_CameraControlledHere = 0x780;
    constexpr int c_GetSourceSlot = 5;
    constexpr int c_RenderDestinationSlots = 32;

    // NPC-started close combat (an arrest resisted, an attack): the host's AI
    // posts (actor {ZEntityRef, ZActor*}, type) into the Hitman's close
    // combat queue, 0x1403FB0D0 (queue, actor*, type; true when taken). The
    // queue is ZHM5MovementCloseCombat+0x58, its Hitman at +0x2D8; the mode
    // starts while the queue has an event (vf6). Only the host runs the AI,
    // so another player's own Hitman never got one and showed no prompts.
    // The host sends each event taken for another player's Hitman
    // (c_CloseCombatMessage: player slot, the actor's key, type); that player
    // posts it on its own Hitman. Their input then reaches the host's copy,
    // which is in the same fight.
    constexpr uintptr_t c_PostCloseCombatRva = 0x3FB0D0;
    constexpr uintptr_t c_QueueHitman = 0x2D8;
    constexpr uintptr_t c_ModeQueue = 0x58;
    constexpr uintptr_t c_MovementsOffset = 0xAA8;
    constexpr uintptr_t c_NetworkRva = 0x3194FD0;
    constexpr uint8_t c_CloseCombatMessage = 6;
    // The AI posts the same event every frame while it lasts.
    constexpr ULONGLONG c_ResendMs = 500;

#pragma pack(push, 1)
    struct CloseCombatMessage {
        uint8_t m_Slot;
        uint64_t m_Actor;
        uint32_t m_Type;
    };
#pragma pack(pop)

    struct RenderRef {
        uintptr_t m_Ref;
        uintptr_t m_Interface;
    };

    // Laid out as the render destination interface: vtable first.
    struct StandIn {
        void** m_VTable;
        uintptr_t m_Real;
        uintptr_t m_Source; // a ZEntityRef: GetSource returns its address
    };

    using ActiveRenderDestination_t = RenderRef*(__fastcall*)(void* p_Manager, RenderRef* p_Result);
    using Step_t = void(__fastcall*)(uintptr_t p_This);
    using Post_t = uint64_t(__fastcall*)(uintptr_t p_Queue, uintptr_t* p_Actor, uint32_t p_Type);
    ActiveRenderDestination_t g_ActiveRenderDestination = nullptr;
    Step_t g_SelectVictim = nullptr;
    Step_t g_TakedownStart = nullptr;
    Post_t g_Post = nullptr;

    void* g_StandInTable[c_RenderDestinationSlots] = {};
    thread_local uintptr_t t_CameraHitman = 0;
    thread_local StandIn t_StandIn {};
    thread_local bool t_Posting = false;

    struct Sent {
        uint64_t m_Actor;
        uint32_t m_Type;
        ULONGLONG m_At;
    };
    std::mutex g_Mutex;
    Sent g_Sent[4] {};
    std::vector<CloseCombatMessage> g_Received;
    std::unordered_map<uint64_t, uintptr_t> g_ActorRefs; // key, the actor's ZEntityRef

    uintptr_t Game() {
        return reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    }

    // 1 host, 2 client, 0 outside a session.
    uint8_t Role() {
        uintptr_t s_Network = 0;
        uint8_t s_InSession = 0, s_Role = 0;
        if (!Memory::Read(Game() + c_NetworkRva, s_Network) || !s_Network || !Memory::Read(s_Network + 0x13, s_InSession) || !s_InSession ||
            !Memory::Read(s_Network + 0x11, s_Role)) {
            return 0;
        }
        return s_Role;
    }

    void* __fastcall StandInSource(StandIn* p_This) {
        return &p_This->m_Source;
    }

    // Slot N of the stand-in: mov rcx, [rcx+8]; mov rax, [rcx]; jmp [rax+N*8].
    bool BuildStandInTable() {
        constexpr size_t c_ThunkSize = 16;
        auto* s_Code = static_cast<uint8_t*>(VirtualAlloc(nullptr, c_ThunkSize * c_RenderDestinationSlots, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!s_Code) {
            return false;
        }

        for (int i = 0; i < c_RenderDestinationSlots; ++i) {
            uint8_t* s_Thunk = s_Code + i * c_ThunkSize;
            const int32_t s_Offset = i * 8;
            const uint8_t s_Bytes[] = { 0x48, 0x8B, 0x49, 0x08, 0x48, 0x8B, 0x01, 0xFF, 0xA0 };
            memcpy(s_Thunk, s_Bytes, sizeof(s_Bytes));
            memcpy(s_Thunk + sizeof(s_Bytes), &s_Offset, sizeof(s_Offset));
            g_StandInTable[i] = s_Thunk;
        }
        g_StandInTable[c_GetSourceSlot] = reinterpret_cast<void*>(&StandInSource);

        DWORD s_Old = 0;
        return VirtualProtect(s_Code, c_ThunkSize * c_RenderDestinationSlots, PAGE_EXECUTE_READ, &s_Old) != 0;
    }

    RenderRef* __fastcall OnActiveRenderDestination(void* p_Manager, RenderRef* p_Result) {
        RenderRef* s_Result = g_ActiveRenderDestination(p_Manager, p_Result);
        const uintptr_t s_Hitman = t_CameraHitman;
        if (!s_Hitman || !s_Result || !s_Result->m_Interface) {
            return s_Result;
        }

        uintptr_t s_CameraRef = 0, s_Camera = 0;
        uint8_t s_ControlledHere = 1;
        if (!Memory::Read(s_Hitman + c_CameraRef, s_CameraRef) || !s_CameraRef || !Memory::Read(s_Hitman + c_Camera, s_Camera) || !s_Camera ||
            !Memory::Read(s_Camera + c_CameraControlledHere, s_ControlledHere) || s_ControlledHere) {
            return s_Result;
        }

        t_StandIn.m_VTable = g_StandInTable;
        t_StandIn.m_Real = s_Result->m_Interface;
        t_StandIn.m_Source = s_CameraRef;
        s_Result->m_Interface = reinterpret_cast<uintptr_t>(&t_StandIn);
        return s_Result;
    }

    void RunWithCamera(Step_t p_Step, uintptr_t p_This, uintptr_t p_HitmanField) {
        uintptr_t s_Hitman = 0;
        Memory::Read(p_This + p_HitmanField, s_Hitman);
        const uintptr_t s_Saved = t_CameraHitman;
        t_CameraHitman = s_Hitman;
        p_Step(p_This);
        t_CameraHitman = s_Saved;
    }

    void __fastcall OnSelectVictim(uintptr_t p_Victims) {
        RunWithCamera(g_SelectVictim, p_Victims, c_VictimHitman);
    }

    void __fastcall OnTakedownStart(uintptr_t p_Mode) {
        RunWithCamera(g_TakedownStart, p_Mode, c_ModeHitman);
    }

    int SlotOf(uintptr_t p_Hitman) {
        for (int i = 0; i < 4; ++i) {
            if (reinterpret_cast<uintptr_t>(Players::Hitman(i)) == p_Hitman) {
                return i;
            }
        }
        return -1;
    }

    uint64_t __fastcall OnPost(uintptr_t p_Queue, uintptr_t* p_Actor, uint32_t p_Type) {
        const uint64_t s_Taken = g_Post(p_Queue, p_Actor, p_Type);
        if (t_Posting || !(s_Taken & 0xFF) || !p_Actor || Role() != 1) {
            return s_Taken;
        }

        uintptr_t s_Hitman = 0;
        Memory::Read(p_Queue + c_QueueHitman, s_Hitman);
        const int s_Slot = SlotOf(s_Hitman);
        if (s_Slot < 0 || s_Slot == Players::LocalMultiplayerSlot()) {
            return s_Taken;
        }

        const uint64_t s_Actor = Entities::Key(p_Actor[0]);
        if (!s_Actor) {
            return s_Taken;
        }

        const ULONGLONG s_Now = GetTickCount64();
        {
            std::lock_guard s_Lock(g_Mutex);
            Sent& s_Sent = g_Sent[s_Slot];
            if (s_Sent.m_Actor == s_Actor && s_Sent.m_Type == p_Type && s_Now - s_Sent.m_At < c_ResendMs) {
                return s_Taken;
            }
            s_Sent = { s_Actor, p_Type, s_Now };
        }

        const CloseCombatMessage s_Message { static_cast<uint8_t>(s_Slot), s_Actor, p_Type };
        Net::Send(c_CloseCombatMessage, &s_Message, sizeof(s_Message));
        Log("[CoopProbe] close combat {:#x} against slot {} sent", p_Type, s_Slot);
        return s_Taken;
    }

    void OnCloseCombatMessage(const uint8_t* p_Payload, size_t p_Size) {
        if (p_Size < sizeof(CloseCombatMessage)) {
            return;
        }

        CloseCombatMessage s_Message;
        memcpy(&s_Message, p_Payload, sizeof(s_Message));
        std::lock_guard s_Lock(g_Mutex);
        g_Received.push_back(s_Message);
    }

    // The actor whose key this is, as {ZEntityRef, ZActor*}; false if none.
    bool FindActor(uint64_t p_Key, uintptr_t p_Actor[2]) {
        if (!Globals::ActorManager) {
            return false;
        }

        for (int s_Pass = 0; s_Pass < 2; ++s_Pass) {
            const auto s_Known = g_ActorRefs.find(p_Key);
            for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
                const uintptr_t s_Ref = *reinterpret_cast<const uintptr_t*>(&s_Entry);
                if (s_Known != g_ActorRefs.end() && s_Known->second == s_Ref && s_Entry.m_pInterfaceRef) {
                    p_Actor[0] = s_Ref;
                    p_Actor[1] = reinterpret_cast<uintptr_t>(s_Entry.m_pInterfaceRef);
                    return true;
                }
            }

            if (s_Pass == 0) {
                g_ActorRefs.clear();
                for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
                    const uintptr_t s_Ref = *reinterpret_cast<const uintptr_t*>(&s_Entry);
                    if (const uint64_t s_Key = Entities::Key(s_Ref)) {
                        g_ActorRefs[s_Key] = s_Ref;
                    }
                }
            }
        }
        return false;
    }

    void Post(const CloseCombatMessage& p_Message) {
        const int s_Local = Players::LocalMultiplayerSlot();
        if (p_Message.m_Slot != s_Local) {
            return;
        }

        const int s_Index = Players::MovementIndex(s_Local, "ZHM5MovementCloseCombat");
        const auto s_Hitman = reinterpret_cast<uintptr_t>(Players::Hitman(s_Local));
        uintptr_t s_Mode = 0, s_Queue = 0, s_QueueHitman = 0;
        if (s_Index < 0 || !s_Hitman || !Memory::Read(s_Hitman + c_MovementsOffset + s_Index * sizeof(uintptr_t), s_Mode) || !s_Mode ||
            !Memory::Read(s_Mode + c_ModeQueue, s_Queue) || !s_Queue || !Memory::Read(s_Queue + c_QueueHitman, s_QueueHitman) ||
            s_QueueHitman != s_Hitman) {
            Logger::Warn("[CoopProbe] no close combat queue on the local Hitman");
            return;
        }

        uintptr_t s_Actor[2] = {};
        if (!FindActor(p_Message.m_Actor, s_Actor)) {
            Logger::Warn("[CoopProbe] close combat actor {:#x} not found", p_Message.m_Actor);
            return;
        }

        t_Posting = true;
        const uint64_t s_Taken = g_Post(s_Queue, s_Actor, p_Message.m_Type);
        t_Posting = false;
        Log("[CoopProbe] close combat {:#x} from the host posted: {}", p_Message.m_Type, s_Taken & 0xFF);
    }

    bool Hook(uintptr_t p_Rva, void* p_Detour, void** p_Original, const char* p_What) {
        const auto s_Target = reinterpret_cast<void*>(Game() + p_Rva);
        if (MH_CreateHook(s_Target, p_Detour, p_Original) != MH_OK || MH_QueueEnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook {}", p_What);
            return false;
        }
        return true;
    }
}

void Melee::Install() {
    if (BuildStandInTable() &&
        Hook(c_ActiveRenderDestinationRva, reinterpret_cast<void*>(&OnActiveRenderDestination), reinterpret_cast<void**>(&g_ActiveRenderDestination),
             "the active render destination")) {
        Hook(c_SelectVictimRva, reinterpret_cast<void*>(&OnSelectVictim), reinterpret_cast<void**>(&g_SelectVictim), "melee victim selection");
        Hook(c_TakedownStartRva, reinterpret_cast<void*>(&OnTakedownStart), reinterpret_cast<void**>(&g_TakedownStart), "the takedown start");
    }
    Hook(c_PostCloseCombatRva, reinterpret_cast<void*>(&OnPost), reinterpret_cast<void**>(&g_Post), "close combat events");
    Net::Listen(c_CloseCombatMessage, &OnCloseCombatMessage);
}

void Melee::Update() {
    std::vector<CloseCombatMessage> s_Received;
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Received.swap(g_Received);
    }
    for (const auto& s_Message : s_Received) {
        Post(s_Message);
    }
}
