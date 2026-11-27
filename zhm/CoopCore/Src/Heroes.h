#pragma once

#include <string>

// The AI's view of each player (see Heroes.cpp and docs/ai.md).
namespace Heroes {
    // Host: computes every player's hero state, not only its own, and sends
    // each to its player. Client: shows its own in the HUD.
    void Install();

    // Undoes what Install does outside MinHook. Call on unload, after the
    // hooks are disabled.
    void Uninstall();

    // Client: copies the received hero state into the HUD's game state. Call
    // each frame on the main thread.
    void Update();

    // Host: runs p_Call with another player's knowledge node as the AI's
    // hero (the actor manager's hitman sensor), for code that belongs to
    // that player's Hitman. False (nothing ran) for the local player or
    // when that player has no node yet.
    bool RunWithHero(int p_Slot, void (*p_Call)(void*), void* p_Context);

    // Switches a per-player part of the AI on or off: perception, cover,
    // behaviour, situations, disguise, hitman. False for an unknown part.
    bool Switch(const std::string& p_Part, bool p_On);

    // Debugging: counters and each player's trespassing flag.
    std::string Describe();

    // Debugging: the NPC nearest a player, its focus and knowledge record.
    std::string NearestNpc(int p_Slot);

    // Debugging: activated actors within 15 m of a player, their focus and
    // attention.
    std::string Actors(int p_Slot);

    // Debugging: every engaged NPC (combat, arrest, stand-off, ...), its
    // focus, the player of the situation it is in, its engagement
    // conditions and which players it sees.
    std::string Engaged();
}
