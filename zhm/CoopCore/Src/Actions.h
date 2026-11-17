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

    // Runs p_Call with another player as "the local player" (every
    // RakPeer GetMyGUID returns their GUID meanwhile). Runs nothing for the
    // local player's own slot.
    void RunAsPlayer(int p_Slot, void (*p_Call)(void*), void* p_Context);

    // Debugging: counts the callers of RakPeer's GetMyGUID (every "local
    // player" lookup) by return address, most frequent first.
    void CountGuidCallers(bool p_On);
    std::vector<std::pair<uintptr_t, int>> GuidCallers();
}
