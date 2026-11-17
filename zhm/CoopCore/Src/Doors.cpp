#include "Doors.h"

#include "Entities.h"
#include "Log.h"
#include "Logging.h"
#include "Memory.h"
#include "Net.h"

#include <MinHook.h>
#include <Windows.h>

#include <cstring>
#include <map>
#include <mutex>
#include <tuple>
#include <vector>

namespace {
    // HITMAN3.exe 3.290.1: every door change ends in ZHM5SingleDoor2's Open
    // (door, {opener ZEntityRef, iface}*, bool, bool) or Close (door,
    // {ZEntityRef, iface}*); double doors call them per leaf. Callers are the
    // door's pins (level logic, network pin signals), actions, and the door
    // manager's per-frame update, which also closes doors on a timer unless
    // the local player stands in them. Every machine runs all of these, so
    // doors drift apart: one open on the host is closed on a client.
    //
    // The host announces each change (c_DoorMessage: the door's path key,
    // open or closed, +0x344 and the swing at +0x26c, whose sign is the side
    // it opens to; Open computes it from the opener when its last argument is
    // set); clients ignore their own calls and apply the host's. The door manager (DAT_1429A0258) lists
    // every door: TArray at +8 of {door*, flags} entries.
    constexpr uintptr_t c_OpenRva = 0x1B7F90;
    constexpr uintptr_t c_CloseRva = 0x1B8540;
    constexpr uintptr_t c_DoorManagerRva = 0x29A0258;
    constexpr uintptr_t c_NetworkRva = 0x3194FD0;
    constexpr uint8_t c_DoorMessage = 3;

#pragma pack(push, 1)
    struct DoorMessage {
        uint64_t m_Key;
        uint8_t m_Open;
        int32_t m_Direction;
        float m_Swing;
    };
#pragma pack(pop)

    using Open_t = void(__fastcall*)(uintptr_t p_Door, uintptr_t* p_Opener, char p_A, char p_B);
    using Close_t = void(__fastcall*)(uintptr_t p_Door, uintptr_t* p_Ref);
    Open_t g_Open = nullptr;
    Close_t g_Close = nullptr;

    thread_local bool t_Applying = false;
    std::mutex g_Mutex;
    std::vector<DoorMessage> g_Received;
    std::map<uint64_t, uintptr_t> g_Doors; // key, door

    uintptr_t Game() {
        return reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    }

    // 1 host, 2 client, 0 outside a session.
    uint8_t Role() {
        uintptr_t s_Network = 0;
        uint8_t s_InSession = 0, s_Role = 0;
        if (!Memory::Read(Game() + c_NetworkRva, s_Network) || !s_Network || !Memory::Read(s_Network + 0x13, s_InSession) || !s_InSession ||
            !Memory::Read(s_Network + 0x11, s_Role)) {
            return 0;
        }
        return s_Role;
    }

    void Announce(uintptr_t p_Door, bool p_Open) {
        DoorMessage s_Message { Entities::Key(p_Door + 8), p_Open, 0, 0.f };
        Memory::Read(p_Door + 0x344, s_Message.m_Direction);
        Memory::Read(p_Door + 0x26C, s_Message.m_Swing);
        if (s_Message.m_Key) {
            Net::Send(c_DoorMessage, &s_Message, sizeof(s_Message));
        }
    }

    void __fastcall OnOpen(uintptr_t p_Door, uintptr_t* p_Opener, char p_A, char p_B) {
        const uint8_t s_Role = Role();
        if (s_Role == 2 && !t_Applying) {
            return;
        }

        g_Open(p_Door, p_Opener, p_A, p_B);
        if (s_Role == 1) {
            Announce(p_Door, true);
        }
    }

    void __fastcall OnClose(uintptr_t p_Door, uintptr_t* p_Ref) {
        const uint8_t s_Role = Role();
        if (s_Role == 2 && !t_Applying) {
            return;
        }

        g_Close(p_Door, p_Ref);
        if (s_Role == 1) {
            Announce(p_Door, false);
        }
    }

    void OnDoorMessage(const uint8_t* p_Payload, size_t p_Size) {
        if (p_Size < sizeof(DoorMessage)) {
            return;
        }

        DoorMessage s_Message;
        memcpy(&s_Message, p_Payload, sizeof(s_Message));
        std::lock_guard s_Lock(g_Mutex);
        g_Received.push_back(s_Message);
    }

    // Every door of the scene by key.
    void IndexDoors() {
        g_Doors.clear();
        uintptr_t s_Manager = 0, s_Begin = 0, s_End = 0;
        if (!Memory::Read(Game() + c_DoorManagerRva, s_Manager) || !s_Manager || !Memory::Read(s_Manager + 8, s_Begin) ||
            !Memory::Read(s_Manager + 0x10, s_End)) {
            return;
        }

        for (uintptr_t s_Entry = s_Begin; s_Entry < s_End && s_End - s_Begin < 8 * 8192; s_Entry += 8) {
            uintptr_t s_State = 0, s_Door = 0;
            if (Memory::Read(s_Entry, s_State) && s_State && Memory::Read(s_State, s_Door) && s_Door) {
                g_Doors[Entities::Key(s_Door + 8)] = s_Door;
            }
        }
    }

    uintptr_t FindDoor(uint64_t p_Key) {
        auto s_Found = g_Doors.find(p_Key);
        if (s_Found == g_Doors.end()) {
            IndexDoors();
            s_Found = g_Doors.find(p_Key);
        }
        return s_Found == g_Doors.end() ? 0 : s_Found->second;
    }
}

void Doors::Update() {
    std::vector<DoorMessage> s_Received;
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Received.swap(g_Received);
    }

    for (const auto& s_Message : s_Received) {
        const uintptr_t s_Door = FindDoor(s_Message.m_Key);
        if (!s_Door) {
            Log("[CoopProbe] doors: no door {:#x}", s_Message.m_Key);
            continue;
        }

        uintptr_t s_Ref[2] = {}, s_Result;
        t_Applying = true;
        bool s_Ok;
        if (s_Message.m_Open) {
            Memory::Write(s_Door + 0x344, &s_Message.m_Direction, sizeof(s_Message.m_Direction));
            Memory::Write(s_Door + 0x26C, &s_Message.m_Swing, sizeof(s_Message.m_Swing));
            s_Ok = Memory::Call(reinterpret_cast<uintptr_t>(&OnOpen), { s_Door, reinterpret_cast<uintptr_t>(s_Ref), 0, 0 }, s_Result);
        }
        else {
            s_Ok = Memory::Call(reinterpret_cast<uintptr_t>(&OnClose), { s_Door, reinterpret_cast<uintptr_t>(s_Ref), 0, 0 }, s_Result);
        }
        t_Applying = false;

        if (!s_Ok) {
            Logger::Warn("[CoopProbe] applying the host's door change faulted");
        }
    }
}

void Doors::Install() {
    Net::Listen(c_DoorMessage, &OnDoorMessage);

    for (const auto [s_Rva, s_Detour, s_Original] : {
             std::tuple { c_OpenRva, reinterpret_cast<void*>(&OnOpen), reinterpret_cast<void**>(&g_Open) },
             std::tuple { c_CloseRva, reinterpret_cast<void*>(&OnClose), reinterpret_cast<void**>(&g_Close) },
         }) {
        const auto s_Target = reinterpret_cast<void*>(Game() + s_Rva);
        if (MH_CreateHook(s_Target, s_Detour, s_Original) != MH_OK || MH_EnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook door function {:#x}", s_Rva);
        }
    }
}
