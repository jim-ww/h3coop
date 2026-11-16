#include "LobbyJoin.h"

#include "Logging.h"

#include <Windows.h>

#include <cstring>
#include <mutex>

namespace {
    constexpr int c_GameLobbyJoinRequested = 333;

    // Steam API structures, packed as steam_api64 packs them on x64.
    struct GameLobbyJoinRequested {
        uint64_t m_SteamIdLobby;
        uint64_t m_SteamIdFriend;
    };

    using RegisterCallback_t = void(__cdecl*)(void* p_Callback, int p_Id);
    using Interface_t = void*(__cdecl*)();
    using GetSteamId_t = uint64_t(__cdecl*)(void* p_Self);
    using DistanceFilter_t = void(__cdecl*)(void* p_Self, int p_Filter);
    using RequestLobbyList_t = uint64_t(__cdecl*)(void* p_Self);
    using IsApiCallCompleted_t = bool(__cdecl*)(void* p_Self, uint64_t p_Call, bool* p_Failed);
    using GetLobbyByIndex_t = uint64_t(__cdecl*)(void* p_Self, int p_Index);
    using GetLobbyOwner_t = uint64_t(__cdecl*)(void* p_Self, uint64_t p_Lobby);
    using GetFriendPersonaName_t = const char*(__cdecl*)(void* p_Self, uint64_t p_SteamId);

    constexpr int c_DistanceWorldwide = 3;
    constexpr int c_MaxLobbies = 50;

    RegisterCallback_t g_RegisterCallback = nullptr;
    void* g_JoinCallback = nullptr;

    std::mutex g_LobbiesMutex;
    std::vector<LobbyJoin::Lobby> g_Lobbies;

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
        s_Lobbies.push_back({ s_Lobby, s_Owner, s_Name ? s_Name : "" });
    }

    std::lock_guard s_Lock(g_LobbiesMutex);
    g_Lobbies = std::move(s_Lobbies);
}

std::vector<LobbyJoin::Lobby> LobbyJoin::Lobbies() {
    std::lock_guard s_Lock(g_LobbiesMutex);
    return g_Lobbies;
}

void LobbyJoin::Join(const Lobby& p_Lobby) {
    if (!g_JoinCallback) {
        return;
    }

    Logger::Info("[CoopProbe] joining {}'s lobby {}", p_Lobby.m_OwnerName, p_Lobby.m_LobbyId);

    GameLobbyJoinRequested s_Request { p_Lobby.m_LobbyId, p_Lobby.m_OwnerId };

    // CCallbackBase vtable as MSVC lays it out: Run(void*, bool, SteamAPICall_t),
    // Run(void*), GetCallbackSizeBytes(). Run(void*) calls the game's handler.
    using Run_t = void(__fastcall*)(void* p_Self, void* p_Param);
    const auto s_Run = (*static_cast<Run_t**>(g_JoinCallback))[1];
    s_Run(g_JoinCallback, &s_Request);
}
