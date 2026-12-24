#pragma once

// The pane a script run belongs to: the one the user started it from, or the focused one when an MCP call began. The
// ticket reads of the `smatchet` and `tracker` modules go there, and so do the jobs the run starts, wherever the focus
// moves meanwhile. `smatchet.create_issue` refuses while another pane is focused. Commands run through
// `commands.invoke` still act on the focused pane. Kept per thread, because a run stays on the thread it started on.
// Null outside a job or a call (a draw callback, the console, a setup script), which means the focused pane.

#include "PendingActionTypes.h"

/// Defined in AppController_LuaBindings.cpp. Set it through LuaRunTargetScope.
extern thread_local const PendingActionTarget* g_luaRunTarget;

class LuaRunTargetScope {
  public:
    /// `target` must outlive the scope.
    explicit LuaRunTargetScope(const PendingActionTarget& target) : prev_(g_luaRunTarget) { g_luaRunTarget = &target; }
    ~LuaRunTargetScope() { g_luaRunTarget = prev_; }
    LuaRunTargetScope(const LuaRunTargetScope&) = delete;
    LuaRunTargetScope& operator=(const LuaRunTargetScope&) = delete;

  private:
    const PendingActionTarget* prev_;
};
