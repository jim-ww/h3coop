#include "Types.h"

#include <Glacier/Reflection.h>
#include <Glacier/ZTypeRegistry.h>
#include <Globals.h>

#include <Windows.h>

#include <cstdio>
#include <fstream>

namespace {
    std::string Quote(const char* p_Text) {
        std::string s_Out = "\"";

        for (const char* c = p_Text ? p_Text : ""; *c; ++c) {
            if (*c == '"' || *c == '\\') {
                s_Out += '\\';
                s_Out += *c;
            }
            else if (static_cast<unsigned char>(*c) < 0x20) {
                char s_Escape[8];
                snprintf(s_Escape, sizeof(s_Escape), "\\u%04x", *c);
                s_Out += s_Escape;
            }
            else {
                s_Out += *c;
            }
        }

        return s_Out + "\"";
    }

    const char* NameOf(const STypeID* p_Type) {
        const IType* s_Info = p_Type ? p_Type->GetTypeInfo() : nullptr;
        return s_Info && s_Info->pszTypeName ? s_Info->pszTypeName : "";
    }

    // An offset into HITMAN3.exe, or the absolute address outside it.
    std::string Code(const void* p_Function) {
        const auto s_Base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        const auto s_Address = reinterpret_cast<uintptr_t>(p_Function);
        char s_Text[32];
        snprintf(s_Text, sizeof(s_Text), "\"%#llx\"",
                 static_cast<unsigned long long>(s_Address > s_Base ? s_Address - s_Base : s_Address));
        return s_Text;
    }

    void WriteClass(std::ostream& p_Out, const IClassType* p_Class) {
        p_Out << ",\"properties\":[";
        for (uint16_t i = 0; i < p_Class->m_nProperties; ++i) {
            const auto& s_Property = p_Class->m_pProperties[i];
            p_Out << (i ? "," : "") << "{\"name\":" << Quote(s_Property.m_pszPropertyName)
                << ",\"id\":" << s_Property.m_nPropertyID
                << ",\"offset\":" << s_Property.m_propertyInfo.m_nExtraData
                << ",\"flags\":" << s_Property.m_propertyInfo.m_Flags
                << ",\"type\":" << Quote(NameOf(s_Property.m_propertyInfo.m_Type)) << "}";
        }

        p_Out << "],\"bases\":[";
        for (uint16_t i = 0; i < p_Class->m_nBaseClasses; ++i) {
            const auto& s_Base = p_Class->m_pBaseClasses[i];
            p_Out << (i ? "," : "") << "{\"type\":" << Quote(NameOf(s_Base.m_Type)) << ",\"offset\":" << s_Base.m_nOffset << "}";
        }

        p_Out << "],\"interfaces\":[";
        for (uint16_t i = 0; i < p_Class->m_nInterfaces; ++i) {
            const auto& s_Interface = p_Class->m_pInterfaces[i];
            p_Out << (i ? "," : "") << "{\"type\":" << Quote(NameOf(s_Interface.type)) << ",\"offset\":" << s_Interface.nOffset << "}";
        }

        p_Out << "],\"constructors\":[";
        for (uint16_t i = 0; i < p_Class->m_nConstructors; ++i) {
            p_Out << (i ? "," : "") << Code(reinterpret_cast<const void*>(p_Class->m_pConstructors[i].m_mfp.__pfn));
        }

        p_Out << "],\"pins\":[";
        for (uint16_t i = 0; i < p_Class->m_nInputPins; ++i) {
            const auto& s_Pin = p_Class->m_pInputPins[i];
            p_Out << (i ? "," : "") << "{\"id\":" << s_Pin.m_nPinID
                << ",\"function\":" << Code(reinterpret_cast<const void*>(s_Pin.m_InputPinInfo.m_functor.func.__pfn))
                << ",\"invoker\":" << Code(reinterpret_cast<const void*>(s_Pin.m_InputPinInfo.m_functor.pfInvoke)) << "}";
        }

        p_Out << "]";
    }

    void WriteEnum(std::ostream& p_Out, const IEnumType* p_Enum) {
        p_Out << ",\"items\":[";
        bool s_First = true;

        for (const auto& s_Item : p_Enum->items) {
            p_Out << (s_First ? "" : ",") << "{\"name\":" << Quote(s_Item.szName) << ",\"value\":" << s_Item.nValue << "}";
            s_First = false;
        }

        p_Out << "]";
    }
}

std::string Types::Dump(const char* p_Path) {
    if (!Globals::TypeRegistry || !*Globals::TypeRegistry) {
        return "error: no type registry";
    }

    std::ofstream s_Out(p_Path);
    if (!s_Out) {
        return std::string("error: cannot write ") + p_Path;
    }

    int s_Types = 0, s_Classes = 0, s_Enums = 0;
    s_Out << "{\"types\":[";

    for (const auto& s_Pair : (*Globals::TypeRegistry)->m_types) {
        const IType* s_Info = s_Pair.second ? s_Pair.second->GetTypeInfo() : nullptr;
        if (!s_Info) {
            continue;
        }

        s_Out << (s_Types ? ",\n" : "\n") << "{\"name\":" << Quote(s_Pair.first.c_str())
            << ",\"size\":" << s_Info->m_nTypeSize << ",\"flags\":" << s_Info->m_nTypeInfoFlags;

        if (s_Info->IsClass()) {
            WriteClass(s_Out, reinterpret_cast<const IClassType*>(s_Info));
            ++s_Classes;
        }
        else if (s_Info->IsEnum()) {
            WriteEnum(s_Out, reinterpret_cast<const IEnumType*>(s_Info));
            ++s_Enums;
        }

        s_Out << "}";
        ++s_Types;
    }

    s_Out << "\n]}\n";

    char s_Summary[128];
    snprintf(s_Summary, sizeof(s_Summary), "wrote %d types (%d classes, %d enums) to %s", s_Types, s_Classes, s_Enums, p_Path);
    return s_Summary;
}
