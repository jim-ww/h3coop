#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct CoopHost;

// Joins another player's lobby the way an accepted invite does: the game's own
// GameLobbyJoinRequested_t callback runs with the lobby and its owner. Steam
// here is whatever implements the Steam API (on our LAN, the emulator); no
// Steam servers are involved.
namespace LobbyJoin {
    struct Lobby {
        uint64_t m_LobbyId;
        uint64_t m_OwnerId;
        std::string m_OwnerName;
        // The lobby's data as the host's game set it, and what of it names
        // the mission (a key mentioning contract, mission, title, location or
        // scene), if any.
        std::vector<std::pair<std::string, std::string>> m_Data;
        std::string m_Mission;
    };

    // Where the game's callback comes from: CoopProbe catches it at startup.
    void SetHost(const CoopHost* p_Host);

    bool HasCallback();

    // Asks for the lobby list now and then and collects the answer. Call on
    // the game's main thread, where Steam calls normally run.
    void Update(bool p_Refresh);

    // Other players' lobbies from the last finished lobby list request.
    std::vector<Lobby> Lobbies();

    // Delivers the join request to the game. Call on the game's main thread.
    void Join(const Lobby& p_Lobby);
}
