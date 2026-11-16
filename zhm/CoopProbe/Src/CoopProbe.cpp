#include "CoopProbe.h"

#include "Logging.h"
#include "GuardedCalls.h"
#include "Players.h"
#include "MissingResources.h"

#include <Glacier/SGameUpdateEvent.h>
#include <Glacier/ZGameLoopManager.h>
#include <Glacier/ZServerProxyRoute.h>
#include <Glacier/ZString.h>
#include <Globals.h>

#include <Windows.h>
#include <imgui.h>

#include <string>

namespace {
    // Logs are buffered; flush so each line survives a crash right after.
    void Flush() {
        const auto s_Loggers = GetLoggers();

        for (size_t i = 0; i < s_Loggers.Count; ++i) {
            s_Loggers.Loggers[i]->flush();
        }
    }

    template <typename... Args>
    void Log(spdlog::format_string_t<Args...> p_Format, const Args&... p_Args) {
        Logger::Info(p_Format, p_Args...);
        Flush();
    }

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

    // Logs one stack frame as module+offset.
    void LogFrame(int p_Index, uintptr_t p_Address) {
        HMODULE s_Module = nullptr;
        GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(p_Address), &s_Module
        );

        char s_Name[MAX_PATH] = "?";
        if (s_Module) {
            GetModuleFileNameA(s_Module, s_Name, MAX_PATH);
        }

        const char* s_Base = strrchr(s_Name, '\\');
        Log("[CoopProbe]   #{} {}+{:#x}", p_Index, s_Base ? s_Base + 1 : s_Name, p_Address - reinterpret_cast<uintptr_t>(s_Module));
    }

    // Logs access violations with the faulting call stack, so crashes can be
    // located from the log alone. The game handles a few of these itself, and
    // guarded calls fault every frame, so each faulting address is logged once;
    // the last one before a crash matters.
    LONG CALLBACK OnException(PEXCEPTION_POINTERS p_Info) {
        static void* s_Seen[64] = {};
        static int s_SeenCount = 0;

        if (p_Info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        void* s_Address = p_Info->ExceptionRecord->ExceptionAddress;
        for (int i = 0; i < s_SeenCount; ++i) {
            if (s_Seen[i] == s_Address) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
        }

        if (s_SeenCount == 64) {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        s_Seen[s_SeenCount++] = s_Address;
        const auto* s_Record = p_Info->ExceptionRecord;
        Log("[CoopProbe] access violation {} address {:#x}, stack:",
            s_Record->ExceptionInformation[0] == 1 ? "writing" : "reading", s_Record->ExceptionInformation[1]);

        CONTEXT s_Context = *p_Info->ContextRecord;

        for (int i = 0; i < 24 && s_Context.Rip; ++i) {
            LogFrame(i, s_Context.Rip);

            DWORD64 s_ImageBase;
            const auto s_Function = RtlLookupFunctionEntry(s_Context.Rip, &s_ImageBase, nullptr);

            if (!s_Function) {
                // A leaf function: the return address is on top of the stack.
                s_Context.Rip = *reinterpret_cast<DWORD64*>(s_Context.Rsp);
                s_Context.Rsp += 8;
                continue;
            }

            PVOID s_HandlerData;
            DWORD64 s_EstablisherFrame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, s_ImageBase, s_Context.Rip, s_Function, &s_Context, &s_HandlerData,
                             &s_EstablisherFrame, nullptr);
        }

        return EXCEPTION_CONTINUE_SEARCH;
    }
}

void CoopProbe::Init() {
    Hooks::ZDynamicObject_Set_ZDynamicObject->AddDetour(this, &CoopProbe::OnSet);
    Hooks::ZDynamicPageController_Expand->AddDetour(this, &CoopProbe::OnExpand);
    m_ExceptionHandler = AddVectoredExceptionHandler(1, OnException);
    LobbyJoin::Install();
    MissingResources::Install();
    GuardedCalls::Install();
}

void CoopProbe::OnEngineInitialized() {
    const ZMemberDelegate<CoopProbe, void(const SGameUpdateEvent&)> s_Delegate(this, &CoopProbe::OnFrameUpdate);
    Globals::GameLoopManager->RegisterFrameUpdate(s_Delegate, 1, EUpdateMode::eUpdateAlways);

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

void CoopProbe::OnFrameUpdate(const SGameUpdateEvent& p_UpdateEvent) {
    bool s_Refresh = false;

    if (m_ShowJoinWindow) {
        m_SinceLobbyRefresh += p_UpdateEvent.m_RealTimeDelta.ToSeconds();
        s_Refresh = m_SinceLobbyRefresh >= 3.f;
        if (s_Refresh) {
            m_SinceLobbyRefresh = 0.f;
        }
    }

    LobbyJoin::Update(s_Refresh);

    // The players overview, logged when it changes, checked every 2 s.
    m_SincePlayersLog += p_UpdateEvent.m_RealTimeDelta.ToSeconds();
    if (m_SincePlayersLog >= 2.f) {
        m_SincePlayersLog = 0.f;
        auto s_Players = Players::Describe();

        if (s_Players != m_LastPlayers) {
            for (const auto& s_Line : s_Players) {
                Log("[CoopProbe] {}", s_Line);
            }
            m_LastPlayers = std::move(s_Players);
        }
    }

    std::optional<LobbyJoin::Lobby> s_Join;

    {
        std::lock_guard s_Lock(m_JoinMutex);
        s_Join.swap(m_PendingJoin);
    }

    if (s_Join) {
        LobbyJoin::Join(*s_Join);
    }
}

void CoopProbe::OnDrawMenu() {
    if (ImGui::Button("Co-op: join a lobby")) {
        m_ShowJoinWindow = !m_ShowJoinWindow;
    }

    if (ImGui::Button("Co-op: players")) {
        m_ShowPlayersWindow = !m_ShowPlayersWindow;
    }
}

void CoopProbe::OnDrawUI(bool p_HasFocus) {
    if (m_ShowPlayersWindow) {
        if (ImGui::Begin("Co-op: players", &m_ShowPlayersWindow)) {
            for (const auto& s_Line : Players::Describe()) {
                ImGui::TextUnformatted(s_Line.c_str());
            }
        }

        ImGui::End();
    }

    if (!m_ShowJoinWindow) {
        return;
    }

    if (ImGui::Begin("Co-op: join a lobby", &m_ShowJoinWindow)) {
        if (!LobbyJoin::HasCallback()) {
            ImGui::TextUnformatted("The game's lobby join callback was not caught; joining is unavailable.");
        }
        else {
            const auto s_Lobbies = LobbyJoin::Lobbies();

            if (s_Lobbies.empty()) {
                ImGui::TextUnformatted("No lobbies found yet. The host searches for players first; the list refreshes every few seconds.");
            }

            for (const auto& s_Lobby : s_Lobbies) {
                ImGui::PushID(static_cast<int>(s_Lobby.m_LobbyId));
                ImGui::Text("%s (lobby %llu)", s_Lobby.m_OwnerName.c_str(), static_cast<unsigned long long>(s_Lobby.m_LobbyId));
                ImGui::SameLine();

                if (ImGui::Button("Join")) {
                    std::lock_guard s_Lock(m_JoinMutex);
                    m_PendingJoin = s_Lobby;
                }

                ImGui::PopID();
            }
        }
    }

    ImGui::End();
}

CoopProbe::~CoopProbe() {
    const ZMemberDelegate<CoopProbe, void(const SGameUpdateEvent&)> s_Delegate(this, &CoopProbe::OnFrameUpdate);
    Globals::GameLoopManager->UnregisterFrameUpdate(s_Delegate, 1, EUpdateMode::eUpdateAlways);

    if (m_ExceptionHandler) {
        RemoveVectoredExceptionHandler(m_ExceptionHandler);
    }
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
