#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Items created at runtime in a multiplayer session (see Items.cpp).
namespace Items {
    // Gives items created for a character the same entity id on every
    // machine, so their replicas pair up, and keeps the other players' drops
    // from being undone.
    void Install();

    // Runs the removals Install() held back. Call each frame on the main
    // thread.
    void Update();

    // Debugging: every item a replica ticked lately, with its key, inventory
    // flag, slot, holder and position.
    std::vector<std::string> Describe();

    // Debugging: drops an item (by key) from a player's Hitman through the
    // game's drop, without telling the other machines.
    bool Drop(int p_Slot, uint64_t p_Key);

    // Debugging: detaches an item (by key) from a player's Hitman.
    bool Detach(int p_Slot, uint64_t p_Key);

    // Debugging: watch the state of the next item another player's Hitman
    // drops (see Watch.h).
    inline bool g_WatchNextDrop = false;
}
