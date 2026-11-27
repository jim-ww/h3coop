#include "Heroes.h"

#include "Actions.h"
#include "Log.h"
#include "Logging.h"
#include "Memory.h"
#include "Net.h"
#include "Players.h"

#include <Glacier/ZActor.h>
#include <Glacier/ZEntity.h>
#include <Glacier/ZSpatialEntity.h>

#include <Globals.h>
#include <MinHook.h>
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <climits>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <intrin.h>
#include <string>
#include <map>
#include <mutex>
#include <tuple>
#include <vector>

namespace {
    // HITMAN3.exe 3.290.1: the AI's one Hitman is the hitman sensor
    // (ZActorManager+0x10710, 0x18 bytes, constructor 0x14041C7D0) and its
    // hero state at +0x8 (0x530 bytes). Its update (0x14041C980, host only)
    // gathers "the local player" into that state, runs each NPC's perception
    // of it (0x1404201A0, 0x1404228B0, a rotating batch: next actor index
    // DAT_144639A28) and copies the state into the HUD's game state
    // (0x140423B70, ZGameStatsManager's ZAIGameState).
    //
    // The host runs the gathering once more for every other player, into a
    // sensor of their own and with them as the local player, skipping the
    // perception and the HUD copy, and sends them the fields the HUD copy
    // reads (c_HeroMessage). Clients copy their state into their HUD with the
    // game's own copy.
    // A sensor only updates with a hero's condition set at +0x0 (the timed
    // facts the AI keeps about that character, trespassing is id 0x14), which
    // 0x1404263D0 (sensor, {Hitman ZEntityRef, its interface 0x144628EC8})
    // looks up and sets; the game does that once, for the local player.
    constexpr uintptr_t c_ConstructRva = 0x41C7D0;
    constexpr uintptr_t c_SetHeroRva = 0x4263D0;
    constexpr uintptr_t c_HeroInterfaceRva = 0x4628EC8;
    constexpr uintptr_t c_QueryInterfaceRva = 0xF12DD0;
    constexpr uintptr_t c_UpdateRva = 0x41C980;
    constexpr uintptr_t c_PerceiveRva = 0x4201A0;
    constexpr uintptr_t c_PerceiveAfterRva = 0x4228B0;
    constexpr uintptr_t c_CopyToHudRva = 0x423B70;
    constexpr uintptr_t c_NextActorRva = 0x4639A28;

    // Trespassing (condition 0x14 in the hero's condition set) and disguise
    // state come from the disguise sensor (ZActorManager+0x10738). Its area
    // pass (0x1405AE5F0) rebuilds the hero's keyword set (THashSet at +0x40)
    // from "the local player" and sets the in-area flags +0x89..+0x8B. Its
    // hero pass (0x1405ADAC0) turns those into conditions, reading the hero
    // through the actor manager's hitman sensor field directly (ZActorManager
    // 0x1430CEEA0, +0x10710), and keeps results at +0x30, +0x38 and
    // +0x8C..+0x8E. Each player gets their own copy of the flags and results,
    // swapped in for their pass; the keyword set is rebuilt every pass.
    constexpr uintptr_t c_HitmanSensorFieldRva = 0x30DF5B0;
    constexpr uintptr_t c_DisguiseSensorFieldRva = 0x30DF5D8;
    // Which zones the hero is in comes from ZDisguiseZoneManager (static at
    // 0x1430CC520): its update (0x1401E1740) queries the zones' volumes at
    // "the local player's" position into each zone node's flags (inside now
    // +0x3C, before +0x3D, +0x38), then fires enter/leave, which add and
    // remove the zone in the disguise sensor's list (sentinel at +0x20,
    // count +0x18; empty points to itself). Zone nodes are linked from the
    // manager's +0x20 until the node whose +0x10 is the manager's +0x30.
    constexpr uintptr_t c_ZoneManagerRva = 0x30CC520;
    constexpr uintptr_t c_ZoneUpdateRva = 0x1E1740;
    constexpr uintptr_t c_DisguiseAreaPassRva = 0x5AE5F0;
    constexpr uintptr_t c_DisguiseHeroPassRva = 0x5ADAC0;
    constexpr std::pair<uint32_t, uint32_t> c_DisguiseRanges[] = { { 0x30, 0x40 }, { 0x89, 0x8F } };
    constexpr size_t c_DisguiseBytes = (0x40 - 0x30) + (0x8F - 0x89);
    constexpr uintptr_t c_NetworkRva = 0x3194FD0;
    constexpr uint8_t c_HeroMessage = 4;
    constexpr ULONGLONG c_SendIntervalMs = 100;

    // The hero's conditions (timed facts; the HUD reads trespassing 0x14 and
    // others from the condition set of the actor manager's hitman sensor).
    // A set keeps ids at +0x9C (count +0x19C); 0x1403AD800 (set, id) tells
    // whether one is active, 0x1403AD6B0 (set, id, seconds) sets one. The
    // host sends the active ids; clients set them in their own hero's set
    // for a little longer than the send interval, so dropped ones expire.
    constexpr uintptr_t c_ConditionHasRva = 0x3AD800;
    constexpr uintptr_t c_ConditionSetRva = 0x3AD6B0;
    constexpr size_t c_MaxConditions = 96;
    constexpr float c_ConditionSeconds = 0.3f;

    // Hero state fields the HUD copy reads.
    constexpr std::pair<uint32_t, uint32_t> c_Ranges[] = { { 0x60, 0x170 }, { 0x220, 0x248 }, { 0x4E0, 0x4F0 } };
    constexpr size_t c_StateBytes = (0x170 - 0x60) + (0x248 - 0x220) + (0x4F0 - 0x4E0);

    using Update_t = void(__fastcall*)(uintptr_t p_Sensor);
    using Perceive_t = void(__fastcall*)(uintptr_t p_Sensor, uintptr_t p_Actor);
    Update_t g_Update = nullptr;
    Perceive_t g_Perceive = nullptr;
    Perceive_t g_PerceiveAfter = nullptr;
    Update_t g_CopyToHud = nullptr;

    thread_local bool t_HeroPass = false;

    // Each multi-hero part can be switched off live (Heroes::Switch), to
    // tell which one a problem comes from.
    std::atomic<bool> g_PerPlayerPerception { true }, g_PerPlayerCover { true }, g_PerPlayerBehavior { true },
        g_PerPlayerSituations { true }, g_PerPlayerDisguise { true }, g_PerPlayerHitman { true };

    // A hitman sensor per player slot (host: the other players; client: its
    // own, holding what the host sent).
    struct Sensor {
        uintptr_t m_Words[3];
        bool m_Built;
        uint8_t m_Disguise[c_DisguiseBytes];
        bool m_HasDisguise;
        std::map<uintptr_t, uint32_t> m_ZoneFlags; // zone node, its +0x3C..+0x3F
        uintptr_t m_ZoneList[3]; // the disguise sensor's +0x18, +0x20, +0x28
        bool m_HasZoneList;
    };
    Sensor g_Sensors[4] {};
    ULONGLONG g_SentAt = 0;

    std::mutex g_Mutex;
    std::vector<uint8_t> g_Received;
    std::vector<int32_t> g_ReceivedConditions;

    std::mutex g_FocusMutex;
    std::map<uintptr_t, int> g_Focus; // actor, player slot (see ChooseFocus)
    // An NPC's perception state about its focus player (ZKnowledge+0x60 to
    // +0x88: attention +0x64, last attention +0x68, state +0x6C, build-up
    // +0x74/+0x78, its time +0x80) is kept per player and swapped in with the
    // focus, so attention on one player never carries over to another.
    constexpr uint32_t c_AttentionBegin = 0x60, c_AttentionEnd = 0x88;
    using AttentionBlock = std::array<uint8_t, c_AttentionEnd - c_AttentionBegin>;
    std::map<std::pair<uintptr_t, int>, AttentionBlock> g_Attention; // actor and player slot
    std::map<uintptr_t, AttentionBlock> g_CalmAttention; // the actor's block when it last had no attention
    // Actors' running behaviour objects and the player each started with.
    std::map<uintptr_t, std::pair<uintptr_t, int>> g_BehaviorFocus;
    // NPCs that are members of a situation about a player: actor, that
    // player (see PrepareSituations).
    std::map<uintptr_t, int> g_SituationFocus;
    int g_Passes = 0, g_Sent = 0, g_ReceivedCount = 0, g_Copied = 0;

    uintptr_t Game() {
        return reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    }

    uint8_t Role() {
        uintptr_t s_Network = 0;
        uint8_t s_InSession = 0, s_Role = 0;
        if (!Memory::Read(Game() + c_NetworkRva, s_Network) || !s_Network || !Memory::Read(s_Network + 0x13, s_InSession) || !s_InSession ||
            !Memory::Read(s_Network + 0x11, s_Role)) {
            return 0;
        }
        return s_Role;
    }

    // Everything above belongs to one level: the game makes a new hitman
    // sensor (and new condition sets, hero states, zones) per level. Drops
    // it all when the actor manager's hitman sensor is a different one.
    uintptr_t g_Level[3] = {}; // the hitman sensor, its condition set and hero state

    void ForgetLevel() {
        for (auto& s_Sensor : g_Sensors) {
            s_Sensor = Sensor {};
        }
        {
            std::lock_guard s_Lock(g_FocusMutex);
            g_Focus.clear();
            g_Attention.clear();
            g_CalmAttention.clear();
            g_BehaviorFocus.clear();
            g_SituationFocus.clear();
        }
        std::lock_guard s_Lock(g_Mutex);
        g_Received.clear();
        g_ReceivedConditions.clear();
    }

    // The AI tick (0x14016D2F0) only runs while a level runs.
    bool LevelRunning() {
        return Players::LevelRunning();
    }

    // False while there is no running level; forgets the last one when it
    // changed.
    bool CheckLevel() {
        uintptr_t s_Level[3] = {};
        // A level that stops running (death, restart, loading) may come back
        // with its objects at the same addresses but freed and remade: forget
        // everything as soon as it stops.
        if (LevelRunning() && Memory::Read(Game() + c_HitmanSensorFieldRva, s_Level[0]) && s_Level[0]) {
            Memory::Read(s_Level[0], s_Level + 1, sizeof(uintptr_t) * 2);
        }
        // A restart keeps the level running and its objects at the same
        // addresses: the hero spawns firing again mark it.
        static unsigned s_Generation = 0;
        const unsigned s_Now = Players::LevelGeneration();
        if (memcmp(s_Level, g_Level, sizeof(s_Level)) != 0 || s_Now != s_Generation) {
            ForgetLevel();
            memcpy(g_Level, s_Level, sizeof(s_Level));
            s_Generation = s_Now;
        }
        return s_Level[0] && s_Level[1] && s_Level[2] && LevelRunning();
    }

    uintptr_t SensorOf(int p_Slot) {
        Sensor& s_Sensor = g_Sensors[p_Slot];
        if (!s_Sensor.m_Built) {
            uintptr_t s_Result;
            if (!Memory::Call(Game() + c_ConstructRva, { reinterpret_cast<uintptr_t>(s_Sensor.m_Words), 0, 0, 0 }, s_Result) ||
                !s_Sensor.m_Words[1]) {
                return 0;
            }
            s_Sensor.m_Built = true;
        }

        if (!s_Sensor.m_Words[0]) {
            const auto s_Entity = reinterpret_cast<uintptr_t>(Players::EntityRef(p_Slot));
            uintptr_t s_Hero[2] = { s_Entity, 0 }, s_Result;
            if (!s_Entity || !Memory::Call(Game() + c_QueryInterfaceRva, { s_Entity, Game() + c_HeroInterfaceRva, 0, 0 }, s_Hero[1]) ||
                !Memory::Call(Game() + c_SetHeroRva, { reinterpret_cast<uintptr_t>(s_Sensor.m_Words), reinterpret_cast<uintptr_t>(s_Hero), 0, 0 },
                              s_Result) ||
                !s_Sensor.m_Words[0]) {
                return 0;
            }
        }
        return reinterpret_cast<uintptr_t>(s_Sensor.m_Words);
    }

    void SwapDisguise(uintptr_t p_Sensor, Sensor& p_Player) {
        uint8_t s_Current[c_DisguiseBytes];
        size_t s_At = 0;
        for (const auto& [s_Begin, s_End] : c_DisguiseRanges) {
            Memory::Read(p_Sensor + s_Begin, s_Current + s_At, s_End - s_Begin);
            if (p_Player.m_HasDisguise) {
                Memory::Write(p_Sensor + s_Begin, p_Player.m_Disguise + s_At, s_End - s_Begin);
            }
            s_At += s_End - s_Begin;
        }
        memcpy(p_Player.m_Disguise, s_Current, sizeof(s_Current));
        p_Player.m_HasDisguise = true;
    }

    // Swaps the zone state of the hero being computed (the zone nodes' flags
    // and the disguise sensor's zone list) with the player's own.
    void SwapZones(uintptr_t p_Disguise, Sensor& p_Player) {
        const uintptr_t s_Manager = Game() + c_ZoneManagerRva;
        uintptr_t s_Node = 0;
        Memory::Read(s_Manager + 0x20, s_Node);
        std::map<uintptr_t, uint32_t> s_Current;
        for (int s_Guard = 0; s_Node && s_Node + 0x10 != s_Manager + 0x30 && s_Guard < 4096; ++s_Guard) {
            uint32_t s_Flags = 0;
            Memory::Read(s_Node + 0x3C, s_Flags);
            s_Current[s_Node] = s_Flags;
            const auto s_Saved = p_Player.m_ZoneFlags.find(s_Node);
            const uint32_t s_Mine = s_Saved != p_Player.m_ZoneFlags.end() ? s_Saved->second : 0;
            Memory::Write(s_Node + 0x3C, &s_Mine, sizeof(s_Mine));
            Memory::Read(s_Node, s_Node);
        }
        p_Player.m_ZoneFlags.swap(s_Current);

        uintptr_t s_List[3] = {};
        Memory::Read(p_Disguise + 0x18, s_List, sizeof(s_List));
        if (!p_Player.m_HasZoneList) {
            p_Player.m_ZoneList[0] = 0;
            p_Player.m_ZoneList[1] = p_Disguise + 0x20;
            p_Player.m_ZoneList[2] = p_Disguise + 0x20;
        }
        Memory::Write(p_Disguise + 0x18, p_Player.m_ZoneList, sizeof(s_List));
        memcpy(p_Player.m_ZoneList, s_List, sizeof(s_List));
        p_Player.m_HasZoneList = true;
    }

    // One player's hero pass, run as that player: the hitman sensor's
    // gathering into their sensor, then the disguise sensor's hero pass with
    // their sensor and their disguise state in the actor manager.
    void HeroPass(void* p_Player) {
        auto& s_Player = *static_cast<Sensor*>(p_Player);
        const auto s_Sensor = reinterpret_cast<uintptr_t>(s_Player.m_Words);
        g_Update(s_Sensor);

        uintptr_t s_HostSensor = 0, s_Disguise = 0, s_Result;
        if (!Memory::Read(Game() + c_HitmanSensorFieldRva, s_HostSensor) || !Memory::Read(Game() + c_DisguiseSensorFieldRva, s_Disguise) ||
            !s_HostSensor || !s_Disguise) {
            return;
        }

        Memory::Write(Game() + c_HitmanSensorFieldRva, &s_Sensor, sizeof(s_Sensor));
        SwapDisguise(s_Disguise, s_Player); // the player's state in, the host's out
        SwapZones(s_Disguise, s_Player);
        Memory::Call(Game() + c_ZoneUpdateRva, { Game() + c_ZoneManagerRva, 0, 0, 0 }, s_Result);
        Memory::Call(Game() + c_DisguiseAreaPassRva, { s_Disguise, 0, 0, 0 }, s_Result);
        Memory::Call(Game() + c_DisguiseHeroPassRva, { s_Disguise, 0, 0, 0 }, s_Result);
        SwapZones(s_Disguise, s_Player);
        SwapDisguise(s_Disguise, s_Player); // the host's back, the player's kept
        Memory::Write(Game() + c_HitmanSensorFieldRva, &s_HostSensor, sizeof(s_HostSensor));
    }

    // Payload: slot, the HUD's hero state fields, condition count, ids.
    void SendState(int p_Slot, const Sensor& p_Sensor) {
        uint8_t s_Payload[1 + c_StateBytes + 1 + c_MaxConditions * 4];
        s_Payload[0] = static_cast<uint8_t>(p_Slot);
        size_t s_At = 1;
        for (const auto& [s_Begin, s_End] : c_Ranges) {
            Memory::Read(p_Sensor.m_Words[1] + s_Begin, s_Payload + s_At, s_End - s_Begin);
            s_At += s_End - s_Begin;
        }

        const uintptr_t s_Set = p_Sensor.m_Words[0];
        uint32_t s_Count = 0;
        Memory::Read(s_Set + 0x19C, s_Count);
        uint8_t& s_Active = s_Payload[s_At++];
        s_Active = 0;
        for (uint32_t i = 0; i < s_Count && i < 64 && s_Active < c_MaxConditions; ++i) {
            int32_t s_Id = 0;
            uintptr_t s_Has = 0;
            Memory::Read(s_Set + 0x9C + i * 4, s_Id);
            if (Memory::Call(Game() + c_ConditionHasRva, { s_Set, static_cast<uintptr_t>(s_Id), 0, 0 }, s_Has) && (s_Has & 0xFF)) {
                memcpy(s_Payload + s_At, &s_Id, 4);
                s_At += 4;
                ++s_Active;
            }
        }
        Net::Send(c_HeroMessage, s_Payload, s_At);
    }

    using SetCondition_t = void(__fastcall*)(uintptr_t p_Set, int32_t p_Id, float p_Seconds);

    bool SetCondition(uintptr_t p_Set, int32_t p_Id) {
        __try {
            reinterpret_cast<SetCondition_t>(Game() + c_ConditionSetRva)(p_Set, p_Id, c_ConditionSeconds);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    void __fastcall OnUpdate(uintptr_t p_Sensor) {
        // The update perceives a batch of NPCs from the next actor index and
        // completes the sensor's cycle (copies its totals, resets them) when
        // it reaches the last one. NPCs focused on other players add to
        // those players' sensors during the local batch, so their passes
        // start from the same index and complete in the same frame.
        int32_t s_BatchStart = 0;
        Memory::Read(Game() + c_NextActorRva, s_BatchStart);
        g_Update(p_Sensor);
        if (t_HeroPass || Role() != 1 || !CheckLevel()) {
            return;
        }

        const int s_Local = Players::LocalMultiplayerSlot();
        const ULONGLONG s_Now = GetTickCount64();
        const bool s_Send = s_Now - g_SentAt >= c_SendIntervalMs;
        if (s_Send) {
            g_SentAt = s_Now;
        }

        bool s_Passed = false;
        for (int i = 0; i < 4; ++i) {
            if (i == s_Local || !Players::Hitman(i) || !Players::NetPlayer(i)) {
                continue;
            }

            const uintptr_t s_Sensor = SensorOf(i);
            if (!s_Sensor) {
                continue;
            }

            int32_t s_NextActor = 0;
            Memory::Read(Game() + c_NextActorRva, s_NextActor);
            Memory::Write(Game() + c_NextActorRva, &s_BatchStart, sizeof(s_BatchStart));
            ++g_Passes;
            t_HeroPass = true;
            Actions::RunAsPlayer(i, &HeroPass, &g_Sensors[i]);
            t_HeroPass = false;
            Memory::Write(Game() + c_NextActorRva, &s_NextActor, sizeof(s_NextActor));

            if (s_Send) {
                SendState(i, g_Sensors[i]);
                ++g_Sent;
            }
            s_Passed = true;
        }

        // The area pass rebuilds the disguise sensor's hero keyword set
        // (+0x40, and +0x60) in place, which the swaps do not cover: build
        // the local player's again, or the disguise sensor's NPC batch (its
        // enforcer check 0x1405AE980) would judge the last player's outfit.
        uintptr_t s_Disguise = 0, s_Result;
        if (s_Passed && Memory::Read(Game() + c_DisguiseSensorFieldRva, s_Disguise) && s_Disguise) {
            Memory::Call(Game() + c_DisguiseAreaPassRva, { s_Disguise, 0, 0, 0 }, s_Result);
        }
    }

    // NPC focus. The AI knows characters through knowledge nodes (pool
    // DAT_14307B868, 0x200 each, refcount +0x1F0) and keeps what one node
    // knows about another in relations (0xA0 each, refcount +0x8, timed facts
    // at +0x20, count +0x40; map DAT_1429AA4E0 keyed by the two nodes'
    // indices). "The Hitman" is one node: the condition set of the actor
    // manager's hitman sensor (*0x1430DF5B0), which some 250 functions read.
    // An NPC's ZKnowledge (IActor vf 0xA0 at actor+0x2E8: its node at +0x18,
    // attention +0x64) caches its relation to that node at +0x48
    // (0x14017ABC0), and the per-NPC perception (0x1404201A0, then
    // 0x1404228B0; (sensor, actor entry), the actor at entry+0x8) reads and
    // writes that relation, whatever sensor it is given.
    //
    // Each NPC deals with one player (see ChooseFocus). An NPC focused on
    // another player perceives as that player, with that player's sensor in
    // the actor manager (so their node is "the Hitman") and its relation to
    // them at +0x48.
    constexpr uintptr_t c_NodePoolRva = 0x307B868;
    constexpr uintptr_t c_RelationMapRva = 0x29AA4E0;
    constexpr uintptr_t c_FindRelationRva = 0x12E480;
    constexpr uintptr_t c_RelationRva = 0x179F40; // (knowledge, out*, node*): finds or makes one; drops a node ref
    constexpr uintptr_t c_FactPoolRva = 0x30DDBA0;
    constexpr uintptr_t c_GameTimeRva = 0x3C1C8A0;
    constexpr uint32_t c_SeesFact = 0x42; // AIET_InSight

    bool PositionOf(void* p_Spatial, float (&p_Out)[3]) {
        __try {
            if (!p_Spatial) {
                return false;
            }
            const auto s_Matrix = static_cast<ZSpatialEntity*>(p_Spatial)->GetObjectToWorldMatrix();
            p_Out[0] = s_Matrix.Trans.x;
            p_Out[1] = s_Matrix.Trans.y;
            p_Out[2] = s_Matrix.Trans.z;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    void* ActorSpatial(uintptr_t p_Actor) {
        __try {
            return ZEntityRef(reinterpret_cast<ZEntityType**>(p_Actor + 8)).QueryInterface<ZSpatialEntity>();
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return nullptr;
        }
    }

    uintptr_t KnowledgeOf(uintptr_t p_Actor) {
        // IActor at actor+0x2E8, vf 0xA0: the actor's ZKnowledge.
        const uintptr_t s_Actor = p_Actor + 0x2E8;
        uintptr_t s_Vtable = 0, s_Get = 0, s_Knowledge = 0;
        if (Memory::Read(s_Actor, s_Vtable) && s_Vtable && Memory::Read(s_Vtable + 0xA0, s_Get) &&
            Memory::Call(s_Get, { s_Actor, 0, 0, 0 }, s_Knowledge)) {
            return s_Knowledge;
        }
        return 0;
    }

    float Attention(uintptr_t p_Actor) {
        const uintptr_t s_Knowledge = KnowledgeOf(p_Actor);
        float s_Attention = 0.f;
        if (s_Knowledge) {
            Memory::Read(s_Knowledge + 0x64, s_Attention);
        }
        return s_Attention;
    }

    uint32_t NodeIndex(uintptr_t p_Node) {
        uintptr_t s_Pool = 0;
        Memory::Read(Game() + c_NodePoolRva, s_Pool);
        return static_cast<uint32_t>((p_Node - s_Pool) >> 9);
    }

    // The NPC's existing relation to a player's node, or 0.
    uintptr_t FindRelation(uintptr_t p_Knowledge, uintptr_t p_Node) {
        uintptr_t s_Node = 0, s_Relation = 0, s_Result;
        if (!Memory::Read(p_Knowledge + 0x18, s_Node) || !s_Node || !p_Node ||
            !Memory::Call(Game() + c_FindRelationRva,
                          { Game() + c_RelationMapRva, reinterpret_cast<uintptr_t>(&s_Relation), NodeIndex(s_Node), NodeIndex(p_Node) },
                          s_Result)) {
            return 0;
        }
        return s_Relation;
    }

    // The NPC's relation to a player's node, made if missing. Callers hold
    // it only for one call (see RunSwapped): relations live and die by the
    // game's own rules, and no pointer to one is kept between calls.
    uintptr_t RelationTo(uintptr_t p_Knowledge, uintptr_t p_Node) {
        if (!p_Node) {
            return 0;
        }
        // The call takes over one reference to the node.
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(p_Node + 0x1F0));
        uintptr_t s_Node = p_Node, s_Relation = 0, s_Result;
        if (!Memory::Call(Game() + c_RelationRva,
                          { p_Knowledge, reinterpret_cast<uintptr_t>(&s_Relation), reinterpret_cast<uintptr_t>(&s_Node), 0 }, s_Result)) {
            return 0;
        }
        return s_Relation;
    }

    // What an NPC's relation to a player says now. Fact ids are
    // EAIEventType (SDK Enums.h): sight sets AIET_InSight, a player's shots
    // AIET_SoundHitmanGunShot and the like, each for a while.
    struct Awareness {
        bool m_Sees = false;
        int64_t m_Latest = INT64_MIN; // start of the newest active fact
    };

    Awareness AwarenessOf(uintptr_t p_Relation) {
        Awareness s_Awareness;
        uint32_t s_Count = 0;
        uintptr_t s_Pool = 0;
        int64_t s_Now = 0;
        if (!p_Relation || !Memory::Read(p_Relation + 0x40, s_Count) || !Memory::Read(Game() + c_FactPoolRva, s_Pool) || !s_Pool ||
            !Memory::Read(Game() + c_GameTimeRva, s_Now)) {
            return s_Awareness;
        }
        for (uint32_t i = 0; i < s_Count && i < 16; ++i) {
            uint16_t s_Index = 0;
            uint32_t s_Fact[3] = {}; // id (top bit: inactive), start, end (game time >> 12; -1: never)
            if (!Memory::Read(p_Relation + 0x20 + i * 2, s_Index) || !Memory::Read(s_Pool + s_Index * 0xCull, s_Fact, sizeof(s_Fact))) {
                break;
            }
            const int64_t s_End = s_Fact[2] == 0xFFFFFFFF ? INT64_MAX : static_cast<int64_t>(s_Fact[2]) << 12;
            if ((s_Fact[0] & 0x80000000) || s_End <= s_Now) {
                continue;
            }
            s_Awareness.m_Sees |= s_Fact[0] == c_SeesFact;
            s_Awareness.m_Latest = (std::max)(s_Awareness.m_Latest, static_cast<int64_t>(s_Fact[1]) << 12);
        }
        return s_Awareness;
    }

    Awareness AwarenessOf(uintptr_t p_Knowledge, int p_Slot) {
        uintptr_t s_Relation = 0;
        if (p_Slot == Players::LocalMultiplayerSlot()) {
            Memory::Read(p_Knowledge + 0x48, s_Relation);
        }
        else {
            s_Relation = FindRelation(p_Knowledge, g_Sensors[p_Slot].m_Words[0]);
        }
        return AwarenessOf(s_Relation);
    }

    bool Sees(uintptr_t p_Knowledge, int p_Slot) {
        return AwarenessOf(p_Knowledge, p_Slot).m_Sees;
    }

    // NPC conditions (EAISharedEventType, on the NPC's own node: its
    // ZKnowledge+0x10, +0x10) that mean it is dealing with a Hitman.
    constexpr int32_t c_EngagedConditions[] = {
        0x06,  // AISET_CloseCombatArrest
        0x07,  // AISET_ReadyForCloseCombatArrest
        0x8A,  // AISET_EscortingOut
        0x95,  // AISET_Shooting
        0xA1,  // AISET_StandOffEscalated
        0xAD,  // AISET_InArrest
        0xAE,  // AISET_Arrestor
        0xAF,  // AISET_InCombat
        0xB0,  // AISET_InCombatWithGuards
        0xB3,  // AISET_CloseCombat
    };

    bool Engaged(uintptr_t p_Actor) {
        const uintptr_t s_Knowledge = KnowledgeOf(p_Actor);
        uintptr_t s_Self = 0, s_Node = 0, s_Has = 0;
        if (!s_Knowledge || !Memory::Read(s_Knowledge + 0x10, s_Self) || !s_Self || !Memory::Read(s_Self + 0x10, s_Node) || !s_Node) {
            return false;
        }
        for (const int32_t s_Id : c_EngagedConditions) {
            if (Memory::Call(Game() + c_ConditionHasRva, { s_Node, static_cast<uintptr_t>(s_Id), 0, 0 }, s_Has) && (s_Has & 0xFF)) {
                return true;
            }
        }
        return false;
    }

    // A player's own knowledge node (the local one's is the actor manager's
    // hitman sensor's).
    uintptr_t NodeOf(int p_Slot) {
        if (p_Slot == Players::LocalMultiplayerSlot()) {
            uintptr_t s_Sensor = 0, s_Node = 0;
            return Memory::Read(Game() + c_HitmanSensorFieldRva, s_Sensor) && s_Sensor && Memory::Read(s_Sensor, s_Node) ? s_Node : 0;
        }
        return p_Slot >= 0 && p_Slot < 4 && g_Sensors[p_Slot].m_Built ? g_Sensors[p_Slot].m_Words[0] : 0;
    }

    // Whether a player is trespassing (AISET_Trespassing on their node).
    bool Trespassing(int p_Slot) {
        const uintptr_t s_Node = NodeOf(p_Slot);
        uintptr_t s_Has = 0;
        return s_Node && Memory::Call(Game() + c_ConditionHasRva, { s_Node, 0x14, 0, 0 }, s_Has) && (s_Has & 0xFF);
    }

    // The focus: an engaged NPC (above) keeps its player. A player the NPC
    // sees trespassing goes before others. Otherwise an NPC with attention
    // keeps its player while it sees them, or while it sees nobody else. Without attention: the player it
    // sees, else the one it has the newest active fact about (heard
    // shooting, ...), else the nearest; ties go to the nearest. Attention is
    // per player (SwitchAttention), so a switch starts from what the NPC
    // knew about the new player.
    int ChooseFocus(uintptr_t p_Actor) {
        const int s_Local = Players::LocalMultiplayerSlot();
        int s_Current = s_Local;
        {
            std::lock_guard s_Lock(g_FocusMutex);
            const auto s_Found = g_Focus.find(p_Actor);
            if (s_Found != g_Focus.end()) {
                s_Current = s_Found->second;
            }
        }
        // A member of a situation deals with the player the situation is
        // about: a guard drawn into a fight or search over one player joins
        // it about that player, whoever it watched before.
        {
            std::lock_guard s_Lock(g_FocusMutex);
            const auto s_Member = g_SituationFocus.find(p_Actor);
            if (s_Member != g_SituationFocus.end() && (s_Member->second == s_Local || g_Sensors[s_Member->second].m_Built)) {
                return s_Member->second;
            }
        }
        // An NPC engaged with its player (arrest, combat, stand-off, ...) is
        // engaged with that player only: it stays with them, dead or not,
        // until it calms down, so its alert state never carries over.
        if (Engaged(p_Actor) && s_Current >= 0 && s_Current < 4 && (s_Current == s_Local || g_Sensors[s_Current].m_Built)) {
            return s_Current;
        }

        float s_Npc[3];
        if (!PositionOf(ActorSpatial(p_Actor), s_Npc)) {
            return s_Current;
        }
        const uintptr_t s_Knowledge = KnowledgeOf(p_Actor);
        int s_Best = s_Local;
        Awareness s_BestAwareness, s_CurrentAwareness;
        bool s_CurrentThere = false, s_BestSuspect = false, s_CurrentSuspect = false;
        float s_BestDistance = 1e30f;
        for (int i = 0; i < 4; ++i) {
            float s_Hero[3];
            if (!Players::Hitman(i) || (i != s_Local && !g_Sensors[i].m_Built) || !PositionOf(Players::Spatial(i), s_Hero)) {
                continue;
            }
            const Awareness s_Awareness = s_Knowledge ? AwarenessOf(s_Knowledge, i) : Awareness {};
            const bool s_Suspect = s_Awareness.m_Sees && Trespassing(i);
            if (i == s_Current) {
                s_CurrentAwareness = s_Awareness;
                s_CurrentThere = true;
                s_CurrentSuspect = s_Suspect;
            }
            const float s_Dx = s_Hero[0] - s_Npc[0], s_Dy = s_Hero[1] - s_Npc[1], s_Dz = s_Hero[2] - s_Npc[2];
            const float s_Distance = s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz;
            const auto s_Rank = std::tuple { s_Suspect, s_Awareness.m_Sees, s_Awareness.m_Latest, -s_Distance };
            if (s_Rank > std::tuple { s_BestSuspect, s_BestAwareness.m_Sees, s_BestAwareness.m_Latest, -s_BestDistance }) {
                s_BestSuspect = s_Suspect;
                s_BestAwareness = s_Awareness;
                s_BestDistance = s_Distance;
                s_Best = i;
            }
        }
        if (s_CurrentThere && Attention(p_Actor) > 0.f && (s_CurrentSuspect || !s_BestSuspect) &&
            (s_CurrentAwareness.m_Sees || !s_BestAwareness.m_Sees)) {
            return s_Current;
        }
        return s_Best;
    }

    // Moves the NPC's perception state from one focus player to another.
    void SwitchAttention(uintptr_t p_Actor, int p_From, int p_To) {
        const uintptr_t s_Knowledge = KnowledgeOf(p_Actor);
        AttentionBlock s_Block;
        if (!s_Knowledge || !Memory::Read(s_Knowledge + c_AttentionBegin, s_Block.data(), s_Block.size())) {
            return;
        }
        std::lock_guard s_Lock(g_FocusMutex);
        g_Attention[{ p_Actor, p_From }] = s_Block;
        const auto s_Saved = g_Attention.find({ p_Actor, p_To });
        if (s_Saved != g_Attention.end()) {
            s_Block = s_Saved->second;
        }
        else {
            const auto s_Calm = g_CalmAttention.find(p_Actor);
            s_Block = s_Calm != g_CalmAttention.end() ? s_Calm->second : AttentionBlock {};
        }
        Memory::Write(s_Knowledge + c_AttentionBegin, s_Block.data(), s_Block.size());
    }

    // Remembers what the NPC's perception state looks like without
    // attention, the start for players it has not perceived yet.
    void NoteCalm(uintptr_t p_Actor) {
        const uintptr_t s_Knowledge = KnowledgeOf(p_Actor);
        float s_Attention = 1.f;
        AttentionBlock s_Block;
        if (s_Knowledge && Memory::Read(s_Knowledge + 0x64, s_Attention) && s_Attention <= 0.f &&
            Memory::Read(s_Knowledge + c_AttentionBegin, s_Block.data(), s_Block.size())) {
            std::lock_guard s_Lock(g_FocusMutex);
            g_CalmAttention[p_Actor] = s_Block;
        }
    }

    // Running NPC code as its focus player: their sensor in the actor
    // manager (their node is "the Hitman"), the NPC's relation to them as its
    // hero relation (ZKnowledge+0x48), and their GUID as this machine's. Only
    // in the AI tick's sequential steps (see docs/ai.md, Knowledge).
    struct FocusCall {
        void (*m_Call)(void*);
        void* m_Context;
        uintptr_t m_Sensor;
        uintptr_t m_Knowledge;
        uintptr_t m_Relation;
    };

    thread_local bool t_AsFocus = false;

    void RunSwapped(void* p_Call) {
        const auto& s_Call = *static_cast<FocusCall*>(p_Call);
        uintptr_t s_HostSensor = 0, s_HostRelation = 0;
        if (!Memory::Read(Game() + c_HitmanSensorFieldRva, s_HostSensor) || !s_HostSensor ||
            !Memory::Read(s_Call.m_Knowledge + 0x48, s_HostRelation)) {
            return;
        }
        // One reference for the call (relation refcount +8), so the game's
        // own take-and-release pairs inside cannot free it meanwhile; it goes
        // back to what it was after, without freeing.
        int32_t s_References = 0;
        Memory::Read(s_Call.m_Relation + 8, s_References);
        ++s_References;
        Memory::Write(s_Call.m_Relation + 8, &s_References, sizeof(s_References));
        Memory::Write(Game() + c_HitmanSensorFieldRva, &s_Call.m_Sensor, sizeof(uintptr_t));
        Memory::Write(s_Call.m_Knowledge + 0x48, &s_Call.m_Relation, sizeof(uintptr_t));
        t_AsFocus = true;
        __try {
            s_Call.m_Call(s_Call.m_Context);
        }
        __finally {
            t_AsFocus = false;
            Memory::Read(s_Call.m_Relation + 8, s_References);
            --s_References;
            Memory::Write(s_Call.m_Relation + 8, &s_References, sizeof(s_References));
            // If the game set a new hero relation meanwhile (refcounted, see
            // 0x14017ABC0), that one stays.
            uintptr_t s_Now = 0;
            if (Memory::Read(s_Call.m_Knowledge + 0x48, s_Now) && s_Now == s_Call.m_Relation) {
                Memory::Write(s_Call.m_Knowledge + 0x48, &s_HostRelation, sizeof(uintptr_t));
            }
            Memory::Write(Game() + c_HitmanSensorFieldRva, &s_HostSensor, sizeof(uintptr_t));
        }
    }

    int FocusOf(uintptr_t p_Actor) {
        std::lock_guard s_Lock(g_FocusMutex);
        const auto s_Found = g_Focus.find(p_Actor);
        return s_Found != g_Focus.end() ? s_Found->second : Players::LocalMultiplayerSlot();
    }

    enum class Focused { Local, Ran, Skipped };

    // Runs p_Call as the NPC's focus player when that is another player
    // (Ran), or tells the caller to run it as is (Local). Skipped: the NPC's
    // relation to that player could not be had, so it would judge the local
    // one; nothing ran.
    Focused RunAsFocus(uintptr_t p_Actor, int p_Focus, void (*p_Call)(void*), void* p_Context) {
        if (t_AsFocus || p_Focus == Players::LocalMultiplayerSlot() || p_Focus < 0 || p_Focus >= 4 || !g_Sensors[p_Focus].m_Built) {
            return Focused::Local;
        }
        const uintptr_t s_Knowledge = KnowledgeOf(p_Actor);
        const uintptr_t s_Relation = s_Knowledge ? RelationTo(s_Knowledge, g_Sensors[p_Focus].m_Words[0]) : 0;
        if (!s_Relation) {
            return Focused::Skipped;
        }
        FocusCall s_Call { p_Call, p_Context, reinterpret_cast<uintptr_t>(g_Sensors[p_Focus].m_Words), s_Knowledge, s_Relation };
        Actions::RunAsPlayer(p_Focus, &RunSwapped, &s_Call);
        return Focused::Ran;
    }

    struct PerceiveCall {
        Perceive_t m_Function;
        uintptr_t m_Sensor;
        uintptr_t m_Entry;
    };

    void RunPerceive(void* p_Call) {
        const auto& s_Call = *static_cast<PerceiveCall*>(p_Call);
        s_Call.m_Function(s_Call.m_Sensor, s_Call.m_Entry);
    }

    // Runs one of the two perception steps for the NPC's focus, with that
    // player's sensor.
    void PerceiveFor(Perceive_t p_Function, uintptr_t p_Sensor, uintptr_t p_Entry, bool p_Choose) {
        uintptr_t s_Actor = 0;
        if (t_HeroPass || !g_PerPlayerPerception || Role() != 1 || !CheckLevel() || !Memory::Read(p_Entry + 8, s_Actor) || !s_Actor) {
            if (!t_HeroPass) {
                p_Function(p_Sensor, p_Entry);
            }
            return;
        }

        int s_Focus;
        if (p_Choose) {
            NoteCalm(s_Actor);
            const int s_Previous = FocusOf(s_Actor);
            s_Focus = ChooseFocus(s_Actor);
            if (s_Focus != s_Previous) {
                SwitchAttention(s_Actor, s_Previous, s_Focus);
            }
            std::lock_guard s_Lock(g_FocusMutex);
            g_Focus[s_Actor] = s_Focus;
            // Joining a situation about another player: the running
            // behaviour (about the old one) takes the new player too.
            const auto s_Member = g_SituationFocus.find(s_Actor);
            if (s_Focus != s_Previous && s_Member != g_SituationFocus.end() && s_Member->second == s_Focus) {
                g_BehaviorFocus.erase(s_Actor);
            }
        }
        else {
            s_Focus = FocusOf(s_Actor);
        }

        const bool s_Other = s_Focus >= 0 && s_Focus < 4 && s_Focus != Players::LocalMultiplayerSlot();
        PerceiveCall s_Call { p_Function, s_Other ? reinterpret_cast<uintptr_t>(g_Sensors[s_Focus].m_Words) : p_Sensor, p_Entry };
        if (RunAsFocus(s_Actor, s_Focus, &RunPerceive, &s_Call) == Focused::Local) {
            p_Function(p_Sensor, p_Entry);
        }
    }

    void __fastcall OnPerceive(uintptr_t p_Sensor, uintptr_t p_Actor) {
        PerceiveFor(g_Perceive, p_Sensor, p_Actor, true);
    }

    void __fastcall OnPerceiveAfter(uintptr_t p_Sensor, uintptr_t p_Actor) {
        PerceiveFor(g_PerceiveAfter, p_Sensor, p_Actor, false);
    }

    // Behaviour. The behaviour service (0x14305D400) keeps a 0xF8-byte slot
    // per actor (from +8; the ZActor at slot+8). In the AI tick,
    // 0x14043BC20 (slot, ?) evaluates the actor's compiled behaviour tree
    // (making behaviours and asking them, vf1, whether they apply) and
    // 0x14043B3C0 runs each chosen behaviour (slot+0xE0) in a ZFiber whose
    // entry is 0x14043BBD0 (slot at fiber+0x10), resumed by 0x140E4DC10
    // (fiber, ?, &time) on the calling thread. Behaviours find "the Hitman"
    // as perception does, so both run as the NPC's focus player.
    constexpr uintptr_t c_EvaluateActorRva = 0x43BC20;
    constexpr uintptr_t c_FiberResumeRva = 0xE4DC10;
    constexpr uintptr_t c_BehaviorFiberRva = 0x43BBD0;

    using EvaluateActor_t = uintptr_t(__fastcall*)(uintptr_t p_Slot, uint32_t p_A);
    using FiberResume_t = uintptr_t(__fastcall*)(uintptr_t p_Fiber, uint32_t p_A, int64_t* p_Time);
    EvaluateActor_t g_EvaluateActor = nullptr;
    FiberResume_t g_FiberResume = nullptr;
    std::atomic<int> g_BehaviorRuns { 0 };

    struct EvaluateCall {
        uintptr_t m_Slot;
        uint32_t m_A;
        uintptr_t m_Result;
    };

    void RunEvaluate(void* p_Call) {
        auto& s_Call = *static_cast<EvaluateCall*>(p_Call);
        s_Call.m_Result = g_EvaluateActor(s_Call.m_Slot, s_Call.m_A);
    }

    struct ResumeCall {
        uintptr_t m_Fiber;
        uint32_t m_A;
        int64_t* m_Time;
        uintptr_t m_Result;
    };

    void RunResume(void* p_Call) {
        auto& s_Call = *static_cast<ResumeCall*>(p_Call);
        s_Call.m_Result = g_FiberResume(s_Call.m_Fiber, s_Call.m_A, s_Call.m_Time);
    }

    // The actor whose behaviour this slot holds, or 0 when it should run as is.
    uintptr_t BehaviorActor(uintptr_t p_Slot) {
        uintptr_t s_Actor = 0;
        if (t_HeroPass || t_AsFocus || !g_PerPlayerBehavior || !p_Slot || Role() != 1 || !Memory::Read(p_Slot + 8, s_Actor) || !CheckLevel()) {
            return 0;
        }
        return s_Actor;
    }

    uintptr_t __fastcall OnEvaluateActor(uintptr_t p_Slot, uint32_t p_A) {
        const uintptr_t s_Actor = BehaviorActor(p_Slot);
        EvaluateCall s_Call { p_Slot, p_A, 0 };
        if (!s_Actor || RunAsFocus(s_Actor, FocusOf(s_Actor), &RunEvaluate, &s_Call) == Focused::Local) {
            return g_EvaluateActor(p_Slot, p_A);
        }
        // Skipped: the tree is evaluated again on a later frame.
        return s_Call.m_Result;
    }

    uintptr_t __fastcall OnFiberResume(uintptr_t p_Fiber, uint32_t p_A, int64_t* p_Time) {
        uintptr_t s_Entry = 0, s_Slot = 0;
        if (!Memory::Read(p_Fiber + 8, s_Entry) || s_Entry != Game() + c_BehaviorFiberRva || !Memory::Read(p_Fiber + 0x10, s_Slot)) {
            return g_FiberResume(p_Fiber, p_A, p_Time);
        }
        const uintptr_t s_Actor = BehaviorActor(s_Slot);
        uintptr_t s_Behavior = 0;
        int s_Focus = Players::LocalMultiplayerSlot();
        if (s_Actor && Memory::Read(s_Slot + 0xE0, s_Behavior)) {
            // A behaviour keeps the player it started with, so what it took
            // from "the Hitman" at its start stays about the same player.
            std::lock_guard s_Lock(g_FocusMutex);
            auto& s_Started = g_BehaviorFocus[s_Actor];
            if (s_Started.first != s_Behavior) {
                const auto s_Found = g_Focus.find(s_Actor);
                s_Started = { s_Behavior, s_Found != g_Focus.end() ? s_Found->second : s_Focus };
            }
            s_Focus = s_Started.second;
        }
        ResumeCall s_Call { p_Fiber, p_A, p_Time, 0 };
        // A behaviour whose relation cannot be had still runs, as the local
        // player: stopping it halfway would leave the NPC stuck.
        if (!s_Actor || RunAsFocus(s_Actor, s_Focus, &RunResume, &s_Call) != Focused::Ran) {
            return g_FiberResume(p_Fiber, p_A, p_Time);
        }
        ++g_BehaviorRuns;
        return s_Call.m_Result;
    }

    // Situations (trespassing, combat, arrest, ...) are level entities, one
    // per type and area, each judging "the Hitman" in its update. The
    // situation manager (0x140141440, ZActorManager+0x10FB0) updates every
    // situation group in its list (+0x74CE0, count +0x74FC0; the situation
    // at group+8) through the situation's vtable slot 0x110. A group's
    // members are records at +0x38 (count +0x1038) holding the member
    // actor's entity at +0x80. A situation runs as the player most of its
    // members focus on, fixed from its first update with members until it
    // leaves the list, so its state stays about one player. Slot 0x110 of
    // each situation class is pointed at OnSituationUpdate when first seen.
    constexpr uintptr_t c_SituationManagerUpdateRva = 0x141440;
    constexpr uint32_t c_SituationList = 0x74CE0, c_SituationCount = 0x74FC0, c_SituationUpdateSlot = 0x110;

    using SituationUpdate_t = void(__fastcall*)(uintptr_t p_Situation, uintptr_t p_Context);
    using SituationManagerUpdate_t = void(__fastcall*)(uintptr_t p_Manager, uintptr_t p_Context);
    SituationManagerUpdate_t g_SituationManagerUpdate = nullptr;
    std::map<uintptr_t, SituationUpdate_t> g_SituationUpdates; // vtable, its slot 0x110
    std::map<uintptr_t, int> g_SituationOwners; // situation, player slot
    std::map<uintptr_t, uintptr_t> g_ActorByEntity; // entity, actor (this tick)
    std::atomic<int> g_SituationRuns { 0 };

    void __fastcall OnSituationUpdate(uintptr_t p_Situation, uintptr_t p_Context);

    // The player whose knowledge node a situation group names as its hero
    // (+0x18, as the stand-off count 0x14046F560 compares), or -1.
    int HeroOfGroup(uintptr_t p_Group) {
        uintptr_t s_Node = 0, s_LocalSensor = 0, s_LocalNode = 0;
        if (!p_Group || !Memory::Read(p_Group + 0x18, s_Node) || !s_Node) {
            return -1;
        }
        if (Memory::Read(Game() + c_HitmanSensorFieldRva, s_LocalSensor) && s_LocalSensor && Memory::Read(s_LocalSensor, s_LocalNode) &&
            s_Node == s_LocalNode) {
            return Players::LocalMultiplayerSlot();
        }
        for (int i = 0; i < 4; ++i) {
            if (g_Sensors[i].m_Built && g_Sensors[i].m_Words[0] == s_Node) {
                return i;
            }
        }
        return -1;
    }

    int SituationOwner(uintptr_t p_Situation) {
        const auto s_Known = g_SituationOwners.find(p_Situation);
        if (s_Known != g_SituationOwners.end()) {
            return s_Known->second;
        }
        uintptr_t s_Group = 0;
        uint32_t s_Count = 0;
        if (!Memory::Read(p_Situation + 0x20, s_Group) || !s_Group) {
            return -1;
        }
        if (const int s_Hero = HeroOfGroup(s_Group); s_Hero >= 0) {
            g_SituationOwners[p_Situation] = s_Hero;
            return s_Hero;
        }
        if (!Memory::Read(s_Group + 0x1038, s_Count) || !s_Count) {
            return -1; // no members yet: undecided
        }
        int s_Votes[4] = {};
        for (uint32_t i = 0; i < s_Count && i < 512; ++i) {
            uintptr_t s_Member = 0, s_Entity = 0;
            if (!Memory::Read(s_Group + 0x38 + i * 8, s_Member) || !s_Member || !Memory::Read(s_Member + 0x80, s_Entity)) {
                continue;
            }
            const auto s_Actor = g_ActorByEntity.find(s_Entity);
            if (s_Actor != g_ActorByEntity.end()) {
                const int s_Focus = FocusOf(s_Actor->second);
                if (s_Focus >= 0 && s_Focus < 4) {
                    ++s_Votes[s_Focus];
                }
            }
        }
        int s_Owner = Players::LocalMultiplayerSlot();
        for (int i = 0; i < 4; ++i) {
            if (s_Votes[i] > (s_Owner >= 0 && s_Owner < 4 ? s_Votes[s_Owner] : 0)) {
                s_Owner = i;
            }
        }
        g_SituationOwners[p_Situation] = s_Owner;
        return s_Owner;
    }

    struct SituationCall {
        SituationUpdate_t m_Update;
        uintptr_t m_Situation;
        uintptr_t m_Context;
    };

    void RunSituation(void* p_Call) {
        const auto& s_Call = *static_cast<SituationCall*>(p_Call);
        s_Call.m_Update(s_Call.m_Situation, s_Call.m_Context);
    }

    // Swaps only the hero (sensor field) and GUID: a situation has no
    // ZKnowledge of its own.
    void RunSituationSwapped(void* p_Call) {
        const auto& s_Call = *static_cast<FocusCall*>(p_Call);
        uintptr_t s_HostSensor = 0;
        if (!Memory::Read(Game() + c_HitmanSensorFieldRva, s_HostSensor) || !s_HostSensor) {
            return;
        }
        Memory::Write(Game() + c_HitmanSensorFieldRva, &s_Call.m_Sensor, sizeof(uintptr_t));
        t_AsFocus = true;
        __try {
            s_Call.m_Call(s_Call.m_Context);
        }
        __finally {
            t_AsFocus = false;
            Memory::Write(Game() + c_HitmanSensorFieldRva, &s_HostSensor, sizeof(uintptr_t));
        }
    }

    void __fastcall OnSituationUpdate(uintptr_t p_Situation, uintptr_t p_Context) {
        uintptr_t s_Vtable = 0;
        Memory::Read(p_Situation, s_Vtable);
        const auto s_Original = g_SituationUpdates.find(s_Vtable);
        if (s_Original == g_SituationUpdates.end()) {
            return; // cannot happen: only patched vtables lead here
        }
        const int s_Owner = t_AsFocus || !g_PerPlayerSituations || Role() != 1 || !CheckLevel() ? -1 : SituationOwner(p_Situation);
        if (s_Owner < 0 || s_Owner >= 4 || s_Owner == Players::LocalMultiplayerSlot() || !g_Sensors[s_Owner].m_Built) {
            s_Original->second(p_Situation, p_Context);
            return;
        }
        SituationCall s_Situation { s_Original->second, p_Situation, p_Context };
        FocusCall s_Call { &RunSituation, &s_Situation, reinterpret_cast<uintptr_t>(g_Sensors[s_Owner].m_Words), 0, 0 };
        Actions::RunAsPlayer(s_Owner, &RunSituationSwapped, &s_Call);
        ++g_SituationRuns;
    }

    // HITMAN3.exe 3.290.1: an NPC joining combat (0x1407A9B70, (?, record):
    // the NPC's actor at record+0x88) takes the first unfinished combat
    // situation in the list (type 0x15, ZCombatSituation; finished flag
    // +0x1448) whoever it is about, and only when there is none creates one
    // (0x140140CC0) about the hero of its own hero relation
    // (ZKnowledge+0x48, relation +0x10). With two players every guard joined
    // one fight about the player it started with. While an NPC joins, combat
    // situations about other heroes are taken out of the search.
    constexpr uintptr_t c_JoinCombatRva = 0x7A9B70;
    // The game's list of active situation groups and its count.
    constexpr uintptr_t c_SituationListRva = 0x3154B30, c_SituationCountRva = 0x3154E10;
    constexpr int32_t c_CombatSituationType = 0x15;
    constexpr uint32_t c_SituationTypeOffset = 0x28, c_SituationDoneOffset = 0x1448;
    constexpr int32_t c_HiddenSituationType = 0x7FFF;

    using JoinCombat_t = void(__fastcall*)(uintptr_t p_A, uintptr_t p_Record);
    JoinCombat_t g_JoinCombat = nullptr;

    // The knowledge node an NPC's hero relation is about, or 0.
    uintptr_t HeroNodeOf(uintptr_t p_Actor) {
        const uintptr_t s_Knowledge = KnowledgeOf(p_Actor);
        uintptr_t s_Relation = 0, s_Node = 0;
        return s_Knowledge && Memory::Read(s_Knowledge + 0x48, s_Relation) && s_Relation && Memory::Read(s_Relation + 0x10, s_Node) ? s_Node
                                                                                                                                     : 0;
    }

    // Joins combat with combat situations about heroes other than the NPC's
    // current one hidden from the search.
    void JoinCombatAsHero(uintptr_t p_A, uintptr_t p_Record, uintptr_t p_Actor) {
        const uintptr_t s_Node = HeroNodeOf(p_Actor);
        int32_t s_Count = 0;
        uintptr_t s_Hidden[92] = {};
        int s_HiddenCount = 0;
        if (s_Node && Memory::Read(Game() + c_SituationCountRva, s_Count)) {
            for (int32_t i = 0; i < s_Count && i < 92; ++i) {
                uintptr_t s_Group = 0, s_Hero = 0;
                int32_t s_Type = 0;
                uint8_t s_Done = 1;
                if (Memory::Read(Game() + c_SituationListRva + i * 8, s_Group) && s_Group &&
                    Memory::Read(s_Group + c_SituationTypeOffset, s_Type) && s_Type == c_CombatSituationType &&
                    Memory::Read(s_Group + c_SituationDoneOffset, s_Done) && !s_Done && Memory::Read(s_Group + 0x18, s_Hero) && s_Hero != s_Node) {
                    Memory::Write(s_Group + c_SituationTypeOffset, &c_HiddenSituationType, sizeof(int32_t));
                    s_Hidden[s_HiddenCount++] = s_Group;
                }
            }
        }
        __try {
            g_JoinCombat(p_A, p_Record);
        }
        __finally {
            for (int i = 0; i < s_HiddenCount; ++i) {
                Memory::Write(s_Hidden[i] + c_SituationTypeOffset, &c_CombatSituationType, sizeof(int32_t));
            }
        }
    }

    struct JoinCombatCall {
        uintptr_t m_A, m_Record, m_Actor;
    };

    void RunJoinCombat(void* p_Call) {
        const auto& s_Call = *static_cast<JoinCombatCall*>(p_Call);
        JoinCombatAsHero(s_Call.m_A, s_Call.m_Record, s_Call.m_Actor);
    }

    // Outside a per-player step the NPC's hero relation is the host's, so the
    // join runs as the NPC's focus player.
    void __fastcall OnJoinCombat(uintptr_t p_A, uintptr_t p_Record) {
        uintptr_t s_Actor = 0;
        if (Role() != 1 || !CheckLevel() || !Memory::Read(p_Record + 0x88, s_Actor) || !s_Actor) {
            g_JoinCombat(p_A, p_Record);
            return;
        }
        static std::atomic<int> s_Logged { 0 };
        if (s_Logged++ < 8) {
            Log("[CoopProbe] combatdbg join actor {:#x} thread {} as-focus {} focus {} node {:#x}", s_Actor, GetCurrentThreadId(), t_AsFocus,
                FocusOf(s_Actor), HeroNodeOf(s_Actor));
        }
        JoinCombatCall s_Call { p_A, p_Record, s_Actor };
        if (t_AsFocus || RunAsFocus(s_Actor, FocusOf(s_Actor), &RunJoinCombat, &s_Call) != Focused::Ran) {
            JoinCombatAsHero(p_A, p_Record, s_Actor);
        }
    }

    // Situations that are about dealing with one player; dead body,
    // investigation and crowd situations also name a hero but are not.
    constexpr const char* c_PlayerSituations[] = {
        ".?AVZCombatSituation@@", ".?AVZCloseCombatSituation@@", ".?AVZStandOffSituation@@", ".?AVZArrestSituation@@",
        ".?AVZTrespassingSituation@@", ".?AVZDisguiseSituation@@",
    };
    std::map<uintptr_t, bool> g_PlayerSituationClasses; // vtable, about a player

    bool IsPlayerSituation(uintptr_t p_Situation) {
        uintptr_t s_Vtable = 0;
        if (!p_Situation || !Memory::Read(p_Situation, s_Vtable) || !s_Vtable) {
            return false;
        }
        const auto s_Known = g_PlayerSituationClasses.find(s_Vtable);
        if (s_Known != g_PlayerSituationClasses.end()) {
            return s_Known->second;
        }
        const std::string s_Class = Memory::ClassName(p_Situation);
        const bool s_About = std::any_of(std::begin(c_PlayerSituations), std::end(c_PlayerSituations),
                                         [&](const char* p_Name) { return s_Class == p_Name; });
        g_PlayerSituationClasses[s_Vtable] = s_About;
        return s_About;
    }

    // Points slot 0x110 of every situation class in the list at
    // OnSituationUpdate, and forgets owners of situations that left it.
    void PrepareSituations(uintptr_t p_Manager) {
        int32_t s_Count = 0;
        Memory::Read(p_Manager + c_SituationCount, s_Count);
        std::map<uintptr_t, int> s_Owners;
        for (int32_t i = 0; i < s_Count && i < 92; ++i) {
            uintptr_t s_Group = 0, s_Situation = 0, s_Vtable = 0;
            if (!Memory::Read(p_Manager + c_SituationList + i * 8, s_Group) || !s_Group || !Memory::Read(s_Group + 8, s_Situation) ||
                !s_Situation || !Memory::Read(s_Situation, s_Vtable) || !s_Vtable) {
                continue;
            }
            const auto s_Owner = g_SituationOwners.find(s_Situation);
            if (s_Owner != g_SituationOwners.end()) {
                s_Owners.insert(*s_Owner);
            }
            if (g_SituationUpdates.count(s_Vtable)) {
                continue;
            }
            uintptr_t s_Update = 0;
            Memory::Read(s_Vtable + c_SituationUpdateSlot, s_Update);
            if (!s_Update || s_Update == reinterpret_cast<uintptr_t>(&OnSituationUpdate)) {
                continue;
            }
            DWORD s_Protect;
            const auto s_Slot = reinterpret_cast<void*>(s_Vtable + c_SituationUpdateSlot);
            if (VirtualProtect(s_Slot, sizeof(uintptr_t), PAGE_READWRITE, &s_Protect)) {
                g_SituationUpdates[s_Vtable] = reinterpret_cast<SituationUpdate_t>(s_Update);
                *static_cast<uintptr_t*>(s_Slot) = reinterpret_cast<uintptr_t>(&OnSituationUpdate);
                VirtualProtect(s_Slot, sizeof(uintptr_t), s_Protect, &s_Protect);
            }
        }
        g_SituationOwners.swap(s_Owners);

        g_ActorByEntity.clear();
        if (Globals::ActorManager) {
            for (const auto& s_Ref : Globals::ActorManager->m_activatedActors) {
                g_ActorByEntity[reinterpret_cast<uintptr_t>(s_Ref.m_entityRef.m_pObj)] = reinterpret_cast<uintptr_t>(s_Ref.m_pInterfaceRef);
            }
        }

        // Members of situations about a player (IsPlayerSituation) that name
        // their player (group +0x18) take that player as their focus, then
        // those of such situations whose owner was settled by vote.
        std::map<uintptr_t, int> s_Members;
        for (const bool s_Named : { true, false }) {
            for (int32_t i = 0; i < s_Count && i < 92; ++i) {
                uintptr_t s_Group = 0, s_Situation = 0;
                uint32_t s_MemberCount = 0;
                if (!Memory::Read(p_Manager + c_SituationList + i * 8, s_Group) || !s_Group || !Memory::Read(s_Group + 8, s_Situation) ||
                    !s_Situation || !IsPlayerSituation(s_Situation) || !Memory::Read(s_Group + 0x1038, s_MemberCount)) {
                    continue;
                }
                int s_Owner = HeroOfGroup(s_Group);
                if (!s_Named && s_Owner < 0) {
                    const auto s_Known = g_SituationOwners.find(s_Situation);
                    s_Owner = s_Known != g_SituationOwners.end() ? s_Known->second : -1;
                }
                if ((s_Named && s_Owner < 0) || s_Owner < 0 || s_Owner >= 4) {
                    continue;
                }
                for (uint32_t k = 0; k < s_MemberCount && k < 512; ++k) {
                    uintptr_t s_Member = 0, s_Entity = 0;
                    if (!Memory::Read(s_Group + 0x38 + k * 8, s_Member) || !s_Member || !Memory::Read(s_Member + 0x80, s_Entity)) {
                        continue;
                    }
                    const auto s_Actor = g_ActorByEntity.find(s_Entity);
                    if (s_Actor != g_ActorByEntity.end()) {
                        s_Members.emplace(s_Actor->second, s_Owner);
                    }
                }
            }
        }
        std::lock_guard s_Lock(g_FocusMutex);
        g_SituationFocus.swap(s_Members);
    }

    // The HUD status bar (ZHM5IngameMessageBarManager vf2 -> 0x14046FCF0)
    // picks "searching", "trespassing", ... from the active situations
    // (types 0xF, 9, 7) without asking whose they are (only stand-offs are
    // matched to the local hero). While it runs on the host, the situation
    // list holds only situations about the local player or about no player.
    constexpr uintptr_t c_MessageBarStatusRva = 0x46FCF0;
    constexpr int c_SituationCapacity = (0x3154E10 - 0x3154B30) / 8;
    using MessageBarStatus_t = void(__fastcall*)(uintptr_t p_A, uintptr_t p_B, uintptr_t p_C, uintptr_t p_D);
    MessageBarStatus_t g_MessageBarStatus = nullptr;

    void __fastcall OnMessageBarStatus(uintptr_t p_A, uintptr_t p_B, uintptr_t p_C, uintptr_t p_D) {
        int32_t s_Count = 0;
        uintptr_t s_List[c_SituationCapacity] = {};
        const int s_Local = Players::LocalMultiplayerSlot();
        if (!g_PerPlayerSituations || Role() != 1 || !CheckLevel() || !Memory::Read(Game() + c_SituationCountRva, s_Count) || s_Count <= 0 ||
            s_Count > c_SituationCapacity || !Memory::Read(Game() + c_SituationListRva, s_List, s_Count * sizeof(uintptr_t))) {
            g_MessageBarStatus(p_A, p_B, p_C, p_D);
            return;
        }
        uintptr_t s_Mine[c_SituationCapacity] = {};
        int32_t s_MineCount = 0;
        for (int32_t i = 0; i < s_Count; ++i) {
            const int s_Hero = HeroOfGroup(s_List[i]);
            if (s_Hero < 0 || s_Hero == s_Local) {
                s_Mine[s_MineCount++] = s_List[i];
            }
        }
        if (s_MineCount == s_Count) {
            g_MessageBarStatus(p_A, p_B, p_C, p_D);
            return;
        }
        Memory::Write(Game() + c_SituationListRva, s_Mine, s_Count * sizeof(uintptr_t));
        Memory::Write(Game() + c_SituationCountRva, &s_MineCount, sizeof(s_MineCount));
        __try {
            g_MessageBarStatus(p_A, p_B, p_C, p_D);
        }
        __finally {
            Memory::Write(Game() + c_SituationListRva, s_List, s_Count * sizeof(uintptr_t));
            Memory::Write(Game() + c_SituationCountRva, &s_Count, sizeof(s_Count));
        }
    }

    void __fastcall OnSituationManagerUpdate(uintptr_t p_Manager, uintptr_t p_Context) {
        if (Role() == 1 && CheckLevel()) {
            PrepareSituations(p_Manager);
        }
        g_SituationManagerUpdate(p_Manager, p_Context);
    }

    // The disguise sensor's NPC batch (ZDisguiseSensor::Update_maybe,
    // 0x1405AD600) judges each NPC against "the Hitman's" disguise state: an
    // inline step sets AISET_HMTrespassing from the in-area flags (+0x89,
    // +0x8E, zone +0x38), and the enforcer check (0x1405AE980, which also
    // looks up the local player) matches the NPC against the outfit keyword
    // set (+0x40). Each iteration starts with IHumanBody vf17 on the NPC
    // (ZActor+0x358, vtable 0x141D67B08 slot 0x88, a flag getter); that slot
    // is patched to load the NPC's focus player's disguise state (their
    // fields and zones as in HeroPass, then the area pass as them to build
    // their keyword set) before the iteration, and the local player's again
    // before the cycle's own area pass and at the end.
    constexpr uintptr_t c_DisguiseUpdateRva = 0x5AD600;
    constexpr uintptr_t c_EnforcerCheckRva = 0x5AE980;
    constexpr uintptr_t c_HumanBodyVtableRva = 0x1D67B08;
    constexpr uint32_t c_HumanBodySlot = 0x88;
    constexpr uint32_t c_HumanBodyOffset = 0x358;
    constexpr uintptr_t c_BatchCallReturnRva = 0x5AD774;

    using DisguiseUpdate_t = void(__fastcall*)(uintptr_t p_Sensor, uintptr_t p_A);
    using EnforcerCheck_t = void(__fastcall*)(uintptr_t p_Sensor, uintptr_t p_Entry);
    using HumanBodyFlag_t = uint8_t(__fastcall*)(uintptr_t p_Body);
    DisguiseUpdate_t g_DisguiseUpdate = nullptr;
    EnforcerCheck_t g_EnforcerCheck = nullptr;
    Update_t g_AreaPass = nullptr;
    HumanBodyFlag_t g_HumanBodyFlag = nullptr;

    bool g_DisguiseBatch = false; // inside the disguise sensor's update (AI tick thread)
    bool g_OwnAreaPass = false;
    uintptr_t g_DisguiseSensor = 0;
    int g_DisguiseLoaded = -1; // whose disguise state is in the sensor; -1: the local player's
    std::atomic<int> g_DisguiseLoads { 0 };

    void AreaPassAs(void* p_Sensor) {
        g_OwnAreaPass = true;
        g_AreaPass(reinterpret_cast<uintptr_t>(p_Sensor));
        g_OwnAreaPass = false;
    }

    struct AreaPassCall {
        uintptr_t m_HitmanSensor;
        uintptr_t m_Disguise;
    };

    void RunAreaPassAs(void* p_Call) {
        const auto& s_Call = *static_cast<AreaPassCall*>(p_Call);
        uintptr_t s_HostSensor = 0;
        if (!Memory::Read(Game() + c_HitmanSensorFieldRva, s_HostSensor) || !s_HostSensor) {
            return;
        }
        Memory::Write(Game() + c_HitmanSensorFieldRva, &s_Call.m_HitmanSensor, sizeof(uintptr_t));
        AreaPassAs(reinterpret_cast<void*>(s_Call.m_Disguise));
        Memory::Write(Game() + c_HitmanSensorFieldRva, &s_HostSensor, sizeof(uintptr_t));
    }

    // Puts a player's disguise state in the sensor (-1: the local player's).
    void LoadDisguise(int p_Slot) {
        if (p_Slot == g_DisguiseLoaded || !g_DisguiseSensor) {
            return;
        }
        if (g_DisguiseLoaded >= 0) {
            Sensor& s_Player = g_Sensors[g_DisguiseLoaded];
            SwapZones(g_DisguiseSensor, s_Player);
            SwapDisguise(g_DisguiseSensor, s_Player);
            g_DisguiseLoaded = -1;
            AreaPassAs(reinterpret_cast<void*>(g_DisguiseSensor));
        }
        if (p_Slot >= 0) {
            Sensor& s_Player = g_Sensors[p_Slot];
            SwapDisguise(g_DisguiseSensor, s_Player);
            SwapZones(g_DisguiseSensor, s_Player);
            g_DisguiseLoaded = p_Slot;
            AreaPassCall s_Call { reinterpret_cast<uintptr_t>(s_Player.m_Words), g_DisguiseSensor };
            Actions::RunAsPlayer(p_Slot, &RunAreaPassAs, &s_Call);
            ++g_DisguiseLoads;
        }
    }

    // The player whose disguise state an NPC is judged by: -1 for the local one.
    int DisguiseFocus(uintptr_t p_Actor) {
        const int s_Focus = FocusOf(p_Actor);
        return s_Focus >= 0 && s_Focus < 4 && s_Focus != Players::LocalMultiplayerSlot() && g_Sensors[s_Focus].m_Built &&
                       g_Sensors[s_Focus].m_HasDisguise
                   ? s_Focus
                   : -1;
    }

    uint8_t __fastcall OnHumanBodyFlag(uintptr_t p_Body) {
        // Only the batch loop's own call (returning to 0x1405AD774) starts an
        // NPC's iteration; other callers inside the update leave the state.
        if (g_DisguiseBatch && !t_AsFocus && reinterpret_cast<uintptr_t>(_ReturnAddress()) == Game() + c_BatchCallReturnRva) {
            LoadDisguise(DisguiseFocus(p_Body - c_HumanBodyOffset));
        }
        return g_HumanBodyFlag(p_Body);
    }

    struct EnforcerCall {
        uintptr_t m_Sensor;
        uintptr_t m_Entry;
    };

    void RunEnforcerCheck(void* p_Call) {
        const auto& s_Call = *static_cast<EnforcerCall*>(p_Call);
        g_EnforcerCheck(s_Call.m_Sensor, s_Call.m_Entry);
    }

    void __fastcall OnEnforcerCheck(uintptr_t p_Sensor, uintptr_t p_Entry) {
        uintptr_t s_Actor = 0;
        if (!g_DisguiseBatch || g_DisguiseLoaded < 0 || !Memory::Read(p_Entry + 8, s_Actor) || DisguiseFocus(s_Actor) != g_DisguiseLoaded) {
            g_EnforcerCheck(p_Sensor, p_Entry);
            return;
        }
        EnforcerCall s_Call { p_Sensor, p_Entry };
        if (RunAsFocus(s_Actor, g_DisguiseLoaded, &RunEnforcerCheck, &s_Call) != Focused::Ran) {
            g_EnforcerCheck(p_Sensor, p_Entry);
        }
    }

    void __fastcall OnAreaPass(uintptr_t p_Sensor) {
        // The cycle's own area pass, for the local player.
        if (g_DisguiseBatch && !g_OwnAreaPass) {
            LoadDisguise(-1);
        }
        g_AreaPass(p_Sensor);
    }

    void __fastcall OnDisguiseUpdate(uintptr_t p_Sensor, uintptr_t p_A) {
        bool s_Others = false;
        if (g_PerPlayerDisguise && Role() == 1 && CheckLevel()) {
            for (int i = 0; i < 4; ++i) {
                s_Others |= i != Players::LocalMultiplayerSlot() && g_Sensors[i].m_Built && g_Sensors[i].m_HasDisguise;
            }
        }
        if (!s_Others) {
            g_DisguiseUpdate(p_Sensor, p_A);
            return;
        }
        g_DisguiseSensor = p_Sensor;
        g_DisguiseLoaded = -1;
        g_DisguiseBatch = true;
        __try {
            g_DisguiseUpdate(p_Sensor, p_A);
        }
        __finally {
            LoadDisguise(-1);
            g_DisguiseBatch = false;
        }
    }

    // Actor deactivation (0x14016A8C0, (actor manager, actor index); the
    // actor at manager+0x10+index*0x10): what is kept per actor goes.
    constexpr uintptr_t c_DeactivateActorRva = 0x16A8C0;
    using DeactivateActor_t = void(__fastcall*)(uintptr_t p_Manager, int32_t p_Index);
    DeactivateActor_t g_DeactivateActor = nullptr;

    void __fastcall OnDeactivateActor(uintptr_t p_Manager, int32_t p_Index) {
        uintptr_t s_Actor = 0;
        if (p_Index >= 0 && Memory::Read(p_Manager + 0x10 + static_cast<uintptr_t>(p_Index) * 0x10, s_Actor) && s_Actor) {
            std::lock_guard s_Lock(g_FocusMutex);
            g_Focus.erase(s_Actor);
            g_BehaviorFocus.erase(s_Actor);
            g_CalmAttention.erase(s_Actor);
            for (auto s_It = g_Attention.lower_bound({ s_Actor, INT_MIN }); s_It != g_Attention.end() && s_It->first.first == s_Actor;) {
                s_It = g_Attention.erase(s_It);
            }
        }
        g_DeactivateActor(p_Manager, p_Index);
    }

    // A client's HUD shows the hero state the host sends (Heroes::Update
    // copies it, calling the original directly). The client's own sensor
    // completing a cycle copied its local state too, about once a second,
    // and the HUD status flickered between the two.
    void __fastcall OnCopyToHud(uintptr_t p_Sensor) {
        if (t_HeroPass) {
            return;
        }
        if (Role() == 2 && CheckLevel()) {
            std::lock_guard s_Lock(g_Mutex);
            if (g_Received.size() == c_StateBytes) {
                return;
            }
        }
        g_CopyToHud(p_Sensor);
    }

    // Sight and cover. The visibility sensor (ZActorManager+0x10700, update
    // 0x14042CBB0) casts rays from NPCs to every perceptible. Rays to the
    // hero (its perceptible id at +0x1A8, from "the local player") are
    // skipped where the hero's cover shields them (0x1404301E0) or its
    // agility pose does (0x140430500), from a block the cover step
    // (0x14042FEF0) fills each frame from the hero node's AISET_InCover and
    // AISET_Agility and the local player's character: +0x1B0 cover, +0x1C0
    // agility flags, +0x1C4 position, +0x1D0 facing. The ray step
    // (0x14042D710) compares each ray's target id with +0x1A8 at 0x14042D878
    // and 0x14042DAB9 (CMP [RBX+0xC],EAX; JNZ; RBX the target entry, R15 the
    // sensor).
    //
    // The host runs the cover step once more for every other player, as that
    // player and with their sensor in the actor manager, and keeps their
    // block. At both comparisons a stub calls RayTarget, which puts the
    // block of the player the ray goes to in place (and the host's back
    // otherwise), so each player's rays are culled by their own cover.
    constexpr uintptr_t c_CoverStepRva = 0x42FEF0;
    constexpr uintptr_t c_RayStepRva = 0x42D710;
    constexpr uintptr_t c_RayCompareRvas[] = { 0x42D878, 0x42DAB9 };
    constexpr uintptr_t c_PerceptibleInterfaceRva = 0x4628D48;
    constexpr uint32_t c_CoverBegin = 0x1A8, c_CoverEnd = 0x1E0;

    struct Cover {
        uint8_t m_Block[c_CoverEnd - c_CoverBegin]; // perceptible id first
        bool m_Valid;
    };
    Cover g_Covers[4] {};
    uint8_t g_HostCover[c_CoverEnd - c_CoverBegin] {};
    int g_CoverIn = -1; // the slot whose block is in the sensor, -1: the host's
    bool g_RayStep = false;
    Update_t g_CoverStep = nullptr;
    Update_t g_RayStepOriginal = nullptr;

    int32_t PerceptibleOf(int p_Slot) {
        // A character's perceptible id: its interface 0x144628D48, vf 0x28.
        const auto s_Entity = reinterpret_cast<uintptr_t>(Players::EntityRef(p_Slot));
        uintptr_t s_Interface = 0, s_Vtable = 0, s_Get = 0, s_Id = 0;
        if (s_Entity && Memory::Call(Game() + c_QueryInterfaceRva, { s_Entity, Game() + c_PerceptibleInterfaceRva, 0, 0 }, s_Interface) &&
            s_Interface && Memory::Read(s_Interface, s_Vtable) && Memory::Read(s_Vtable + 0x28, s_Get) &&
            Memory::Call(s_Get, { s_Interface, 0, 0, 0 }, s_Id)) {
            return static_cast<int32_t>(s_Id);
        }
        return 0;
    }

    struct CoverCall {
        uintptr_t m_VisibilitySensor;
        uintptr_t m_HitmanSensor;
    };

    void RunCoverStep(void* p_Call) {
        const auto& s_Call = *static_cast<CoverCall*>(p_Call);
        uintptr_t s_HostSensor = 0;
        if (!Memory::Read(Game() + c_HitmanSensorFieldRva, s_HostSensor) || !s_HostSensor) {
            return;
        }
        Memory::Write(Game() + c_HitmanSensorFieldRva, &s_Call.m_HitmanSensor, sizeof(uintptr_t));
        __try {
            g_CoverStep(s_Call.m_VisibilitySensor);
        }
        __finally {
            Memory::Write(Game() + c_HitmanSensorFieldRva, &s_HostSensor, sizeof(uintptr_t));
        }
    }

    void __fastcall OnCoverStep(uintptr_t p_Sensor) {
        g_CoverStep(p_Sensor);
        for (auto& s_Cover : g_Covers) {
            s_Cover.m_Valid = false;
        }
        if (!g_PerPlayerCover || Role() != 1 || !CheckLevel()) {
            return;
        }

        uint8_t s_Host[sizeof(g_HostCover)];
        if (!Memory::Read(p_Sensor + c_CoverBegin, s_Host, sizeof(s_Host))) {
            return;
        }
        const int s_Local = Players::LocalMultiplayerSlot();
        for (int i = 0; i < 4; ++i) {
            if (i == s_Local || !Players::Hitman(i) || !g_Sensors[i].m_Built || !g_Sensors[i].m_Words[0]) {
                continue;
            }
            const int32_t s_Id = PerceptibleOf(i);
            if (!s_Id) {
                continue;
            }
            CoverCall s_Call { p_Sensor, reinterpret_cast<uintptr_t>(g_Sensors[i].m_Words) };
            Actions::RunAsPlayer(i, &RunCoverStep, &s_Call);
            Cover& s_Cover = g_Covers[i];
            s_Cover.m_Valid = Memory::Read(p_Sensor + c_CoverBegin, s_Cover.m_Block, sizeof(s_Cover.m_Block));
            memcpy(s_Cover.m_Block, &s_Id, sizeof(s_Id));
            Memory::Write(p_Sensor + c_CoverBegin, s_Host, sizeof(s_Host));
        }
    }

    // Called by the stubs before each ray's target comparison.
    void __fastcall RayTarget(uintptr_t p_Sensor, int32_t p_Target) {
        if (!g_RayStep) {
            return;
        }
        int s_Slot = -1;
        for (int i = 0; i < 4; ++i) {
            int32_t s_Id;
            memcpy(&s_Id, g_Covers[i].m_Block, sizeof(s_Id));
            if (g_Covers[i].m_Valid && s_Id == p_Target) {
                s_Slot = i;
                break;
            }
        }
        if (s_Slot == g_CoverIn) {
            return;
        }
        if (g_CoverIn < 0) {
            Memory::Read(p_Sensor + c_CoverBegin, g_HostCover, sizeof(g_HostCover));
        }
        Memory::Write(p_Sensor + c_CoverBegin, s_Slot < 0 ? g_HostCover : g_Covers[s_Slot].m_Block, sizeof(g_HostCover));
        g_CoverIn = s_Slot;
    }

    void __fastcall OnRayStep(uintptr_t p_Sensor) {
        g_RayStep = false;
        for (const auto& s_Cover : g_Covers) {
            g_RayStep |= s_Cover.m_Valid;
        }
        g_CoverIn = -1;
        g_RayStepOriginal(p_Sensor);
        if (g_CoverIn >= 0) {
            Memory::Write(p_Sensor + c_CoverBegin, g_HostCover, sizeof(g_HostCover));
            g_CoverIn = -1;
        }
        g_RayStep = false;
    }

    // push rcx, rdx, r8..r11; sub rsp,0x80; save xmm0..5; mov rcx,r15;
    // mov edx,[rbx+0xC]; mov rax,RayTarget; call rax; restore xmm0..5;
    // add rsp,0x80; pop r11..r8, rdx, rcx; mov eax,[r15+0x1A8];
    // jmp [rip]; dq trampoline (the original CMP and JNZ, last 8 bytes).
    std::vector<uint8_t> RayStubCode() {
        std::vector<uint8_t> s_Code = { 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 };
        for (uint8_t i = 0; i < 6; ++i) {
            s_Code.insert(s_Code.end(), { 0xF3, 0x0F, 0x7F, static_cast<uint8_t>(0x44 | (i << 3)), 0x24, static_cast<uint8_t>(0x20 + i * 0x10) });
        }
        s_Code.insert(s_Code.end(), { 0x4C, 0x89, 0xF9, 0x8B, 0x53, 0x0C, 0x48, 0xB8 });
        const auto s_Function = reinterpret_cast<uint64_t>(&RayTarget);
        s_Code.insert(s_Code.end(), reinterpret_cast<const uint8_t*>(&s_Function), reinterpret_cast<const uint8_t*>(&s_Function) + 8);
        s_Code.insert(s_Code.end(), { 0xFF, 0xD0 });
        for (uint8_t i = 0; i < 6; ++i) {
            s_Code.insert(s_Code.end(), { 0xF3, 0x0F, 0x6F, static_cast<uint8_t>(0x44 | (i << 3)), 0x24, static_cast<uint8_t>(0x20 + i * 0x10) });
        }
        s_Code.insert(s_Code.end(), { 0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00, 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59 });
        s_Code.insert(s_Code.end(), { 0x41, 0x8B, 0x87, 0xA8, 0x01, 0x00, 0x00, 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });
        s_Code.insert(s_Code.end(), 8, 0);
        return s_Code;
    }

    // MinHook makes the trampoline when the hook is created, so the stub's
    // jump target is filled in after.
    bool HookRayCompare(uintptr_t p_Rva) {
        const std::vector<uint8_t> s_Code = RayStubCode();
        auto* s_Stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, s_Code.size(), MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        void* s_Trampoline = nullptr;
        const auto s_Target = reinterpret_cast<void*>(Game() + p_Rva);
        if (!s_Stub) {
            return false;
        }
        memcpy(s_Stub, s_Code.data(), s_Code.size());
        if (MH_CreateHook(s_Target, s_Stub, &s_Trampoline) != MH_OK) {
            return false;
        }
        const auto s_Next = reinterpret_cast<uint64_t>(s_Trampoline);
        memcpy(s_Stub + s_Code.size() - 8, &s_Next, 8);
        return MH_QueueEnableHook(s_Target) == MH_OK;
    }

    void OnHeroMessage(const uint8_t* p_Payload, size_t p_Size) {
        if (p_Size < 1 + c_StateBytes || p_Payload[0] != Players::LocalMultiplayerSlot()) {
            return;
        }

        std::lock_guard s_Lock(g_Mutex);
        g_Received.assign(p_Payload + 1, p_Payload + 1 + c_StateBytes);
        g_ReceivedConditions.clear();
        if (p_Size > 1 + c_StateBytes) {
            const uint8_t s_Count = p_Payload[1 + c_StateBytes];
            for (size_t i = 0; i < s_Count && 2 + c_StateBytes + i * 4 + 4 <= p_Size; ++i) {
                int32_t s_Id;
                memcpy(&s_Id, p_Payload + 2 + c_StateBytes + i * 4, 4);
                g_ReceivedConditions.push_back(s_Id);
            }
        }
        ++g_ReceivedCount;
    }
}

void Heroes::Update() {
    if (Role() != 2 || !CheckLevel()) {
        return;
    }

    std::vector<uint8_t> s_Received;
    std::vector<int32_t> s_Conditions;
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Received = g_Received;
        s_Conditions.swap(g_ReceivedConditions);
    }

    // The client's own hero: the actor manager's hitman sensor's condition set.
    uintptr_t s_MainSensor = 0, s_Set = 0;
    if (!s_Conditions.empty() && Memory::Read(Game() + c_HitmanSensorFieldRva, s_MainSensor) && s_MainSensor &&
        Memory::Read(s_MainSensor, s_Set) && s_Set) {
        for (const int32_t s_Id : s_Conditions) {
            SetCondition(s_Set, s_Id);
        }
    }
    const int s_Local = Players::LocalMultiplayerSlot();
    if (s_Received.size() != c_StateBytes || s_Local < 0) {
        return;
    }

    const uintptr_t s_Sensor = SensorOf(s_Local);
    if (!s_Sensor) {
        return;
    }

    size_t s_At = 0;
    for (const auto& [s_Begin, s_End] : c_Ranges) {
        Memory::Write(g_Sensors[s_Local].m_Words[1] + s_Begin, s_Received.data() + s_At, s_End - s_Begin);
        s_At += s_End - s_Begin;
    }

    uintptr_t s_Result;
    if (!Memory::Call(reinterpret_cast<uintptr_t>(g_CopyToHud), { s_Sensor, 0, 0, 0 }, s_Result)) {
        Logger::Warn("[CoopProbe] copying the hero state to the HUD faulted");
    }
    ++g_Copied;
}

namespace {
    // Actors as the SDK lists them: name, interface pointer, position.
    struct ActorInfo {
        std::string m_Name;
        uintptr_t m_Interface;
        float m_Position[3];
    };

    bool ReadActor(const TEntityRef<ZActor>& p_Ref, ActorInfo& p_Out) {
        __try {
            p_Out.m_Interface = reinterpret_cast<uintptr_t>(p_Ref.m_pInterfaceRef);
            const auto* s_Spatial = p_Ref.m_entityRef.QueryInterface<ZSpatialEntity>();
            if (!p_Out.m_Interface || !s_Spatial) {
                return false;
            }
            const auto s_Matrix = s_Spatial->GetObjectToWorldMatrix();
            p_Out.m_Position[0] = s_Matrix.Trans.x;
            p_Out.m_Position[1] = s_Matrix.Trans.y;
            p_Out.m_Position[2] = s_Matrix.Trans.z;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
}

std::string Heroes::Actors(int p_Slot) {
    float s_Hero[3] = {};
    PositionOf(Players::Spatial(p_Slot), s_Hero);
    std::string s_Out;
    if (!Globals::ActorManager) {
        return "no actor manager";
    }
    for (const auto& s_Ref : Globals::ActorManager->m_activatedActors) {
        ActorInfo s_Info {};
        if (!ReadActor(s_Ref, s_Info)) {
            continue;
        }
        const float s_Dx = s_Info.m_Position[0] - s_Hero[0], s_Dy = s_Info.m_Position[1] - s_Hero[1];
        const float s_Distance = std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy);
        if (s_Distance > 15.f) {
            continue;
        }
        int s_Focus = -2;
        {
            std::lock_guard s_Lock(g_FocusMutex);
            const auto s_Found = g_Focus.find(s_Info.m_Interface);
            if (s_Found != g_Focus.end()) {
                s_Focus = s_Found->second;
            }
        }
        char s_Text[400];
        int s_Length = snprintf(s_Text, sizeof(s_Text), "%llx %.1fm focus %d record:", static_cast<unsigned long long>(s_Info.m_Interface), s_Distance,
                                s_Focus);
        const uintptr_t s_Knowledge = s_Info.m_Interface + 0x2E8;
        uintptr_t s_Vtable = 0, s_Get = 0, s_Record = 0;
        uint8_t s_Bytes[0x30] = {};
        if (Memory::Read(s_Knowledge, s_Vtable) && Memory::Read(s_Vtable + 0xA0, s_Get) &&
            Memory::Call(s_Get, { s_Knowledge, 0, 0, 0 }, s_Record) && s_Record) {
            Memory::Read(s_Record + 0x60, s_Bytes, sizeof(s_Bytes));
        }
        for (size_t i = 0; i < sizeof(s_Bytes); i += 4) {
            uint32_t s_Raw;
            memcpy(&s_Raw, s_Bytes + i, 4);
            s_Length += snprintf(s_Text + s_Length, sizeof(s_Text) - s_Length, " %08x", s_Raw);
        }
        s_Out += s_Text;
        s_Out += "\n";
    }
    return s_Out.empty() ? "no actor within 15 m" : s_Out;
}

std::string Heroes::Engaged() {
    std::string s_Text;
    std::map<uintptr_t, int> s_Focus, s_Situation;
    {
        std::lock_guard s_Lock(g_FocusMutex);
        s_Focus = g_Focus;
        s_Situation = g_SituationFocus;
    }
    for (const auto& [s_Actor, s_Slot] : s_Focus) {
        const uintptr_t s_Knowledge = KnowledgeOf(s_Actor);
        uintptr_t s_Self = 0, s_Node = 0;
        if (!s_Knowledge || !Memory::Read(s_Knowledge + 0x10, s_Self) || !s_Self || !Memory::Read(s_Self + 0x10, s_Node) || !s_Node) {
            continue;
        }
        std::string s_Conditions;
        for (const int32_t s_Id : c_EngagedConditions) {
            uintptr_t s_Has = 0;
            if (Memory::Call(Game() + c_ConditionHasRva, { s_Node, static_cast<uintptr_t>(s_Id), 0, 0 }, s_Has) && (s_Has & 0xFF)) {
                s_Conditions += fmt::format(" {:#x}", s_Id);
            }
        }
        if (s_Conditions.empty()) {
            continue;
        }
        const auto s_In = s_Situation.find(s_Actor);
        std::string s_Sees;
        for (int i = 0; i < 4; ++i) {
            if (Players::Hitman(i) && (i == Players::LocalMultiplayerSlot() || g_Sensors[i].m_Built) && Sees(s_Knowledge, i)) {
                s_Sees += fmt::format(" {}", i);
            }
        }
        s_Text += fmt::format("npc {:x} focus {} situation {} conditions{} sees{}\n", s_Actor, s_Slot,
                              s_In != s_Situation.end() ? s_In->second : -1, s_Conditions, s_Sees.empty() ? " none" : s_Sees);
    }
    return s_Text.empty() ? "no engaged NPCs" : s_Text;
}

std::string Heroes::NearestNpc(int p_Slot) {
    float s_Hero[3];
    if (!PositionOf(Players::Spatial(p_Slot), s_Hero)) {
        return "no player";
    }
    uintptr_t s_Best = 0;
    float s_BestDistance = 1e30f;
    int s_Focus = -1;
    {
        std::lock_guard s_Lock(g_FocusMutex);
        for (const auto& [s_Actor, s_Slot] : g_Focus) {
            float s_Npc[3];
            if (!PositionOf(ActorSpatial(s_Actor), s_Npc)) {
                continue;
            }
            const float s_Dx = s_Npc[0] - s_Hero[0], s_Dy = s_Npc[1] - s_Hero[1], s_Dz = s_Npc[2] - s_Hero[2];
            const float s_Distance = s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz;
            if (s_Distance < s_BestDistance) {
                s_BestDistance = s_Distance;
                s_Best = s_Actor;
                s_Focus = s_Slot;
            }
        }
    }
    if (!s_Best) {
        return "no NPC";
    }

    const uintptr_t s_Knowledge = s_Best + 0x2E8;
    uintptr_t s_Vtable = 0, s_Get = 0, s_Record = 0;
    uint8_t s_Bytes[0x30] = {};
    if (Memory::Read(s_Knowledge, s_Vtable) && Memory::Read(s_Vtable + 0xA0, s_Get) && Memory::Call(s_Get, { s_Knowledge, 0, 0, 0 }, s_Record) &&
        s_Record) {
        Memory::Read(s_Record + 0x60, s_Bytes, sizeof(s_Bytes));
    }
    char s_Text[512];
    int s_Length = snprintf(s_Text, sizeof(s_Text), "npc %llx at %.1fm focus %d record %llx +0x60:", static_cast<unsigned long long>(s_Best),
                            std::sqrt(s_BestDistance), s_Focus, static_cast<unsigned long long>(s_Record));
    for (size_t i = 0; i < sizeof(s_Bytes); i += 4) {
        float s_Float;
        memcpy(&s_Float, s_Bytes + i, 4);
        s_Length += snprintf(s_Text + s_Length, sizeof(s_Text) - s_Length, " %g", s_Float);
    }
    return s_Text;
}

std::string Heroes::Describe() {
    char s_Text[2048];
    int s_Focus[4] = {}, s_Seeing[4] = {}, s_InSituation[4] = {};
    size_t s_Relations = 0;
    {
        std::lock_guard s_Lock(g_FocusMutex);
        s_Relations = g_Attention.size();
        for (const auto& [s_Actor, s_Slot] : g_SituationFocus) {
            if (s_Slot >= 0 && s_Slot < 4) {
                ++s_InSituation[s_Slot];
            }
        }
        for (const auto& [s_Actor, s_Slot] : g_Focus) {
            if (s_Slot >= 0 && s_Slot < 4) {
                ++s_Focus[s_Slot];
                const uintptr_t s_Knowledge = KnowledgeOf(s_Actor);
                s_Seeing[s_Slot] += s_Knowledge && Sees(s_Knowledge, s_Slot);
            }
        }
    }
    int s_Length = snprintf(s_Text, sizeof(s_Text),
                            "role %d passes %d sent %d received %d copied %d; NPCs focused on 0..3: %d %d %d %d, seeing their focus: %d %d %d %d, "
                            "in situations about 0..3: %d %d %d %d, "
                            "attention blocks kept %zu, behaviour runs as another player %d, situation updates %d, disguise loads %d;",
                            Role(), g_Passes, g_Sent, g_ReceivedCount, g_Copied, s_Focus[0], s_Focus[1], s_Focus[2], s_Focus[3], s_Seeing[0],
                            s_Seeing[1], s_Seeing[2], s_Seeing[3], s_InSituation[0], s_InSituation[1], s_InSituation[2], s_InSituation[3], s_Relations, g_BehaviorRuns.load(), g_SituationRuns.load(), g_DisguiseLoads.load());
    {
        std::lock_guard s_Lock(g_FocusMutex);
        for (const auto& [s_Actor, s_Slot] : g_Focus) {
            const float s_Attention = Attention(s_Actor);
            if (s_Attention > 0.f && s_Length < 1600) {
                s_Length += snprintf(s_Text + s_Length, sizeof(s_Text) - s_Length, " npc %llx->%d attention %.2f;",
                                     static_cast<unsigned long long>(s_Actor), s_Slot, s_Attention);
            }
        }
    }
    for (int i = 0; i < 4; ++i) {
        uint8_t s_Trespassing = 0;
        if (g_Sensors[i].m_Built && Memory::Read(g_Sensors[i].m_Words[1] + 0x6C, s_Trespassing)) {
            const uint8_t* s_Area = g_Sensors[i].m_Disguise + (0x40 - 0x30);
            s_Length += snprintf(s_Text + s_Length, sizeof(s_Text) - s_Length,
                                 " slot %d conditions %llx trespassing %d in-area %d %d %d ", i,
                                 static_cast<unsigned long long>(g_Sensors[i].m_Words[0]), s_Trespassing, s_Area[0], s_Area[1], s_Area[2]);
        }
    }
    return s_Text;
}

bool Heroes::RunWithHero(int p_Slot, void (*p_Call)(void*), void* p_Context) {
    if (!g_PerPlayerHitman || t_AsFocus || p_Slot < 0 || p_Slot >= 4 || p_Slot == Players::LocalMultiplayerSlot() || Role() != 1 ||
        !CheckLevel() || !g_Sensors[p_Slot].m_Built || !g_Sensors[p_Slot].m_Words[0]) {
        return false;
    }
    uintptr_t s_HostSensor = 0;
    if (!Memory::Read(Game() + c_HitmanSensorFieldRva, s_HostSensor) || !s_HostSensor) {
        return false;
    }
    const auto s_Sensor = reinterpret_cast<uintptr_t>(g_Sensors[p_Slot].m_Words);
    Memory::Write(Game() + c_HitmanSensorFieldRva, &s_Sensor, sizeof(s_Sensor));
    t_AsFocus = true;
    __try {
        p_Call(p_Context);
    }
    __finally {
        t_AsFocus = false;
        Memory::Write(Game() + c_HitmanSensorFieldRva, &s_HostSensor, sizeof(s_HostSensor));
    }
    return true;
}

bool Heroes::Switch(const std::string& p_Part, bool p_On) {
    for (auto& [s_Name, s_Flag] : std::initializer_list<std::pair<const char*, std::atomic<bool>*>> {
             { "perception", &g_PerPlayerPerception },
             { "cover", &g_PerPlayerCover },
             { "behaviour", &g_PerPlayerBehavior },
             { "situations", &g_PerPlayerSituations },
             { "disguise", &g_PerPlayerDisguise },
             { "hitman", &g_PerPlayerHitman },
         }) {
        if (p_Part == s_Name) {
            *s_Flag = p_On;
            return true;
        }
    }
    return false;
}

void Heroes::Uninstall() {
    if (g_HumanBodyFlag) {
        DWORD s_Protect;
        const auto s_Slot = reinterpret_cast<void*>(Game() + c_HumanBodyVtableRva + c_HumanBodySlot);
        if (VirtualProtect(s_Slot, sizeof(uintptr_t), PAGE_READWRITE, &s_Protect)) {
            *static_cast<uintptr_t*>(s_Slot) = reinterpret_cast<uintptr_t>(g_HumanBodyFlag);
            VirtualProtect(s_Slot, sizeof(uintptr_t), s_Protect, &s_Protect);
        }
    }
    // Situation vtables are patched directly, not through MinHook.
    for (const auto& [s_Vtable, s_Update] : g_SituationUpdates) {
        DWORD s_Protect;
        const auto s_Slot = reinterpret_cast<void*>(s_Vtable + c_SituationUpdateSlot);
        if (VirtualProtect(s_Slot, sizeof(uintptr_t), PAGE_READWRITE, &s_Protect)) {
            *static_cast<uintptr_t*>(s_Slot) = reinterpret_cast<uintptr_t>(s_Update);
            VirtualProtect(s_Slot, sizeof(uintptr_t), s_Protect, &s_Protect);
        }
    }
    g_SituationUpdates.clear();
}

void Heroes::Install() {
    Net::Listen(c_HeroMessage, &OnHeroMessage);

    {
        DWORD s_Protect;
        const auto s_Slot = reinterpret_cast<uintptr_t*>(Game() + c_HumanBodyVtableRva + c_HumanBodySlot);
        if (VirtualProtect(s_Slot, sizeof(uintptr_t), PAGE_READWRITE, &s_Protect)) {
            g_HumanBodyFlag = reinterpret_cast<HumanBodyFlag_t>(*s_Slot);
            *s_Slot = reinterpret_cast<uintptr_t>(&OnHumanBodyFlag);
            VirtualProtect(s_Slot, sizeof(uintptr_t), s_Protect, &s_Protect);
        }
        else {
            Logger::Warn("[CoopProbe] could not patch IHumanBody vf17");
        }
    }

    for (const uintptr_t s_Rva : c_RayCompareRvas) {
        if (!HookRayCompare(s_Rva)) {
            Logger::Warn("[CoopProbe] could not patch the ray target comparison at {:#x}", s_Rva);
        }
    }

    for (const auto [s_Rva, s_Detour, s_Original] : {
             std::tuple { c_UpdateRva, reinterpret_cast<void*>(&OnUpdate), reinterpret_cast<void**>(&g_Update) },
             std::tuple { c_PerceiveRva, reinterpret_cast<void*>(&OnPerceive), reinterpret_cast<void**>(&g_Perceive) },
             std::tuple { c_PerceiveAfterRva, reinterpret_cast<void*>(&OnPerceiveAfter), reinterpret_cast<void**>(&g_PerceiveAfter) },
             std::tuple { c_CopyToHudRva, reinterpret_cast<void*>(&OnCopyToHud), reinterpret_cast<void**>(&g_CopyToHud) },
             std::tuple { c_CoverStepRva, reinterpret_cast<void*>(&OnCoverStep), reinterpret_cast<void**>(&g_CoverStep) },
             std::tuple { c_EvaluateActorRva, reinterpret_cast<void*>(&OnEvaluateActor), reinterpret_cast<void**>(&g_EvaluateActor) },
             std::tuple { c_SituationManagerUpdateRva, reinterpret_cast<void*>(&OnSituationManagerUpdate), reinterpret_cast<void**>(&g_SituationManagerUpdate) },
             std::tuple { c_JoinCombatRva, reinterpret_cast<void*>(&OnJoinCombat), reinterpret_cast<void**>(&g_JoinCombat) },
             std::tuple { c_MessageBarStatusRva, reinterpret_cast<void*>(&OnMessageBarStatus), reinterpret_cast<void**>(&g_MessageBarStatus) },
             std::tuple { c_DisguiseUpdateRva, reinterpret_cast<void*>(&OnDisguiseUpdate), reinterpret_cast<void**>(&g_DisguiseUpdate) },
             std::tuple { c_DeactivateActorRva, reinterpret_cast<void*>(&OnDeactivateActor), reinterpret_cast<void**>(&g_DeactivateActor) },
             std::tuple { c_EnforcerCheckRva, reinterpret_cast<void*>(&OnEnforcerCheck), reinterpret_cast<void**>(&g_EnforcerCheck) },
             std::tuple { c_DisguiseAreaPassRva, reinterpret_cast<void*>(&OnAreaPass), reinterpret_cast<void**>(&g_AreaPass) },
             std::tuple { c_FiberResumeRva, reinterpret_cast<void*>(&OnFiberResume), reinterpret_cast<void**>(&g_FiberResume) },
             std::tuple { c_RayStepRva, reinterpret_cast<void*>(&OnRayStep), reinterpret_cast<void**>(&g_RayStepOriginal) },
         }) {
        const auto s_Target = reinterpret_cast<void*>(Game() + s_Rva);
        if (MH_CreateHook(s_Target, s_Detour, s_Original) != MH_OK || MH_QueueEnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook hero function {:#x}", s_Rva);
        }
    }
}
