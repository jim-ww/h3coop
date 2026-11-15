#pragma once

#include "IPluginInterface.h"

class ZDynamicObject;

// Logs the menu page data the game builds, and clears values that have a type
// but no data, which crash the engine when it copies them.
class CoopProbe : public IPluginInterface {
public:
    ~CoopProbe() override;
    void Init() override;

private:
    void* m_ExceptionHandler = nullptr;

    DECLARE_PLUGIN_DETOUR(CoopProbe, ZDynamicObject*, OnSet, ZDynamicObject* th, const ZString& p_Key, const ZDynamicObject& p_Value);
};

DECLARE_ZHM_PLUGIN(CoopProbe)
