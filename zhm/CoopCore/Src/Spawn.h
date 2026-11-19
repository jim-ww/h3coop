#pragma once

// Puts every player's Hitman at the mission's entrance (see Spawn.cpp).
namespace Spawn {
    void Install();

    // Call each frame on the main thread.
    void Update(float p_Seconds);
}
