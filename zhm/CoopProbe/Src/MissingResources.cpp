#include "MissingResources.h"

#include "Logging.h"

#include <Glacier/TArray.h>
#include <Glacier/ZString.h>

#include <MinHook.h>
#include <Windows.h>
#include <intrin.h>

namespace {
    // HITMAN3.exe 3.290.1: reports missing resources for a match, taking the
    // list of missing resource paths.
    constexpr uintptr_t c_ReportMissingRva = 0xC56050;

    // HITMAN3.exe 3.290.1: lists the resources a match's contract needs, from
    // an object whose class we want to learn. An empty list makes a joining
    // game leave the match.
    constexpr uintptr_t c_RequiredResourcesRva = 0xD21870;

    // Both functions are called with more register arguments than they name;
    // the hooks pass all four through untouched.
    using ReportMissing_t = void(__fastcall*)(void* p_Self, TArray<ZString>* p_Missing, void* p_Arg3, void* p_Arg4);
    ReportMissing_t g_Original = nullptr;

    using RequiredResources_t = TArray<ZString>*(__fastcall*)(void* p_Source, TArray<ZString>* p_Out, void* p_Arg3, void* p_Arg4);
    RequiredResources_t g_OriginalRequired = nullptr;

    // The MSVC RTTI class name of a polymorphic object, or "?" if it has none.
    const char* ClassName(void* p_Object) {
        __try {
            const auto* s_Vtable = *static_cast<uintptr_t**>(p_Object);
            const auto s_Col = static_cast<const uint8_t*>(reinterpret_cast<void*>(s_Vtable[-1]));
            const auto s_Base = reinterpret_cast<uintptr_t>(s_Col) - *reinterpret_cast<const uint32_t*>(s_Col + 0x14);
            const auto s_TypeDescriptor = s_Base + *reinterpret_cast<const uint32_t*>(s_Col + 0x0C);
            return reinterpret_cast<const char*>(s_TypeDescriptor + 0x10);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return "?";
        }
    }

    // The lists hold 16-byte entries of a type not known yet (not strings), so
    // they are logged as raw words.
    void LogEntries(TArray<ZString>* p_List) {
        if (!p_List) {
            return;
        }

        for (auto& s_Entry : *p_List) {
            const auto* s_Words = reinterpret_cast<const uint64_t*>(&s_Entry);
            Logger::Info("[CoopProbe]   {:016x} {:016x}", s_Words[0], s_Words[1]);
        }
    }

    void Flush() {
        const auto s_Loggers = GetLoggers();
        for (size_t i = 0; i < s_Loggers.Count; ++i) {
            s_Loggers.Loggers[i]->flush();
        }
    }

    TArray<ZString>* __fastcall OnRequiredResources(void* p_Source, TArray<ZString>* p_Out, void* p_Arg3, void* p_Arg4) {
        const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        const auto s_Caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - s_Game;
        auto* s_Result = g_OriginalRequired(p_Source, p_Out, p_Arg3, p_Arg4);

        Logger::Info("[CoopProbe] required resources of {} @ {} (from HITMAN3.exe+{:#x}): {}",
                     ClassName(p_Source), p_Source, s_Caller, p_Out ? p_Out->size() : 0);

        LogEntries(p_Out);

        Flush();
        return s_Result;
    }

    void __fastcall OnReportMissing(void* p_Self, TArray<ZString>* p_Missing, void* p_Arg3, void* p_Arg4) {
        const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        const auto s_Caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - s_Game;

        Logger::Warn("[CoopProbe] the game reports {} missing resource(s) for the match (from HITMAN3.exe+{:#x}):",
                     p_Missing ? p_Missing->size() : 0, s_Caller);

        LogEntries(p_Missing);

        Flush();
        g_Original(p_Self, p_Missing, p_Arg3, p_Arg4);
    }
}

void MissingResources::Install() {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    const auto s_Report = reinterpret_cast<void*>(s_Game + c_ReportMissingRva);
    const auto s_Required = reinterpret_cast<void*>(s_Game + c_RequiredResourcesRva);

    // The SDK has its own MinHook state in its DLL; this is a separate copy.
    MH_Initialize();

    if (MH_CreateHook(s_Report, reinterpret_cast<void*>(&OnReportMissing), reinterpret_cast<void**>(&g_Original)) != MH_OK ||
        MH_EnableHook(s_Report) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the missing resource report");
    }

    if (MH_CreateHook(s_Required, reinterpret_cast<void*>(&OnRequiredResources), reinterpret_cast<void**>(&g_OriginalRequired)) != MH_OK ||
        MH_EnableHook(s_Required) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the required resources list");
    }
}
