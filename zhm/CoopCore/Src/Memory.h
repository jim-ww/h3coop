#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Reads and writes memory that may not be mapped. Clang's __try only catches
// faults inside calls made from the guarded block, so every access goes
// through a function that is never inlined.
namespace Memory {
    bool Read(uintptr_t p_Address, void* p_Out, size_t p_Size);
    bool Write(uintptr_t p_Address, const void* p_Data, size_t p_Size);

    // The MSVC RTTI class name of the object at an address, or empty.
    std::string ClassName(uintptr_t p_Object);

    template <typename T>
    bool Read(uintptr_t p_Address, T& p_Value) {
        return Read(p_Address, &p_Value, sizeof(T));
    }
}
