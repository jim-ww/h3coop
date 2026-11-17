#pragma once

#include <cstdint>

namespace Entities {
    // A number that is the same on every machine for the same entity (a hash
    // of its path), or 0. Takes the entity's ZEntityRef pointer (entity+8).
    uint64_t Key(uintptr_t p_EntityRef);
}
