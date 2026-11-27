#include "HitmanUpdate.h"

#include "Heroes.h"

#include "Players.h"

#include <Glacier/ZSpatialEntity.h>

#include <MinHook.h>
#include <Windows.h>

#include <atomic>
#include <intrin.h>
#include <cstdio>
#include <cstring>
#include <tuple>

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

    // HITMAN3.exe 3.290.1: a Hitman's flags (ZHitman5+0xE28) mix movement
    // bits, which 0x1402EB6C0 (ZHitman5*) derives from its current movement
    // mode (+0xAA0, type at +0x28; bit 0x10000000: type 4, the mode in slot
    // 4 of +0xAA8, whose entity at +0xD0 ICharacterMovementState vf65 hands
    // out only while the bit is set) on every mode change, with state from
    // elsewhere. ZHeroGameStateReplicator's read (slot 17; its Hitman at
    // +0x88) overwrites the whole word with the controlling machine's, so a
    // remote Hitman's movement bits describe its owner's mode, not the one
    // this machine simulates. The host's copy in mode 4 (which also sets
    // +0xC39 from the mode's flags) then got an empty entity from vf65 in the
    // overlap and agility checks and faulted. After each read the movement
    // bits are derived again from the local mode.
    constexpr uintptr_t c_HeroStateReadRva = 0xEBD80;
    constexpr uintptr_t c_MovementFlagsRva = 0x2EB6C0;
    using Read_t = void(__fastcall*)(uintptr_t p_Replicator, void* p_Stream);
    Read_t g_OriginalHeroStateRead = nullptr;

    void __fastcall OnHeroStateRead(uintptr_t p_Replicator, void* p_Stream) {
        g_OriginalHeroStateRead(p_Replicator, p_Stream);
        const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        const uintptr_t s_Hitman = *reinterpret_cast<uintptr_t*>(p_Replicator + 0x88);
        if (s_Hitman) {
            reinterpret_cast<void(__fastcall*)(uintptr_t)>(s_Game + c_MovementFlagsRva)(s_Hitman);
        }
    }

    // Distinct call stacks that changed the traced slot's transform.
    constexpr int c_MaxTraces = 16;
    constexpr int c_TraceFrames = 6;
    struct Trace {
        void* m_Frames[c_TraceFrames];
        int m_Count;
        int m_Hits;
        float m_Last[3]; // the position after its latest write
    };
    Trace g_Traces[c_MaxTraces];
    std::atomic<int> g_TraceCount { 0 };
    std::atomic<int> g_Trace { -1 }; // the slot whose transform changes are traced

    // HITMAN3.exe 3.290.1: ZEntityPropertyReplica reading received property
    // values (slot 17) and applying interpolated ones each tick (slot 11); the
    // replica's entity ref is at +0x60.
    constexpr uintptr_t c_PropertyReadRva = 0x1002180;
    constexpr uintptr_t c_PropertyTickRva = 0x1002840;
    Update_t g_OriginalPropertyRead = nullptr;
    Update_t g_OriginalPropertyTick = nullptr;
    std::atomic<int> g_PropertyReads { 0 };
    std::atomic<int> g_PropertyTicks { 0 };

    // HITMAN3.exe 3.290.1: how far between samples an interpolated property
    // has to be before the sample is applied as is instead of blended in.
    constexpr uintptr_t c_InterpolationThresholdRva = 0x1FB9398;
    std::atomic<int> g_Snap { -1 }; // the slot whose replicated properties are applied as is

    bool IsSlotEntity(void* p_Replica, int p_Slot) {
        if (p_Slot < 0) {
            return false;
        }

        void* s_Object = *reinterpret_cast<void**>(static_cast<char*>(p_Replica) + 0x60);
        return s_Object && s_Object == Players::EntityRef(p_Slot);
    }

    bool IsTracedEntity(void* p_Replica) {
        return IsSlotEntity(p_Replica, g_Trace);
    }

    void __fastcall OnPropertyRead(void* p_Replica, void* p_B, void* p_C, void* p_D) {
        if (IsTracedEntity(p_Replica)) {
            ++g_PropertyReads;
        }
        g_OriginalPropertyRead(p_Replica, p_B, p_C, p_D);
    }

    void __fastcall OnPropertyTick(void* p_Replica, void* p_B, void* p_C, void* p_D) {
        if (IsTracedEntity(p_Replica)) {
            ++g_PropertyTicks;
        }

        if (!IsSlotEntity(p_Replica, g_Snap)) {
            g_OriginalPropertyTick(p_Replica, p_B, p_C, p_D);
            return;
        }

        auto* s_Threshold = reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + c_InterpolationThresholdRva);
        const float s_Saved = *s_Threshold;
        *s_Threshold = 0.f;
        g_OriginalPropertyTick(p_Replica, p_B, p_C, p_D);
        *s_Threshold = s_Saved;
    }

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

    struct UpdateCall {
        void* m_Hitman;
        void* m_A;
        void* m_B;
        void* m_C;
    };

    void RunUpdate(void* p_Call) {
        const auto& s_Call = *static_cast<UpdateCall*>(p_Call);
        g_Original(s_Call.m_Hitman, s_Call.m_A, s_Call.m_B, s_Call.m_C);
    }

    void __fastcall OnUpdate(void* p_Hitman, void* p_A, void* p_B, void* p_C) {
        const int s_Slot = SlotOf(p_Hitman);
        ++g_Calls[s_Slot];

        if (s_Slot == g_Skip) {
            return;
        }

        t_UpdatingSlot = s_Slot;
        // What a Hitman's update writes to or reads from the AI's hero
        // (close combat's AISET 0x138, say) is about that Hitman: on the
        // host another player's runs with their knowledge node as the hero.
        UpdateCall s_Call { p_Hitman, p_A, p_B, p_C };
        if (!Heroes::RunWithHero(s_Slot, &RunUpdate, &s_Call)) {
            g_Original(p_Hitman, p_A, p_B, p_C);
        }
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
        Trace* s_Hit = nullptr;
        const int s_Traced = g_Trace;
        if (s_Traced >= 0 && p_Spatial == Players::Spatial(s_Traced)) {
            void* s_Frames[c_TraceFrames];
            const int s_Count = RtlCaptureStackBackTrace(1, c_TraceFrames, s_Frames, nullptr);
            const int s_Known = g_TraceCount < c_MaxTraces ? g_TraceCount.load() : c_MaxTraces;
            bool s_Found = false;

            for (int i = 0; i < s_Known && !s_Found; ++i) {
                if (g_Traces[i].m_Count == s_Count && !memcmp(g_Traces[i].m_Frames, s_Frames, s_Count * sizeof(void*))) {
                    ++g_Traces[i].m_Hits;
                    s_Hit = &g_Traces[i];
                    s_Found = true;
                }
            }

            if (!s_Found && s_Known < c_MaxTraces) {
                auto& s_Trace = g_Traces[g_TraceCount++];
                memcpy(s_Trace.m_Frames, s_Frames, sizeof(s_Frames));
                s_Trace.m_Count = s_Count;
                s_Trace.m_Hits = 1;
                s_Hit = &s_Trace;
            }
        }

        g_OriginalTransformChanged(p_Spatial, p_B, p_C, p_D);

        if (s_Hit) {
            const auto s_World = static_cast<ZSpatialEntity*>(p_Spatial)->GetObjectToWorldMatrix();
            s_Hit->m_Last[0] = s_World.Trans.x;
            s_Hit->m_Last[1] = s_World.Trans.y;
            s_Hit->m_Last[2] = s_World.Trans.z;
        }
    }
}

void HitmanUpdate::Install() {
    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));

    // The threshold is a constant in read-only data; snapping changes it.
    DWORD s_Protect;
    VirtualProtect(reinterpret_cast<void*>(s_Game + c_InterpolationThresholdRva), sizeof(float), PAGE_READWRITE, &s_Protect);
    const auto s_Update = reinterpret_cast<void*>(s_Game + c_HitmanUpdateRva);
    const auto s_SetTransform = reinterpret_cast<void*>(s_Game + c_SetTransformRva);

    if (MH_CreateHook(s_Update, reinterpret_cast<void*>(&OnUpdate), reinterpret_cast<void**>(&g_Original)) != MH_OK ||
        MH_QueueEnableHook(s_Update) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the Hitman update");
    }

    const auto s_TransformChanged = reinterpret_cast<void*>(s_Game + c_TransformChangedRva);
    if (MH_CreateHook(s_TransformChanged, reinterpret_cast<void*>(&OnTransformChanged), reinterpret_cast<void**>(&g_OriginalTransformChanged)) != MH_OK ||
        MH_QueueEnableHook(s_TransformChanged) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the transform change");
    }

    for (const auto [s_Rva, s_Detour, s_Original] : {
             std::tuple { c_PropertyReadRva, reinterpret_cast<void*>(&OnPropertyRead), &g_OriginalPropertyRead },
             std::tuple { c_PropertyTickRva, reinterpret_cast<void*>(&OnPropertyTick), &g_OriginalPropertyTick },
         }) {
        const auto s_Target = reinterpret_cast<void*>(s_Game + s_Rva);
        if (MH_CreateHook(s_Target, s_Detour, reinterpret_cast<void**>(s_Original)) != MH_OK || MH_QueueEnableHook(s_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook a property replica method");
        }
    }

    const auto s_HeroStateRead = reinterpret_cast<void*>(s_Game + c_HeroStateReadRva);
    if (MH_CreateHook(s_HeroStateRead, reinterpret_cast<void*>(&OnHeroStateRead), reinterpret_cast<void**>(&g_OriginalHeroStateRead)) != MH_OK ||
        MH_QueueEnableHook(s_HeroStateRead) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the hero game state read");
    }

    if (MH_CreateHook(s_SetTransform, reinterpret_cast<void*>(&OnSetTransform), reinterpret_cast<void**>(&g_OriginalSetTransform)) != MH_OK ||
        MH_QueueEnableHook(s_SetTransform) != MH_OK) {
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
    s_Lines.push_back("traced slot's property replica: " + std::to_string(g_PropertyReads.exchange(0)) + " reads, " +
                      std::to_string(g_PropertyTicks.exchange(0)) + " ticks");

    const auto s_Game = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    const int s_Traces = g_TraceCount < c_MaxTraces ? g_TraceCount.load() : c_MaxTraces;
    for (int i = 0; i < s_Traces; ++i) {
        char s_Position[64];
        snprintf(s_Position, sizeof(s_Position), " to %.1f %.1f %.1f:", g_Traces[i].m_Last[0], g_Traces[i].m_Last[1], g_Traces[i].m_Last[2]);
        std::string s_Line = "transform change x" + std::to_string(g_Traces[i].m_Hits) + s_Position;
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

void HitmanUpdate::Snap(int p_Slot) {
    g_Snap = p_Slot;
}
