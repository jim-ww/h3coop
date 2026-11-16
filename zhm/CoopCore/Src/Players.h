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
    void* Spatial(int p_Slot); // its ZSpatialEntity
    void* EntityRef(int p_Slot); // the raw pointer inside its ZEntityRef

    // Puts player slot N's Hitman at a world position, keeping its rotation,
    // through its m_mTransform property.
    bool Move(int p_Slot, float p_X, float p_Y, float p_Z);
}
