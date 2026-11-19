#include "LobbyJoin.h"

#include "CoreApi.h"

#include "Logging.h"

#include <Windows.h>

#include <cctype>
#include <mutex>

namespace {
    constexpr int c_GameLobbyJoinRequested = 333;

    // Steam API structures, packed as steam_api64 packs them on x64.
    struct GameLobbyJoinRequested {
        uint64_t m_SteamIdLobby;
        uint64_t m_SteamIdFriend;
    };

    using Interface_t = void*(__cdecl*)();
    using GetSteamId_t = uint64_t(__cdecl*)(void* p_Self);
    using DistanceFilter_t = void(__cdecl*)(void* p_Self, int p_Filter);
    using RequestLobbyList_t = uint64_t(__cdecl*)(void* p_Self);
    using IsApiCallCompleted_t = bool(__cdecl*)(void* p_Self, uint64_t p_Call, bool* p_Failed);
    using GetLobbyByIndex_t = uint64_t(__cdecl*)(void* p_Self, int p_Index);
    using GetLobbyOwner_t = uint64_t(__cdecl*)(void* p_Self, uint64_t p_Lobby);
    using GetFriendPersonaName_t = const char*(__cdecl*)(void* p_Self, uint64_t p_SteamId);
    using GetLobbyDataCount_t = int(__cdecl*)(void* p_Self, uint64_t p_Lobby);
    using GetLobbyDataByIndex_t = bool(__cdecl*)(void* p_Self, uint64_t p_Lobby, int p_Index, char* p_Key, int p_KeySize, char* p_Value,
                                                 int p_ValueSize);

    constexpr int c_DistanceWorldwide = 3;
    constexpr int c_MaxLobbies = 50;

    const CoopHost* g_Host = nullptr;

    std::mutex g_LobbiesMutex;
    std::vector<LobbyJoin::Lobby> g_Lobbies;

    template <typename T>
    T SteamApi(const char* p_Name) {
        return reinterpret_cast<T>(GetProcAddress(GetModuleHandleA("steam_api64.dll"), p_Name));
    }
}

void LobbyJoin::SetHost(const CoopHost* p_Host) {
    g_Host = p_Host;
}

bool LobbyJoin::HasCallback() {
    return g_Host && g_Host->m_JoinCallback;
}

void LobbyJoin::Update(bool p_Refresh) {
    static void* s_Matchmaking = nullptr;
    static void* s_Utils = nullptr;
    static void* s_Friends = nullptr;
    static void* s_User = nullptr;
    static uint64_t s_PendingCall = 0;

    if (!s_Matchmaking) {
        const auto s_GetMatchmaking = SteamApi<Interface_t>("SteamAPI_SteamMatchmaking_v009");
        const auto s_GetUtils = SteamApi<Interface_t>("SteamAPI_SteamUtils_v011");
        const auto s_GetFriends = SteamApi<Interface_t>("SteamAPI_SteamFriends_v018");
        const auto s_GetUser = SteamApi<Interface_t>("SteamAPI_SteamUser_v023");

        if (!s_GetMatchmaking || !s_GetUtils || !s_GetFriends || !s_GetUser) {
            return;
        }

        s_Matchmaking = s_GetMatchmaking();
        s_Utils = s_GetUtils();
        s_Friends = s_GetFriends();
        s_User = s_GetUser();

        if (!s_Matchmaking || !s_Utils || !s_Friends || !s_User) {
            s_Matchmaking = nullptr;
            return;
        }
    }

    if (!s_PendingCall) {
        if (p_Refresh) {
            SteamApi<DistanceFilter_t>("SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter")(
                s_Matchmaking, c_DistanceWorldwide
            );
            s_PendingCall = SteamApi<RequestLobbyList_t>("SteamAPI_ISteamMatchmaking_RequestLobbyList")(s_Matchmaking);
        }
        return;
    }

    bool s_Failed = false;
    if (!SteamApi<IsApiCallCompleted_t>("SteamAPI_ISteamUtils_IsAPICallCompleted")(s_Utils, s_PendingCall, &s_Failed)) {
        return;
    }

    s_PendingCall = 0;

    if (s_Failed) {
        return;
    }

    const auto s_GetLobbyByIndex = SteamApi<GetLobbyByIndex_t>("SteamAPI_ISteamMatchmaking_GetLobbyByIndex");
    const auto s_GetLobbyOwner = SteamApi<GetLobbyOwner_t>("SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    const auto s_GetName = SteamApi<GetFriendPersonaName_t>("SteamAPI_ISteamFriends_GetFriendPersonaName");
    const uint64_t s_Self = SteamApi<GetSteamId_t>("SteamAPI_ISteamUser_GetSteamID")(s_User);

    std::vector<Lobby> s_Lobbies;

    for (int i = 0; i < c_MaxLobbies; ++i) {
        const uint64_t s_Lobby = s_GetLobbyByIndex(s_Matchmaking, i);
        if (!s_Lobby) {
            break;
        }

        const uint64_t s_Owner = s_GetLobbyOwner(s_Matchmaking, s_Lobby);
        if (s_Owner == s_Self) {
            continue;
        }

        const char* s_Name = s_GetName(s_Friends, s_Owner);
        Lobby s_Entry { s_Lobby, s_Owner, s_Name ? s_Name : "", {}, {} };
        const auto s_GetDataCount = SteamApi<GetLobbyDataCount_t>("SteamAPI_ISteamMatchmaking_GetLobbyDataCount");
        const auto s_GetData = SteamApi<GetLobbyDataByIndex_t>("SteamAPI_ISteamMatchmaking_GetLobbyDataByIndex");
        const int s_Count = s_GetDataCount && s_GetData ? s_GetDataCount(s_Matchmaking, s_Lobby) : 0;
        for (int j = 0; j < s_Count && j < 64; ++j) {
            char s_Key[256] = {}, s_Value[1024] = {};
            if (!s_GetData(s_Matchmaking, s_Lobby, j, s_Key, sizeof(s_Key), s_Value, sizeof(s_Value))) {
                continue;
            }
            std::string s_Lower = s_Key;
            for (char& c : s_Lower) {
                c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            }
            if (s_Entry.m_Mission.empty() && *s_Value &&
                (s_Lower.find("contract") != std::string::npos || s_Lower.find("mission") != std::string::npos ||
                 s_Lower.find("title") != std::string::npos || s_Lower.find("location") != std::string::npos ||
                 s_Lower.find("scene") != std::string::npos)) {
                s_Entry.m_Mission = s_Value;
            }
            s_Entry.m_Data.emplace_back(s_Key, s_Value);
        }
        s_Lobbies.push_back(std::move(s_Entry));
    }

    std::lock_guard s_Lock(g_LobbiesMutex);
    g_Lobbies = std::move(s_Lobbies);
}

std::vector<LobbyJoin::Lobby> LobbyJoin::Lobbies() {
    std::lock_guard s_Lock(g_LobbiesMutex);
    return g_Lobbies;
}

void LobbyJoin::Join(const Lobby& p_Lobby) {
    if (!HasCallback()) {
        return;
    }

    void* s_Callback = g_Host->m_JoinCallback;

    Logger::Info("[CoopProbe] joining {}'s lobby {}", p_Lobby.m_OwnerName, p_Lobby.m_LobbyId);

    GameLobbyJoinRequested s_Request { p_Lobby.m_LobbyId, p_Lobby.m_OwnerId };

    // CCallbackBase vtable as MSVC lays it out: Run(void*, bool, SteamAPICall_t),
    // Run(void*), GetCallbackSizeBytes(). Run(void*) calls the game's handler.
    using Run_t = void(__fastcall*)(void* p_Self, void* p_Param);
    const auto s_Run = (*static_cast<Run_t**>(s_Callback))[1];
    s_Run(s_Callback, &s_Request);
}
