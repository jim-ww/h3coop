#include "CoopProbe.h"

#include "Log.h"

#include <Glacier/SGameUpdateEvent.h>
#include <Glacier/ZGameLoopManager.h>
#include <Glacier/ZServerProxyRoute.h>
#include <Glacier/ZString.h>
#include <Globals.h>

#include <Windows.h>

#include <string>

namespace {
    const char* ObjectTypeName(const ZDynamicObject& p_Object) {
        const auto* s_Type = p_Object.GetTypeID();

        if (!s_Type || !s_Type->GetTypeInfo() || !s_Type->GetTypeInfo()->pszTypeName) {
            return "<no type>";
        }

        return s_Type->GetTypeInfo()->pszTypeName;
    }

    bool IsVoid(const ZDynamicObject& p_Object) {
        return p_Object.GetTypeID() == ZObjectRef::GetVoidType();
    }

    bool PointsNowhere(const void* p_Pointer) {
        return reinterpret_cast<uintptr_t>(p_Pointer) < 0x10000;
    }

    const ZDynamicObject* Find(const ZDynamicObject& p_Object, std::string_view p_Key) {
        if (!p_Object.IsObject() || PointsNowhere(p_Object.GetData())) {
            return nullptr;
        }

        for (auto& s_Pair : *p_Object.As<TArray<SDynamicObjectKeyValuePair>>()) {
            if (std::string_view(s_Pair.sKey.c_str(), s_Pair.sKey.size()) == p_Key) {
                return &s_Pair.value;
            }
        }

        return nullptr;
    }

    // A planning page: {template, data: {Contract, ...}}.
    bool IsPlanning(const ZDynamicObject& p_Page) {
        const auto* s_Data = Find(p_Page, "data");
        return s_Data && Find(*s_Data, "Contract") && Find(*s_Data, "UserCentric");
    }

    // Counts values that have a type but point nowhere, and keys that are not
    // plain text. Either means the value was built from a destroyed object.
    void Check(const ZDynamicObject& p_Object, int& p_Broken) {
        if (IsVoid(p_Object)) {
            return;
        }

        if (PointsNowhere(p_Object.GetData())) {
            ++p_Broken;
            return;
        }

        if (p_Object.IsObject()) {
            for (auto& s_Pair : *p_Object.As<TArray<SDynamicObjectKeyValuePair>>()) {
                for (const char* c = s_Pair.sKey.c_str(); c && *c; ++c) {
                    if (*c < 0x20 || *c > 0x7e) {
                        ++p_Broken;
                        break;
                    }
                }

                Check(s_Pair.value, p_Broken);
            }
        }
        else if (p_Object.IsArray()) {
            for (auto& s_Item : *p_Object.As<TArray<ZDynamicObject>>()) {
                Check(s_Item, p_Broken);
            }
        }
    }

    struct CheckArgs {
        const ZDynamicObject* m_pObject;
        int m_nBroken;
    };

    void CheckThunk(void* p_Args) {
        auto* s_Args = static_cast<CheckArgs*>(p_Args);
        Check(*s_Args->m_pObject, s_Args->m_nBroken);
    }

    // True if the value is intact. A bad pointer met while checking counts as
    // broken instead of crashing.
    bool IsIntact(const ZDynamicObject& p_Object) {
        CheckArgs s_Args { &p_Object, 0 };

        __try {
            CheckThunk(&s_Args);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }

        return s_Args.m_nBroken == 0;
    }

    constexpr int c_GameLobbyJoinRequested = 333;

    using RegisterCallback_t = void(__cdecl*)(void* p_Callback, int p_Id);
    RegisterCallback_t g_RegisterCallback = nullptr;
    CoopHost g_Host {};

    void __cdecl OnRegisterCallback(void* p_Callback, int p_Id) {
        if (p_Id == c_GameLobbyJoinRequested) {
            g_Host.m_JoinCallback = p_Callback;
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

    std::string CorePath() {
        char s_Exe[MAX_PATH];
        GetModuleFileNameA(nullptr, s_Exe, MAX_PATH);
        std::string s_Path = s_Exe;
        return s_Path.substr(0, s_Path.find_last_of('\\') + 1) + "mods\\coop\\CoopCore.dll";
    }

    bool WriteTime(const std::string& p_Path, FILETIME& p_Time) {
        WIN32_FILE_ATTRIBUTE_DATA s_Data;

        if (!GetFileAttributesExA(p_Path.c_str(), GetFileExInfoStandard, &s_Data)) {
            return false;
        }

        p_Time = s_Data.ftLastWriteTime;
        return true;
    }
}

void CoopProbe::Init() {
    Hooks::ZDynamicObject_Set_ZDynamicObject->AddDetour(this, &CoopProbe::OnSet);
    Hooks::ZDynamicPageController_Expand->AddDetour(this, &CoopProbe::OnExpand);

    g_RegisterCallback = reinterpret_cast<RegisterCallback_t>(
        PatchImport("steam_api64.dll", "SteamAPI_RegisterCallback", reinterpret_cast<void*>(&OnRegisterCallback))
    );

    if (!g_RegisterCallback) {
        Logger::Warn("[CoopProbe] could not hook SteamAPI_RegisterCallback, joining lobbies will not work");
    }
}

void CoopProbe::OnEngineInitialized() {
    const ZMemberDelegate<CoopProbe, void(const SGameUpdateEvent&)> s_Delegate(this, &CoopProbe::OnFrameUpdate);
    Globals::GameLoopManager->RegisterFrameUpdate(s_Delegate, 1, EUpdateMode::eUpdateAlways);

    LoadCore();

    if (!Globals::ZProfileServerPageProxyBase_m_aRouteMap) {
        Log("[CoopProbe] no menu route map, planning data will not be kept");
        return;
    }

    for (auto& s_Pair : *Globals::ZProfileServerPageProxyBase_m_aRouteMap) {
        Log("[CoopProbe] menu route {} -> {}", s_Pair.first.c_str(), s_Pair.second->m_sUrl.c_str());

        if (std::string_view(s_Pair.first.c_str(), s_Pair.first.size()) != "planning") {
            continue;
        }

        // Keep a copy of every planning response as it arrives, while it is
        // still intact.
        const auto s_Original = s_Pair.second->m_fnExecute;
        s_Pair.second->m_fnExecute = [this, s_Original](
            const ZDynamicObject& p_Request,
            std::function<void(const ZDynamicObject&)> p_OkCb,
            std::function<void(int)> p_ErrorCb,
            ZAsyncContext* p_AsyncContext,
            const SHttpRequestBehavior& p_Behavior
        ) {
            const auto s_OkCb = [this, p_OkCb](const ZDynamicObject& p_Response) {
                KeepPlanning(p_Response, "planning response");
                p_OkCb(p_Response);
            };
            s_Original(p_Request, s_OkCb, p_ErrorCb, p_AsyncContext, p_Behavior);
        };
    }
}

void CoopProbe::LoadCore() {
    const auto s_Path = CorePath();

    if (!WriteTime(s_Path, m_CoreTime)) {
        Log("[CoopProbe] no core at {}", s_Path);
        return;
    }

    // Load a copy, so the build can replace the original while it runs.
    char s_Temp[MAX_PATH];
    GetTempPathA(MAX_PATH, s_Temp);
    m_CoreCopy = std::string(s_Temp) + "h3coop-core-" + std::to_string(GetCurrentProcessId()) + "-" +
        std::to_string(m_CoreLoads++) + ".dll";

    if (!CopyFileA(s_Path.c_str(), m_CoreCopy.c_str(), FALSE)) {
        Log("[CoopProbe] could not copy the core to {}", m_CoreCopy);
        return;
    }

    m_Core = LoadLibraryA(m_CoreCopy.c_str());
    if (!m_Core) {
        Log("[CoopProbe] could not load the core ({})", GetLastError());
        DeleteFileA(m_CoreCopy.c_str());
        return;
    }

    const auto s_Load = reinterpret_cast<CoopCoreLoad_t>(GetProcAddress(m_Core, "CoopCore_Load"));
    m_CoreUnload = reinterpret_cast<CoopCoreUnload_t>(GetProcAddress(m_Core, "CoopCore_Unload"));
    m_CoreFrame = reinterpret_cast<CoopCoreFrame_t>(GetProcAddress(m_Core, "CoopCore_Frame"));
    m_CoreDrawMenu = reinterpret_cast<CoopCoreDrawMenu_t>(GetProcAddress(m_Core, "CoopCore_DrawMenu"));
    m_CoreDrawUI = reinterpret_cast<CoopCoreDrawUI_t>(GetProcAddress(m_Core, "CoopCore_DrawUI"));

    if (!s_Load || !m_CoreUnload || !m_CoreFrame || !m_CoreDrawMenu || !m_CoreDrawUI) {
        Log("[CoopProbe] the core misses an entry point");
        FreeLibrary(m_Core);
        m_Core = nullptr;
        return;
    }

    s_Load(&g_Host);
}

void CoopProbe::UnloadCore() {
    if (!m_Core) {
        return;
    }

    // The old core stays in memory: game threads may still be running its
    // hooks, which it only disables.
    std::lock_guard s_Lock(m_CoreMutex);
    m_CoreUnload();
    m_Core = nullptr;
}

void CoopProbe::OnFrameUpdate(const SGameUpdateEvent& p_UpdateEvent) {
    const float s_Seconds = p_UpdateEvent.m_RealTimeDelta.ToSeconds();

    // Reload the core when a new build replaces it.
    m_SinceCoreCheck += s_Seconds;
    if (m_SinceCoreCheck >= 1.f) {
        m_SinceCoreCheck = 0.f;
        FILETIME s_Time;

        if (WriteTime(CorePath(), s_Time) && CompareFileTime(&s_Time, &m_CoreTime) != 0) {
            Log("[CoopProbe] core changed, reloading");
            UnloadCore();
            std::lock_guard s_Lock(m_CoreMutex);
            LoadCore();
        }
    }

    if (m_Core) {
        m_CoreFrame(s_Seconds);
    }
}

void CoopProbe::OnDrawMenu() {
    std::lock_guard s_Lock(m_CoreMutex);

    if (m_Core) {
        m_CoreDrawMenu();
    }
}

void CoopProbe::OnDrawUI(bool p_HasFocus) {
    std::lock_guard s_Lock(m_CoreMutex);

    if (m_Core) {
        m_CoreDrawUI(p_HasFocus);
    }
}

CoopProbe::~CoopProbe() {
    const ZMemberDelegate<CoopProbe, void(const SGameUpdateEvent&)> s_Delegate(this, &CoopProbe::OnFrameUpdate);
    Globals::GameLoopManager->UnregisterFrameUpdate(s_Delegate, 1, EUpdateMode::eUpdateAlways);
    UnloadCore();
}

void CoopProbe::KeepPlanning(const ZDynamicObject& p_Page, const char* p_Source) {
    if (!IsPlanning(p_Page) || !IsIntact(p_Page)) {
        return;
    }

    m_Planning = p_Page;
    m_HasPlanning = true;
    Log("[CoopProbe] kept planning data from {}", p_Source);
}

DEFINE_PLUGIN_DETOUR(CoopProbe, void, OnExpand, ZDynamicPageController* th, ZDynamicObject& p_Data, void* a3, void* a4, void* a5) {
    KeepPlanning(p_Data, "page expand");
    return HookResult<void>(HookAction::Continue());
}

DEFINE_PLUGIN_DETOUR(CoopProbe, ZDynamicObject*, OnSet, ZDynamicObject* th, const ZString& p_Key, const ZDynamicObject& p_Value) {
    if (p_Key != "pageData" || IsVoid(p_Value)) {
        return HookResult<ZDynamicObject*>(HookAction::Continue());
    }

    if (IsIntact(p_Value)) {
        KeepPlanning(p_Value, "pageData");
        return HookResult<ZDynamicObject*>(HookAction::Continue());
    }

    Log("[CoopProbe] pageData ({} @ {}) is built from a destroyed object, storing {}",
        ObjectTypeName(p_Value), p_Value.GetData(), m_HasPlanning ? "the kept planning data" : "an empty value");

    const ZDynamicObject s_Empty;
    return HookResult<ZDynamicObject*>(
        HookAction::Return(), p_Hook->CallOriginal(th, p_Key, m_HasPlanning ? m_Planning : s_Empty)
    );
}

DEFINE_ZHM_PLUGIN(CoopProbe);
