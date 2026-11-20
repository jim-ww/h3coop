#pragma once

#include <cstdint>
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

    // A Hitman's movement modes (ZHitman5+0xAA8...), marking the current one
    // (ZHitman5+0xAA0).
    std::vector<std::string> Movements(int p_Slot);

    // Switches a Hitman to one of its movement modes through the game's own
    // switch. Call on the main thread.
    bool ChangeMovement(int p_Slot, int p_Index);

    // The local player's slot in a multiplayer session, or -1.
    int LocalMultiplayerSlot();

    // The slot whose Hitman entity a ZEntityRef points at, or -1.
    int SlotOfEntityRef(void* p_Entity);

    // A slot's ZNetPlayer, or null.
    void* NetPlayer(int p_Slot);

    // A Hitman's movement mode index by class name (e.g.
    // "ZHM5MovementLocomotion"), or -1; and whether it is the current one.
    int MovementIndex(int p_Slot, const char* p_Class, bool* p_Current = nullptr);

    // Puts player slot N's Hitman at a world position, keeping its rotation,
    // through its m_mTransform property.
    bool Move(int p_Slot, float p_X, float p_Y, float p_Z);

    // Whether slot N's player plays the character with this id's first
    // 32 bits (its ZGuid data1).
    bool CharacterIs(int p_Slot, uint32_t p_Data1);

    // Distance between two slots' Hitmen, or a negative number.
    float Distance(int p_Slot, int p_Other);

    // Players of other machines in the session (lobby or level).
    int RemotePlayers();

    // The game's level state (*(*0x1430CBCE8)), or -1.
    int LevelState();

    // Counts level starts and restarts (a new batch of hero spawns, see
    // Spawn.cpp); a restart keeps the level state running.
    unsigned LevelGeneration();
    void NewLevelGeneration();

    // Whether a level is running: the game's level state (*(*0x1430CBCE8))
    // is above 2 and not 5; loading, dying and restarting are outside that.
    bool LevelRunning();

    // Puts slot N's Hitman p_Right metres to the right of p_Anchor's, facing
    // the same way.
    bool PlaceBeside(int p_Slot, int p_Anchor, float p_Right);
}
