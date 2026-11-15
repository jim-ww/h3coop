#include "CoopProbe.h"

#include "Logging.h"

#include <Glacier/ZObject.h>
#include <Glacier/ZString.h>

#include <Windows.h>

#include <string>

namespace {
    // ZObjectRef keeps its fields protected; the layout is type, then data.
    struct RawObjectRef {
        STypeID* m_pTypeID;
        void* m_pData;
    };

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

    bool IsBroken(const ZDynamicObject& p_Object) {
        return p_Object.GetTypeID() && p_Object.GetTypeID() != ZObjectRef::GetVoidType() && !p_Object.GetData();
    }

    // Walks the value, logging its shape to the given depth and every broken
    // node at any depth. Broken nodes are turned into void values.
    void Walk(const ZDynamicObject& p_Object, const std::string& p_Path, int p_Depth, int& p_Broken) {
        if (IsBroken(p_Object)) {
            ++p_Broken;
            Log("[CoopProbe] broken value at {} (type {}), clearing it", p_Path, ObjectTypeName(p_Object));
            reinterpret_cast<RawObjectRef*>(const_cast<ZDynamicObject*>(&p_Object))->m_pTypeID = ZObjectRef::GetVoidType();
            return;
        }

        if (p_Depth > 0) {
            Log("[CoopProbe] {} : {} @ {}", p_Path, ObjectTypeName(p_Object), p_Object.GetData());
        }

        if (p_Object.IsObject()) {
            for (auto& s_Pair : *p_Object.As<TArray<SDynamicObjectKeyValuePair>>()) {
                Walk(s_Pair.value, p_Path + "." + s_Pair.sKey.c_str(), p_Depth - 1, p_Broken);
            }
        }
        else if (p_Object.IsArray()) {
            int s_Index = 0;

            for (auto& s_Item : *p_Object.As<TArray<ZDynamicObject>>()) {
                Walk(s_Item, p_Path + "[" + std::to_string(s_Index++) + "]", p_Depth - 1, p_Broken);
            }
        }
    }

    struct WalkArgs {
        const ZDynamicObject* m_pObject;
        int m_nBroken;
    };

    void WalkPageData(void* p_Args) {
        auto* s_Args = static_cast<WalkArgs*>(p_Args);
        Walk(*s_Args->m_pObject, "pageData", 4, s_Args->m_nBroken);
    }

    // Runs the walk so that a bad pointer is reported instead of crashing.
    bool GuardedWalk(WalkArgs& p_Args) {
        __try {
            WalkPageData(&p_Args);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
}

void CoopProbe::Init() {
    Hooks::ZDynamicObject_Set_ZDynamicObject->AddDetour(this, &CoopProbe::OnSet);
}

// Logs the call stack, with game frames as offsets into HITMAN3.exe.
void LogCallers() {
    void* s_Frames[24];
    const auto s_Count = RtlCaptureStackBackTrace(0, 24, s_Frames, nullptr);
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));

    for (USHORT i = 0; i < s_Count; ++i) {
        HMODULE s_Module = nullptr;
        GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCSTR>(s_Frames[i]), &s_Module
        );

        char s_Name[MAX_PATH] = "?";
        if (s_Module) {
            GetModuleFileNameA(s_Module, s_Name, MAX_PATH);
        }

        const char* s_Base = strrchr(s_Name, '\\');
        const auto s_Offset = reinterpret_cast<uintptr_t>(s_Frames[i]) - reinterpret_cast<uintptr_t>(s_Module);
        Log("[CoopProbe]   #{} {}+{:#x}{}", i, s_Base ? s_Base + 1 : s_Name, s_Offset,
            reinterpret_cast<uintptr_t>(s_Module) == s_Game ? " (game)" : "");
    }
}

DEFINE_PLUGIN_DETOUR(CoopProbe, ZDynamicObject*, OnSet, ZDynamicObject* th, const ZString& p_Key, const ZDynamicObject& p_Value) {
    if (p_Key == "pageData") {
        Log("[CoopProbe] set pageData on {}: {} @ {}", static_cast<void*>(th), ObjectTypeName(p_Value), p_Value.GetData());

        // A typed value whose data points into the first pages is a member of
        // a null object. Copying it crashes, so store an empty value instead.
        if (p_Value.GetTypeID() != ZObjectRef::GetVoidType() && reinterpret_cast<uintptr_t>(p_Value.GetData()) < 0x10000) {
            Log("[CoopProbe] pageData points into a null object, storing an empty value; called from:");
            LogCallers();
            const ZDynamicObject s_Empty;
            return HookResult<ZDynamicObject*>(HookAction::Return(), p_Hook->CallOriginal(th, p_Key, s_Empty));
        }

        WalkArgs s_Args { &p_Value, 0 };

        if (GuardedWalk(s_Args)) {
            Log("[CoopProbe] pageData checked, {} broken value(s)", s_Args.m_nBroken);
        }
        else {
            Log("[CoopProbe] pageData walk hit a bad pointer after the lines above");
        }
    }

    return HookResult<ZDynamicObject*>(HookAction::Continue());
}

DEFINE_ZHM_PLUGIN(CoopProbe);
