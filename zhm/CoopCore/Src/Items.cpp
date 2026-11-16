#include "Items.h"

#include "Logging.h"
#include "Memory.h"
#include "Net.h"
#include "Players.h"
#include "Watch.h"

#include <MinHook.h>
#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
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
    // hand (0x1408C7E60, (hand controller, {ZEntityRef, item}*)), which hides
    // it: it cannot tell a drop from putting the item away. Dropping is
    // 0x1408C31F0 ({inventory, ?, hand list*}*, TArray<{ZEntityRef, item}>*),
    // started by the character's animation; copies of other players' Hitmen
    // run it only sometimes.
    //
    // So the machine whose player drops an item says so (message
    // c_DropMessage: the player's slot and the item's path hash), and the
    // others drop it from their copy when its hand empties, instead of
    // removing it. A removal nobody announced a drop for runs after a moment
    // (the item was put away).
    constexpr uintptr_t c_InventoryReadRva = 0x748830;
    constexpr uintptr_t c_DropRva = 0x8C31F0;
    constexpr uintptr_t c_RemoveFromHandRva = 0x8C7E60;
    constexpr ULONGLONG c_RemoveDelayMs = 1500;
    constexpr ULONGLONG c_DropMemoryMs = 15000; // the hand update can come seconds after the drop
    constexpr uint8_t c_DropMessage = 1;

    // HITMAN3.exe 3.290.1: an entity's path (0x140F1E1B0, (ZEntityManager*,
    // out, ZEntityRef*): root id, up to ten ids, count at +0x58), the same
    // on every machine for paired items; QueryInterface (0x140F12DD0,
    // (entity, type)); a Hitman's inventory: QueryInterface of
    // [[ZHitman5+0xF28]+0xB8] for ZCharacterSubcontrollerInventory.
    constexpr uintptr_t c_EntityPathRva = 0xF1E1B0;
    constexpr uintptr_t c_EntityManagerRva = 0x318B3A0;
    constexpr uintptr_t c_QueryInterfaceRva = 0xF12DD0;
    constexpr uintptr_t c_InventoryTypeRva = 0x46310D0;

    using Read_t = void(__fastcall*)(void* p_Inventory, void* p_Stream);
    using Drop_t = void(__fastcall*)(uintptr_t* p_Hand, uintptr_t* p_Items);
    using Remove_t = void(__fastcall*)(void* p_Controller, uintptr_t* p_Item);
    Read_t g_InventoryRead = nullptr;
    Drop_t g_Drop = nullptr;
    Remove_t g_RemoveFromHand = nullptr;

    thread_local bool t_ReadingInventory = false;
    thread_local bool t_Replaying = false;
    std::mutex g_Mutex;

    struct Removal {
        void* m_Controller;
        uintptr_t m_Item[2];
        uint64_t m_Key;
        ULONGLONG m_At;
    };

    struct DropNotice {
        int m_Slot;
        uint64_t m_Key;
        ULONGLONG m_At;
    };

#pragma pack(push, 1)
    struct DropMessage {
        uint8_t m_Slot;
        uint64_t m_Key;
    };
#pragma pack(pop)

    std::vector<Removal> g_Removals;
    std::vector<DropNotice> g_Notices;
    std::map<uintptr_t, ULONGLONG> g_Dropped; // item entity, when dropped

    uintptr_t Game() {
        return reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    }

    // The same number on every machine for the same item.
    uint64_t ItemKey(uintptr_t p_Entity) {
        uintptr_t s_Ref = p_Entity, s_Result;
        uint64_t s_Path[12] = {};

        if (!p_Entity || !Memory::Call(Game() + c_EntityPathRva,
                                       { Game() + c_EntityManagerRva, reinterpret_cast<uintptr_t>(s_Path), reinterpret_cast<uintptr_t>(&s_Ref), 0 },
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

    uintptr_t Inventory(int p_Slot) {
        const auto s_Hitman = reinterpret_cast<uintptr_t>(Players::Hitman(p_Slot));
        uintptr_t s_Subcontrollers = 0, s_Entity = 0, s_Inventory = 0;

        if (!s_Hitman || !Memory::Read(s_Hitman + 0xF28, s_Subcontrollers) || !s_Subcontrollers ||
            !Memory::Read(s_Subcontrollers + 0xB8, s_Entity) || !s_Entity ||
            !Memory::Call(Game() + c_QueryInterfaceRva, { s_Entity, Game() + c_InventoryTypeRva, 0, 0 }, s_Inventory)) {
            return 0;
        }

        return s_Inventory;
    }

    int SlotOfInventory(uintptr_t p_Inventory) {
        for (int i = 0; i < 4; ++i) {
            if (p_Inventory && Inventory(i) == p_Inventory) {
                return i;
            }
        }
        return -1;
    }

    void __fastcall OnInventoryRead(void* p_Inventory, void* p_Stream) {
        t_ReadingInventory = true;
        g_InventoryRead(p_Inventory, p_Stream);
        t_ReadingInventory = false;
    }

    void __fastcall OnDrop(uintptr_t* p_Hand, uintptr_t* p_Items) {
        // TArray: begin, end, and inline storage when bit 62 of the third word
        // is set (count in its low byte).
        uintptr_t s_Begin = p_Items[0], s_End = p_Items[1];
        if (p_Items[2] >> 62 & 1) {
            s_Begin = reinterpret_cast<uintptr_t>(p_Items);
            s_End = s_Begin + (p_Items[2] & 0xFF) * 16;
        }

        const int s_Slot = t_Replaying ? -1 : SlotOfInventory(p_Hand ? p_Hand[0] : 0);
        const bool s_Announce = s_Slot >= 0 && s_Slot == Players::LocalMultiplayerSlot();

        for (uintptr_t s_Entry = s_Begin; s_Entry < s_End && s_End - s_Begin <= 16 * 16; s_Entry += 16) {
            uintptr_t s_Entity = 0, s_Item = 0;
            if (!Memory::Read(s_Entry, s_Entity) || !s_Entity) {
                continue;
            }
            Memory::Read(s_Entry + 8, s_Item);

            {
                // Hand removals pass the item differently; remember both.
                std::lock_guard s_Lock(g_Mutex);
                g_Dropped[s_Entity] = GetTickCount64();
                if (s_Item) {
                    g_Dropped[s_Item] = GetTickCount64();
                }
            }
            Logger::Info("[CoopProbe] items: {} drop of {:#x} key {:#x} (slot {})", t_Replaying ? "replayed" : "own", s_Entity, ItemKey(s_Entity), s_Slot);
            if (Items::g_WatchNextDrop && s_Slot >= 0 && s_Slot != Players::LocalMultiplayerSlot()) {
                Items::g_WatchNextDrop = false;
                Logger::Info("[CoopProbe] items: {}", Watch::Start(s_Entity - 8 + 0x388, 8));
            }
            Logger::Info("[CoopProbe] items: {} drop of {:#x} key {:#x} (slot {})", t_Replaying ? "replayed" : "own", s_Entity, ItemKey(s_Entity), s_Slot);
            if (Items::g_WatchNextDrop && s_Slot >= 0 && s_Slot != Players::LocalMultiplayerSlot()) {
                Items::g_WatchNextDrop = false;
                Logger::Info("[CoopProbe] items: {}", Watch::Start(s_Entity - 8 + 0x388, 8));
            }

            if (s_Announce) {
                const DropMessage s_Message { static_cast<uint8_t>(s_Slot), ItemKey(s_Entity) };
                Net::Send(c_DropMessage, &s_Message, sizeof(s_Message));
            }
        }

        g_Drop(p_Hand, p_Items);
    }

    void OnDropMessage(const uint8_t* p_Payload, size_t p_Size) {
        if (p_Size < sizeof(DropMessage)) {
            return;
        }

        DropMessage s_Message;
        memcpy(&s_Message, p_Payload, sizeof(s_Message));
        Logger::Info("[CoopProbe] items: slot {} dropped {:#x}", s_Message.m_Slot, s_Message.m_Key);
        std::lock_guard s_Lock(g_Mutex);
        g_Notices.push_back({ s_Message.m_Slot, s_Message.m_Key, GetTickCount64() });
    }

    void __fastcall OnRemoveFromHand(void* p_Controller, uintptr_t* p_Item) {
        if (!t_ReadingInventory) {
            void* s_Frames[8];
            const int s_Count = RtlCaptureStackBackTrace(0, 8, s_Frames, nullptr);
            std::string s_Stack;
            for (int i = 0; i < s_Count; ++i) {
                char s_Text[24];
                snprintf(s_Text, sizeof(s_Text), " %#llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(s_Frames[i]) - Game()));
                s_Stack += s_Text;
            }
            Logger::Info("[CoopProbe] items: other removal of {:#x} key {:#x}:{}", p_Item[0], ItemKey(p_Item[0]), s_Stack);
            g_RemoveFromHand(p_Controller, p_Item);
            return;
        }

        const uint64_t s_Key = ItemKey(p_Item[0]);
        Logger::Info("[CoopProbe] items: holding back removal of {:#x} / {:#x} key {:#x}", p_Item[0], p_Item[1], s_Key);
        std::lock_guard s_Lock(g_Mutex);
        g_Removals.push_back({ p_Controller, { p_Item[0], p_Item[1] }, s_Key, GetTickCount64() });
    }

    // Drops an item from a player's Hitman as its own drop would.
    void ReplayDrop(int p_Slot, const uintptr_t (&p_Item)[2]) {
        const uintptr_t s_Inventory = Inventory(p_Slot);
        if (!s_Inventory) {
            return;
        }

        uintptr_t s_Element[2] = { p_Item[0], p_Item[1] };
        uintptr_t s_HandElement[2] = { p_Item[0], p_Item[1] };
        uintptr_t s_Items[3] = { reinterpret_cast<uintptr_t>(s_Element), reinterpret_cast<uintptr_t>(s_Element + 2),
                                 reinterpret_cast<uintptr_t>(s_Element + 2) };
        uintptr_t s_HandList[3] = { reinterpret_cast<uintptr_t>(s_HandElement), reinterpret_cast<uintptr_t>(s_HandElement + 2),
                                    reinterpret_cast<uintptr_t>(s_HandElement + 2) };
        uintptr_t s_Hand[3] = { s_Inventory, 0, reinterpret_cast<uintptr_t>(s_HandList) };
        uintptr_t s_Result;

        Logger::Info("[CoopProbe] items: dropping {:#x} from slot {}", p_Item[0], p_Slot);
        t_Replaying = true;
        const bool s_Ok = Memory::Call(reinterpret_cast<uintptr_t>(&OnDrop),
                                       { reinterpret_cast<uintptr_t>(s_Hand), reinterpret_cast<uintptr_t>(s_Items), 0, 0 }, s_Result);
        t_Replaying = false;

        if (!s_Ok) {
            Logger::Warn("[CoopProbe] dropping the other player's item faulted");
        }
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
    std::vector<std::pair<int, Removal>> s_Drops;

    {
        std::lock_guard s_Lock(g_Mutex);
        std::erase_if(g_Removals, [&](const Removal& p_Removal) {
            // Its copy dropped it already, driven by the animation.
            if (g_Dropped.contains(p_Removal.m_Item[0]) || g_Dropped.contains(p_Removal.m_Item[1])) {
                Logger::Info("[CoopProbe] items: skipped removal of dropped {:#x}", p_Removal.m_Item[0]);
                return true;
            }

            const auto s_Notice = std::find_if(g_Notices.begin(), g_Notices.end(), [&](const DropNotice& p_Notice) {
                return p_Notice.m_Key == p_Removal.m_Key;
            });
            if (s_Notice != g_Notices.end()) {
                s_Drops.emplace_back(s_Notice->m_Slot, p_Removal);
                g_Notices.erase(s_Notice);
                return true;
            }

            if (s_Now - p_Removal.m_At < c_RemoveDelayMs) {
                return false;
            }

            Logger::Info("[CoopProbe] items: removing {:#x} from hand", p_Removal.m_Item[0]);
            s_Due.push_back(p_Removal);
            return true;
        });

        std::erase_if(g_Notices, [&](const DropNotice& p_Notice) {
            if (s_Now - p_Notice.m_At <= c_DropMemoryMs) {
                return false;
            }
            Logger::Info("[CoopProbe] items: nothing to drop for {:#x}", p_Notice.m_Key);
            return true;
        });
        std::erase_if(g_Dropped, [&](const auto& p_Entry) { return s_Now - p_Entry.second > c_DropMemoryMs; });
    }

    for (const auto& [s_Slot, s_Removal] : s_Drops) {
        ReplayDrop(s_Slot, s_Removal.m_Item);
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
    Net::Listen(c_DropMessage, &OnDropMessage);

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
