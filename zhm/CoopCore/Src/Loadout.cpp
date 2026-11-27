#include "Loadout.h"

#include "Log.h"
#include "Logging.h"
#include "Memory.h"

#include <Glacier/ZModule.h>
#include <Glacier/ZScene.h>
#include <Globals.h>

#include <MinHook.h>
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

namespace {
    // HITMAN3.exe 3.290.1: every item a character, a stash point or a spawner
    // gets is requested from the world inventory (0x140DE8430: world
    // inventory, const ZRepositoryID*, and eight more); a request answered with the invalid ticket (*0x1430CE4D4) creates
    // nothing, which every caller handles (CreateItem returns null).
    //
    // The co-op contract keeps the sniper maps' character setup, so both
    // players were handed the sniper co-op rifles (and the inventory replica
    // made one again as a stand-in). Outside the sniper maps' scenes those
    // rifles are refused.
    constexpr uintptr_t c_RequestItemRva = 0xDE8430;
    constexpr uintptr_t c_InvalidTicketRva = 0x30CE4D4;

    // Repository ids of FIREARMS_SC_* (Peacock's unlockables), as GUID text.
    constexpr const char* c_SniperRifles[] = {
        "5f5e10e1-4c38-4fd0-ac16-8f42526ab232", // FIREARMS_SC_HERO_SNIPER_HM
        "646ae32f-5978-4fb9-8c9f-93d612c76e23", // FIREARMS_SC_HERO_SNIPER_STONE
        "fa63018a-59c8-4468-9bc7-bcfae65c5d7e", // FIREARMS_SC_HERO_SNIPER_KNIGHT
        "2f209936-1427-43b6-9812-d6f60b24336f", // FIREARMS_SC_FALCON_HM
        "b0111e5e-f7ba-47c2-b16e-6b9bde14a0ca", // FIREARMS_SC_FALCON_STONE
        "d8da0a25-925b-4e5d-a5c2-6fe5154434c7", // FIREARMS_SC_FALCON_KNIGHT
        "c8b2d7ab-c952-4ad3-99fe-4627047318b9", // FIREARMS_SC_SEAGULL_HM
        "edcd3a40-cab7-41c5-af1b-461625594298", // FIREARMS_SC_SEAGULL_STONE
        "58cef3b5-9b24-45c1-bf86-60f9958ae013", // FIREARMS_SC_SEAGULL_KNIGHT
    };

    // The sniper maps' scenes carry their code names (Missions/Hawk is
    // confirmed; the other two by their bricks' and locations' names).
    constexpr const char* c_SniperScenes[] = { "hawk", "falcon", "seagull", "salty", "caged" };

    // Ten arguments; only the first two are read here, the rest are passed
    // on as they came.
    using RequestItem_t = uint32_t(__fastcall*)(void* p_Inventory, const uint8_t* p_RepositoryId, void* p_3, void* p_4, void* p_5, void* p_6,
                                                void* p_7, void* p_8, void* p_9, uint64_t p_10);
    RequestItem_t g_RequestItem = nullptr;

    // ZRepositoryID is a ZGuid: u32, u16, u16, 8 bytes.
    std::string GuidText(const uint8_t* p_Guid) {
        uint32_t s_A;
        uint16_t s_B, s_C;
        memcpy(&s_A, p_Guid, 4);
        memcpy(&s_B, p_Guid + 4, 2);
        memcpy(&s_C, p_Guid + 6, 2);
        char s_Text[40];
        snprintf(s_Text, sizeof(s_Text), "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", s_A, s_B, s_C, p_Guid[8], p_Guid[9], p_Guid[10],
                 p_Guid[11], p_Guid[12], p_Guid[13], p_Guid[14], p_Guid[15]);
        return s_Text;
    }

    std::string SceneName() {
        __try {
            if (!Globals::Hitman5Module || !Globals::Hitman5Module->m_pEntitySceneContext) {
                return {};
            }
            const ZString& s_Scene = Globals::Hitman5Module->m_pEntitySceneContext->m_SceneInitParameters.m_SceneResource;
            return std::string(s_Scene.c_str(), s_Scene.size());
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return {};
        }
    }

    bool IsSniperScene() {
        std::string s_Scene = SceneName();
        std::transform(s_Scene.begin(), s_Scene.end(), s_Scene.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return std::any_of(std::begin(c_SniperScenes), std::end(c_SniperScenes),
                           [&](const char* p_Name) { return s_Scene.find(p_Name) != std::string::npos; });
    }

    uint32_t __fastcall OnRequestItem(void* p_Inventory, const uint8_t* p_RepositoryId, void* p_3, void* p_4, void* p_5, void* p_6, void* p_7,
                                      void* p_8, void* p_9, uint64_t p_10) {
        if (p_RepositoryId) {
            const std::string s_Id = GuidText(p_RepositoryId);
            if (std::any_of(std::begin(c_SniperRifles), std::end(c_SniperRifles), [&](const char* p_Rifle) { return s_Id == p_Rifle; }) &&
                !IsSniperScene()) {
                uint32_t s_Invalid = 0;
                Memory::Read(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + c_InvalidTicketRva, s_Invalid);
                Log("[CoopProbe] refused sniper rifle {} outside the sniper maps", s_Id);
                return s_Invalid;
            }
        }
        return g_RequestItem(p_Inventory, p_RepositoryId, p_3, p_4, p_5, p_6, p_7, p_8, p_9, p_10);
    }
}

void Loadout::Install() {
    const auto s_Target = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + c_RequestItemRva);
    if (MH_CreateHook(s_Target, reinterpret_cast<void*>(&OnRequestItem), reinterpret_cast<void**>(&g_RequestItem)) != MH_OK ||
        MH_QueueEnableHook(s_Target) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the world inventory's item request");
    }
}
