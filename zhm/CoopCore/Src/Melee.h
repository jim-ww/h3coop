#pragma once

// Melee for every Hitman, not only the local one (see Melee.cpp): victims
// picked with each Hitman's own camera, and close combat events the host's
// AI starts against another player's Hitman sent to that player.
namespace Melee {
    void Install();

    // Posts the close combat events received from the host. Call each frame
    // on the main thread.
    void Update();
}
