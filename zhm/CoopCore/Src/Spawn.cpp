#include "Spawn.h"

#include "Log.h"
#include "Logging.h"
#include "Memory.h"
#include "Players.h"

#include <Glacier/ZObject.h>
#include <Glacier/ZContract.h>
#include <Glacier/ZSpatialEntity.h>
#include <Globals.h>

#include <MinHook.h>
#include <Windows.h>

#include <cmath>
#include <cstring>
#include <atomic>
#include <mutex>
#include <set>

namespace {
    // HITMAN3.exe 3.290.1: a level's hero spawns (ZHeroSpawn) are activated
    // through vf6 (0x1400EED30). Outside multiplayer the one whose entrance id
    // (+0x28, 16 bytes) is the contract's chosen entrance places the local
    // Hitman; in multiplayer only spawns flagged for it (+0x38, +0x81) do, and
    // they place this machine's local Hitman unless one player is set. The
    // co-op brick's spawn is such a one, at the scene's origin, so each
    // machine put its own Hitman there (under the world in Paris) and the
    // entrance spawn did nothing.
    //
    // Placing a Hitman as the spawn does (0x1400EEE20): the transform through
    // its spatial entity (0x140F40750 on ZHitman5+0xC0), then 0x1400F9030
    // (the Hitman) and its camera's reset (0x14073B400 on
    // [ZHitman5+0x13B0]+0x2D8). Setting m_mTransform alone was undone by the
    // Hitman's own update.
    //
    // Once the level runs, the chosen entrance's spawn gets every player's
    // Hitman, a metre apart to its right in slot order. The host owns every
    // Hitman's transform (replicated to the others) and places them all; a
    // client places its own too, as the replicated one alone may be undone by
    // its own movement state.
    constexpr uintptr_t c_SpawnActivateRva = 0xEED30;
    constexpr uintptr_t c_SetTransformRva = 0xF40750;
    constexpr uintptr_t c_ResetHitmanRva = 0xF9030;
    constexpr uintptr_t c_ResetCameraRva = 0x73B400;
    constexpr uintptr_t c_NetworkRva = 0x3194FD0;
    constexpr uintptr_t c_SpawnSpatial = 0x20;
    constexpr uintptr_t c_SpawnEntrance = 0x28;
    constexpr uintptr_t c_HitmanSpatial = 0xC0;
    constexpr uintptr_t c_HitmanCamera = 0x13B0;
    constexpr uintptr_t c_CameraReset = 0x2D8;
    constexpr float c_PlaceDelay = 1.f; // running level time before placing
    constexpr float c_PlaceWindow = 4.f; // and until when it is corrected
    constexpr float c_PlaceTolerance = 1.5f;
    constexpr float c_Spacing = 1.f;

    using Activate_t = void(__fastcall*)(uintptr_t p_Spawn);
    Activate_t g_Activate = nullptr;

    std::mutex g_Mutex;
    std::set<uintptr_t> g_Spawns; // this level's hero spawns
    // Time since this level's spawns activated, -1 outside a level. A
    // restart keeps the level running but activates the spawns again.
    float g_Running = -1.f;
    std::atomic<bool> g_Activated { false };
    ULONGLONG g_LastActivation = 0;
    constexpr ULONGLONG c_BatchGapMs = 2000;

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

    void __fastcall OnActivate(uintptr_t p_Spawn) {
        {
            // Spawns fire together at a level start or restart (while it
            // loads); a batch after a pause is a new level.
            std::lock_guard s_Lock(g_Mutex);
            const ULONGLONG s_Now = GetTickCount64();
            if (s_Now - g_LastActivation > c_BatchGapMs) {
                g_Spawns.clear();
                Players::NewLevelGeneration();
            }
            g_LastActivation = s_Now;
            g_Spawns.insert(p_Spawn);
        }
        g_Activated = true;
        g_Activate(p_Spawn);
    }

    // The chosen entrance's spawn's world matrix.
    bool EntranceMatrix(SMatrix& p_Out) {
        if (!Globals::ContractsManager) {
            return false;
        }
        uint8_t s_Entrance[16];
        memcpy(s_Entrance, &Globals::ContractsManager->m_contractContext.m_EnabledEntranceId, sizeof(s_Entrance));

        std::lock_guard s_Lock(g_Mutex);
        for (const uintptr_t s_Spawn : g_Spawns) {
            uint8_t s_Id[16];
            uintptr_t s_Spatial = 0;
            if (!Memory::Read(s_Spawn + c_SpawnEntrance, s_Id, sizeof(s_Id)) || memcmp(s_Id, s_Entrance, sizeof(s_Id)) ||
                !Memory::Read(s_Spawn + c_SpawnSpatial, s_Spatial) || !s_Spatial) {
                continue;
            }
            __try {
                p_Out = reinterpret_cast<ZSpatialEntity*>(s_Spatial)->GetObjectToWorldMatrix();
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        return false;
    }

    bool HitmanPosition(uintptr_t p_Hitman, float4& p_Out) {
        uintptr_t s_Spatial = 0;
        if (!Memory::Read(p_Hitman + c_HitmanSpatial, s_Spatial) || !s_Spatial) {
            return false;
        }
        __try {
            p_Out = reinterpret_cast<ZSpatialEntity*>(s_Spatial)->GetObjectToWorldMatrix().Trans;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    void PlaceAt(uintptr_t p_Hitman, const SMatrix& p_Matrix) {
        uintptr_t s_Spatial = 0, s_Camera = 0, s_CameraReset = 0;
        if (!Memory::Read(p_Hitman + c_HitmanSpatial, s_Spatial) || !s_Spatial) {
            return;
        }
        SMatrix s_Matrix = p_Matrix;
        reinterpret_cast<void(__fastcall*)(uintptr_t, SMatrix*)>(Game() + c_SetTransformRva)(s_Spatial, &s_Matrix);
        reinterpret_cast<void(__fastcall*)(uintptr_t)>(Game() + c_ResetHitmanRva)(p_Hitman);
        if (Memory::Read(p_Hitman + c_HitmanCamera, s_Camera) && s_Camera && Memory::Read(s_Camera + c_CameraReset, s_CameraReset) &&
            s_CameraReset) {
            reinterpret_cast<void(__fastcall*)(uintptr_t)>(Game() + c_ResetCameraRva)(s_CameraReset);
        }
    }
}

void Spawn::Install() {
    const auto s_Target = reinterpret_cast<void*>(Game() + c_SpawnActivateRva);
    if (MH_CreateHook(s_Target, reinterpret_cast<void*>(&OnActivate), reinterpret_cast<void**>(&g_Activate)) != MH_OK ||
        MH_QueueEnableHook(s_Target) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook hero spawns");
    }
}

void Spawn::Update(float p_Seconds) {
    if (!Players::LevelRunning()) {
        g_Running = -1.f;
        return;
    }
    if (g_Running < 0.f || g_Activated.exchange(false)) {
        g_Running = 0.f;
    }
    g_Running += p_Seconds;
    if (g_Running < c_PlaceDelay || g_Running > c_PlaceWindow || Role() == 0) {
        return;
    }

    SMatrix s_Entrance;
    if (!EntranceMatrix(s_Entrance)) {
        static float s_Warned = -1.f;
        if (s_Warned != g_Running && g_Running - p_Seconds < c_PlaceDelay) {
            Logger::Warn("[CoopProbe] no hero spawn for the chosen entrance");
        }
        s_Warned = g_Running;
        return;
    }

    // Slot order (the host is slot 0) gives every machine the same places;
    // the host moves every Hitman, a client its own.
    const uint8_t s_Role = Role();
    const int s_Local = Players::LocalMultiplayerSlot();
    int s_Order = 0;
    for (int s_Slot = 0; s_Slot < 4; ++s_Slot) {
        const auto s_Hitman = reinterpret_cast<uintptr_t>(Players::Hitman(s_Slot));
        if (!s_Hitman) {
            continue;
        }
        const float s_Right = c_Spacing * static_cast<float>(s_Order++);
        if (s_Role != 1 && s_Slot != s_Local) {
            continue;
        }

        SMatrix s_Target = s_Entrance;
        s_Target.Trans.x += s_Entrance.XAxis.x * s_Right;
        s_Target.Trans.y += s_Entrance.XAxis.y * s_Right;
        s_Target.Trans.z += s_Entrance.XAxis.z * s_Right;

        float4 s_Now;
        if (!HitmanPosition(s_Hitman, s_Now)) {
            continue;
        }
        const float s_Dx = s_Now.x - s_Target.Trans.x, s_Dy = s_Now.y - s_Target.Trans.y, s_Dz = s_Now.z - s_Target.Trans.z;
        if (std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz) <= c_PlaceTolerance) {
            continue;
        }
        PlaceAt(s_Hitman, s_Target);
        Log("[CoopProbe] put slot {}'s Hitman at the entrance ({:.1f} m right)", s_Slot, s_Right);
    }
}

std::vector<std::string> Spawn::Describe() {
    std::vector<std::string> s_Lines;
    char s_Text[256];
    snprintf(s_Text, sizeof(s_Text), "role %d, level running %d for %.1f s", Role(), Players::LevelRunning(), g_Running);
    s_Lines.emplace_back(s_Text);

    uint8_t s_Entrance[16] = {};
    if (Globals::ContractsManager) {
        memcpy(s_Entrance, &Globals::ContractsManager->m_contractContext.m_EnabledEntranceId, sizeof(s_Entrance));
    }
    snprintf(s_Text, sizeof(s_Text), "chosen entrance %02x%02x%02x%02x-...", s_Entrance[3], s_Entrance[2], s_Entrance[1], s_Entrance[0]);
    s_Lines.emplace_back(s_Text);

    std::lock_guard s_Lock(g_Mutex);
    for (const uintptr_t s_Spawn : g_Spawns) {
        uint8_t s_Id[16] = {};
        uintptr_t s_Spatial = 0;
        uint8_t s_Flags[2] = {};
        Memory::Read(s_Spawn + c_SpawnEntrance, s_Id, sizeof(s_Id));
        Memory::Read(s_Spawn + c_SpawnSpatial, s_Spatial);
        Memory::Read(s_Spawn + 0x38, s_Flags[0]);
        Memory::Read(s_Spawn + 0x81, s_Flags[1]);
        float4 s_At {};
        __try {
            if (s_Spatial) {
                s_At = reinterpret_cast<ZSpatialEntity*>(s_Spatial)->GetObjectToWorldMatrix().Trans;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        snprintf(s_Text, sizeof(s_Text), "spawn %p entrance %02x%02x%02x%02x-...%s mp %d/%d at %.1f %.1f %.1f", reinterpret_cast<void*>(s_Spawn), s_Id[3],
                 s_Id[2], s_Id[1], s_Id[0], memcmp(s_Id, s_Entrance, 16) ? "" : " (chosen)", s_Flags[0], s_Flags[1], s_At.x, s_At.y, s_At.z);
        s_Lines.emplace_back(s_Text);
    }
    return s_Lines;
}

void Spawn::PlaceAgain() {
    g_Activated = true;
}
