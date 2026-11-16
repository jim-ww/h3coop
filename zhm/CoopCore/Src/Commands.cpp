#include "Commands.h"

#include "HitmanUpdate.h"
#include "Items.h"
#include "Log.h"
#include "Memory.h"
#include "Players.h"
#include "Probe.h"
#include "Types.h"
#include "Watch.h"

#include <Globals.h>

#include <Windows.h>

#include <cmath>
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
    // build runs; at most ten minutes.
    if (g_Freeze) {
        g_Freeze = false;
        const auto s_Thaw = FilePath(".thaw");
        DeleteFileA(s_Thaw.c_str());
        Log("[CoopProbe] frozen");

        for (int i = 0; i < 6000 && GetFileAttributesA(s_Thaw.c_str()) == INVALID_FILE_ATTRIBUTES; ++i) {
            Sleep(100);
        }

        DeleteFileA(s_Thaw.c_str());
        Log("[CoopProbe] thawed");
    }
}
