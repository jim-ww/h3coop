#pragma once

// The interface between CoopProbe, the SDK plugin that stays loaded, and
// CoopCore, which CoopProbe loads from mods/coop/CoopCore.dll and reloads
// whenever that file changes. Everything the core changes in the game it
// undoes in CoopCore_Unload; an unloaded core stays in memory, so hooks it
// disabled stay safe for threads still running them.
struct CoopHost {
    // The game's GameLobbyJoinRequested_t callback, caught at startup, or null.
    void* m_JoinCallback;
};

using CoopCoreLoad_t = void (*)(const CoopHost* p_Host);
using CoopCoreUnload_t = void (*)();
using CoopCoreFrame_t = void (*)(float p_Seconds);
using CoopCoreDrawMenu_t = void (*)();
using CoopCoreDrawUI_t = void (*)(bool p_HasFocus);
