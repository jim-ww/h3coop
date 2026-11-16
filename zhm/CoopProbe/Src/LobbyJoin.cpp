#include "LobbyJoin.h"

#include "Logging.h"

#include <Windows.h>

#include <cstring>

namespace {
    constexpr int c_GameLobbyJoinRequested = 333;
    constexpr int c_AllFriends = 0xFFFF;

    // Steam API structures, packed as steam_api64 packs them on x64.
    struct GameLobbyJoinRequested {
        uint64_t m_SteamIdLobby;
        uint64_t m_SteamIdFriend;
    };

    struct FriendGameInfo {
        uint64_t m_GameId;
        uint32_t m_GameIp;
        uint16_t m_GamePort;
        uint16_t m_QueryPort;
        uint64_t m_SteamIdLobby;
    };

    using RegisterCallback_t = void(__cdecl*)(void* p_Callback, int p_Id);
    using SteamFriends_t = void*(__cdecl*)();
    using GetFriendCount_t = int(__cdecl*)(void* p_Self, int p_Flags);
    using GetFriendByIndex_t = uint64_t(__cdecl*)(void* p_Self, int p_Index, int p_Flags);
    using GetFriendGamePlayed_t = bool(__cdecl*)(void* p_Self, uint64_t p_SteamId, FriendGameInfo* p_Info);
    using GetFriendPersonaName_t = const char*(__cdecl*)(void* p_Self, uint64_t p_SteamId);

    RegisterCallback_t g_RegisterCallback = nullptr;
    void* g_JoinCallback = nullptr;

    void __cdecl OnRegisterCallback(void* p_Callback, int p_Id) {
        if (p_Id == c_GameLobbyJoinRequested) {
            g_JoinCallback = p_Callback;
            Logger::Info("[CoopProbe] caught the game's lobby join callback");
        }

        g_RegisterCallback(p_Callback, p_Id);
    }

    // Points the game's import of a function at a replacement and returns the
    // original.
    void* PatchImport(const char* p_Dll, const char* p_Function, void* p_Replacement) {
        auto* s_Base = reinterpret_cast<uint8_t*>(GetModuleHandleA(nullptr));
        auto* s_Dos = reinterpret_cast<IMAGE_DOS_HEADER*>(s_Base);
        auto* s_Nt = reinterpret_cast<IMAGE_NT_HEADERS*>(s_Base + s_Dos->e_lfanew);
        const auto& s_Dir = s_Nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];

        for (auto* s_Import = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(s_Base + s_Dir.VirtualAddress);
             s_Import->Name; ++s_Import) {
            if (_stricmp(reinterpret_cast<const char*>(s_Base + s_Import->Name), p_Dll) != 0) {
                continue;
            }

            auto* s_Names = reinterpret_cast<IMAGE_THUNK_DATA*>(s_Base + s_Import->OriginalFirstThunk);
            auto* s_Addresses = reinterpret_cast<IMAGE_THUNK_DATA*>(s_Base + s_Import->FirstThunk);

            for (; s_Names->u1.AddressOfData; ++s_Names, ++s_Addresses) {
                if (IMAGE_SNAP_BY_ORDINAL(s_Names->u1.Ordinal)) {
                    continue;
                }

                const auto* s_Name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(s_Base + s_Names->u1.AddressOfData);
                if (strcmp(s_Name->Name, p_Function) != 0) {
                    continue;
                }

                void* s_Original = reinterpret_cast<void*>(s_Addresses->u1.Function);
                DWORD s_Protect;
                VirtualProtect(&s_Addresses->u1.Function, sizeof(void*), PAGE_READWRITE, &s_Protect);
                s_Addresses->u1.Function = reinterpret_cast<ULONGLONG>(p_Replacement);
                VirtualProtect(&s_Addresses->u1.Function, sizeof(void*), s_Protect, &s_Protect);
                return s_Original;
            }
        }

        return nullptr;
    }

    template <typename T>
    T SteamApi(const char* p_Name) {
        return reinterpret_cast<T>(GetProcAddress(GetModuleHandleA("steam_api64.dll"), p_Name));
    }
}

void LobbyJoin::Install() {
    g_RegisterCallback = reinterpret_cast<RegisterCallback_t>(
        PatchImport("steam_api64.dll", "SteamAPI_RegisterCallback", reinterpret_cast<void*>(&OnRegisterCallback))
    );

    if (!g_RegisterCallback) {
        Logger::Warn("[CoopProbe] could not hook SteamAPI_RegisterCallback, joining lobbies will not work");
    }
}

bool LobbyJoin::HasCallback() {
    return g_JoinCallback != nullptr;
}

std::vector<LobbyJoin::Player> LobbyJoin::PlayersInLobbies() {
    std::vector<Player> s_Players;

    const auto s_SteamFriends = SteamApi<SteamFriends_t>("SteamAPI_SteamFriends_v018");
    const auto s_GetFriendCount = SteamApi<GetFriendCount_t>("SteamAPI_ISteamFriends_GetFriendCount");
    const auto s_GetFriendByIndex = SteamApi<GetFriendByIndex_t>("SteamAPI_ISteamFriends_GetFriendByIndex");
    const auto s_GetFriendGamePlayed = SteamApi<GetFriendGamePlayed_t>("SteamAPI_ISteamFriends_GetFriendGamePlayed");
    const auto s_GetFriendPersonaName = SteamApi<GetFriendPersonaName_t>("SteamAPI_ISteamFriends_GetFriendPersonaName");

    if (!s_SteamFriends || !s_GetFriendCount || !s_GetFriendByIndex || !s_GetFriendGamePlayed || !s_GetFriendPersonaName) {
        return s_Players;
    }

    void* s_Friends = s_SteamFriends();
    if (!s_Friends) {
        return s_Players;
    }

    const int s_Count = s_GetFriendCount(s_Friends, c_AllFriends);

    for (int i = 0; i < s_Count; ++i) {
        const uint64_t s_Id = s_GetFriendByIndex(s_Friends, i, c_AllFriends);
        FriendGameInfo s_Info {};

        if (!s_GetFriendGamePlayed(s_Friends, s_Id, &s_Info) || !s_Info.m_SteamIdLobby) {
            continue;
        }

        const char* s_Name = s_GetFriendPersonaName(s_Friends, s_Id);
        s_Players.push_back({ s_Id, s_Info.m_SteamIdLobby, s_Name ? s_Name : "" });
    }

    return s_Players;
}

void LobbyJoin::Join(const Player& p_Player) {
    if (!g_JoinCallback) {
        return;
    }

    Logger::Info("[CoopProbe] joining {}'s lobby {}", p_Player.m_Name, p_Player.m_LobbyId);

    GameLobbyJoinRequested s_Request { p_Player.m_LobbyId, p_Player.m_SteamId };

    // CCallbackBase vtable as MSVC lays it out: Run(void*, bool, SteamAPICall_t),
    // Run(void*), GetCallbackSizeBytes(). Run(void*) calls the game's handler.
    using Run_t = void(__fastcall*)(void* p_Self, void* p_Param);
    const auto s_Run = (*static_cast<Run_t**>(g_JoinCallback))[1];
    s_Run(g_JoinCallback, &s_Request);
}
