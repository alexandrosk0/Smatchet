#include "../support/TestEnvGuard.h"
#include "ConfigManager.h"

#include <doctest/doctest.h>

// Here and not in the Core suite: the setting exists only in builds with Lua.
TEST_CASE("the Scripts & Actions window reopens after a restart (#3072)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.ShowLuaAutomationWindow = !cfg.ShowLuaAutomationWindow;
    const bool want = cfg.ShowLuaAutomationWindow;
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().ShowLuaAutomationWindow == want);
}
