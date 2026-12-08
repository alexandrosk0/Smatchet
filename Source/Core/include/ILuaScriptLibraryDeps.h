#pragma once

// ILuaScriptLibraryDeps — the only AppController-side state LuaScriptLibraryService touches: the latched
// Lua scripts directory and the "open the Scripting window" request flag. Everything else the service
// uses (ConfigManager, the runtime asset directory, the consent core, the filesystem) is a process-wide
// static seam it calls directly.
// Implementer: AppController::Impl::LuaScriptLibraryDeps (AppControllerImpl.h), owned by
// AppController::Impl and declared BEFORE the service there, so it is built first and destroyed last.
// Fake: tests/support/FakeLuaScriptLibraryDeps.h.
// Threading: callable from the UI thread, the automation worker, the MCP worker and async command
// workers, exactly as the former AppController bodies were. LatchedLuaScriptsDirectory() is the same
// unsynchronised read of a string written once in Initialize (before any worker starts) that the old
// direct member read was; RequestScriptingWindowOpen() is an atomic store. The service never caches the
// directory, so the pre-Initialize fallback (#2144) and the Initialize latch behave as before.

#include <string>

class ILuaScriptLibraryDeps {
  public:
    virtual ~ILuaScriptLibraryDeps() = default;

    /// AppController's latched scripts directory: empty until Initialize assigns it (before that the
    /// service falls back to the runtime asset directory). Read on every call; never cached.
    virtual const std::string& LatchedLuaScriptsDirectory() const = 0;

    /// Ask the UI to open the Scripting window (AppController::ConsumeScriptingWindowRequest consumes it).
    virtual void RequestScriptingWindowOpen() = 0;
};
