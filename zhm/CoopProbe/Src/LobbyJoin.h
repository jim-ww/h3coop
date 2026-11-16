#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Joins another player's lobby the way an accepted invite does: the game's own
// GameLobbyJoinRequested_t callback runs with the lobby and the player. Steam
// here is whatever implements the Steam API (on our LAN, the emulator); no
// Steam servers are involved.
namespace LobbyJoin {
    struct Player {
        uint64_t m_SteamId;
        uint64_t m_LobbyId;
        std::string m_Name;
    };

    // Catches the game's callback registration; call before the game sets up
    // its platform services.
    void Install();

    bool HasCallback();

    // Players the Steam API knows of who are in a lobby of this game.
    std::vector<Player> PlayersInLobbies();

    // Delivers the join request to the game. Call on the game's main thread,
    // where Steam callbacks normally run.
    void Join(const Player& p_Player);
}
