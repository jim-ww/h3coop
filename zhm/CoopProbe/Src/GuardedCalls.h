#pragma once

// Catches faults in game functions that break with two players, so a test
// session keeps running. Each is a workaround until the cause is found.
namespace GuardedCalls {
    void Install();
}
