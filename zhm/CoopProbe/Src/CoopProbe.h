#pragma once

#include "IPluginInterface.h"

#include "LobbyJoin.h"

#include <Glacier/ZObject.h>

#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

class ZDynamicPageController;
struct SGameUpdateEvent;

// Works around co-op menu page data the game builds from destroyed objects:
// keeps a copy of the last planning response and stores it instead of a
// broken one. Lets a player join another's lobby from the SDK menu. Also logs
// crashes with their call stack.
class CoopProbe : public IPluginInterface {
public:
    ~CoopProbe() override;
    void Init() override;
    void OnEngineInitialized() override;
    void OnDrawMenu() override;
    void OnDrawUI(bool p_HasFocus) override;

private:
    void KeepPlanning(const ZDynamicObject& p_Page, const char* p_Source);
    void OnFrameUpdate(const SGameUpdateEvent& p_UpdateEvent);

    DECLARE_PLUGIN_DETOUR(CoopProbe, ZDynamicObject*, OnSet, ZDynamicObject* th, const ZString& p_Key, const ZDynamicObject& p_Value);
    DECLARE_PLUGIN_DETOUR(CoopProbe, void, OnExpand, ZDynamicPageController* th, ZDynamicObject& p_Data, void* a3, void* a4, void* a5);

    void* m_ExceptionHandler = nullptr;
    ZDynamicObject m_Planning;
    bool m_HasPlanning = false;

    bool m_ShowJoinWindow = false;
    bool m_ShowPlayersWindow = false;
    float m_SincePlayersLog = 0.f;
    std::vector<std::string> m_LastPlayers;
    std::mutex m_JoinMutex;
    std::optional<LobbyJoin::Lobby> m_PendingJoin; // joined on the next frame
    float m_SinceLobbyRefresh = 0.f;
};

DECLARE_ZHM_PLUGIN(CoopProbe)
