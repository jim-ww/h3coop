#pragma once

#include <string>
#include <vector>

// Hooks the per-frame Hitman update (HITMAN3.exe+0x2E5770) to count which
// Hitmen it runs for. For a chosen player slot it can skip the whole update,
// or only the step where the update writes the Hitman's transform, so the
// transform the host replicates stays.
namespace HitmanUpdate {
    void Install();

    // Calls per player slot since the last call, and the slot being skipped.
    std::vector<std::string> Report();

    // -1 skips none.
    void Skip(int p_Slot);
    void SkipTransform(int p_Slot);

    // Applies a slot's replicated properties as received instead of blending
    // them from the current value (-1: none).
    void Snap(int p_Slot);

    // Records the call stacks that change a slot's transform (-1: none).
    void TraceTransforms(int p_Slot);
}
