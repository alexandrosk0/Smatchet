#ifndef SMATCHET_LUA_HOOK_GUARD_H
#define SMATCHET_LUA_HOOK_GUARD_H

// RAII Lua instruction-count timeout hook.
//
// Hoisted out of the src-private AppController_LuaBindings_detail.h so the
// timeout regression guard (tests/Lua/LuaTimeout.test.cpp, via
// tests/support/LuaHostFixture.h) installs THIS hook rather than a copy of it
// (DR29). The detail header still re-exports the name for the two binding TUs.
//
// The contract under test: lua_sethook(LUA_MASKCOUNT, count) + a hook body that
// raises an error, which — in the Lua-as-C++ build (CMakeLists.txt, LUAI_THROW
// = throw) — unwinds into sol2's pcall and surfaces as an invalid
// protected_function_result rather than a panic/abort. The uniform budget is
// 100000 instructions per docs/plans/active/applied/lua-recorded-cmd-list.md
// (§LuaHookGuard, Q7); the count is a parameter so tests can make the abort fire
// in milliseconds without changing the mechanism.

// GCC 13+ / sol2 v2.20.6: sol2 reaches for std::numeric_limits<std::size_t>::max
// without including <limits>. Mirror AppController.h's ordering (limits + cstdint
// BEFORE sol/sol.hpp) so this header is safe to include first.
#include <limits>
#include <cstdint>

#include <sol/sol.hpp>

#include "Lua/LuaWorkBudget.h" // RaiseLuaLimitError, LuaWorkCell

namespace smatchet {
namespace lua {

// Default instruction budget for one script/callback invocation.
constexpr int kLuaHookInstructionBudget = 100000;

/// True once RaiseLuaLimitError has stopped a script under the hook that is still installed: anything else
/// run on this state fails at once.
inline bool LuaLimitReached(lua_State* L) { return lua_gethook(L) != nullptr && lua_gethookcount(L) == 1; }

/// Limits everything run on the state for as long as the guard lives. Under a hook that is already
/// installed the guard does nothing: a script started from another one spends that script's budget, and
/// the outer limit is still there when the inner run ends.
struct LuaHookGuard {
    lua_State* L; // null when an outer hook was left in place
    // The state's budget for library work that runs inside one instruction (Lua/LuaWorkBudget.h); owned by the
    // Lua state. Null with L.
    LuaWorkCell* work = nullptr;

    explicit LuaHookGuard(sol::state& lua, int count = kLuaHookInstructionBudget, long long workBudget = kLuaWorkBudget)
        : L(lua_gethook(lua.lua_state()) == nullptr ? lua.lua_state() : nullptr) {
        if (L != nullptr) {
            // Before the hook goes in: creating the cell on a state's first run is host work.
            work = LuaWorkCellOf(L);
            work->remaining = workBudget;
            lua_sethook(
                L, [](lua_State* s, lua_Debug*) { RaiseLuaLimitError(s, "Script execution timeout exceeded."); },
                LUA_MASKCOUNT, count);
        }
    }

    ~LuaHookGuard() {
        if (L != nullptr) {
            lua_sethook(L, nullptr, 0, 0);
            work->remaining = kLuaWorkUnlimited;
        }
    }

    LuaHookGuard(const LuaHookGuard&) = delete;
    LuaHookGuard& operator=(const LuaHookGuard&) = delete;
};

/// `xpcall` that calls its message handler after the failed call has unwound. Lua's own calls it where the
/// error is raised, which for a limit error is inside the hook, where hooks are off and nothing limits the
/// handler. Scripts have no `debug` library, so they cannot see the difference.
inline int XpcallUnwindFirst(lua_State* L) {
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int args = lua_gettop(L) - 2;
    // (function, handler, args...) -> (function, handler, true, function, args...). `true` goes in before the
    // call: the results may leave no free slot on the stack.
    lua_pushboolean(L, 1);
    lua_pushvalue(L, 1);
    lua_rotate(L, 3, 2);
    if (lua_pcall(L, args, LUA_MULTRET, 0) == LUA_OK) {
        return lua_gettop(L) - 2;
    }
    lua_pushboolean(L, 0);
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 4); // the error
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        lua_pop(L, 1);
        lua_pushliteral(L, "error in error handling"); // as Lua's own xpcall for a handler that keeps failing
    }
    return 2;
}

/// Replaces the global `xpcall`. Call once per state, after the base library is opened.
inline void InstallLimitedXpcall(sol::state& lua) {
    lua_pushcfunction(lua.lua_state(), &XpcallUnwindFirst);
    lua_setglobal(lua.lua_state(), "xpcall");
}

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_LUA_HOOK_GUARD_H
