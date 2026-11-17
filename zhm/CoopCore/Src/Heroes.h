#pragma once

#include <string>

// The AI's view of each player (see Heroes.cpp and docs/ai.md).
namespace Heroes {
    // Host: computes every player's hero state, not only its own, and sends
    // each to its player. Client: shows its own in the HUD.
    void Install();

    // Client: copies the received hero state into the HUD's game state. Call
    // each frame on the main thread.
    void Update();

    // Debugging: counters and each player's trespassing flag.
    std::string Describe();
}
