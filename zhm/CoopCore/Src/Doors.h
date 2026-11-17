#pragma once

// Doors in a multiplayer session: the host's doors are the only truth.
namespace Doors {
    // Sends the host's door changes and applies them on clients instead of
    // the clients' own (see Doors.cpp).
    void Install();

    // Applies received door changes. Call each frame on the main thread.
    void Update();
}
