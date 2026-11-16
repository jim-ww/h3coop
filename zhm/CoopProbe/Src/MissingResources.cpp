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

    using ReportMissing_t = void(__fastcall*)(void* p_Self, TArray<ZString>* p_Missing);
    ReportMissing_t g_Original = nullptr;

    void __fastcall OnReportMissing(void* p_Self, TArray<ZString>* p_Missing) {
        const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        const auto s_Caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - s_Game;

        Logger::Warn("[CoopProbe] the game reports {} missing resource(s) for the match (from HITMAN3.exe+{:#x}):",
                     p_Missing ? p_Missing->size() : 0, s_Caller);

        if (p_Missing) {
            for (auto& s_Path : *p_Missing) {
                Logger::Warn("[CoopProbe]   {}", std::string_view(s_Path.c_str(), s_Path.size()));
            }
        }

        const auto s_Loggers = GetLoggers();
        for (size_t i = 0; i < s_Loggers.Count; ++i) {
            s_Loggers.Loggers[i]->flush();
        }

        g_Original(p_Self, p_Missing);
    }
}

void MissingResources::Install() {
    const auto s_Target = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + c_ReportMissingRva);

    // The SDK has its own MinHook state in its DLL; this is a separate copy.
    MH_Initialize();

    if (MH_CreateHook(s_Target, reinterpret_cast<void*>(&OnReportMissing), reinterpret_cast<void**>(&g_Original)) != MH_OK ||
        MH_EnableHook(s_Target) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the missing resource report");
    }
}
