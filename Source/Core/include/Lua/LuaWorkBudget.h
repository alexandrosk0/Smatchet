#ifndef SMATCHET_LUA_WORK_BUDGET_H
#define SMATCHET_LUA_WORK_BUDGET_H

// A work limit for the Lua library functions that loop inside one instruction.
//
// The instruction hook (Lua/LuaHookGuard.h) counts Lua instructions. A library function is one instruction
// however long it runs, so the hook says nothing about a pattern match, a plain-text search, a table sort or a
// table.move / insert / remove / concat over a long range. Those loops charge this budget instead: one unit is
// a few nanoseconds of work. A run that spends its budget is stopped the way the instruction hook stops one.
//
// Not covered: a call whose time is in proportion to the memory it reads or builds (string.rep, upper, `..`,
// a compare of two long strings). The memory limit caps one such call, not a run that repeats it.
//
// Included by the Lua library sources the build patches (cmake/SmatchetLuaWorkBudget.cmake) and by the host,
// so it uses the Lua C API only: no sol2.

#include <climits>

#include "lauxlib.h"
#include "lua.h"

namespace smatchet {
namespace lua {

/// What one script or callback run may spend. About a tenth of a second of the slowest loop charged.
constexpr long long kLuaWorkBudget = 16LL * 1024 * 1024;

/// The value while no limited run is in progress: host work on the state is never stopped.
constexpr long long kLuaWorkUnlimited = LLONG_MAX;

/// Stops the running script with `message`. The instruction hook, if one is installed, then fires at every
/// instruction, so a script that catches the error with pcall is stopped again at its next step.
inline void RaiseLuaLimitError(lua_State* L, const char* message) {
    lua_sethook(L, lua_gethook(L), LUA_MASKCOUNT, 1);
    luaL_error(L, "%s", message);
}

/// The work left for the current run of one Lua state. Never negative.
struct LuaWorkCell {
    long long remaining;
};

/// The cell of the state `L` belongs to, created unlimited on first use. Lua owns it and keeps it for the
/// life of the state, so the pointer stays valid until the state closes. Needs two free stack slots, which
/// every C function has on entry.
inline LuaWorkCell* LuaWorkCellOf(lua_State* L) {
    static const char kRegistryKey[] = "smatchet.lua.work";
    lua_getfield(L, LUA_REGISTRYINDEX, kRegistryKey);
    void* found = lua_touserdata(L, -1);
    lua_pop(L, 1);
    if (found == nullptr) {
        found = lua_newuserdata(L, sizeof(LuaWorkCell));
        static_cast<LuaWorkCell*>(found)->remaining = kLuaWorkUnlimited;
        lua_setfield(L, LUA_REGISTRYINDEX, kRegistryKey);
    }
    return static_cast<LuaWorkCell*>(found);
}

/// `count` steps of `weight` units each. Saturates, so a range a script made up cannot wrap to a small charge.
inline unsigned long long LuaWorkUnits(long long count, unsigned int weight) {
    if (count <= 0 || weight == 0u) {
        return 0ULL;
    }
    const unsigned long long steps = static_cast<unsigned long long>(count);
    return steps > ULLONG_MAX / weight ? ULLONG_MAX : steps * weight;
}

constexpr char kLuaWorkLimitMessage[] = "Script execution timeout exceeded.";

/// The hook a run has once its work budget is spent: it stops the script at every instruction.
inline void LuaWorkStopHook(lua_State* L, lua_Debug* /*ar*/) { RaiseLuaLimitError(L, kLuaWorkLimitMessage); }

/// Spends `units` of the run's budget, and stops the script when that is more than is left. Once the budget
/// is spent every later charge stops the script too, a charge of zero included, and a script that catches the
/// error with pcall is stopped again at its next instruction.
inline void ChargeLuaWork(lua_State* L, LuaWorkCell* cell, unsigned long long units) {
    if (units < static_cast<unsigned long long>(cell->remaining)) {
        cell->remaining -= static_cast<long long>(units);
        return;
    }
    cell->remaining = 0;
    if (lua_gethook(L) != nullptr) {
        // The installed hook may not raise by itself (an automation job's does not), so it is replaced.
        lua_sethook(L, &LuaWorkStopHook, LUA_MASKCOUNT, 1);
    }
    luaL_error(L, "%s", kLuaWorkLimitMessage);
}

/// Limits the library work of everything run on the state for as long as the scope lives, then lifts the
/// limit again. Not nestable: the instruction guards that own one never nest (LuaHookGuard).
class LuaWorkScope {
  public:
    LuaWorkScope(lua_State* L, long long budget) : cell_(LuaWorkCellOf(L)) { cell_->remaining = budget; }
    ~LuaWorkScope() { cell_->remaining = kLuaWorkUnlimited; }
    LuaWorkScope(const LuaWorkScope&) = delete;
    LuaWorkScope& operator=(const LuaWorkScope&) = delete;

  private:
    LuaWorkCell* cell_; // owned by the Lua state
};

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_LUA_WORK_BUDGET_H
