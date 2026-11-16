#pragma once

#include <string>

// Writes the game's runtime type registry as JSON for the Ghidra import: every
// named type with its size and flags; for classes their properties (name, id,
// offset, type), base classes and interfaces with offsets, constructors and
// input pin handlers; for enums their items. Function addresses are written as
// offsets into HITMAN3.exe.
namespace Types {
    // Returns a one-line summary, or an error.
    std::string Dump(const char* p_Path);
}
