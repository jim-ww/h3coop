#pragma once

#include <string>
#include <vector>

// Puts every player's Hitman at the mission's entrance (see Spawn.cpp).
namespace Spawn {
    void Install();

    // Call each frame on the main thread.
    void Update(float p_Seconds);

    // Places the Hitmen again as after a level start.
    void PlaceAgain();

    // What placing sees: role, level time, spawns, the chosen entrance.
    std::vector<std::string> Describe();
}
