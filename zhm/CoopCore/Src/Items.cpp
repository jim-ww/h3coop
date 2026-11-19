#include "Items.h"

#include "Log.h"
#include "Logging.h"
#include "Memory.h"
#include "Net.h"
#include "Players.h"
#include "Watch.h"

#include <Functions.h>
#include <Globals.h>
#include <Glacier/ZEntity.h>
#include <Glacier/ZSpatialEntity.h>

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
    thread_local int t_ReplaySlot = -1;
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

    // HITMAN3.exe 3.290.1: ZItemReplicator's per-tick methods, run for every
    // item: writing on the host (vf16), interpolating on clients (vf11). Its
    // item is at +0x88; an item's entity ref is its +0x8 and its IItem +0x20.
    constexpr uintptr_t c_ItemWriteRva = 0x32CD00;
    constexpr uintptr_t c_ItemTickRva = 0x32D260;
    constexpr ULONGLONG c_NoticeWaitMs = 1000;
    constexpr ULONGLONG c_ItemsRefreshMs = 3000;

    using ReplicaUpdate_t = void(__fastcall*)(uintptr_t p_Replica, uintptr_t p_A);
    ReplicaUpdate_t g_ItemWrite = nullptr;
    ReplicaUpdate_t g_ItemTick = nullptr;

    // Items seen lately (refreshed so destroyed ones drop out).
    std::vector<uintptr_t> g_Items, g_ItemsNext;
    ULONGLONG g_ItemsAt = 0;

    void SeeItem(uintptr_t p_Replica) {
        uintptr_t s_Item = 0;
        if (!Memory::Read(p_Replica + 0x88, s_Item) || !s_Item) {
            return;
        }

        std::lock_guard s_Lock(g_Mutex);
        g_ItemsNext.push_back(s_Item);
    }

    void __fastcall OnItemWrite(uintptr_t p_Replica, uintptr_t p_A) {
        SeeItem(p_Replica);
        g_ItemWrite(p_Replica, p_A);
    }

    void __fastcall OnItemTick(uintptr_t p_Replica, uintptr_t p_A) {
        SeeItem(p_Replica);
        g_ItemTick(p_Replica, p_A);
    }

    // An item someone picks up from the floor is destroyed and a new one
    // created in their inventory, by the host (it performs pickups). Clients
    // keep their copy of the floor item; the host announces each destroyed
    // item (c_DestroyMessage: its key and where IItemBase sits in it) and
    // clients destroy their copy, if they have it lying in the world.
    constexpr uint8_t c_DestroyMessage = 2;

#pragma pack(push, 1)
    struct DestroyMessage {
        uint64_t m_Key;
        uint32_t m_InterfaceOffset;
    };
#pragma pack(pop)

    using Destroy_t = void(__fastcall*)(void* p_WorldInventory, uintptr_t* p_Item);
    Destroy_t g_Destroy = nullptr;
    thread_local bool t_Destroying = false;

    std::vector<DestroyMessage> g_Destroys;
    std::map<uintptr_t, uint64_t> g_InWorld; // dropped item entity, its key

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
        Log("[CoopProbe] items: inventory update for slot {}", SlotOfInventory(reinterpret_cast<uintptr_t>(p_Inventory)));
        t_ReadingInventory = true;
        g_InventoryRead(p_Inventory, p_Stream);
        t_ReadingInventory = false;
    }

    // Only the host's drop detaches the item from the Hitman (the others
    // leave it to the item replica, which cannot for Hitmen; see OnItemRead):
    // detach what is still attached.
    constexpr uintptr_t c_ItemRefTypeRva = 0x46283E8;
    using Detach_t = void*(__fastcall*)(uintptr_t p_Handler, uintptr_t* p_Item);
    Detach_t g_Detach = nullptr;

    void DetachDropped(int p_Slot, const std::vector<uintptr_t>& p_Entities) {
        uintptr_t s_Handler = 0, s_Result;
        if (p_Slot < 0 || !Inventory(p_Slot) || !Memory::Read(Inventory(p_Slot) + 0x50, s_Handler) || !s_Handler) {
            return;
        }

        for (const uintptr_t s_Entity : p_Entities) {
            uintptr_t s_Interface = 0;
            uint8_t s_Flags = 0;
            if (!Memory::Read(s_Entity - 8 + 0x38C, s_Flags) || !(s_Flags & 1) ||
                !Memory::Call(Game() + c_QueryInterfaceRva, { s_Entity, Game() + c_ItemRefTypeRva, 0, 0 }, s_Interface)) {
                continue;
            }

            uintptr_t s_Ref[2] = { s_Entity, s_Interface };
            Log("[CoopProbe] items: detaching dropped {:#x} from slot {}", s_Entity, p_Slot);
            Memory::Call(reinterpret_cast<uintptr_t>(g_Detach), { s_Handler, reinterpret_cast<uintptr_t>(s_Ref), 0, 0 }, s_Result);
        }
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
        std::vector<uintptr_t> s_Entities;

        for (uintptr_t s_Entry = s_Begin; s_Entry < s_End && s_End - s_Begin <= 16 * 16; s_Entry += 16) {
            uintptr_t s_Entity = 0, s_Item = 0;
            if (!Memory::Read(s_Entry, s_Entity) || !s_Entity) {
                continue;
            }
            Memory::Read(s_Entry + 8, s_Item);
            s_Entities.push_back(s_Entity);

            {
                // Hand removals pass the item differently; remember both.
                std::lock_guard s_Lock(g_Mutex);
                g_Dropped[s_Entity] = GetTickCount64();
                if (s_Item) {
                    g_Dropped[s_Item] = GetTickCount64();
                }
            }
            const uint64_t s_DroppedKey = ItemKey(s_Entity);
            {
                std::lock_guard s_Lock(g_Mutex);
                g_InWorld[s_Entity] = s_DroppedKey;
            }
            void* s_Frames[12];
            const int s_Count = RtlCaptureStackBackTrace(1, 12, s_Frames, nullptr);
            std::string s_Stack;
            for (int i = 0; i < s_Count; ++i) {
                char s_Text[24];
                snprintf(s_Text, sizeof(s_Text), " %#llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(s_Frames[i]) - Game()));
                s_Stack += s_Text;
            }
            Log("[CoopProbe] items: {} drop of {:#x} key {:#x} (slot {}):{}", t_Replaying ? "replayed" : "own", s_Entity, s_DroppedKey, s_Slot, s_Stack);
            if (Items::g_WatchNextDrop && s_Slot >= 0 && s_Slot != Players::LocalMultiplayerSlot()) {
                Items::g_WatchNextDrop = false;
                Log("[CoopProbe] items: {}", Watch::Start(s_Entity - 8 + 0x388, 8));
            }

            if (s_Announce) {
                const DropMessage s_Message { static_cast<uint8_t>(s_Slot), ItemKey(s_Entity) };
                Net::Send(c_DropMessage, &s_Message, sizeof(s_Message));
            }
        }

        g_Drop(p_Hand, p_Items);
        if (Players::LocalMultiplayerSlot() != 0) {
            DetachDropped(t_Replaying ? t_ReplaySlot : s_Slot, s_Entities);
        }
    }

    void OnDropMessage(const uint8_t* p_Payload, size_t p_Size) {
        if (p_Size < sizeof(DropMessage)) {
            return;
        }

        DropMessage s_Message;
        memcpy(&s_Message, p_Payload, sizeof(s_Message));
        Log("[CoopProbe] items: slot {} dropped {:#x}", s_Message.m_Slot, s_Message.m_Key);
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
            Log("[CoopProbe] items: other removal of {:#x} key {:#x}:{}", p_Item[0], ItemKey(p_Item[0]), s_Stack);
            g_RemoveFromHand(p_Controller, p_Item);
            return;
        }

        const uint64_t s_Key = ItemKey(p_Item[0]);
        Log("[CoopProbe] items: holding back removal of {:#x} / {:#x} key {:#x}", p_Item[0], p_Item[1], s_Key);
        std::lock_guard s_Lock(g_Mutex);
        g_Removals.push_back({ p_Controller, { p_Item[0], p_Item[1] }, s_Key, GetTickCount64() });
    }

    // A client's item replica puts a synced item into its holder's inventory
    // (0x140E1D050, (holder's attachment handler, {ZEntityRef, IItem}*,
    // slot)) but nothing puts it in the hand of a copy of another player's
    // Hitman, which then holds nothing. The holder's attachment handler is
    // +0x60 of its QueryInterface for 0x144627C50; equipping is 0x1408CE220
    // ([inventory+0x40], {ZEntityRef, IItem}*, right hand, 0, 0).
    constexpr uintptr_t c_ItemReadRva = 0x32CE30;
    constexpr uintptr_t c_AttachRva = 0xE1D050;
    constexpr uintptr_t c_DetachRva = 0xE1DC50;
    constexpr uintptr_t c_EquipRva = 0x8CE220;
    constexpr uintptr_t c_HolderTypeRva = 0x4627C50;

    using Attach_t = void*(__fastcall*)(uintptr_t p_Handler, uintptr_t* p_Item, uintptr_t p_Slot);
    ReplicaUpdate_t g_ItemRead = nullptr;
    Attach_t g_Attach = nullptr;
    thread_local bool t_ReadingItem = false;

    uintptr_t AttachmentHandler(int p_Slot) {
        const auto s_Entity = reinterpret_cast<uintptr_t>(Players::EntityRef(p_Slot));
        uintptr_t s_Holder = 0, s_Handler = 0;

        if (!s_Entity || !Memory::Call(Game() + c_QueryInterfaceRva, { s_Entity, Game() + c_HolderTypeRva, 0, 0 }, s_Holder) ||
            !s_Holder || !Memory::Read(s_Holder + 0x60, s_Handler)) {
            return 0;
        }

        return s_Handler;
    }

    uintptr_t Holder(uintptr_t p_Item) {
        uintptr_t s_Vtable = 0, s_GetHolder = 0, s_HolderRef = 0, s_Holder = 0;
        if (Memory::Read(p_Item + 0x20, s_Vtable) && Memory::Read(s_Vtable + 0x58, s_GetHolder) &&
            Memory::Call(s_GetHolder, { p_Item + 0x20, 0, 0, 0 }, s_HolderRef) && s_HolderRef) {
            Memory::Read(s_HolderRef, s_Holder);
        }
        return s_Holder;
    }

    // The item replica's read takes the attachment flag and slot from the
    // stream (vf 0xE8 for bools, 0xB8 for ints; the flag and slot come
    // first), but applies them only through the holder's ZActor interface,
    // which Hitmen lack: the other machines' copies of a Hitman's items keep
    // whatever their copy of the Hitman did. A Hitman's attachment handler is
    // its inventory's +0x50. The item argument is {replica+0x80, its QueryInterface for
    // 0x1446283E8}.
    constexpr size_t c_StreamVtableSize = 0x40;

    using StreamBool_t = uintptr_t(__fastcall*)(void* p_Stream, uint8_t* p_Value);
    using StreamInt_t = uintptr_t(__fastcall*)(void* p_Stream, int32_t* p_Value);
    thread_local StreamBool_t t_StreamBool = nullptr;
    thread_local StreamInt_t t_StreamInt = nullptr;
    thread_local int t_Bools = 0, t_Ints = 0;
    thread_local uint8_t t_Attached = 0;
    thread_local int32_t t_AttachSlot = 0;

    uintptr_t __fastcall CaptureBool(void* p_Stream, uint8_t* p_Value) {
        const uintptr_t s_Result = t_StreamBool(p_Stream, p_Value);
        if (t_Bools++ == 0) {
            t_Attached = *p_Value;
        }
        return s_Result;
    }

    uintptr_t __fastcall CaptureInt(void* p_Stream, int32_t* p_Value) {
        const uintptr_t s_Result = t_StreamInt(p_Stream, p_Value);
        if (t_Ints++ == 0) {
            t_AttachSlot = *p_Value;
        }
        return s_Result;
    }

    uintptr_t HitmanHandler(uintptr_t p_HolderRef) {
        const int s_Slot = p_HolderRef ? Players::SlotOfEntityRef(reinterpret_cast<void*>(p_HolderRef)) : -1;
        uintptr_t s_Handler = 0;
        if (s_Slot < 0 || !Inventory(s_Slot) || !Memory::Read(Inventory(s_Slot) + 0x50, s_Handler)) {
            return 0;
        }
        return s_Handler;
    }

    void __fastcall OnItemRead(uintptr_t p_Replica, uintptr_t p_Stream) {
        uintptr_t s_Item = 0, s_Vtable = 0;
        uint8_t s_Flags = 0;
        int32_t s_Slot = 0;
        Memory::Read(p_Replica + 0x88, s_Item);
        const bool s_HaveItem = s_Item && Memory::Read(s_Item + 0x38C, s_Flags) && Memory::Read(s_Item + 0x388, s_Slot);
        const uintptr_t s_HolderBefore = s_HaveItem ? Holder(s_Item) : 0;

        // Read through a copy of the stream's vtable that records the flag
        // and slot.
        uintptr_t s_Copy[c_StreamVtableSize];
        const bool s_Patched = s_HaveItem && Memory::Read(p_Stream, s_Vtable) &&
                               Memory::Read(s_Vtable, s_Copy, sizeof(s_Copy));
        if (s_Patched) {
            t_StreamBool = reinterpret_cast<StreamBool_t>(s_Copy[0xE8 / 8]);
            t_StreamInt = reinterpret_cast<StreamInt_t>(s_Copy[0xB8 / 8]);
            s_Copy[0xE8 / 8] = reinterpret_cast<uintptr_t>(&CaptureBool);
            s_Copy[0xB8 / 8] = reinterpret_cast<uintptr_t>(&CaptureInt);
            t_Bools = t_Ints = 0;
            *reinterpret_cast<uintptr_t**>(p_Stream) = s_Copy;
        }

        t_ReadingItem = true;
        g_ItemRead(p_Replica, p_Stream);
        t_ReadingItem = false;

        if (!s_Patched) {
            Log("[CoopProbe] items: read {:#x} without capture", s_Item);
            return;
        }
        *reinterpret_cast<uintptr_t*>(p_Stream) = s_Vtable;
        if (!t_Bools || !t_Ints) {
            Log("[CoopProbe] items: read {:#x} captured {} bools {} ints", s_Item, t_Bools, t_Ints);
            return;
        }

        const uintptr_t s_HolderAfter = Holder(s_Item);
        const uintptr_t s_HandlerBefore = HitmanHandler(s_HolderBefore), s_HandlerAfter = HitmanHandler(s_HolderAfter);
        if (s_HolderBefore || s_HolderAfter || (s_Flags & 1)) {
            Log("[CoopProbe] items: read {:#x} key {:#x}: local attached {} slot {} holder {:#x}; host attached {} slot {} holder {:#x}; handlers {:#x} {:#x}",
                         s_Item + 8, ItemKey(s_Item + 8), s_Flags & 1, s_Slot, s_HolderBefore, t_Attached, t_AttachSlot, s_HolderAfter,
                         s_HandlerBefore, s_HandlerAfter);
        }
        if (!s_HandlerBefore && !s_HandlerAfter) {
            return;
        }

        uintptr_t s_Entity = 0, s_Interface = 0, s_Result;
        Memory::Read(p_Replica + 0x80, s_Entity);
        if (!s_Entity || !Memory::Call(Game() + c_QueryInterfaceRva, { s_Entity, Game() + c_ItemRefTypeRva, 0, 0 }, s_Interface)) {
            return;
        }
        uintptr_t s_Ref[2] = { s_Entity, s_Interface };

        const bool s_WasAttached = s_Flags & 1;
        const bool s_Moved = s_HolderBefore != s_HolderAfter || s_Slot != t_AttachSlot;
        if (s_WasAttached && (!t_Attached || s_Moved)) {
            const uintptr_t s_Handler = s_HandlerBefore ? s_HandlerBefore : s_HandlerAfter;
            Log("[CoopProbe] items: detaching {:#x} key {:#x} from a Hitman", s_Entity, ItemKey(s_Entity));
            Memory::Call(reinterpret_cast<uintptr_t>(g_Detach), { s_Handler, reinterpret_cast<uintptr_t>(s_Ref), 0, 0 }, s_Result);
        }
        if (t_Attached && s_HandlerAfter && (!s_WasAttached || s_Moved)) {
            Log("[CoopProbe] items: attaching {:#x} key {:#x} to a Hitman, slot {}", s_Entity, ItemKey(s_Entity), t_AttachSlot);
            Memory::Call(reinterpret_cast<uintptr_t>(g_Attach),
                         { s_HandlerAfter, reinterpret_cast<uintptr_t>(s_Ref), static_cast<uintptr_t>(t_AttachSlot), 0 }, s_Result);
        }
    }

    void* __fastcall OnDetach(uintptr_t p_Handler, uintptr_t* p_Item) {
        Log("[CoopProbe] items: detach {:#x} key {:#x} from handler {:#x} (replica {})", p_Item ? p_Item[0] : 0,
                     p_Item ? ItemKey(p_Item[0]) : 0, p_Handler, t_ReadingItem);
        return g_Detach(p_Handler, p_Item);
    }

    void* __fastcall OnAttach(uintptr_t p_Handler, uintptr_t* p_Item, uintptr_t p_Slot) {
        void* s_Result = g_Attach(p_Handler, p_Item, p_Slot);
        Log("[CoopProbe] items: attach {:#x} key {:#x} to handler {:#x} slot {} (replica {}, handlers {:#x} {:#x})", p_Item ? p_Item[0] : 0,
                     p_Item ? ItemKey(p_Item[0]) : 0, p_Handler, p_Slot, t_ReadingItem, AttachmentHandler(0), AttachmentHandler(1));

        if (!t_ReadingItem || !p_Item) {
            return s_Result;
        }

        const int s_Local = Players::LocalMultiplayerSlot();
        for (int i = 0; i < 4; ++i) {
            if (i == s_Local || !Players::Hitman(i) || AttachmentHandler(i) != p_Handler) {
                continue;
            }

            uintptr_t s_Controller = 0, s_Result2;
            const uintptr_t s_Inventory = Inventory(i);
            if (s_Inventory && Memory::Read(s_Inventory + 0x40, s_Controller) && s_Controller) {
                Log("[CoopProbe] items: putting {:#x} in the hand of slot {}", p_Item[0], i);
                uintptr_t s_Ref[2] = { p_Item[0], p_Item[1] };
                // Five arguments: the last two are zero and go on the stack.
                using Equip_t = int(__fastcall*)(uintptr_t, uintptr_t*, bool, uintptr_t, uintptr_t);
                __try {
                    reinterpret_cast<Equip_t>(Game() + c_EquipRva)(s_Controller, s_Ref, true, 0, 0);
                }
                __except (EXCEPTION_EXECUTE_HANDLER) {
                    Logger::Warn("[CoopProbe] putting an item in a hand faulted");
                }
                (void) s_Result2;
            }
            break;
        }

        return s_Result;
    }

    bool IsHost() {
        return Players::LocalMultiplayerSlot() == 0;
    }

    void __fastcall OnDestroy(void* p_WorldInventory, uintptr_t* p_Item) {
        Log("[CoopProbe] items: destroy {:#x} key {:#x}", p_Item ? p_Item[0] : 0, p_Item ? ItemKey(p_Item[0]) : 0);
        if (!t_Destroying && p_Item && p_Item[0] && IsHost()) {
            const DestroyMessage s_Message { ItemKey(p_Item[0]), static_cast<uint32_t>(p_Item[1] - (p_Item[0] - 8)) };
            if (s_Message.m_Key && s_Message.m_InterfaceOffset < 0x1000) {
                Net::Send(c_DestroyMessage, &s_Message, sizeof(s_Message));
            }
        }

        if (p_Item) {
            // The registry must never hand out an item that is gone.
            std::lock_guard s_Lock(g_Mutex);
            g_InWorld.erase(p_Item[0]);
            const uintptr_t s_Item = p_Item[0] - 8;
            std::erase(g_Items, s_Item);
            std::erase(g_ItemsNext, s_Item);
        }

        g_Destroy(p_WorldInventory, p_Item);
    }

    void OnDestroyMessage(const uint8_t* p_Payload, size_t p_Size) {
        if (p_Size < sizeof(DestroyMessage)) {
            return;
        }

        DestroyMessage s_Message;
        memcpy(&s_Message, p_Payload, sizeof(s_Message));
        Log("[CoopProbe] items: host destroyed {:#x}", s_Message.m_Key);
        std::lock_guard s_Lock(g_Mutex);
        g_Destroys.push_back(s_Message);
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

        Log("[CoopProbe] items: dropping {:#x} from slot {}", p_Item[0], p_Slot);
        t_Replaying = true;
        t_ReplaySlot = p_Slot;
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
        Log("[CoopProbe] items: created type {} for slot {} -> {} (inventory update {})", p_Type,
                     SlotOfInventory(reinterpret_cast<uintptr_t>(p_Inventory)), s_Result, t_ReadingInventory);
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

    // While no level runs (dying, restarting, loading: the level state
    // *(*0x1430CBCE8) is 2 or less, or 5) items are freed wholesale without
    // passing the destroy hook: forget every item seen.
    {
        uintptr_t s_State = 0;
        uint32_t s_Value = 0;
        if (!Memory::Read(Game() + 0x30CBCE8, s_State) || !s_State || !Memory::Read(s_State, s_Value) || s_Value <= 2 || s_Value == 5) {
            std::lock_guard s_Lock(g_Mutex);
            g_Items.clear();
            g_ItemsNext.clear();
            g_InWorld.clear();
            return;
        }
    }

    {
        std::lock_guard s_Lock(g_Mutex);
        std::erase_if(g_Removals, [&](const Removal& p_Removal) {
            // Its copy dropped it already, driven by the animation.
            if (g_Dropped.contains(p_Removal.m_Item[0]) || g_Dropped.contains(p_Removal.m_Item[1])) {
                Log("[CoopProbe] items: skipped removal of dropped {:#x}", p_Removal.m_Item[0]);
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

            Log("[CoopProbe] items: removing {:#x} from hand", p_Removal.m_Item[0]);
            s_Due.push_back(p_Removal);
            return true;
        });

        if (s_Now - g_ItemsAt > c_ItemsRefreshMs) {
            std::sort(g_ItemsNext.begin(), g_ItemsNext.end());
            g_ItemsNext.erase(std::unique(g_ItemsNext.begin(), g_ItemsNext.end()), g_ItemsNext.end());
            g_Items.swap(g_ItemsNext);
            g_ItemsNext.clear();
            g_ItemsAt = s_Now;
        }

        // A drop no hand change follows: the copy still holds the item.
        std::erase_if(g_Notices, [&](const DropNotice& p_Notice) {
            if (s_Now - p_Notice.m_At < c_NoticeWaitMs) {
                return false;
            }

            for (const uintptr_t s_Item : g_Items) {
                if (ItemKey(s_Item + 8) == p_Notice.m_Key) {
                    if (!g_Dropped.contains(s_Item + 8)) {
                        s_Drops.emplace_back(p_Notice.m_Slot, Removal { nullptr, { s_Item + 8, s_Item + 0x20 }, p_Notice.m_Key, s_Now });
                    }
                    return true;
                }
            }

            Log("[CoopProbe] items: nothing to drop for {:#x}", p_Notice.m_Key);
            return true;
        });
        std::erase_if(g_Dropped, [&](const auto& p_Entry) { return s_Now - p_Entry.second > c_DropMemoryMs; });
    }

    for (const auto& [s_Slot, s_Removal] : s_Drops) {
        ReplayDrop(s_Slot, s_Removal.m_Item);
    }

    std::vector<std::pair<uintptr_t, uint32_t>> s_ToDestroy;
    {
        std::lock_guard s_Lock(g_Mutex);
        for (const auto& s_Destroy : g_Destroys) {
            for (const auto& [s_Entity, s_Key] : g_InWorld) {
                if (s_Key == s_Destroy.m_Key) {
                    s_ToDestroy.emplace_back(s_Entity, s_Destroy.m_InterfaceOffset);
                }
            }
        }
        g_Destroys.clear();
    }

    for (const auto& [s_Entity, s_Offset] : s_ToDestroy) {
        uintptr_t s_Item[2] = { s_Entity, s_Entity - 8 + s_Offset }, s_Result;
        Log("[CoopProbe] items: destroying {:#x}", s_Entity);
        t_Destroying = true;
        if (!Memory::Call(reinterpret_cast<uintptr_t>(&OnDestroy),
                          { reinterpret_cast<uintptr_t>(Globals::WorldInventory), reinterpret_cast<uintptr_t>(s_Item), 0, 0 }, s_Result)) {
            Logger::Warn("[CoopProbe] destroying the host's destroyed item faulted");
        }
        t_Destroying = false;
    }

    for (auto& s_Removal : s_Due) {
        uintptr_t s_Result;
        if (!Memory::Call(reinterpret_cast<uintptr_t>(g_RemoveFromHand),
                          { reinterpret_cast<uintptr_t>(s_Removal.m_Controller), reinterpret_cast<uintptr_t>(s_Removal.m_Item), 0, 0 }, s_Result)) {
            Logger::Warn("[CoopProbe] a held-back removal from a hand faulted");
        }
    }
}

namespace {
    // IItem vf 0x2A0 gives {?, spatial}; 0x140F42170 (spatial, out) its
    // world matrix, translation at +0x30.
    void ItemPosition(uintptr_t p_Item, char* p_Out, size_t p_Size) {
        uintptr_t s_Vtable = 0, s_Get = 0, s_Pair = 0, s_Spatial = 0, s_Result, s_Temp[2] = {};
        float s_Matrix[16] = {};
        if (Memory::Read(p_Item + 0x20, s_Vtable) && Memory::Read(s_Vtable + 0x2A0, s_Get) &&
            Memory::Call(s_Get, { p_Item + 0x20, reinterpret_cast<uintptr_t>(s_Temp), 0, 0 }, s_Pair) && s_Pair &&
            Memory::Read(s_Pair + 8, s_Spatial) && s_Spatial &&
            Memory::Call(Game() + 0xF42170, { s_Spatial, reinterpret_cast<uintptr_t>(s_Matrix), 0, 0 }, s_Result)) {
            snprintf(p_Out, p_Size, "%.2f %.2f %.2f", s_Matrix[12], s_Matrix[13], s_Matrix[14]);
        }
    }
}

bool Items::Detach(int p_Slot, uint64_t p_Key) {
    std::vector<uintptr_t> s_Items;
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Items = g_Items;
    }

    for (const uintptr_t s_Item : s_Items) {
        if (ItemKey(s_Item + 8) == p_Key) {
            DetachDropped(p_Slot, { s_Item + 8 });
            return true;
        }
    }
    return false;
}

bool Items::Drop(int p_Slot, uint64_t p_Key) {
    std::vector<uintptr_t> s_Items;
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Items = g_Items;
    }

    for (const uintptr_t s_Item : s_Items) {
        if (ItemKey(s_Item + 8) == p_Key) {
            const uintptr_t s_Ref[2] = { s_Item + 8, s_Item + 0x20 };
            ReplayDrop(p_Slot, s_Ref);
            return true;
        }
    }
    return false;
}

std::vector<std::string> Items::Describe() {
    std::vector<uintptr_t> s_Items;
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Items = g_Items;
    }

    std::vector<std::string> s_Lines;
    for (int i = 0; i < 2; ++i) {
        char s_Line[160];
        snprintf(s_Line, sizeof(s_Line), "~ slot %d hitman %p ref %p inventory %llx handler %llx", i, Players::Hitman(i), Players::EntityRef(i),
                 static_cast<unsigned long long>(Inventory(i)),
                 static_cast<unsigned long long>(HitmanHandler(reinterpret_cast<uintptr_t>(Players::EntityRef(i)))));
        s_Lines.emplace_back(s_Line);
    }
    for (const uintptr_t s_Item : s_Items) {
        uint8_t s_Flags = 0;
        int32_t s_Slot = 0;
        uintptr_t s_Interface = 0, s_Vtable = 0, s_GetHolder = 0, s_HolderRef = 0, s_Holder = 0;
        Memory::Read(s_Item + 0x38C, s_Flags);
        Memory::Read(s_Item + 0x388, s_Slot);

        // IItem vf 0x58: the holder's ZEntityRef.
        s_Interface = s_Item + 0x20;
        if (Memory::Read(s_Interface, s_Vtable) && Memory::Read(s_Vtable + 0x58, s_GetHolder) &&
            Memory::Call(s_GetHolder, { s_Interface, 0, 0, 0 }, s_HolderRef) && s_HolderRef) {
            Memory::Read(s_HolderRef, s_Holder);
        }

        char s_Position[64] = "?";
        ItemPosition(s_Item, s_Position, sizeof(s_Position));

        char s_Line[256];
        snprintf(s_Line, sizeof(s_Line), "%016llx item %llx in-inventory %d slot %d holder %llx (player %d) at %s%s",
                 static_cast<unsigned long long>(ItemKey(s_Item + 8)), static_cast<unsigned long long>(s_Item), s_Flags & 1, s_Slot,
                 static_cast<unsigned long long>(s_Holder), s_Holder ? Players::SlotOfEntityRef(reinterpret_cast<void*>(s_Holder)) : -1,
                 s_Position, g_InWorld.contains(s_Item + 8) ? " (dropped here)" : "");
        s_Lines.emplace_back(s_Line);
    }

    std::sort(s_Lines.begin(), s_Lines.end());
    return s_Lines;
}

void Items::Install() {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    Net::Listen(c_DropMessage, &OnDropMessage);
    Net::Listen(c_DestroyMessage, &OnDestroyMessage);

    // The SDK finds DestroyItem by pattern; EngineFunction keeps the address
    // first.
    if (const auto s_Address = *reinterpret_cast<void**>(Functions::ZWorldInventory_DestroyItem)) {
        if (MH_CreateHook(s_Address, reinterpret_cast<void*>(&OnDestroy), reinterpret_cast<void**>(&g_Destroy)) != MH_OK ||
            MH_EnableHook(s_Address) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook item destruction");
        }
    }

    for (const auto [s_Rva, s_Detour, s_Original] : {
             std::tuple { c_CreateItemRva, reinterpret_cast<void*>(&OnCreateItem), reinterpret_cast<void**>(&g_CreateItem) },
             std::tuple { c_GenerateIdRva, reinterpret_cast<void*>(&OnGenerateId), reinterpret_cast<void**>(&g_GenerateId) },
             std::tuple { c_InventoryReadRva, reinterpret_cast<void*>(&OnInventoryRead), reinterpret_cast<void**>(&g_InventoryRead) },
             std::tuple { c_DropRva, reinterpret_cast<void*>(&OnDrop), reinterpret_cast<void**>(&g_Drop) },
             std::tuple { c_RemoveFromHandRva, reinterpret_cast<void*>(&OnRemoveFromHand), reinterpret_cast<void**>(&g_RemoveFromHand) },
             std::tuple { c_ItemReadRva, reinterpret_cast<void*>(&OnItemRead), reinterpret_cast<void**>(&g_ItemRead) },
             std::tuple { c_DetachRva, reinterpret_cast<void*>(&OnDetach), reinterpret_cast<void**>(&g_Detach) },
             std::tuple { c_AttachRva, reinterpret_cast<void*>(&OnAttach), reinterpret_cast<void**>(&g_Attach) },
             std::tuple { c_ItemWriteRva, reinterpret_cast<void*>(&OnItemWrite), reinterpret_cast<void**>(&g_ItemWrite) },
             std::tuple { c_ItemTickRva, reinterpret_cast<void*>(&OnItemTick), reinterpret_cast<void**>(&g_ItemTick) },
         }) {
        const auto s_Target = reinterpret_cast<void*>(s_Game + s_Rva);
        if (MH_CreateHook(s_Target, s_Detour, s_Original) != MH_OK || MH_EnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook item function {:#x}", s_Rva);
        }
    }
}
