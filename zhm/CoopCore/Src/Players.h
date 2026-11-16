#pragma once

#include <string>
#include <vector>

// Each game's view of the multiplayer players: the player registry slots, the
// Hitman entity each one controls and where it is.
namespace Players {
    std::vector<std::string> Describe();

    // Player slot N's ZHitman5 and its entity, or null.
    void* Hitman(int p_Slot);
    void* Entity(int p_Slot);
}
