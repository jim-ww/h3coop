#include "CoopProbe.h"

#include "Logging.h"

#include <Glacier/ZObject.h>
#include <Glacier/ZString.h>

#include <string>

namespace {
    // ZObjectRef keeps its fields protected; the layout is type, then data.
    struct RawObjectRef {
        STypeID* m_pTypeID;
        void* m_pData;
    };

    const char* TypeName(const ZDynamicObject& p_Object) {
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
            Logger::Warn("[CoopProbe] broken value at {} (type {}), clearing it", p_Path, TypeName(p_Object));
            reinterpret_cast<RawObjectRef*>(const_cast<ZDynamicObject*>(&p_Object))->m_pTypeID = ZObjectRef::GetVoidType();
            return;
        }

        if (p_Depth > 0) {
            Logger::Info("[CoopProbe] {} : {}", p_Path, TypeName(p_Object));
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
}

void CoopProbe::Init() {
    Hooks::ZDynamicObject_Set_ZDynamicObject->AddDetour(this, &CoopProbe::OnSet);
}

DEFINE_PLUGIN_DETOUR(CoopProbe, ZDynamicObject*, OnSet, ZDynamicObject* th, const ZString& p_Key, const ZDynamicObject& p_Value) {
    if (p_Key == "pageData") {
        int s_Broken = 0;
        Walk(p_Value, "pageData", 3, s_Broken);
        Logger::Info("[CoopProbe] pageData checked, {} broken value(s)", s_Broken);

        // Logs are buffered; flush so they survive a crash right after.
        const auto s_Loggers = GetLoggers();

        for (size_t i = 0; i < s_Loggers.Count; ++i) {
            s_Loggers.Loggers[i]->flush();
        }
    }

    return HookResult<ZDynamicObject*>(HookAction::Continue());
}

DEFINE_ZHM_PLUGIN(CoopProbe);
