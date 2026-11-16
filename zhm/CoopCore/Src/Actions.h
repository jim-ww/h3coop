#pragma once

// World actions (doors, containers, item pickups) and their prompts in a
// multiplayer session.
namespace Actions {
    // Runs the action manager's per-frame occlusion pass only for the local
    // player's Hitman (see Actions.cpp).
    void Install();
}
