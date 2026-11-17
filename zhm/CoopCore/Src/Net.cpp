#include "Net.h"

#include "Logging.h"
#include "Memory.h"

#include <Windows.h>

#include <atomic>
#include <cstring>

namespace {
    // HITMAN3.exe 3.290.1: ZNetworkComponent (byte +0x13: in a session), its
    // RPC4 plugin at +0x18; RPC4's RegisterSlot (rpc4, name, callback,
    // priority, context) and Signal (rpc4, name, BitStream*, priority,
    // reliability, ordering channel, AddressOrGUID*, broadcast, invoke
    // locally). Slot callbacks get (BitStream*, Packet*, name, context).
    // The "unassigned" system address (10 bytes) and GUID (16 + 4 bytes)
    // make up the AddressOrGUID of a broadcast.
    constexpr uintptr_t c_NetworkRva = 0x3194FD0;
    constexpr uintptr_t c_RegisterSlotRva = 0x117C070;
    constexpr uintptr_t c_SignalRva = 0x117C6C0;
    constexpr uintptr_t c_UnassignedAddressRva = 0x2371D90;
    constexpr uintptr_t c_UnassignedGuidRva = 0x2373E10;

    constexpr char c_SlotName[] = "H3COOP_CORE";
    constexpr uint32_t c_Magic = 0x31433348; // "H3C1"
    constexpr size_t c_MaxPayload = 1000;
    constexpr uint8_t c_HighPriority = 1, c_ReliableOrdered = 3;

    // RakNet::BitStream with its stack buffer.
    struct BitStream {
        uint32_t m_BitsUsed;
        uint32_t m_BitsAllocated;
        uint32_t m_ReadOffset;
        uint32_t m_Pad;
        uint8_t* m_Data;
        bool m_CopyData;
        uint8_t m_Stack[256];
    };

    struct AddressOrGuid {
        uint8_t m_Bytes[0x24];
    };

    using Callback_t = void(__fastcall*)(BitStream* p_Stream, void* p_Packet, const char* p_Name, void* p_Context);
    using Register_t = void(__fastcall*)(void* p_Rpc, const char* p_Name, Callback_t p_Callback, int p_Priority, void* p_Context);
    using Signal_t = void(__fastcall*)(void* p_Rpc, const char* p_Name, BitStream* p_Stream, int p_Priority, int p_Reliability,
                                       char p_Channel, AddressOrGuid* p_Target, bool p_Broadcast, bool p_InvokeLocal);

    std::atomic<bool> g_Active { true };
    void* g_RegisteredOn = nullptr;
    Net::Handler g_Handlers[256] {};

    uintptr_t Game() {
        return reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    }

    // The session's RPC4 plugin, or null outside a session.
    void* Rpc() {
        uintptr_t s_Network = 0, s_Rpc = 0;
        uint8_t s_InSession = 0;

        if (!Memory::Read(Game() + c_NetworkRva, s_Network) || !s_Network ||
            !Memory::Read(s_Network + 0x13, s_InSession) || !s_InSession ||
            !Memory::Read(s_Network + 0x18, s_Rpc)) {
            return nullptr;
        }

        return reinterpret_cast<void*>(s_Rpc);
    }

    void __fastcall OnMessage(BitStream* p_Stream, void* p_Packet, const char* p_Name, void* p_Context) {
        if (!g_Active || !p_Stream || !p_Stream->m_Data) {
            return;
        }

        const uint32_t s_Start = (p_Stream->m_ReadOffset + 7) / 8;
        const uint32_t s_End = p_Stream->m_BitsUsed / 8;
        if (s_End < s_Start + 5) {
            return;
        }

        const uint8_t* s_Bytes = p_Stream->m_Data + s_Start;
        uint32_t s_Magic;
        memcpy(&s_Magic, s_Bytes, sizeof(s_Magic));

        if (s_Magic != c_Magic) {
            return;
        }

        if (const auto s_Handler = g_Handlers[s_Bytes[4]]) {
            s_Handler(s_Bytes + 5, s_End - s_Start - 5);
        }
    }

    bool CallSignal(void* p_Rpc, BitStream* p_Stream, AddressOrGuid* p_Target) {
        __try {
            reinterpret_cast<Signal_t>(Game() + c_SignalRva)(p_Rpc, c_SlotName, p_Stream, c_HighPriority, c_ReliableOrdered, 0,
                                                             p_Target, true, false);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    bool CallRegister(void* p_Rpc) {
        __try {
            reinterpret_cast<Register_t>(Game() + c_RegisterSlotRva)(p_Rpc, c_SlotName, &OnMessage, 0, nullptr);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
}

void Net::Update() {
    void* s_Rpc = Rpc();
    if (!s_Rpc || s_Rpc == g_RegisteredOn) {
        return;
    }

    if (CallRegister(s_Rpc)) {
        g_RegisteredOn = s_Rpc;
        Logger::Info("[CoopProbe] co-op messages registered");
    }
    else {
        Logger::Warn("[CoopProbe] could not register co-op messages");
        g_RegisteredOn = s_Rpc;
    }
}

void Net::Stop() {
    g_Active = false;
}

bool Net::Send(uint8_t p_Type, const void* p_Payload, size_t p_Size) {
    void* s_Rpc = Rpc();
    if (!s_Rpc || s_Rpc != g_RegisteredOn || p_Size > c_MaxPayload) {
        return false;
    }

    uint8_t s_Buffer[5 + c_MaxPayload];
    memcpy(s_Buffer, &c_Magic, sizeof(c_Magic));
    s_Buffer[4] = p_Type;
    memcpy(s_Buffer + 5, p_Payload, p_Size);

    // The data stays ours (m_CopyData false: the stream never frees it).
    BitStream s_Stream {};
    s_Stream.m_BitsAllocated = sizeof(s_Buffer) * 8;
    s_Stream.m_Data = s_Buffer;
    s_Stream.m_CopyData = false;
    s_Stream.m_BitsUsed = static_cast<uint32_t>((5 + p_Size) * 8);

    AddressOrGuid s_Target {};
    Memory::Read(Game() + c_UnassignedAddressRva, s_Target.m_Bytes, 10);
    Memory::Read(Game() + c_UnassignedGuidRva, s_Target.m_Bytes + 0x10, 0x14);

    return CallSignal(s_Rpc, &s_Stream, &s_Target);
}

void Net::Listen(uint8_t p_Type, Handler p_Handler) {
    g_Handlers[p_Type] = p_Handler;
}
