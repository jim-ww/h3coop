#pragma once

// World actions (doors, containers, item pickups) in a multiplayer session.
namespace Actions {
    // Runs the action manager's per-frame occlusion pass only for the local
    // player's Hitman, and runs other players' actions as theirs (see
    // Actions.cpp).
    void Install();
}
