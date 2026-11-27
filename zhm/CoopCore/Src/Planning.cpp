#include "Planning.h"

#include "Log.h"
#include "Logging.h"
#include "Memory.h"
#include "Players.h"

#include <MinHook.h>
#include <Windows.h>

#include <algorithm>
#include <cstring>

namespace {
    // HITMAN3.exe 3.290.1: the game mode decides how a multiplayer session
    // starts: its lobby, the game mode (ZGameModeNormal, ZGameModeSniper,
    // ZGameModeVersus) that switches the network systems on, and the
    // "gamemode" the session is registered with. It is set by
    // 0x140F112A0 (&0x14318B4E0, index: 0 normal, 1 sniper, 2 versus) when
    // the UI enters a game mode's pages, and by the multiplayer lobby page
    // from its "gamemode" argument. The planning page controller
    // (ZPlanningPageControllerEntity vf41, 0x140B53510, when the page opens;
    // its arguments at +0x60) reads that argument but only acts on versus.
    //
    // Co-op only works in the sniper game mode, and "Play co-op" opens the
    // multiplayer planning page from a normal mission's planning page, in the
    // normal mode: the lobby was never created, so "Invite player" stayed
    // disabled (or, without the argument, the session started as "normal"
    // with no contract and failed). The link passes gamemode "sniper"; when a
    // planning page opens with it, the game mode is set as the lobby page
    // would.
    constexpr uintptr_t c_PlanningOpenedRva = 0xB53510;
    constexpr uintptr_t c_SetGameModeRva = 0xF112A0;
    constexpr uintptr_t c_GameModesRva = 0x318B4E0;
    constexpr uintptr_t c_ArgumentRva = 0x5BF80; // (args, const ZString* key) -> ZVariant*
    constexpr uintptr_t c_StringTypeRva = 0x2379880;
    constexpr uintptr_t c_PageArguments = 0x60;
    constexpr int c_SniperMode = 1;

    struct ZStringView {
        uint32_t m_Size; // top bits: flags
        uint32_t m_Pad;
        const char* m_Chars;
    };

    using Opened_t = void*(__fastcall*)(uintptr_t p_Controller, void* p_A, void* p_B, void* p_C);
    Opened_t g_Opened = nullptr;

    uintptr_t Game() {
        return reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    }

    // The page's "gamemode" argument is "sniper".
    bool WantsSniper(uintptr_t p_Controller) {
        static const char c_Key[] = "gamemode";
        ZStringView s_Key { static_cast<uint32_t>(sizeof(c_Key) - 1) | 0x80000000u, 0, c_Key };
        uintptr_t s_Variant = 0;
        if (!Memory::Call(Game() + c_ArgumentRva, { p_Controller + c_PageArguments, reinterpret_cast<uintptr_t>(&s_Key), 0, 0 }, s_Variant) ||
            !s_Variant) {
            return false;
        }

        uintptr_t s_Type = 0, s_Data = 0;
        ZStringView s_Value {};
        if (!Memory::Read(s_Variant, s_Type) || s_Type != Game() + c_StringTypeRva || !Memory::Read(s_Variant + 8, s_Data) || !s_Data ||
            !Memory::Read(s_Data, s_Value) || !s_Value.m_Chars) {
            return false;
        }

        char s_Text[8] = {};
        const size_t s_Size = s_Value.m_Size & 0x3FFFFFFF;
        return s_Size == 6 && Memory::Read(reinterpret_cast<uintptr_t>(s_Value.m_Chars), s_Text, 6) && !memcmp(s_Text, "sniper", 6);
    }

    // The active game mode's index (its object at +0x88, vf20), or -1.
    int CurrentMode() {
        uintptr_t s_Mode = 0, s_VTable = 0, s_Index = 0;
        if (!Memory::Read(Game() + c_GameModesRva + 0x88, s_Mode) || !s_Mode || !Memory::Read(s_Mode, s_VTable) || !s_VTable ||
            !Memory::Read(s_VTable + 0xA0, s_Index) || !s_Index) {
            return -1;
        }
        uintptr_t s_Result = 0;
        return Memory::Call(s_Index, { s_Mode, 0, 0, 0 }, s_Result) ? static_cast<int>(s_Result) : -1;
    }

    void SetMode(int p_Mode) {
        reinterpret_cast<void(__fastcall*)(uintptr_t, int)>(Game() + c_SetGameModeRva)(Game() + c_GameModesRva, p_Mode);
    }

    // Set before the page's own code, which sets up the lobby from the mode.
    // Entering the mode is what sets the lobby up: a co-op planning page
    // opened again (after picking a loadout item) while the mode was still
    // active got no lobby, so the mode is left and entered again. Not with
    // another player in the lobby, whom that would drop.
    void* __fastcall OnOpened(uintptr_t p_Controller, void* p_A, void* p_B, void* p_C) {
        if (WantsSniper(p_Controller)) {
            if (CurrentMode() == c_SniperMode && Players::RemotePlayers() == 0) {
                SetMode(0);
            }
            SetMode(c_SniperMode);
            Log("[CoopProbe] co-op planning: sniper game mode");
        }
        return g_Opened(p_Controller, p_A, p_B, p_C);
    }
}

namespace {
    // HITMAN3.exe 3.290.1: a planning page controller leaving its page
    // (ZPlanningPageController vf33) releases the game mode the page entered
    // (0x140BEB6E0: scope at controller+0x4A0, its mode at +0x48; the link
    // being followed: target page ZString at +0, "backward" at +0x41,
    // "clearcurrentpagecontext" at +0x45). With either flag set and the mode
    // still the requested one, the request goes back to none, the UI game
    // mode state leaves the sniper mode and the lobby is left: the host saw
    // the joined player disconnect.
    //
    // The co-op planning page's loadout tiles open their item lists with the
    // game's own action, which clears the page context (the plugin's version
    // of that action is not used on this page, whatever the page loads). An
    // item list always comes back to the page, so for the pages a planning
    // page's loadout opens the context is kept while the page holds a mode.
    constexpr uintptr_t c_PageLeaveRva = 0xBEB6E0;
    constexpr uintptr_t c_ScopeMode = 0x48;
    constexpr uintptr_t c_LinkClearContext = 0x45;
    constexpr const char* c_LoadoutPages[] = { "stashpoint", "selectagencypickup", "selectentrance" };

    using PageLeave_t = void(__fastcall*)(uintptr_t p_Scope, uintptr_t p_Link);
    PageLeave_t g_PageLeave = nullptr;

    void __fastcall OnPageLeave(uintptr_t p_Scope, uintptr_t p_Link) {
        int s_Mode = 0;
        ZStringView s_Page {};
        char s_Name[32] = {};
        const size_t s_Size = Memory::Read(p_Link, s_Page) ? s_Page.m_Size & 0x3FFFFFFF : 0;

        if (Memory::Read(p_Scope + c_ScopeMode, s_Mode) && s_Mode != 0 && s_Page.m_Chars && s_Size < sizeof(s_Name) &&
            Memory::Read(reinterpret_cast<uintptr_t>(s_Page.m_Chars), s_Name, s_Size) &&
            std::any_of(std::begin(c_LoadoutPages), std::end(c_LoadoutPages), [&](const char* p_Name) { return !strcmp(s_Name, p_Name); })) {
            uint8_t s_Clear = 0;
            if (Memory::Read(p_Link + c_LinkClearContext, s_Clear) && s_Clear) {
                s_Clear = 0;
                Memory::Write(p_Link + c_LinkClearContext, &s_Clear, 1);
                Log("[CoopProbe] co-op planning kept for {}", s_Name);
            }
        }

        g_PageLeave(p_Scope, p_Link);
    }
}

void Planning::Install() {
    {
        const auto s_Leave = reinterpret_cast<void*>(Game() + c_PageLeaveRva);
        if (MH_CreateHook(s_Leave, reinterpret_cast<void*>(&OnPageLeave), reinterpret_cast<void**>(&g_PageLeave)) != MH_OK ||
            MH_QueueEnableHook(s_Leave) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook the planning page leave");
        }
    }
    const auto s_Target = reinterpret_cast<void*>(Game() + c_PlanningOpenedRva);
    if (MH_CreateHook(s_Target, reinterpret_cast<void*>(&OnOpened), reinterpret_cast<void**>(&g_Opened)) != MH_OK ||
        MH_QueueEnableHook(s_Target) != MH_OK) {
        Logger::Warn("[CoopProbe] could not hook the planning page");
    }
}
