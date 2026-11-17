#include "Entities.h"

#include "Memory.h"

#include <Windows.h>

namespace {
    // HITMAN3.exe 3.290.1: an entity's path (0x140F1E1B0, (ZEntityManager*,
    // out, ZEntityRef*): root id, up to ten ids, count at +0x58), the same on
    // every machine for entities of the scene and for paired runtime items.
    constexpr uintptr_t c_EntityPathRva = 0xF1E1B0;
    constexpr uintptr_t c_EntityManagerRva = 0x318B3A0;
}

uint64_t Entities::Key(uintptr_t p_EntityRef) {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uintptr_t s_Ref = p_EntityRef, s_Result;
    uint64_t s_Path[12] = {};

    if (!p_EntityRef || !Memory::Call(s_Game + c_EntityPathRva,
                                      { s_Game + c_EntityManagerRva, reinterpret_cast<uintptr_t>(s_Path), reinterpret_cast<uintptr_t>(&s_Ref), 0 },
                                      s_Result)) {
        return 0;
    }

    uint64_t s_Key = 0xCBF29CE484222325;
    const int s_Count = static_cast<uint8_t>(s_Path[11]);
    for (int i = 0; i <= s_Count && i <= 10; ++i) {
        s_Key = (s_Key ^ s_Path[i]) * 0x100000001B3;
    }
    return s_Key;
}
