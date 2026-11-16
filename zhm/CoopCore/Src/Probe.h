#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Counts calls to game functions while the game runs: per hooked function,
// how often it ran, the objects it ran on (first argument, up to 256) and its
// call stacks.
// Forwards up to eight integer arguments, so only hook functions that take no
// more than that.
namespace Probe {
    std::string Hook(uintptr_t p_Function);
    std::string Unhook(uintptr_t p_Function);
    void UnhookAll();

    // What each hook saw since the last report.
    std::vector<std::string> Report();
}
