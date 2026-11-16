#include "CoreApi.h"

#include "Commands.h"
#include "CrashLog.h"
#include "GuardedCalls.h"
#include "HitmanUpdate.h"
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

    Log("[CoopProbe] core loaded");
}

// The core is not freed after this (see CoopProbe::UnloadCore), so the hooks'
// trampolines stay valid for threads still inside them.
COOP_EXPORT void CoopCore_Unload() {
    Watch::Stop();
    MH_DisableHook(MH_ALL_HOOKS);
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
                ImGui::Text("%s (lobby %llu)", s_Lobby.m_OwnerName.c_str(), static_cast<unsigned long long>(s_Lobby.m_LobbyId));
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
