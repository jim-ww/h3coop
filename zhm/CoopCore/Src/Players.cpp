#include "Players.h"

#include "Memory.h"

#include <Glacier/ZHitman5.h>
#include <Glacier/ZPlayerRegistry.h>
#include <Glacier/ZSpatialEntity.h>
#include <Globals.h>

#include <Windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>

namespace {
    struct Slot {
        int32_t m_PlayerId;
        bool m_Local;
        bool m_Multiplayer;
        bool m_HasNetPlayer;
        ZGuid m_Character;
        void* m_Hitman;
        bool m_HasPosition;
        float m_Position[3];
        bool m_HasFlags;
        uint64_t m_Flags;
    };

    // HITMAN3.exe 3.290.1: ZHitman5's interface at +0x320 (vtable RVA
    // 0x1DD7BD8) answers slot 0x208 with an entity only while bit 0x10000000
    // of the Hitman's flags at +0xE28 is set. Movement code uses that entity
    // unchecked, so a Hitman without the bit crashes it.
    constexpr uintptr_t c_HitmanInterfaceVtableRva = 0x1DD7BD8;
    constexpr size_t c_HitmanInterfaceOffset = 0x320;
    constexpr size_t c_HitmanFlagsOffset = 0xE28;

    constexpr int c_MaxSlots = 4;

    // Reads the registry without C++ objects, so faults can be caught.
    int ReadSlots(Slot* p_Slots) {
        int s_Count = 0;

        __try {
            auto* s_Registry = Globals::PlayerRegistry;
            if (!s_Registry) {
                return 0;
            }

            // The fixed array holds every player; m_PlayerData only some.
            for (auto& s_Data : s_Registry->m_aPlayerData) {
                auto& s_Slot = p_Slots[s_Count++];
                const auto& s_Controller = s_Data.m_Controller;
                s_Slot.m_PlayerId = s_Data.m_nPlayerId;
                s_Slot.m_Local = s_Controller.m_bLocalPlayer;
                s_Slot.m_Multiplayer = s_Controller.m_bConnectedToMultiplayer;
                s_Slot.m_HasNetPlayer = s_Controller.m_pNetPlayer != nullptr;
                s_Slot.m_Character = s_Controller.m_SelectedCharacterId;
                s_Slot.m_Hitman = s_Controller.m_HitmanEntity.GetEntity();
                s_Slot.m_HasPosition = false;

                if (s_Slot.m_Hitman) {
                    if (const auto* s_Spatial = s_Controller.m_HitmanEntity.QueryInterface<ZSpatialEntity>()) {
                        const auto s_Matrix = s_Spatial->GetObjectToWorldMatrix();
                        s_Slot.m_Position[0] = s_Matrix.Trans.x;
                        s_Slot.m_Position[1] = s_Matrix.Trans.y;
                        s_Slot.m_Position[2] = s_Matrix.Trans.z;
                        s_Slot.m_HasPosition = true;
                    }

                    s_Slot.m_HasFlags = false;
                    if (auto* s_Hitman = reinterpret_cast<uint8_t*>(s_Controller.m_HitmanEntity.QueryInterface<ZHitman5>())) {
                        uintptr_t s_Vtable = 0;
                        const auto s_Base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));

                        if (Memory::Read(reinterpret_cast<uintptr_t>(s_Hitman) + c_HitmanInterfaceOffset, s_Vtable) &&
                            s_Vtable == s_Base + c_HitmanInterfaceVtableRva) {
                            s_Slot.m_HasFlags = Memory::Read(reinterpret_cast<uintptr_t>(s_Hitman) + c_HitmanFlagsOffset, s_Slot.m_Flags);
                        }
                    }
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return -1;
        }

        return s_Count;
    }
}

std::vector<std::string> Players::Describe() {
    Slot s_Slots[c_MaxSlots] {};
    const int s_Count = ReadSlots(s_Slots);
    std::vector<std::string> s_Lines;

    if (s_Count < 0) {
        s_Lines.emplace_back("player registry unreadable");
        return s_Lines;
    }

    for (int i = 0; i < s_Count; ++i) {
        const auto& s_Slot = s_Slots[i];
        char s_Line[256];
        snprintf(
            s_Line, sizeof(s_Line),
            "slot %d: id %d%s%s%s character %08x-%04x hitman %p%s",
            i, s_Slot.m_PlayerId,
            s_Slot.m_Local ? " local" : " remote",
            s_Slot.m_Multiplayer ? " mp" : "",
            s_Slot.m_HasNetPlayer ? " netplayer" : "",
            s_Slot.m_Character.data1, s_Slot.m_Character.data2,
            s_Slot.m_Hitman, s_Slot.m_HasPosition ? "" : " (no position)"
        );
        std::string s_Text = s_Line;

        if (s_Slot.m_HasPosition) {
            snprintf(s_Line, sizeof(s_Line), " at %.1f %.1f %.1f", s_Slot.m_Position[0], s_Slot.m_Position[1], s_Slot.m_Position[2]);
            s_Text += s_Line;
        }

        if (s_Slot.m_HasFlags) {
            snprintf(s_Line, sizeof(s_Line), " flags %016llx%s", static_cast<unsigned long long>(s_Slot.m_Flags),
                     s_Slot.m_Flags & 0x10000000 ? "" : " (no 0x10000000)");
            s_Text += s_Line;
        }
        else if (s_Slot.m_Hitman) {
            s_Text += " flags ?";
        }

        s_Lines.push_back(std::move(s_Text));
    }

    return s_Lines;
}

void* Players::Hitman(int p_Slot) {
    __try {
        if (!Globals::PlayerRegistry || p_Slot < 0 || p_Slot >= 4) {
            return nullptr;
        }

        return Globals::PlayerRegistry->m_aPlayerData[p_Slot].m_Controller.m_HitmanEntity.QueryInterface<ZHitman5>();
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void* Players::Entity(int p_Slot) {
    __try {
        if (!Globals::PlayerRegistry || p_Slot < 0 || p_Slot >= 4) {
            return nullptr;
        }

        return Globals::PlayerRegistry->m_aPlayerData[p_Slot].m_Controller.m_HitmanEntity.GetEntity();
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void* Players::EntityRef(int p_Slot) {
    if (!Globals::PlayerRegistry || p_Slot < 0 || p_Slot >= 4) {
        return nullptr;
    }

    return *reinterpret_cast<void**>(&Globals::PlayerRegistry->m_aPlayerData[p_Slot].m_Controller.m_HitmanEntity);
}

void* Players::Spatial(int p_Slot) {
    if (!Globals::PlayerRegistry || p_Slot < 0 || p_Slot >= 4 || !Entity(p_Slot)) {
        return nullptr;
    }

    return Globals::PlayerRegistry->m_aPlayerData[p_Slot].m_Controller.m_HitmanEntity.QueryInterface<ZSpatialEntity>();
}

bool Players::Move(int p_Slot, float p_X, float p_Y, float p_Z) {
    if (!Globals::PlayerRegistry || p_Slot < 0 || p_Slot >= 4 || !Entity(p_Slot)) {
        return false;
    }

    auto& s_Hitman = Globals::PlayerRegistry->m_aPlayerData[p_Slot].m_Controller.m_HitmanEntity;
    const auto* s_Spatial = s_Hitman.QueryInterface<ZSpatialEntity>();
    if (!s_Spatial) {
        return false;
    }

    auto s_Transform = s_Spatial->GetObjectToWorldMatrix().ToMatrix43();
    s_Transform.Trans = { p_X, p_Y, p_Z };
    return s_Hitman.SetProperty("m_mTransform", s_Transform);
}

bool Players::CharacterIs(int p_Slot, uint32_t p_Data1) {
    __try {
        return Globals::PlayerRegistry && p_Slot >= 0 && p_Slot < 4 &&
               Globals::PlayerRegistry->m_aPlayerData[p_Slot].m_Controller.m_SelectedCharacterId.data1 == p_Data1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

namespace {
    bool WorldMatrix(int p_Slot, SMatrix& p_Out) {
        __try {
            const auto* s_Spatial = static_cast<ZSpatialEntity*>(Players::Spatial(p_Slot));
            if (!s_Spatial) {
                return false;
            }
            p_Out = s_Spatial->GetObjectToWorldMatrix();
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
}

float Players::Distance(int p_Slot, int p_Other) {
    SMatrix s_A, s_B;
    if (!WorldMatrix(p_Slot, s_A) || !WorldMatrix(p_Other, s_B)) {
        return -1.f;
    }
    const float s_X = s_A.Trans.x - s_B.Trans.x, s_Y = s_A.Trans.y - s_B.Trans.y, s_Z = s_A.Trans.z - s_B.Trans.z;
    return std::sqrt(s_X * s_X + s_Y * s_Y + s_Z * s_Z);
}

bool Players::PlaceBeside(int p_Slot, int p_Anchor, float p_Right) {
    SMatrix s_Anchor;
    if (!Globals::PlayerRegistry || p_Slot < 0 || p_Slot >= 4 || !Entity(p_Slot) || !WorldMatrix(p_Anchor, s_Anchor)) {
        return false;
    }
    // Right is the matrix's X axis.
    s_Anchor.Trans.x += s_Anchor.XAxis.x * p_Right;
    s_Anchor.Trans.y += s_Anchor.XAxis.y * p_Right;
    s_Anchor.Trans.z += s_Anchor.XAxis.z * p_Right;
    auto& s_Hitman = Globals::PlayerRegistry->m_aPlayerData[p_Slot].m_Controller.m_HitmanEntity;
    return s_Hitman.SetProperty("m_mTransform", s_Anchor.ToMatrix43());
}

namespace {
    // HITMAN3.exe 3.290.1: switches a Hitman's movement mode,
    // (ZHitman5*, index, ?, bool).
    constexpr uintptr_t c_ChangeMovementRva = 0x2F6E60;
    constexpr size_t c_CurrentMovementOffset = 0xAA0;
    constexpr size_t c_MovementsOffset = 0xAA8;
    constexpr int c_MaxMovements = 48;
}

std::vector<std::string> Players::Movements(int p_Slot) {
    std::vector<std::string> s_Lines;
    const auto s_Hitman = reinterpret_cast<uintptr_t>(Hitman(p_Slot));

    if (!s_Hitman) {
        s_Lines.emplace_back("no Hitman in that slot");
        return s_Lines;
    }

    uintptr_t s_Current = 0;
    Memory::Read(s_Hitman + c_CurrentMovementOffset, s_Current);

    for (int i = 0; i < c_MaxMovements; ++i) {
        uintptr_t s_Movement = 0;
        if (!Memory::Read(s_Hitman + c_MovementsOffset + i * sizeof(uintptr_t), s_Movement) || !s_Movement) {
            continue;
        }

        const auto s_Class = Memory::ClassName(s_Movement);
        if (s_Class.find("Movement") == std::string::npos) {
            continue;
        }

        s_Lines.push_back(std::to_string(i) + ": " + s_Class + (s_Movement == s_Current ? " (current)" : ""));
    }

    return s_Lines;
}

bool Players::ChangeMovement(int p_Slot, int p_Index) {
    void* s_Hitman = Hitman(p_Slot);
    if (!s_Hitman || p_Index < 0 || p_Index >= c_MaxMovements) {
        return false;
    }

    using ChangeMovement_t = void(__fastcall*)(void* p_Hitman, int p_Index, void* p_Request, bool p_Flag);
    const auto s_Change = reinterpret_cast<ChangeMovement_t>(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + c_ChangeMovementRva);
    s_Change(s_Hitman, p_Index, nullptr, false);
    return true;
}

int Players::LocalMultiplayerSlot() {
    if (!Globals::PlayerRegistry) {
        return -1;
    }

    for (int i = 0; i < 4; ++i) {
        const auto& s_Controller = Globals::PlayerRegistry->m_aPlayerData[i].m_Controller;
        if (s_Controller.m_bLocalPlayer && s_Controller.m_bConnectedToMultiplayer && Entity(i)) {
            return i;
        }
    }

    return -1;
}

int Players::SlotOfEntityRef(void* p_Entity) {
    if (!p_Entity) {
        return -1;
    }

    for (int i = 0; i < 4; ++i) {
        if (EntityRef(i) == p_Entity) {
            return i;
        }
    }

    return -1;
}

void* Players::NetPlayer(int p_Slot) {
    if (!Globals::PlayerRegistry || p_Slot < 0 || p_Slot >= 4) {
        return nullptr;
    }

    return Globals::PlayerRegistry->m_aPlayerData[p_Slot].m_Controller.m_pNetPlayer;
}

int Players::MovementIndex(int p_Slot, const char* p_Class, bool* p_Current) {
    const auto s_Hitman = reinterpret_cast<uintptr_t>(Hitman(p_Slot));
    if (!s_Hitman) {
        return -1;
    }

    uintptr_t s_Current = 0;
    Memory::Read(s_Hitman + c_CurrentMovementOffset, s_Current);
    const std::string s_Wanted = std::string(".?AV") + p_Class + "@@";

    for (int i = 0; i < c_MaxMovements; ++i) {
        uintptr_t s_Movement = 0;
        if (Memory::Read(s_Hitman + c_MovementsOffset + i * sizeof(uintptr_t), s_Movement) && s_Movement &&
            Memory::ClassName(s_Movement) == s_Wanted) {
            if (p_Current) {
                *p_Current = s_Movement == s_Current;
            }
            return i;
        }
    }

    return -1;
}

int Players::LevelState() {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uintptr_t s_State = 0;
    uint32_t s_Value = 0;
    return Memory::Read(s_Game + 0x30CBCE8, s_State) && s_State && Memory::Read(s_State, s_Value) ? static_cast<int>(s_Value) : -1;
}

bool Players::LevelRunning() {
    const int s_Value = LevelState();
    return s_Value > 2 && s_Value != 5;
}

namespace {
    std::atomic<unsigned> g_LevelGeneration { 0 };
}

unsigned Players::LevelGeneration() {
    return g_LevelGeneration;
}

void Players::NewLevelGeneration() {
    ++g_LevelGeneration;
}

int Players::RemotePlayers() {
    int s_Count = 0;
    __try {
        if (!Globals::PlayerRegistry) {
            return 0;
        }
        for (int i = 0; i < 4; ++i) {
            const auto& s_Controller = Globals::PlayerRegistry->m_aPlayerData[i].m_Controller;
            if (!s_Controller.m_bLocalPlayer && s_Controller.m_pNetPlayer) {
                ++s_Count;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return s_Count;
}
