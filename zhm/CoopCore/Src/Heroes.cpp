#include "Heroes.h"

#include "Actions.h"
#include "Log.h"
#include "Logging.h"
#include "Memory.h"
#include "Net.h"
#include "Players.h"

#include <MinHook.h>
#include <Windows.h>

#include <cstdio>
#include <cstring>
#include <string>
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
    // pass (0x1405AE5F0) finds the zones "the local player" is in: +0x40,
    // +0x44, the in-area flags +0x89..+0x8B and the zone array (pointer
    // +0x50, count +0x4C). Its hero pass (0x1405ADAC0) turns those into
    // conditions, reading the hero through the actor manager's hitman sensor
    // field directly (ZActorManager 0x1430CEEA0, +0x10710), and keeps results
    // at +0x30, +0x38 and +0x8C..+0x8E. Each player gets their own copy of all
    // of that, swapped in for their pass.
    constexpr uintptr_t c_HitmanSensorFieldRva = 0x30DF5B0;
    constexpr uintptr_t c_DisguiseSensorFieldRva = 0x30DF5D8;
    constexpr uintptr_t c_DisguiseAreaPassRva = 0x5AE5F0;
    constexpr uintptr_t c_DisguiseHeroPassRva = 0x5ADAC0;
    constexpr std::pair<uint32_t, uint32_t> c_DisguiseRanges[] = { { 0x30, 0x48 }, { 0x89, 0x8F } };
    constexpr size_t c_DisguiseBytes = (0x48 - 0x30) + (0x8F - 0x89);
    constexpr uintptr_t c_NetworkRva = 0x3194FD0;
    constexpr uint8_t c_HeroMessage = 4;
    constexpr ULONGLONG c_SendIntervalMs = 100;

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

    // A hitman sensor per player slot (host: the other players; client: its
    // own, holding what the host sent).
    struct Sensor {
        uintptr_t m_Words[3];
        bool m_Built;
        uint8_t m_Disguise[c_DisguiseBytes];
        std::vector<uint8_t> m_Zones;
        bool m_HasDisguise;
    };
    Sensor g_Sensors[4] {};
    ULONGLONG g_SentAt = 0;

    std::mutex g_Mutex;
    std::vector<uint8_t> g_Received;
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
        uint32_t s_ZoneCount = 0;
        uintptr_t s_Zones = 0;
        Memory::Read(p_Sensor + 0x4C, s_ZoneCount);
        Memory::Read(p_Sensor + 0x50, s_Zones);
        std::vector<uint8_t> s_CurrentZones(s_Zones && s_ZoneCount < 4096 ? s_ZoneCount * 4 : 0);
        if (!s_CurrentZones.empty()) {
            Memory::Read(s_Zones, s_CurrentZones.data(), s_CurrentZones.size());
            if (p_Player.m_HasDisguise && p_Player.m_Zones.size() == s_CurrentZones.size()) {
                Memory::Write(s_Zones, p_Player.m_Zones.data(), p_Player.m_Zones.size());
            }
        }
        p_Player.m_Zones.swap(s_CurrentZones);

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
        Memory::Call(Game() + c_DisguiseAreaPassRva, { s_Disguise, 0, 0, 0 }, s_Result);
        Memory::Call(Game() + c_DisguiseHeroPassRva, { s_Disguise, 0, 0, 0 }, s_Result);
        SwapDisguise(s_Disguise, s_Player); // the host's back, the player's kept
        Memory::Write(Game() + c_HitmanSensorFieldRva, &s_HostSensor, sizeof(s_HostSensor));
    }

    void SendState(int p_Slot, uintptr_t p_State) {
        uint8_t s_Payload[1 + c_StateBytes];
        s_Payload[0] = static_cast<uint8_t>(p_Slot);
        size_t s_At = 1;
        for (const auto& [s_Begin, s_End] : c_Ranges) {
            Memory::Read(p_State + s_Begin, s_Payload + s_At, s_End - s_Begin);
            s_At += s_End - s_Begin;
        }
        Net::Send(c_HeroMessage, s_Payload, sizeof(s_Payload));
    }

    void __fastcall OnUpdate(uintptr_t p_Sensor) {
        g_Update(p_Sensor);
        if (t_HeroPass || Role() != 1) {
            return;
        }

        const int s_Local = Players::LocalMultiplayerSlot();
        const ULONGLONG s_Now = GetTickCount64();
        const bool s_Send = s_Now - g_SentAt >= c_SendIntervalMs;
        if (s_Send) {
            g_SentAt = s_Now;
        }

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
            ++g_Passes;
            t_HeroPass = true;
            Actions::RunAsPlayer(i, &HeroPass, &g_Sensors[i]);
            t_HeroPass = false;
            Memory::Write(Game() + c_NextActorRva, &s_NextActor, sizeof(s_NextActor));

            if (s_Send) {
                SendState(i, g_Sensors[i].m_Words[1]);
                ++g_Sent;
            }
        }
    }

    void __fastcall OnPerceive(uintptr_t p_Sensor, uintptr_t p_Actor) {
        if (!t_HeroPass) {
            g_Perceive(p_Sensor, p_Actor);
        }
    }

    void __fastcall OnPerceiveAfter(uintptr_t p_Sensor, uintptr_t p_Actor) {
        if (!t_HeroPass) {
            g_PerceiveAfter(p_Sensor, p_Actor);
        }
    }

    void __fastcall OnCopyToHud(uintptr_t p_Sensor) {
        if (!t_HeroPass) {
            g_CopyToHud(p_Sensor);
        }
    }

    void OnHeroMessage(const uint8_t* p_Payload, size_t p_Size) {
        if (p_Size < 1 + c_StateBytes || p_Payload[0] != Players::LocalMultiplayerSlot()) {
            return;
        }

        std::lock_guard s_Lock(g_Mutex);
        g_Received.assign(p_Payload + 1, p_Payload + 1 + c_StateBytes);
        ++g_ReceivedCount;
    }
}

void Heroes::Update() {
    if (Role() != 2) {
        return;
    }

    std::vector<uint8_t> s_Received;
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Received = g_Received;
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

std::string Heroes::Describe() {
    char s_Text[512];
    int s_Length = snprintf(s_Text, sizeof(s_Text), "role %d passes %d sent %d received %d copied %d;", Role(), g_Passes, g_Sent, g_ReceivedCount,
                            g_Copied);
    for (int i = 0; i < 4; ++i) {
        uint8_t s_Trespassing = 0;
        if (g_Sensors[i].m_Built && Memory::Read(g_Sensors[i].m_Words[1] + 0x6C, s_Trespassing)) {
            const uint8_t* s_Area = g_Sensors[i].m_Disguise + (0x48 - 0x30);
            s_Length += snprintf(s_Text + s_Length, sizeof(s_Text) - s_Length,
                                 " slot %d conditions %llx trespassing %d in-area %d %d %d zones %zu", i,
                                 static_cast<unsigned long long>(g_Sensors[i].m_Words[0]), s_Trespassing, s_Area[0], s_Area[1], s_Area[2],
                                 g_Sensors[i].m_Zones.size() / 4);
        }
    }
    return s_Text;
}

void Heroes::Install() {
    Net::Listen(c_HeroMessage, &OnHeroMessage);

    for (const auto [s_Rva, s_Detour, s_Original] : {
             std::tuple { c_UpdateRva, reinterpret_cast<void*>(&OnUpdate), reinterpret_cast<void**>(&g_Update) },
             std::tuple { c_PerceiveRva, reinterpret_cast<void*>(&OnPerceive), reinterpret_cast<void**>(&g_Perceive) },
             std::tuple { c_PerceiveAfterRva, reinterpret_cast<void*>(&OnPerceiveAfter), reinterpret_cast<void**>(&g_PerceiveAfter) },
             std::tuple { c_CopyToHudRva, reinterpret_cast<void*>(&OnCopyToHud), reinterpret_cast<void**>(&g_CopyToHud) },
         }) {
        const auto s_Target = reinterpret_cast<void*>(Game() + s_Rva);
        if (MH_CreateHook(s_Target, s_Detour, s_Original) != MH_OK || MH_EnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook hero function {:#x}", s_Rva);
        }
    }
}
