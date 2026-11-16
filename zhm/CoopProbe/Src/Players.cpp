#include "Players.h"

#include <Glacier/ZPlayerRegistry.h>
#include <Glacier/ZSpatialEntity.h>
#include <Globals.h>

#include <Windows.h>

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
    };

    constexpr int c_MaxSlots = 8;

    // Reads the registry without C++ objects, so faults can be caught.
    int ReadSlots(Slot* p_Slots) {
        int s_Count = 0;

        __try {
            auto* s_Registry = Globals::PlayerRegistry;
            if (!s_Registry) {
                return 0;
            }

            for (auto& s_Data : s_Registry->m_PlayerData) {
                if (s_Count == c_MaxSlots) {
                    break;
                }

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

        s_Lines.push_back(std::move(s_Text));
    }

    return s_Lines;
}
