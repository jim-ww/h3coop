#include "Items.h"

#include "Logging.h"
#include "Memory.h"

#include <MinHook.h>
#include <Windows.h>

#include <cstdint>
#include <map>
#include <mutex>
#include <tuple>
#include <vector>

namespace {
    // HITMAN3.exe 3.290.1: ZCharacterSubcontrollerInventory::CreateItem
    // (this, const ZRepositoryID&, const ZString& onlineInstanceId,
    // const TArray<ZRepositoryID>& modifiers, ECreateItemType) takes the new
    // item's root entity id from ZEntityManager::GenerateDynamicObjectID
    // (this, ZEntityRef& character, EDynamicEntityType, uint8 flags):
    // character id bits | flags << 16 | type | (count % 0xFFF) << 4, with one
    // count per character. Replicas hash the entity path, so an item pairs up
    // with the other machines' copy only if its id matches. The owner of a
    // Hitman creates items the others never do (a second loadout weapon), so
    // the counts drift apart and nothing created later syncs. Items get a
    // count from their repository id instead: 8 bits of its hash and 4 bits
    // for repeats of the same item on that character.
    constexpr uintptr_t c_CreateItemRva = 0x74DAF0;
    constexpr uintptr_t c_GenerateIdRva = 0xF1B1C0;
    constexpr uint64_t c_CountMask = 0xFFF0;

    // HITMAN3.exe 3.290.1: a character's inventory replica only carries what
    // is in its hand. Reading a change (vf29) takes the old item out of the
    // hand (0x1408C7E60, (hand controller, {ZEntityRef, item}*)). A copy of
    // another player's Hitman drops the item itself, driven by that player's
    // replicated input (0x1408C31F0, (controller*, TArray<{ZEntityRef,
    // item}>*)), and the removal would then take away the dropped item. The
    // removal waits a moment and is skipped when the item was dropped shortly
    // before or meanwhile.
    constexpr uintptr_t c_InventoryReadRva = 0x748830;
    constexpr uintptr_t c_DropRva = 0x8C31F0;
    constexpr uintptr_t c_RemoveFromHandRva = 0x8C7E60;
    constexpr ULONGLONG c_RemoveDelayMs = 1500;
    constexpr ULONGLONG c_DropMemoryMs = 15000; // the hand update can come seconds after the drop

    using Read_t = void(__fastcall*)(void* p_Inventory, void* p_Stream);
    using Drop_t = void(__fastcall*)(void* p_Controller, uintptr_t* p_Items);
    using Remove_t = void(__fastcall*)(void* p_Controller, uintptr_t* p_Item);
    Read_t g_InventoryRead = nullptr;
    Drop_t g_Drop = nullptr;
    Remove_t g_RemoveFromHand = nullptr;

    thread_local bool t_ReadingInventory = false;
    std::mutex g_Mutex;

    struct Removal {
        void* m_Controller;
        uintptr_t m_Item[2];
        ULONGLONG m_At;
    };

    std::vector<Removal> g_Removals;
    std::map<uintptr_t, ULONGLONG> g_Dropped; // item entity, when dropped

    void __fastcall OnInventoryRead(void* p_Inventory, void* p_Stream) {
        t_ReadingInventory = true;
        g_InventoryRead(p_Inventory, p_Stream);
        t_ReadingInventory = false;
    }

    void __fastcall OnDrop(void* p_Controller, uintptr_t* p_Items) {
        // TArray: begin, end, and inline storage when bit 62 of the third word
        // is set (count in its low byte).
        uintptr_t s_Begin = p_Items[0], s_End = p_Items[1];
        if (p_Items[2] >> 62 & 1) {
            s_Begin = reinterpret_cast<uintptr_t>(p_Items);
            s_End = s_Begin + (p_Items[2] & 0xFF) * 16;
        }

        {
            std::lock_guard s_Lock(g_Mutex);
            for (uintptr_t s_Entry = s_Begin; s_Entry < s_End && s_End - s_Begin <= 16 * 16; s_Entry += 16) {
                uintptr_t s_Entity = 0;
                if (Memory::Read(s_Entry, s_Entity) && s_Entity) {
                    g_Dropped[s_Entity] = GetTickCount64();
                }
            }
        }

        g_Drop(p_Controller, p_Items);
    }

    void __fastcall OnRemoveFromHand(void* p_Controller, uintptr_t* p_Item) {
        if (!t_ReadingInventory) {
            g_RemoveFromHand(p_Controller, p_Item);
            return;
        }

        std::lock_guard s_Lock(g_Mutex);
        g_Removals.push_back({ p_Controller, { p_Item[0], p_Item[1] }, GetTickCount64() });
    }

    using CreateItem_t = void*(__fastcall*)(void* p_Inventory, const uint8_t* p_RepositoryId, void* p_InstanceId, void* p_Modifiers, uintptr_t p_Type);
    using GenerateId_t = uint64_t(__fastcall*)(void* p_Manager, void* p_Character, uintptr_t p_Type, uintptr_t p_Flags);
    CreateItem_t g_CreateItem = nullptr;
    GenerateId_t g_GenerateId = nullptr;

    // The repository id of the item being created on this thread.
    thread_local const uint8_t* t_RepositoryId = nullptr;

    // Repeats per character (its id without the count) and item hash.
    std::map<std::pair<uint64_t, uint8_t>, int> g_Repeats;

    uint8_t Hash(const uint8_t* p_Bytes) {
        uint32_t s_Hash = 0x811C9DC5;
        for (int i = 0; i < 16; ++i) {
            s_Hash = (s_Hash ^ p_Bytes[i]) * 0x1000193;
        }
        return static_cast<uint8_t>(s_Hash ^ s_Hash >> 8 ^ s_Hash >> 16 ^ s_Hash >> 24);
    }

    void* __fastcall OnCreateItem(void* p_Inventory, const uint8_t* p_RepositoryId, void* p_InstanceId, void* p_Modifiers, uintptr_t p_Type) {
        t_RepositoryId = p_RepositoryId;
        void* s_Result = g_CreateItem(p_Inventory, p_RepositoryId, p_InstanceId, p_Modifiers, p_Type);
        t_RepositoryId = nullptr;
        return s_Result;
    }

    uint64_t __fastcall OnGenerateId(void* p_Manager, void* p_Character, uintptr_t p_Type, uintptr_t p_Flags) {
        const uint64_t s_Id = g_GenerateId(p_Manager, p_Character, p_Type, p_Flags);
        const uint8_t* s_RepositoryId = t_RepositoryId;
        t_RepositoryId = nullptr; // only the item's own id

        if (!s_RepositoryId) {
            return s_Id;
        }

        const uint64_t s_Base = s_Id & ~c_CountMask;
        const uint8_t s_Hash = Hash(s_RepositoryId);
        std::lock_guard s_Lock(g_Mutex);

        // The game's count restarts with a new scene; so do the repeats.
        if ((s_Id & c_CountMask) == 0) {
            std::erase_if(g_Repeats, [&](const auto& p_Entry) { return p_Entry.first.first == s_Base; });
        }

        const int s_Repeat = g_Repeats[{ s_Base, s_Hash }]++;
        if (s_Repeat > 0xF) {
            Logger::Warn("[CoopProbe] more than 16 items of one kind on a character; their ids may not match");
        }

        return s_Base | static_cast<uint64_t>(s_Hash) << 8 | static_cast<uint64_t>(s_Repeat & 0xF) << 4;
    }
}

void Items::Update() {
    const ULONGLONG s_Now = GetTickCount64();
    std::vector<Removal> s_Due;

    {
        std::lock_guard s_Lock(g_Mutex);
        std::erase_if(g_Removals, [&](const Removal& p_Removal) {
            const auto s_Dropped = g_Dropped.find(p_Removal.m_Item[0]);
            if (s_Dropped != g_Dropped.end()) {
                return true;
            }

            if (s_Now - p_Removal.m_At < c_RemoveDelayMs) {
                return false;
            }

            s_Due.push_back(p_Removal);
            return true;
        });

        std::erase_if(g_Dropped, [&](const auto& p_Entry) { return s_Now - p_Entry.second > c_DropMemoryMs; });
    }

    for (auto& s_Removal : s_Due) {
        uintptr_t s_Result;
        if (!Memory::Call(reinterpret_cast<uintptr_t>(g_RemoveFromHand),
                          { reinterpret_cast<uintptr_t>(s_Removal.m_Controller), reinterpret_cast<uintptr_t>(s_Removal.m_Item), 0, 0 }, s_Result)) {
            Logger::Warn("[CoopProbe] a held-back removal from a hand faulted");
        }
    }
}

void Items::Install() {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));

    for (const auto [s_Rva, s_Detour, s_Original] : {
             std::tuple { c_CreateItemRva, reinterpret_cast<void*>(&OnCreateItem), reinterpret_cast<void**>(&g_CreateItem) },
             std::tuple { c_GenerateIdRva, reinterpret_cast<void*>(&OnGenerateId), reinterpret_cast<void**>(&g_GenerateId) },
             std::tuple { c_InventoryReadRva, reinterpret_cast<void*>(&OnInventoryRead), reinterpret_cast<void**>(&g_InventoryRead) },
             std::tuple { c_DropRva, reinterpret_cast<void*>(&OnDrop), reinterpret_cast<void**>(&g_Drop) },
             std::tuple { c_RemoveFromHandRva, reinterpret_cast<void*>(&OnRemoveFromHand), reinterpret_cast<void**>(&g_RemoveFromHand) },
         }) {
        const auto s_Target = reinterpret_cast<void*>(s_Game + s_Rva);
        if (MH_CreateHook(s_Target, s_Detour, s_Original) != MH_OK || MH_EnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook item function {:#x}", s_Rva);
        }
    }
}
