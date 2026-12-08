#pragma once

// Header-only fake for ILuaScriptLibraryDeps: a settable latched scripts directory and a counter of
// Scripting-window requests (atomic, so a threaded case can bump it off the test thread).

#include "ILuaScriptLibraryDeps.h"

#include <atomic>
#include <string>

namespace smatchet_tests {

class FakeLuaScriptLibraryDeps final : public ILuaScriptLibraryDeps {
  public:
    std::string LatchedDir;
    std::atomic<int> ScriptingWindowRequests{0};

    const std::string& LatchedLuaScriptsDirectory() const override { return LatchedDir; }
    void RequestScriptingWindowOpen() override { ScriptingWindowRequests.fetch_add(1); }
};

} // namespace smatchet_tests
