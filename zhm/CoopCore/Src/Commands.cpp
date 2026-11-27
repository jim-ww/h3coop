#include "Commands.h"

#include "Actions.h"
#include "Heroes.h"

#include "HitmanUpdate.h"
#include "Items.h"
#include "Log.h"
#include "Memory.h"
#include "Players.h"
#include "Spawn.h"
#include "Probe.h"
#include "Types.h"
#include "Watch.h"

#include <Functions.h>
#include <Glacier/THashSet.h>
#include <Glacier/ZGameKeywordManager.h>
#include <Globals.h>

#include <Windows.h>

#include <cmath>
#include <map>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {
    // Both games on one PC run in Retail/, so the files carry the player's
    // Steam ID: coop-<id>.cmd and coop-<id>.out next to HITMAN3.exe.
    bool g_Freeze = false;

    std::string FilePath(const char* p_Extension) {
        using Interface_t = void*(__cdecl*)();
        using GetSteamId_t = uint64_t(__cdecl*)(void* p_Self);
        static std::string s_Base;

        if (s_Base.empty()) {
            const auto s_Steam = GetModuleHandleA("steam_api64.dll");
            const auto s_GetUser = reinterpret_cast<Interface_t>(GetProcAddress(s_Steam, "SteamAPI_SteamUser_v023"));
            const auto s_GetId = reinterpret_cast<GetSteamId_t>(GetProcAddress(s_Steam, "SteamAPI_ISteamUser_GetSteamID"));
            void* s_User = s_GetUser ? s_GetUser() : nullptr;

            if (!s_User || !s_GetId) {
                return {};
            }

            char s_Exe[MAX_PATH];
            GetModuleFileNameA(nullptr, s_Exe, MAX_PATH);
            std::string s_Dir = s_Exe;
            s_Base = s_Dir.substr(0, s_Dir.find_last_of('\\') + 1) + "coop-" + std::to_string(s_GetId(s_User));
            Log("[CoopProbe] commands are read from {}.cmd", s_Base);
        }

        return s_Base + p_Extension;
    }

    // Parses an address expression; see Commands.h.
    class Parser {
    public:
        explicit Parser(const std::string& p_Text) :
            m_Text(p_Text) {}

        bool Parse(uintptr_t& p_Value, std::string& p_Error) {
            if (!Sum(p_Value, p_Error)) {
                return false;
            }

            if (m_Pos != m_Text.size()) {
                p_Error = "unexpected '" + m_Text.substr(m_Pos) + "'";
                return false;
            }

            return true;
        }

    private:
        bool Sum(uintptr_t& p_Value, std::string& p_Error) {
            if (!Term(p_Value, p_Error)) {
                return false;
            }

            while (m_Pos < m_Text.size() && (m_Text[m_Pos] == '+' || m_Text[m_Pos] == '-')) {
                const char s_Op = m_Text[m_Pos++];
                uintptr_t s_Right;

                if (!Term(s_Right, p_Error)) {
                    return false;
                }

                p_Value = s_Op == '+' ? p_Value + s_Right : p_Value - s_Right;
            }

            return true;
        }

        bool Term(uintptr_t& p_Value, std::string& p_Error) {
            if (m_Pos < m_Text.size() && m_Text[m_Pos] == '[') {
                ++m_Pos;
                uintptr_t s_Address;

                if (!Sum(s_Address, p_Error)) {
                    return false;
                }

                if (m_Pos >= m_Text.size() || m_Text[m_Pos] != ']') {
                    p_Error = "missing ']'";
                    return false;
                }

                ++m_Pos;

                if (!Memory::Read(s_Address, p_Value)) {
                    p_Error = "cannot read pointer at " + Hex(s_Address);
                    return false;
                }

                return true;
            }

            const size_t s_Start = m_Pos;
            while (m_Pos < m_Text.size() && isalnum(static_cast<unsigned char>(m_Text[m_Pos]))) {
                ++m_Pos;
            }

            const std::string s_Word = m_Text.substr(s_Start, m_Pos - s_Start);

            if (s_Word == "exe") {
                p_Value = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
                return true;
            }

            if (s_Word == "registry") {
                p_Value = reinterpret_cast<uintptr_t>(Globals::PlayerRegistry);
                return true;
            }

            for (const char* s_Prefix : { "hitman", "entity", "spatial" }) {
                const size_t s_Length = strlen(s_Prefix);

                if (s_Word.size() == s_Length + 1 && s_Word.compare(0, s_Length, s_Prefix) == 0 && isdigit(s_Word.back())) {
                    const int s_Slot = s_Word.back() - '0';
                    void* s_Pointer = s_Prefix[0] == 'h' ? Players::Hitman(s_Slot) :
                        s_Prefix[0] == 'e' ? Players::Entity(s_Slot) : Players::Spatial(s_Slot);

                    if (!s_Pointer) {
                        p_Error = s_Word + " has no object";
                        return false;
                    }

                    p_Value = reinterpret_cast<uintptr_t>(s_Pointer);
                    return true;
                }
            }

            char* s_End = nullptr;
            p_Value = strtoull(s_Word.c_str(), &s_End, 0);

            if (s_Word.empty() || *s_End) {
                p_Error = "unknown term '" + s_Word + "'";
                return false;
            }

            return true;
        }

        static std::string Hex(uintptr_t p_Value) {
            char s_Text[32];
            snprintf(s_Text, sizeof(s_Text), "%#llx", static_cast<unsigned long long>(p_Value));
            return s_Text;
        }

        std::string m_Text;
        size_t m_Pos = 0;
    };

    std::string Where(uintptr_t p_Address) {
        HMODULE s_Module = nullptr;
        char s_Name[MAX_PATH] = "?";

        if (!GetModuleHandleExA(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(p_Address), &s_Module
            )) {
            return "not in a module";
        }

        GetModuleFileNameA(s_Module, s_Name, MAX_PATH);
        const char* s_Base = strrchr(s_Name, '\\');
        char s_Text[MAX_PATH + 32];
        snprintf(s_Text, sizeof(s_Text), "%s+%#llx", s_Base ? s_Base + 1 : s_Name,
                 static_cast<unsigned long long>(p_Address - reinterpret_cast<uintptr_t>(s_Module)));
        return s_Text;
    }

    // Where the game's image stores a pointer-sized value.
    std::vector<uintptr_t> Scan(uintptr_t p_Value) {
        const auto s_Base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        const auto* s_Nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(s_Base + reinterpret_cast<const IMAGE_DOS_HEADER*>(s_Base)->e_lfanew);
        const auto s_End = s_Base + s_Nt->OptionalHeader.SizeOfImage;
        std::vector<uintptr_t> s_Found;
        std::vector<uint8_t> s_Page(0x10000);

        for (uintptr_t s_Address = s_Base; s_Address < s_End && s_Found.size() < 64; s_Address += s_Page.size()) {
            MEMORY_BASIC_INFORMATION s_Info;
            if (!VirtualQuery(reinterpret_cast<void*>(s_Address), &s_Info, sizeof(s_Info)) ||
                !(s_Info.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE))) {
                continue;
            }

            const size_t s_Size = s_Address + s_Page.size() > s_End ? s_End - s_Address : s_Page.size();
            if (!Memory::Read(s_Address, s_Page.data(), s_Size)) {
                continue;
            }

            for (size_t i = 0; i + 8 <= s_Size; i += 8) {
                if (*reinterpret_cast<uintptr_t*>(&s_Page[i]) == p_Value) {
                    s_Found.push_back(s_Address + i);
                }
            }
        }

        return s_Found;
    }

    // HITMAN3.exe 3.290.1: the action manager's TArray<ZHM5Action*> and the
    // action fields the local player's prompt query filters on.
    constexpr uintptr_t c_ActionManagerRva = 0x2FEC660;

    std::string ReadString(uintptr_t p_ZString) {
        uint32_t s_Length = 0;
        uintptr_t s_Chars = 0;
        char s_Text[64] = {};

        if (!Memory::Read(p_ZString, s_Length) || !Memory::Read(p_ZString + 8, s_Chars) || !s_Chars) {
            return {};
        }

        s_Length &= 0x3FFFFFFF;
        Memory::Read(s_Chars, s_Text, s_Length < sizeof(s_Text) - 1 ? s_Length : sizeof(s_Text) - 1);
        return s_Text;
    }

    // Actions whose prompt position is within a radius of a player's Hitman.
    void Actions(int p_Slot, float p_Radius, std::ostream& p_Out) {
        const auto s_Manager = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + c_ActionManagerRva;
        uintptr_t s_Begin = 0, s_End = 0;
        float s_Hitman[3];
        const auto s_Spatial = reinterpret_cast<uintptr_t>(Players::Spatial(p_Slot));

        if (!s_Spatial || !Memory::Read(s_Spatial + 0x44, s_Hitman) ||
            !Memory::Read(s_Manager + 8, s_Begin) || !Memory::Read(s_Manager + 16, s_End)) {
            p_Out << "error: no Hitman or action manager\n";
            return;
        }

        int s_Total = 0, s_Shown = 0;
        for (uintptr_t s_Entry = s_Begin; s_Entry < s_End; s_Entry += 8, ++s_Total) {
            uintptr_t s_Action = 0, s_Prompt = 0;
            if (!Memory::Read(s_Entry, s_Action) || !s_Action) {
                continue;
            }

            float s_Position[3] = {};
            if (!Memory::Read(s_Action + 0xE0, s_Prompt) || !s_Prompt || !Memory::Read(s_Prompt + 0x44, s_Position)) {
                Memory::Read(s_Action + 0x170, s_Position);
            }

            const float s_Dx = s_Position[0] - s_Hitman[0], s_Dy = s_Position[1] - s_Hitman[1], s_Dz = s_Position[2] - s_Hitman[2];
            const float s_Distance = sqrtf(s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz);
            if (s_Distance > p_Radius) {
                continue;
            }

            uint32_t s_Type = 0;
            uint8_t s_Visible = 0, s_Busy = 0;
            Memory::Read(s_Action + 0x148, s_Type);
            Memory::Read(s_Action + 0x88, s_Visible);
            Memory::Read(s_Action + 0x192, s_Busy);

            char s_Line[256];
            snprintf(s_Line, sizeof(s_Line), "%#llx %.1fm type %#x visible %d busy %d %s %s\n",
                     static_cast<unsigned long long>(s_Action), s_Distance, s_Type, s_Visible, s_Busy,
                     ReadString(s_Action + 0x78).c_str(), Memory::ClassName(s_Action).c_str());
            p_Out << s_Line;
            ++s_Shown;
        }

        p_Out << s_Shown << " of " << s_Total << " actions\n";
    }

    // HITMAN3.exe 3.290.1: builds an entity's path (root id, up to ten ids,
    // count at +0x58), (ZEntityManager*, out, ZEntityRef*); replicas hash it
    // into their network id.
    constexpr uintptr_t c_EntityPathRva = 0xF1E1B0;
    constexpr uintptr_t c_EntityManagerRva = 0x318B3A0;

    // The path of an entity given by its IEntity (ZEntityImpl) interface.
    void EntityPath(uintptr_t p_Entity, std::ostream& p_Out) {
        const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        uintptr_t s_Vtable = 0, s_GetRef = 0, s_Ref = 0;
        uint8_t s_RefBuffer[16] = {};
        uint64_t s_Path[12] = {};

        if (!Memory::Read(p_Entity, s_Vtable) || !Memory::Read(s_Vtable + 0x28, s_GetRef) ||
            !Memory::Call(s_GetRef, { p_Entity, reinterpret_cast<uintptr_t>(s_RefBuffer), 0, 0 }, s_Ref) || !s_Ref ||
            !Memory::Call(s_Game + c_EntityPathRva, { s_Game + c_EntityManagerRva, reinterpret_cast<uintptr_t>(s_Path), s_Ref, 0 }, s_Ref)) {
            p_Out << "error: no path\n";
            return;
        }

        const int s_Count = static_cast<uint8_t>(s_Path[11]);
        char s_Text[32];
        snprintf(s_Text, sizeof(s_Text), "%016llx", static_cast<unsigned long long>(s_Path[0]));
        p_Out << s_Text;
        for (int i = 1; i <= s_Count && i <= 10; ++i) {
            snprintf(s_Text, sizeof(s_Text), " %016llx", static_cast<unsigned long long>(s_Path[i]));
            p_Out << s_Text;
        }
        p_Out << "\n";
    }

    bool Address(const std::string& p_Text, uintptr_t& p_Value, std::ostream& p_Out) {
        std::string s_Error;

        if (!Parser(p_Text).Parse(p_Value, s_Error)) {
            p_Out << "error: " << s_Error << "\n";
            return false;
        }

        return true;
    }

    void Run(const std::string& p_Line, std::ostream& p_Out) {
        std::istringstream s_Words(p_Line);
        std::string s_Command;
        s_Words >> s_Command;

        if (s_Command.empty() || s_Command[0] == '#') {
            return;
        }

        p_Out << "> " << p_Line << "\n";

        if (s_Command == "types") {
            p_Out << Types::Dump(FilePath("-types.json").c_str()) << "\n";
            return;
        }

        if (s_Command == "movement") {
            int s_Slot = -1, s_Index = -1;
            s_Words >> s_Slot >> s_Index;

            if (s_Index >= 0) {
                p_Out << (Players::ChangeMovement(s_Slot, s_Index) ? "switched\n" : "error: cannot switch\n");
            }

            for (const auto& s_Line : Players::Movements(s_Slot)) {
                p_Out << s_Line << "\n";
            }
            return;
        }

        if (s_Command == "snap") {
            int s_Slot = -1;
            s_Words >> s_Slot;
            HitmanUpdate::Snap(s_Slot);
            p_Out << "applying replicated properties of slot " << s_Slot << " as received\n";
            return;
        }

        if (s_Command == "trace") {
            int s_Slot = -1;
            s_Words >> s_Slot;
            HitmanUpdate::TraceTransforms(s_Slot);
            p_Out << "tracing transform changes of slot " << s_Slot << "\n";
            return;
        }

        if (s_Command == "transforms") {
            int s_Slot = -1;
            s_Words >> s_Slot;
            HitmanUpdate::SkipTransform(s_Slot);

            for (const auto& s_Line : HitmanUpdate::Report()) {
                p_Out << s_Line << "\n";
            }
            return;
        }

        if (s_Command == "updates") {
            int s_Skip = -2;
            s_Words >> s_Skip;
            if (s_Skip != -2) {
                HitmanUpdate::Skip(s_Skip);
            }

            for (const auto& s_Line : HitmanUpdate::Report()) {
                p_Out << s_Line << "\n";
            }
            return;
        }

        if (s_Command == "unwatch") {
            for (const auto& s_Line : Watch::Stop()) {
                p_Out << s_Line << "\n";
            }
            return;
        }

        if (s_Command == "watch") {
            std::string s_Target;
            int s_Size = 8;
            s_Words >> s_Target >> s_Size;
            uintptr_t s_Address;

            if (Address(s_Target, s_Address, p_Out)) {
                p_Out << Watch::Start(s_Address, s_Size) << "\n";
            }
            return;
        }

        if (s_Command == "move") {
            int s_Slot = -1;
            float s_X, s_Y, s_Z;

            if (!(s_Words >> s_Slot >> s_X >> s_Y >> s_Z)) {
                p_Out << "error: move <slot> <x> <y> <z>\n";
            }
            else {
                p_Out << (Players::Move(s_Slot, s_X, s_Y, s_Z) ? "moved\n" : "error: cannot move\n");
            }
            return;
        }

        if (s_Command == "hooks") {
            for (const auto& s_Line : Probe::Report()) {
                p_Out << s_Line << "\n";
            }
            return;
        }

        if (s_Command == "actions") {
            int s_Slot = -1;
            float s_Radius = 5.f;
            s_Words >> s_Slot >> s_Radius;
            Actions(s_Slot, s_Radius, p_Out);
            return;
        }

        if (s_Command == "items") {
            for (const auto& s_Line : Items::Describe()) {
                p_Out << s_Line << "\n";
            }
            return;
        }

        // g_NetFeatureMask: the enabled ENetworkSystemIDs (see replication.md).
        // A ZHM5SingleDoor2: state (+0x344), flags ([+0x238]+8), world axes.
        if (s_Command == "door") {
            std::string s_Arg;
            uintptr_t s_Door = 0, s_Flags = 0, s_Result;
            s_Words >> s_Arg;
            if (!Address(s_Arg, s_Door, p_Out)) {
                return;
            }
            int32_t s_State = 0;
            uint8_t s_Bits = 0;
            float s_Matrix[16] = {};
            Memory::Read(s_Door + 0x344, s_State);
            if (Memory::Read(s_Door + 0x238, s_Flags) && s_Flags) {
                Memory::Read(s_Flags + 8, s_Bits);
            }
            Memory::Call(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + 0xF42170, { s_Door, reinterpret_cast<uintptr_t>(s_Matrix), 0, 0 }, s_Result);
            char s_Text[200];
            snprintf(s_Text, sizeof(s_Text), "state %d flags %02x x-axis %.2f %.2f %.2f pos %.2f %.2f %.2f\n", s_State, s_Bits, s_Matrix[0], s_Matrix[1],
                     s_Matrix[2], s_Matrix[12], s_Matrix[13], s_Matrix[14]);
            p_Out << s_Text;
            return;
        }

        // The door manager's list (DAT_1429A0258: TArray at +8): each entry,
        // its class, and for doors the state, flags and position.
        // The AI's situations (ZSituationManager list DAT_143154B30, count
        // DAT_143154E10): type (+0x28, ESituationType), hero condition set
        // (+0x18), hero entity (+0x20), done flag (+0x1448).
        // A Hitman's location set (its interface 0x144628D00, vf 0x130), as the
        // disguise sensor's area pass reads it.
        // Hero references (ZHeroReferenceSpatial): each registers a delegate
        // in DAT_14315E7C8 (TArray of 0x20-byte entries, context at +0x18)
        // and keeps its Hitman at +0xA0 (entity) / +0xA8 (ZHitman5).
        // The volume trigger manager (DAT_142FEBE80): listeners (+0x230, 0x10
        // entries: {?, listener}), their state (+0x218, 0x50 entries: inside
        // now +0x14, before +0x15), and the Hitmen each listener tracks (its
        // entity lists at +0x28, +0x40, +0x58: 0x10 entries, ZEntityRef first).
        // A Hitman's keywords as ZGameKeywordManager holds them.
        // The disguise sensor's hero keyword set (ZActorManager+0x10738,
        // THashSet<int32> at +0x40: buckets +0x50 (count +0x4C), nodes +0x58
        // {next, keyword}).
        // The disguise sensor's zones (list at +0x20: nodes {next, ?, ?, zone};
        // ends at the list head +0x20 itself) and each zone's rules (TArray at
        // +0x90 of {?, rule}) with their flag +0x68.
        if (s_Command == "zones") {
            const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            uintptr_t s_Sensor = 0, s_Node = 0;
            Memory::Read(s_Game + 0x30DF5D8, s_Sensor);
            Memory::Read(s_Sensor + 0x20, s_Node);
            for (int s_Guard = 0; s_Node && s_Node + 0x10 != s_Sensor + 0x30 && s_Guard < 64; ++s_Guard) {
                uintptr_t s_Zone = 0, s_Begin = 0, s_End = 0, s_Flags = 0;
                uint8_t s_ZoneFlag = 0;
                Memory::Read(s_Node + 0x18, s_Zone);
                Memory::Read(s_Zone + 0x68, s_ZoneFlag);
                Memory::Read(s_Zone + 0x90, s_Begin);
                Memory::Read(s_Zone + 0x98, s_End);
                Memory::Read(s_Zone + 0xA0, s_Flags);
                if (s_Flags >> 62 & 1) {
                    s_Begin = s_Zone + 0x90;
                    s_End = s_Begin + (s_Flags & 0xFF) * 0x10;
                }
                char s_Text[160];
                snprintf(s_Text, sizeof(s_Text), "zone %llx %s flag %d rules:", static_cast<unsigned long long>(s_Zone), Memory::ClassName(s_Zone).c_str(),
                         s_ZoneFlag);
                p_Out << s_Text;
                for (uintptr_t s_Entry = s_Begin; s_Entry < s_End && s_End - s_Begin < 0x10 * 64; s_Entry += 0x10) {
                    uintptr_t s_Rule = 0;
                    uint8_t s_Flag = 0;
                    Memory::Read(s_Entry + 8, s_Rule);
                    Memory::Read(s_Rule + 0x68, s_Flag);
                    snprintf(s_Text, sizeof(s_Text), " %llx:%d", static_cast<unsigned long long>(s_Rule), s_Flag);
                    p_Out << s_Text;
                }
                p_Out << "\n";
                Memory::Read(s_Node, s_Node);
            }
            return;
        }

        if (s_Command == "herokeywords") {
            const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            uintptr_t s_Sensor = 0, s_Buckets = 0, s_Nodes = 0;
            uint32_t s_Count = 0;
            Memory::Read(s_Game + 0x30DF5D8, s_Sensor);
            Memory::Read(s_Sensor + 0x4C, s_Count);
            Memory::Read(s_Sensor + 0x50, s_Buckets);
            Memory::Read(s_Sensor + 0x58, s_Nodes);
            for (uint32_t i = 0; i < s_Count && i < 1024; ++i) {
                uint32_t s_Node = 0xFFFFFFFF;
                Memory::Read(s_Buckets + i * 4, s_Node);
                for (int s_Guard = 0; s_Node != 0xFFFFFFFF && s_Guard < 64; ++s_Guard) {
                    int32_t s_Keyword = 0;
                    Memory::Read(s_Nodes + s_Node * 8 + 4, s_Keyword);
                    ZString s_Name;
                    Functions::ZGameKeywordManager_GetKeywordString->Call(Globals::GameKeywordManager, s_Name, s_Keyword);
                    p_Out << s_Keyword << " " << std::string(s_Name.c_str(), s_Name.size()) << "\n";
                    Memory::Read(s_Nodes + s_Node * 8, s_Node);
                }
            }
            return;
        }

        // The visibility registry (DAT_1430CBC80: lists at +0x38 and +0x40,
        // TArrays of 0x18-byte groups; each group's perceptible entries are a
        // range [+0x10, +0x14) into the list's +0x18 array of 0x10-byte
        // entries, perceptible id at +0xC) and each Hitman's perceptible id
        // (its interface 0x144628D48, vf 0x28).
        if (s_Command == "perceptibles") {
            const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            for (int i = 0; i < 2; ++i) {
                const auto s_Entity = reinterpret_cast<uintptr_t>(Players::EntityRef(i));
                uintptr_t s_Interface = 0, s_Vtable = 0, s_Get = 0, s_Id = 0;
                if (s_Entity && Memory::Call(s_Game + 0xF12DD0, { s_Entity, s_Game + 0x4628D48, 0, 0 }, s_Interface) && s_Interface &&
                    Memory::Read(s_Interface, s_Vtable) && Memory::Read(s_Vtable + 0x28, s_Get) && Memory::Call(s_Get, { s_Interface, 0, 0, 0 }, s_Id)) {
                    p_Out << "player " << i << " perceptible " << static_cast<int32_t>(s_Id) << "\n";
                }
            }
            uintptr_t s_Registry = 0;
            Memory::Read(s_Game + 0x30CBC80, s_Registry);
            for (uint32_t s_ListField : { 0x38u, 0x40u }) {
                uintptr_t s_List = 0, s_Entries = 0, s_EntriesEnd = 0;
                Memory::Read(s_Registry + s_ListField, s_List);
                Memory::Read(s_List + 0x18, s_Entries);
                Memory::Read(s_List + 0x20, s_EntriesEnd);
                std::map<int32_t, int> s_Ids;
                for (uintptr_t s_Entry = s_Entries; s_Entry < s_EntriesEnd && s_EntriesEnd - s_Entries < 0x10 * 100000; s_Entry += 0x10) {
                    int32_t s_Id = 0;
                    Memory::Read(s_Entry + 0xC, s_Id);
                    ++s_Ids[s_Id];
                }
                p_Out << "list +" << std::hex << s_ListField << std::dec << ": " << (s_EntriesEnd - s_Entries) / 0x10 << " entries, ids:";
                for (const auto& [s_Id, s_Count] : s_Ids) {
                    p_Out << " " << s_Id << "x" << s_Count;
                }
                p_Out << "\n";
            }
            return;
        }

        if (s_Command == "keywords") {
            int s_Slot = -1;
            s_Words >> s_Slot;
            auto* s_Ref = static_cast<ZEntityType**>(Players::EntityRef(s_Slot));
            if (!s_Ref || !Globals::GameKeywordManager) {
                p_Out << "error\n";
                return;
            }
            THashSet<int32_t, TDefaultHashSetPolicy<int32_t>> s_Set;
            Functions::ZGameKeywordManager_GetKeywords->Call(Globals::GameKeywordManager, ZEntityRef(s_Ref), s_Set);
            for (auto it = s_Set.begin(); it != s_Set.end(); ++it) {
                ZString s_Name;
                Functions::ZGameKeywordManager_GetKeywordString->Call(Globals::GameKeywordManager, s_Name, *it);
                p_Out << *it << " " << std::string(s_Name.c_str(), s_Name.size()) << "\n";
            }
            return;
        }

        if (s_Command == "volumes") {
            const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            const uintptr_t s_Manager = s_Game + 0x2FEBE80;
            auto s_Array = [](uintptr_t p_Field, size_t p_Size, uintptr_t& p_Begin, uintptr_t& p_End) {
                uintptr_t s_Flags = 0;
                Memory::Read(p_Field, p_Begin);
                Memory::Read(p_Field + 8, p_End);
                Memory::Read(p_Field + 0x10, s_Flags);
                if (s_Flags >> 62 & 1) {
                    p_Begin = p_Field;
                    p_End = p_Field + (s_Flags & 0xFF) * p_Size;
                }
            };
            uintptr_t s_States = 0, s_StatesEnd = 0, s_Listeners = 0, s_ListenersEnd = 0;
            s_Array(s_Manager + 0x218, 0x50, s_States, s_StatesEnd);
            s_Array(s_Manager + 0x230, 0x10, s_Listeners, s_ListenersEnd);
            const size_t s_Count = (s_ListenersEnd - s_Listeners) / 0x10;
            p_Out << s_Count << " listeners, " << (s_StatesEnd - s_States) / 0x50 << " states\n";
            for (size_t i = 0; i < s_Count && i < 256; ++i) {
                uintptr_t s_Listener = 0;
                uint8_t s_Inside[2] = {};
                Memory::Read(s_Listeners + i * 0x10 + 8, s_Listener);
                Memory::Read(s_States + i * 0x50 + 0x14, s_Inside);
                std::string s_Tracks;
                for (uint32_t s_List : { 0x28u, 0x40u, 0x58u }) {
                    uintptr_t s_Begin = 0, s_End = 0;
                    s_Array(s_Listener + s_List, 0x10, s_Begin, s_End);
                    for (uintptr_t s_Item = s_Begin; s_Item < s_End && s_End - s_Begin < 0x10 * 64; s_Item += 0x10) {
                        uintptr_t s_Ref = 0;
                        Memory::Read(s_Item, s_Ref);
                        const int s_Slot = s_Ref ? Players::SlotOfEntityRef(reinterpret_cast<void*>(s_Ref)) : -1;
                        s_Tracks += s_Slot >= 0 ? " player" + std::to_string(s_Slot) : " other";
                    }
                }
                uint8_t s_Categories[8] = {};
                Memory::Read(s_Listener + 0x80, s_Categories);
                char s_Text[200];
                snprintf(s_Text, sizeof(s_Text), "%llx %s inside %d/%d categories %02x%02x%02x%02x%02x%02x%02x%02x tracks:", static_cast<unsigned long long>(s_Listener),
                         Memory::ClassName(s_Listener).c_str(), s_Inside[0], s_Inside[1], s_Categories[0], s_Categories[1], s_Categories[2],
                         s_Categories[3], s_Categories[4], s_Categories[5], s_Categories[6], s_Categories[7]);
                p_Out << s_Text << s_Tracks << "\n";
            }
            return;
        }

        if (s_Command == "herorefs") {
            const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            uintptr_t s_Begin = 0, s_End = 0, s_Flags = 0;
            Memory::Read(s_Game + 0x315E7C8, s_Begin);
            Memory::Read(s_Game + 0x315E7D0, s_End);
            Memory::Read(s_Game + 0x315E7D8, s_Flags);
            if (s_Flags >> 62 & 1) {
                s_Begin = s_Game + 0x315E7C8;
                s_End = s_Begin + (s_Flags & 0xFF) * 0x20;
            }
            for (uintptr_t s_Entry = s_Begin; s_Entry < s_End && s_End - s_Begin < 0x20 * 1024; s_Entry += 0x20) {
                uintptr_t s_Reference = 0, s_Entity = 0, s_Hitman = 0;
                Memory::Read(s_Entry + 0x18, s_Reference);
                Memory::Read(s_Reference + 0xA0, s_Entity);
                Memory::Read(s_Reference + 0xA8, s_Hitman);
                char s_Text[200];
                snprintf(s_Text, sizeof(s_Text), "%llx %s hero %llx (player %d)\n", static_cast<unsigned long long>(s_Reference),
                         Memory::ClassName(s_Reference).c_str(), static_cast<unsigned long long>(s_Entity),
                         s_Entity ? Players::SlotOfEntityRef(reinterpret_cast<void*>(s_Entity)) : -1);
                p_Out << s_Text;
            }
            return;
        }

        if (s_Command == "areas") {
            int s_Slot = -1;
            s_Words >> s_Slot;
            const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            const auto s_Entity = reinterpret_cast<uintptr_t>(Players::EntityRef(s_Slot));
            uintptr_t s_Interface = 0, s_Vtable = 0, s_Function = 0, s_Result;
            uint8_t s_Set[0x40] = {};
            if (!s_Entity || !Memory::Call(s_Game + 0xF12DD0, { s_Entity, s_Game + 0x4628D00, 0, 0 }, s_Interface) || !s_Interface ||
                !Memory::Read(s_Interface, s_Vtable) || !Memory::Read(s_Vtable + 0x130, s_Function) ||
                !Memory::Call(s_Function, { s_Interface, reinterpret_cast<uintptr_t>(s_Set), 0, 0 }, s_Result)) {
                p_Out << "error\n";
                return;
            }
            for (size_t i = 0; i < sizeof(s_Set); ++i) {
                char s_Hex[4];
                snprintf(s_Hex, sizeof(s_Hex), "%02x", s_Set[i]);
                p_Out << s_Hex << ((i % 16 == 15) ? "\n" : " ");
            }
            return;
        }

        if (s_Command == "situations") {
            const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            uint32_t s_Count = 0;
            Memory::Read(s_Game + 0x3154E10, s_Count);
            for (uint32_t i = 0; i < s_Count && i < 128; ++i) {
                uintptr_t s_Situation = 0, s_Set = 0, s_Hero = 0;
                int32_t s_Type = 0;
                uint8_t s_Done = 0;
                Memory::Read(s_Game + 0x3154B30 + i * 8, s_Situation);
                Memory::Read(s_Situation + 0x28, s_Type);
                Memory::Read(s_Situation + 0x18, s_Set);
                Memory::Read(s_Situation + 0x20, s_Hero);
                Memory::Read(s_Situation + 0x1448, s_Done);
                uintptr_t s_Object = 0;
                uint32_t s_Members = 0;
                Memory::Read(s_Situation + 8, s_Object);
                Memory::Read(s_Situation + 0x1038, s_Members);
                char s_Text[200];
                snprintf(s_Text, sizeof(s_Text), "%llx type %d set %llx hero %llx done %d members %u %s\n", static_cast<unsigned long long>(s_Situation),
                         s_Type, static_cast<unsigned long long>(s_Set), static_cast<unsigned long long>(s_Hero), s_Done, s_Members,
                         s_Object ? Memory::ClassName(s_Object).c_str() : "-");
                p_Out << s_Text;
            }
            return;
        }

        if (s_Command == "nearactors") {
            int s_Slot = 1;
            s_Words >> s_Slot;
            p_Out << Heroes::Actors(s_Slot) << "\n";
            return;
        }

        if (s_Command == "engaged") {
            p_Out << Heroes::Engaged() << "\n";
            return;
        }

        if (s_Command == "nearnpc") {
            int s_Slot = 1;
            s_Words >> s_Slot;
            p_Out << Heroes::NearestNpc(s_Slot) << "\n";
            return;
        }

        if (s_Command == "heroes") {
            std::string s_Part, s_Switch;
            s_Words >> s_Part >> s_Switch;
            if (!s_Part.empty() && !Heroes::Switch(s_Part, s_Switch != "off")) {
                p_Out << "parts: perception cover behaviour situations disguise hitman\n";
                return;
            }
            p_Out << Heroes::Describe() << "\n";
            return;
        }

        if (s_Command == "guidcallers") {
            std::string s_Switch;
            s_Words >> s_Switch;
            if (s_Switch == "on" || s_Switch == "off") {
                Actions::CountGuidCallers(s_Switch == "on");
                p_Out << "counting " << s_Switch << "\n";
                return;
            }
            const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            for (const auto& [s_Address, s_Count] : Actions::GuidCallers()) {
                p_Out << "exe+" << std::hex << s_Address - s_Game << std::dec << " x" << s_Count << "\n";
            }
            return;
        }

        if (s_Command == "doors") {
            uintptr_t s_Manager = 0, s_Begin = 0, s_End = 0;
            Memory::Read(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + 0x29A0258, s_Manager);
            if (!s_Manager || !Memory::Read(s_Manager + 8, s_Begin) || !Memory::Read(s_Manager + 0x10, s_End)) {
                p_Out << "no door manager\n";
                return;
            }
            for (uintptr_t s_Entry = s_Begin; s_Entry < s_End && s_End - s_Begin < 8 * 4096; s_Entry += 8) {
                uintptr_t s_Door = 0, s_Flags = 0;
                int32_t s_State = 0;
                uint8_t s_Bits = 0;
                float s_Trans[3] = {};
                Memory::Read(s_Entry, s_Door);
                Memory::Read(s_Door + 0x344, s_State);
                if (Memory::Read(s_Door + 0x238, s_Flags) && s_Flags) {
                    Memory::Read(s_Flags + 8, s_Bits);
                }
                Memory::Read(s_Door + 0x20 + 36, s_Trans);
                char s_Text[200];
                snprintf(s_Text, sizeof(s_Text), "%llx %s state %d flags %02x pos %.1f %.1f %.1f\n", static_cast<unsigned long long>(s_Door),
                         Memory::ClassName(s_Door).c_str(), s_State, s_Bits, s_Trans[0], s_Trans[1], s_Trans[2]);
                p_Out << s_Text;
            }
            return;
        }

        if (s_Command == "netsystems") {
            auto* s_Mask = reinterpret_cast<uint64_t*>(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + 0x3195250);
            std::string s_Switch;
            int s_Id = -1;
            s_Words >> s_Switch >> s_Id;
            if ((s_Switch == "on" || s_Switch == "off") && s_Id >= 0 && s_Id < 128) {
                const uint64_t s_Bit = 1ull << (s_Id % 64);
                s_Mask[s_Id / 64] = s_Switch == "on" ? s_Mask[s_Id / 64] | s_Bit : s_Mask[s_Id / 64] & ~s_Bit;
            }
            for (int i = 0; i < 128; ++i) {
                if (s_Mask[i / 64] >> (i % 64) & 1) {
                    p_Out << i << " ";
                }
            }
            p_Out << "\n";
            return;
        }

        if (s_Command == "detach") {
            int s_Slot = -1;
            std::string s_Key;
            s_Words >> s_Slot >> s_Key;
            p_Out << (Items::Detach(s_Slot, strtoull(s_Key.c_str(), nullptr, 16)) ? "detached\n" : "no such item\n");
            return;
        }

        if (s_Command == "drop") {
            int s_Slot = -1;
            std::string s_Key;
            s_Words >> s_Slot >> s_Key;
            p_Out << (Items::Drop(s_Slot, strtoull(s_Key.c_str(), nullptr, 16)) ? "dropped\n" : "no such item\n");
            return;
        }

        if (s_Command == "watchdrop") {
            Items::g_WatchNextDrop = true;
            p_Out << "watching the next item another player drops; unwatch to see its writers\n";
            return;
        }

        if (s_Command == "freeze") {
            g_Freeze = true;
            p_Out << "freezing until " << FilePath(".thaw") << " appears\n";
            return;
        }

        if (s_Command == "players") {
            for (const auto& s_Line : Players::Describe()) {
                p_Out << s_Line << "\n";
            }
            return;
        }

        std::string s_Expression;
        s_Words >> s_Expression;
        uintptr_t s_Address;

        if (s_Command == "call") {
            uintptr_t s_Function, s_Args[4] = {}, s_Result;
            std::string s_Arg;

            if (!Address(s_Expression, s_Function, p_Out)) {
                return;
            }

            for (int i = 0; i < 4 && s_Words >> s_Arg; ++i) {
                if (!Address(s_Arg, s_Args[i], p_Out)) {
                    return;
                }
            }

            if (!Memory::Call(s_Function, s_Args, s_Result)) {
                p_Out << "error: faulted\n";
                return;
            }

            char s_Text[64];
            snprintf(s_Text, sizeof(s_Text), "%#llx\n", static_cast<unsigned long long>(s_Result));
            p_Out << s_Text;
            return;
        }

        if (s_Command == "scan") {
            if (!Address(s_Expression, s_Address, p_Out)) {
                return;
            }

            for (const auto s_Found : Scan(s_Address)) {
                p_Out << "exe+" << std::hex << s_Found - reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) << std::dec << "\n";
            }
            return;
        }

        if (s_Command == "path") {
            if (Address(s_Expression, s_Address, p_Out)) {
                EntityPath(s_Address, p_Out);
            }
            return;
        }

        if (s_Command == "unhook" && s_Expression == "all") {
            Probe::UnhookAll();
            p_Out << "unhooked all\n";
            return;
        }

        // export <module> <name>: an exported function's address, for hooking
        // code outside the game (the Steam API's interfaces).
        if (s_Command == "export") {
            std::string s_Name;
            s_Words >> s_Name;
            const HMODULE s_Module = GetModuleHandleA(s_Expression.c_str());
            const FARPROC s_Function = s_Module ? GetProcAddress(s_Module, s_Name.c_str()) : nullptr;
            char s_Text[64];
            snprintf(s_Text, sizeof(s_Text), "%p", reinterpret_cast<void*>(s_Function));
            p_Out << (s_Function ? s_Text : "error: not found") << "\n";
            return;
        }

        if (s_Command == "spawn") {
            if (s_Expression == "place") {
                Spawn::PlaceAgain();
                p_Out << "placing again\n";
                return;
            }
            for (const auto& s_Line : Spawn::Describe()) {
                p_Out << s_Line << "\n";
            }
            return;
        }

        if (s_Command == "hook" || s_Command == "unhook") {
            if (Address(s_Expression, s_Address, p_Out)) {
                p_Out << (s_Command == "hook" ? Probe::Hook(s_Address) : Probe::Unhook(s_Address)) << "\n";
            }
            return;
        }

        if (s_Command != "read" && s_Command != "write" && s_Command != "class" && s_Command != "where") {
            p_Out << "error: unknown command\n";
            return;
        }

        if (!Address(s_Expression, s_Address, p_Out)) {
            return;
        }

        char s_Text[128];

        if (s_Command == "class") {
            const auto s_Name = Memory::ClassName(s_Address);
            p_Out << (s_Name.empty() ? "no RTTI" : s_Name) << "\n";
        }
        else if (s_Command == "where") {
            p_Out << Where(s_Address) << "\n";
        }
        else if (s_Command == "read") {
            size_t s_Size = 64;
            s_Words >> s_Size;
            s_Size = s_Size > 4096 ? 4096 : s_Size;
            std::vector<uint8_t> s_Bytes(s_Size);

            if (!Memory::Read(s_Address, s_Bytes.data(), s_Size)) {
                p_Out << "error: cannot read\n";
                return;
            }

            for (size_t i = 0; i < s_Size; i += 16) {
                snprintf(s_Text, sizeof(s_Text), "%016llx:", static_cast<unsigned long long>(s_Address + i));
                p_Out << s_Text;

                for (size_t j = i; j < i + 16 && j < s_Size; ++j) {
                    snprintf(s_Text, sizeof(s_Text), " %02x", s_Bytes[j]);
                    p_Out << s_Text;
                }

                p_Out << "\n";
            }
        }
        else {
            std::string s_Hex, s_Part;
            while (s_Words >> s_Part) {
                s_Hex += s_Part;
            }

            std::vector<uint8_t> s_Bytes;
            for (size_t i = 0; i + 1 < s_Hex.size(); i += 2) {
                s_Bytes.push_back(static_cast<uint8_t>(strtoul(s_Hex.substr(i, 2).c_str(), nullptr, 16)));
            }

            if (s_Bytes.empty() || s_Hex.size() % 2) {
                p_Out << "error: give an even number of hex digits\n";
                return;
            }

            p_Out << (Memory::Write(s_Address, s_Bytes.data(), s_Bytes.size()) ? "written\n" : "error: cannot write\n");
        }
    }
}

void Commands::Update(float p_Seconds) {
    static float s_Since = 0.f;
    s_Since += p_Seconds;

    if (s_Since < 0.2f) {
        return;
    }

    s_Since = 0.f;

    const auto s_InFile = FilePath(".cmd");
    if (s_InFile.empty() || GetFileAttributesA(s_InFile.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return;
    }

    std::vector<std::string> s_Lines;
    {
        std::ifstream s_In(s_InFile);
        std::string s_Line;

        while (std::getline(s_In, s_Line)) {
            if (!s_Line.empty() && s_Line.back() == '\r') {
                s_Line.pop_back();
            }
            s_Lines.push_back(s_Line);
        }
    }

    DeleteFileA(s_InFile.c_str());

    std::ostringstream s_Out;
    for (const auto& s_Line : s_Lines) {
        Run(s_Line, s_Out);
    }
    s_Out << "-- done\n";

    std::ofstream(FilePath(".out"), std::ios::app) << s_Out.str();

    // Holds the game's main thread (and with it most of the game) while a
    // build runs; at most ten minutes. The main thread owns the game window:
    // messages other threads send it (the swapchain's among them) are still
    // handled, posted ones wait until the game runs again.
    if (g_Freeze) {
        g_Freeze = false;
        const auto s_Thaw = FilePath(".thaw");
        DeleteFileA(s_Thaw.c_str());
        Log("[CoopProbe] frozen");

        const ULONGLONG s_End = GetTickCount64() + 10 * 60 * 1000;
        while (GetTickCount64() < s_End && GetFileAttributesA(s_Thaw.c_str()) == INVALID_FILE_ATTRIBUTES) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_SENDMESSAGE);
            MSG s_Message;
            PeekMessageA(&s_Message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        }

        DeleteFileA(s_Thaw.c_str());
        Log("[CoopProbe] thawed");
    }
}
