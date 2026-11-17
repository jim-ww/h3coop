#pragma once

#include <cstdint>
#include <utility>
#include <vector>

// World actions (doors, containers, item pickups) in a multiplayer session.
namespace Actions {
    // Runs the action manager's per-frame occlusion pass only for the local
    // player's Hitman, and runs other players' actions as theirs (see
    // Actions.cpp).
    void Install();

    // Debugging: counts the callers of RakPeer's GetMyGUID (every "local
    // player" lookup) by return address, most frequent first.
    void CountGuidCallers(bool p_On);
    std::vector<std::pair<uintptr_t, int>> GuidCallers();
}
