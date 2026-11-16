#pragma once

#include "IPluginInterface.h"

#include "CoreApi.h"

#include <Glacier/ZObject.h>

#include <Windows.h>

#include <mutex>
#include <string>

class ZDynamicPageController;
struct SGameUpdateEvent;

// Works around co-op menu page data the game builds from destroyed objects:
// keeps a copy of the last planning response and stores it instead of a
// broken one. Catches the game's lobby join callback at startup. Everything
// else lives in CoopCore (see CoreApi.h), which this loads and reloads.
class CoopProbe : public IPluginInterface {
public:
    ~CoopProbe() override;
    void Init() override;
    void OnEngineInitialized() override;
    void OnDrawMenu() override;
    void OnDrawUI(bool p_HasFocus) override;

private:
    void KeepPlanning(const ZDynamicObject& p_Page, const char* p_Source);
    void LoadCore();
    void UnloadCore();
    void OnFrameUpdate(const SGameUpdateEvent& p_UpdateEvent);

    DECLARE_PLUGIN_DETOUR(CoopProbe, ZDynamicObject*, OnSet, ZDynamicObject* th, const ZString& p_Key, const ZDynamicObject& p_Value);
    DECLARE_PLUGIN_DETOUR(CoopProbe, void, OnExpand, ZDynamicPageController* th, ZDynamicObject& p_Data, void* a3, void* a4, void* a5);

    ZDynamicObject m_Planning;
    bool m_HasPlanning = false;

    HMODULE m_Core = nullptr;
    std::string m_CoreCopy;
    int m_CoreLoads = 0;
    FILETIME m_CoreTime {};
    float m_SinceCoreCheck = 0.f;
    std::mutex m_CoreMutex; // the UI draws on another thread
    CoopCoreUnload_t m_CoreUnload = nullptr;
    CoopCoreFrame_t m_CoreFrame = nullptr;
    CoopCoreDrawMenu_t m_CoreDrawMenu = nullptr;
    CoopCoreDrawUI_t m_CoreDrawUI = nullptr;
};

DECLARE_ZHM_PLUGIN(CoopProbe)
