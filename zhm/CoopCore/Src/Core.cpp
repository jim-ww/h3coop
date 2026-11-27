#include "CoreApi.h"

#include "Commands.h"
#include "CrashLog.h"
#include "Actions.h"
#include "GuardedCalls.h"
#include "HitmanUpdate.h"
#include "Doors.h"
#include "Focus.h"
#include "Heroes.h"
#include "Loadout.h"
#include "Melee.h"
#include "Planning.h"
#include "Spawn.h"
#include "Items.h"
#include "Net.h"
#include "LobbyJoin.h"
#include "Log.h"
#include "MissingResources.h"
#include "Players.h"
#include "Watch.h"

#include <IModSDK.h>

#include <MinHook.h>
#include <imgui.h>

#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace {
    bool g_ShowJoinWindow = false;
    bool g_ShowPlayersWindow = false;
    float g_SincePlayersLog = 0.f;
    float g_SinceLobbyRefresh = 0.f;
    std::vector<std::string> g_LastPlayers;
    std::mutex g_JoinMutex;
    std::optional<LobbyJoin::Lobby> g_PendingJoin; // joined on the next frame

    // A joining player's Hitman starts in the cover movement of its spawn and
    // never leaves it on its own machine (sniper co-op never moved players),
    // so it cannot walk there. For the first seconds of each Hitman of the
    // local player, switch it from cover to locomotion.
    void* g_SpawnedHitman = nullptr;
    float g_SinceSpawn = 0.f;
    constexpr float c_SpawnWindow = 5.f;

    void LeaveSpawnCover(float p_Seconds) {
        const int s_Slot = Players::LocalMultiplayerSlot();
        void* s_Hitman = s_Slot >= 0 ? Players::Hitman(s_Slot) : nullptr;

        if (s_Hitman != g_SpawnedHitman) {
            g_SpawnedHitman = s_Hitman;
            g_SinceSpawn = 0.f;
        }

        if (!s_Hitman || g_SinceSpawn > c_SpawnWindow) {
            return;
        }

        g_SinceSpawn += p_Seconds;
        bool s_InCover = false;

        if (Players::MovementIndex(s_Slot, "ZHM5MovementCover", &s_InCover) < 0 || !s_InCover) {
            return;
        }

        const int s_Locomotion = Players::MovementIndex(s_Slot, "ZHM5MovementLocomotion");
        if (s_Locomotion >= 0 && Players::ChangeMovement(s_Slot, s_Locomotion)) {
            Log("[CoopProbe] moved the local Hitman out of its spawn cover");
        }
    }
}

#define COOP_EXPORT extern "C" __declspec(dllexport)

COOP_EXPORT void CoopCore_Load(const CoopHost* p_Host) {
    ImGui::SetCurrentContext(SDK()->GetImGuiContext());
    ImGui::SetAllocatorFunctions(SDK()->GetImGuiAlloc(), SDK()->GetImGuiFree(), SDK()->GetImGuiAllocatorUserData());

    LobbyJoin::SetHost(p_Host);
    CrashLog::Install();

    // The SDK has its own MinHook state in its DLL; this is a separate copy.
    MH_Initialize();
    MissingResources::Install();
    GuardedCalls::Install();
    HitmanUpdate::Install();
    Actions::Install();
    Items::Install();
    Loadout::Install();
    Melee::Install();
    Planning::Install();
    Spawn::Install();
    Doors::Install();
    Focus::Install();
    Heroes::Install();

    // Enabling hooks suspends every other game thread, render thread
    // included: the Install functions queue theirs, enabled here at once.
    if (MH_ApplyQueued() != MH_OK) {
        Logger::Warn("[CoopProbe] could not enable the hooks");
    }

    Log("[CoopProbe] core loaded");
}

// The core is not freed after this (see CoopProbe::UnloadCore), so the hooks'
// trampolines stay valid for threads still inside them.
COOP_EXPORT void CoopCore_Unload() {
    Watch::Stop();
    Net::Stop();
    MH_DisableHook(MH_ALL_HOOKS);
    Heroes::Uninstall();
    CrashLog::Uninstall();
    LobbyJoin::SetHost(nullptr);
    Log("[CoopProbe] core unloaded");
}

COOP_EXPORT void CoopCore_Frame(float p_Seconds) {
    bool s_Refresh = false;

    if (g_ShowJoinWindow) {
        g_SinceLobbyRefresh += p_Seconds;
        s_Refresh = g_SinceLobbyRefresh >= 3.f;
        if (s_Refresh) {
            g_SinceLobbyRefresh = 0.f;
        }
    }

    LobbyJoin::Update(s_Refresh);
    Commands::Update(p_Seconds);
    LeaveSpawnCover(p_Seconds);
    Spawn::Update(p_Seconds);
    {
        static int s_LevelState = -2;
        const int s_State = Players::LevelState();
        if (s_State != s_LevelState) {
            Log("[CoopProbe] level state {} (generation {})", s_State, Players::LevelGeneration());
            s_LevelState = s_State;
        }
    }
    Net::Update();
    Items::Update();
    Doors::Update();
    Melee::Update();
    Heroes::Update();

    // The players overview, logged when it changes, checked every 2 s.
    g_SincePlayersLog += p_Seconds;
    if (g_SincePlayersLog >= 2.f) {
        g_SincePlayersLog = 0.f;
        auto s_Players = Players::Describe();

        if (s_Players != g_LastPlayers) {
            for (const auto& s_Line : s_Players) {
                Log("[CoopProbe] {}", s_Line);
            }
            g_LastPlayers = std::move(s_Players);
        }
    }

    std::optional<LobbyJoin::Lobby> s_Join;

    {
        std::lock_guard s_Lock(g_JoinMutex);
        s_Join.swap(g_PendingJoin);
    }

    if (s_Join) {
        LobbyJoin::Join(*s_Join);
    }
}

COOP_EXPORT void CoopCore_DrawMenu() {
    if (ImGui::Button("Co-op: join a lobby")) {
        g_ShowJoinWindow = !g_ShowJoinWindow;
    }

    if (ImGui::Button("Co-op: players")) {
        g_ShowPlayersWindow = !g_ShowPlayersWindow;
    }
}

COOP_EXPORT void CoopCore_DrawUI(bool p_HasFocus) {
    if (g_ShowPlayersWindow) {
        if (ImGui::Begin("Co-op: players", &g_ShowPlayersWindow)) {
            for (const auto& s_Line : Players::Describe()) {
                ImGui::TextUnformatted(s_Line.c_str());
            }
        }

        ImGui::End();
    }

    if (!g_ShowJoinWindow) {
        return;
    }

    if (ImGui::Begin("Co-op: join a lobby", &g_ShowJoinWindow)) {
        if (!LobbyJoin::HasCallback()) {
            ImGui::TextUnformatted("The game's lobby join callback was not caught; joining is unavailable.");
        }
        else {
            const auto s_Lobbies = LobbyJoin::Lobbies();

            if (s_Lobbies.empty()) {
                ImGui::TextUnformatted("No lobbies found yet. The host searches for players first; the list refreshes every few seconds.");
            }

            for (const auto& s_Lobby : s_Lobbies) {
                ImGui::PushID(static_cast<int>(s_Lobby.m_LobbyId));
                if (s_Lobby.m_Mission.empty()) {
                    ImGui::Text("%s (lobby %llu)", s_Lobby.m_OwnerName.c_str(), static_cast<unsigned long long>(s_Lobby.m_LobbyId));
                }
                else {
                    ImGui::Text("%s: %s", s_Lobby.m_OwnerName.c_str(), s_Lobby.m_Mission.c_str());
                }
                if (ImGui::IsItemHovered() && !s_Lobby.m_Data.empty()) {
                    ImGui::BeginTooltip();
                    for (const auto& [s_Key, s_Value] : s_Lobby.m_Data) {
                        ImGui::Text("%s = %s", s_Key.c_str(), s_Value.c_str());
                    }
                    ImGui::EndTooltip();
                }
                ImGui::SameLine();

                if (ImGui::Button("Join")) {
                    std::lock_guard s_Lock(g_JoinMutex);
                    g_PendingJoin = s_Lobby;
                }

                ImGui::PopID();
            }
        }
    }

    ImGui::End();
}
