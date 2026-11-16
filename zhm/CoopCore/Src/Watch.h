#pragma once

#include <cstdint>
#include <string>
#include <vector>

// A hardware write watchpoint (debug register 0) on every thread of the game:
// collects each distinct instruction that writes the watched bytes, with the
// call stack of its first hit.
namespace Watch {
    // Watches 1, 2, 4 or 8 bytes at an address aligned to that size.
    std::string Start(uintptr_t p_Address, int p_Size);

    // Stops watching and describes the writers seen.
    std::vector<std::string> Stop();
}
