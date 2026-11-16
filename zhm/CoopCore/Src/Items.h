#pragma once

// Items created at runtime in a multiplayer session (see Items.cpp).
namespace Items {
    // Gives items created for a character the same entity id on every
    // machine, so their replicas pair up, and keeps the other players' drops
    // from being undone.
    void Install();

    // Runs the removals Install() held back. Call each frame on the main
    // thread.
    void Update();

    // Debugging: watch the state of the next item another player's Hitman
    // drops (see Watch.h).
    inline bool g_WatchNextDrop = false;
}
