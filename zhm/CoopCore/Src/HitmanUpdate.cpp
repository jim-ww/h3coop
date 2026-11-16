#include "HitmanUpdate.h"

#include "Players.h"

#include <MinHook.h>
#include <Windows.h>

#include <atomic>
#include <intrin.h>
#include <cstdio>
#include <cstring>

#include "Log.h"

namespace {
    // HITMAN3.exe 3.290.1: the per-frame Hitman update, (ZHitman5*, ?).
    constexpr uintptr_t c_HitmanUpdateRva = 0x2E5770;

    // HITMAN3.exe 3.290.1: sets a transform from the Hitman update; its call
    // there returns to +0x2E6608.
    constexpr uintptr_t c_SetTransformRva = 0xF40750;
    constexpr uintptr_t c_SetTransformReturnRva = 0x2E6608;

    using Update_t = void(__fastcall*)(void* p_Hitman, void* p_A, void* p_B, void* p_C);
    Update_t g_Original = nullptr;
    Update_t g_OriginalSetTransform = nullptr;

    // HITMAN3.exe 3.290.1: propagates a spatial entity's new world transform;
    // every transform change ends up here.
    constexpr uintptr_t c_TransformChangedRva = 0xF419F0;
    Update_t g_OriginalTransformChanged = nullptr;

    // Distinct call stacks that changed the traced slot's transform.
    constexpr int c_MaxTraces = 16;
    constexpr int c_TraceFrames = 6;
    struct Trace {
        void* m_Frames[c_TraceFrames];
        int m_Count;
        int m_Hits;
    };
    Trace g_Traces[c_MaxTraces];
    std::atomic<int> g_TraceCount { 0 };
    std::atomic<int> g_Trace { -1 }; // the slot whose transform changes are traced

    thread_local int t_UpdatingSlot = -1;
    std::atomic<int> g_SkipTransform { -1 };
    std::atomic<int> g_TransformsSkipped { 0 };

    std::atomic<int> g_Calls[5] {}; // per slot, last for Hitmen not in a slot
    std::atomic<int> g_Skip { -1 };

    int SlotOf(void* p_Hitman) {
        for (int i = 0; i < 4; ++i) {
            if (Players::Hitman(i) == p_Hitman) {
                return i;
            }
        }
        return 4;
    }

    void __fastcall OnUpdate(void* p_Hitman, void* p_A, void* p_B, void* p_C) {
        const int s_Slot = SlotOf(p_Hitman);
        ++g_Calls[s_Slot];

        if (s_Slot == g_Skip) {
            return;
        }

        t_UpdatingSlot = s_Slot;
        g_Original(p_Hitman, p_A, p_B, p_C);
        t_UpdatingSlot = -1;
    }

    void __fastcall OnSetTransform(void* p_A, void* p_B, void* p_C, void* p_D) {
        static const uintptr_t s_Return = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + c_SetTransformReturnRva;

        if (t_UpdatingSlot >= 0 && t_UpdatingSlot == g_SkipTransform &&
            reinterpret_cast<uintptr_t>(_ReturnAddress()) == s_Return) {
            ++g_TransformsSkipped;
            return;
        }

        g_OriginalSetTransform(p_A, p_B, p_C, p_D);
    }

    void __fastcall OnTransformChanged(void* p_Spatial, void* p_B, void* p_C, void* p_D) {
        const int s_Traced = g_Trace;
        if (s_Traced >= 0 && p_Spatial == Players::Spatial(s_Traced)) {
            void* s_Frames[c_TraceFrames];
            const int s_Count = RtlCaptureStackBackTrace(1, c_TraceFrames, s_Frames, nullptr);
            const int s_Known = g_TraceCount < c_MaxTraces ? g_TraceCount.load() : c_MaxTraces;
            bool s_Found = false;

            for (int i = 0; i < s_Known && !s_Found; ++i) {
                if (g_Traces[i].m_Count == s_Count && !memcmp(g_Traces[i].m_Frames, s_Frames, s_Count * sizeof(void*))) {
                    ++g_Traces[i].m_Hits;
                    s_Found = true;
                }
            }

            if (!s_Found && s_Known < c_MaxTraces) {
                auto& s_Trace = g_Traces[g_TraceCount++];
                memcpy(s_Trace.m_Frames, s_Frames, sizeof(s_Frames));
                s_Trace.m_Count = s_Count;
                s_Trace.m_Hits = 1;
            }
        }

        g_OriginalTransformChanged(p_Spatial, p_B, p_C, p_D);
    }
}

void HitmanUpdate::Install() {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    const auto s_Update = reinterpret_cast<void*>(s_Game + c_HitmanUpdateRva);
    const auto s_SetTransform = reinterpret_cast<void*>(s_Game + c_SetTransformRva);

    if (MH_CreateHook(s_Update, reinterpret_cast<void*>(&OnUpdate), reinterpret_cast<void**>(&g_Original)) != MH_OK ||
        MH_EnableHook(s_Update) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the Hitman update");
    }

    const auto s_TransformChanged = reinterpret_cast<void*>(s_Game + c_TransformChangedRva);
    if (MH_CreateHook(s_TransformChanged, reinterpret_cast<void*>(&OnTransformChanged), reinterpret_cast<void**>(&g_OriginalTransformChanged)) != MH_OK ||
        MH_EnableHook(s_TransformChanged) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the transform change");
    }

    if (MH_CreateHook(s_SetTransform, reinterpret_cast<void*>(&OnSetTransform), reinterpret_cast<void**>(&g_OriginalSetTransform)) != MH_OK ||
        MH_EnableHook(s_SetTransform) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the transform setter");
    }
}

std::vector<std::string> HitmanUpdate::Report() {
    std::vector<std::string> s_Lines;

    for (int i = 0; i < 5; ++i) {
        char s_Line[64];
        snprintf(s_Line, sizeof(s_Line), "%s: %d updates", i < 4 ? ("slot " + std::to_string(i)).c_str() : "other Hitmen",
                 g_Calls[i].exchange(0));
        s_Lines.emplace_back(s_Line);
    }

    s_Lines.push_back("skipping slot " + std::to_string(g_Skip.load()) + ", transforms of slot " +
                      std::to_string(g_SkipTransform.load()) + " (" + std::to_string(g_TransformsSkipped.exchange(0)) + " skipped)");
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    const int s_Traces = g_TraceCount < c_MaxTraces ? g_TraceCount.load() : c_MaxTraces;
    for (int i = 0; i < s_Traces; ++i) {
        std::string s_Line = "transform change x" + std::to_string(g_Traces[i].m_Hits) + ":";
        for (int j = 0; j < g_Traces[i].m_Count; ++j) {
            char s_Frame[32];
            const auto s_Address = reinterpret_cast<uintptr_t>(g_Traces[i].m_Frames[j]);
            snprintf(s_Frame, sizeof(s_Frame), " %#llx", static_cast<unsigned long long>(s_Address - s_Game));
            s_Line += s_Frame;
        }
        s_Lines.push_back(std::move(s_Line));
    }

    return s_Lines;
}

void HitmanUpdate::Skip(int p_Slot) {
    g_Skip = p_Slot;
}

void HitmanUpdate::SkipTransform(int p_Slot) {
    g_SkipTransform = p_Slot;
}

void HitmanUpdate::TraceTransforms(int p_Slot) {
    g_TraceCount = 0;
    g_Trace = p_Slot;
}
