#pragma once

#include "IPluginInterface.h"

#include <Glacier/ZObject.h>

class ZDynamicPageController;

// Works around co-op menu page data the game builds from destroyed objects:
// keeps a copy of the last planning response and stores it instead of a
// broken one. Also logs crashes with their call stack.
class CoopProbe : public IPluginInterface {
public:
    ~CoopProbe() override;
    void Init() override;
    void OnEngineInitialized() override;

private:
    void KeepPlanning(const ZDynamicObject& p_Page, const char* p_Source);

    DECLARE_PLUGIN_DETOUR(CoopProbe, ZDynamicObject*, OnSet, ZDynamicObject* th, const ZString& p_Key, const ZDynamicObject& p_Value);
    DECLARE_PLUGIN_DETOUR(CoopProbe, void, OnExpand, ZDynamicPageController* th, ZDynamicObject& p_Data, void* a3, void* a4, void* a5);

    void* m_ExceptionHandler = nullptr;
    ZDynamicObject m_Planning;
    bool m_HasPlanning = false;
};

DECLARE_ZHM_PLUGIN(CoopProbe)
