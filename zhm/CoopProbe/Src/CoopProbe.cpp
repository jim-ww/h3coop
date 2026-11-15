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

DEFINE_PLUGIN_DETOUR(CoopProbe, ZDynamicObject*, OnSet, ZDynamicObject* th, const ZString& p_Key, const ZDynamicObject& p_Value) {
    if (p_Key == "pageData") {
        Log("[CoopProbe] set pageData on {}: {} @ {}", static_cast<void*>(th), ObjectTypeName(p_Value), p_Value.GetData());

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
