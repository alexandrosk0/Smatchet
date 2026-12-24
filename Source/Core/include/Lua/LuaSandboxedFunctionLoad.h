#ifndef SMATCHET_LUA_SANDBOXED_FUNCTION_LOAD_H
#define SMATCHET_LUA_SANDBOXED_FUNCTION_LOAD_H

// Runs a script's bytes in a caller-built sandbox and hands back one function it defined.
// Header-only and free of AppController, so tests/Lua exercises this code itself.

// <limits> + <cstdint> before sol/sol.hpp: see LuaHookGuard.h.
#include <limits>
#include <cstdint>

#include <sol/sol.hpp>

#include "FieldEditAuditSource.h"
#include "Lua/LuaHookGuard.h"
#include "LuaScriptConsent.h"

#include <memory>
#include <string>

namespace smatchet {
namespace lua {

/// Keeps what a script assigns out of the main state: `_G` becomes the sandbox itself, and the standard
/// library tables the sandbox would share with the globals become copies. Library tables the caller already
/// put in the sandbox are left as they are. The host's own API tables stay shared.
inline void IsolateSandboxGlobals(sol::state& lua, sol::environment& sandbox) {
    sandbox["_G"] = sandbox;
    for (const std::string name : {"string", "table", "math", "os", "utf8", "coroutine"}) {
        const sol::object own = sandbox.raw_get<sol::object>(name);
        const sol::object shared = lua[name];
        if (own.get_type() != sol::type::lua_nil || shared.get_type() != sol::type::table) {
            continue;
        }
        sol::table copy = lua.create_table();
        for (const auto& entry : shared.as<sol::table>()) {
            copy[entry.first] = entry.second;
        }
        sandbox[name] = copy;
    }
}

/// Runs `scriptBytes` in `sandbox` under the instruction budget and returns the function the script
/// defined there as `fnName`; an invalid function with `outError` set when there is none.
///
/// The bytes are the ones the caller consent-checked: nothing here reads the file, `path` only labels
/// error messages. The lookup is raw, so a name the sandbox merely inherits from the globals is never
/// returned. The returned function keeps the sandbox alive as its environment. Only Lua source is
/// accepted, so what the user approved is what can be read. Ticket edits the script makes while it loads
/// are audited as made by Lua.
///
/// A script can reach this through a command it invokes. Its own hook is then already installed and is
/// left in place, so the load spends the remaining budget of that script instead of renewing it.
inline sol::protected_function LoadSandboxedFunction(sol::state& lua, sol::environment& sandbox,
                                                     const std::string& scriptBytes, const std::string& path,
                                                     const std::string& fnName, std::string& outError,
                                                     int instructionBudget = kLuaHookInstructionBudget) {
    outError.clear();
    const std::string chunk = smatchet::lua_consent::LuaChunkTextForLoad(scriptBytes);
    sol::load_result script = lua.load_buffer(chunk.data(), chunk.size(), "@" + path, sol::load_mode::text);
    if (!script.valid()) {
        const sol::error err = script;
        outError = err.what();
        return sol::protected_function();
    }
    sol::protected_function run = script;
    IsolateSandboxGlobals(lua, sandbox);
    sandbox.set_on(run);
    {
        std::unique_ptr<LuaHookGuard> hook;
        if (lua_gethook(lua.lua_state()) == nullptr) {
            hook = std::make_unique<LuaHookGuard>(lua, instructionBudget);
        }
        FieldEditAuditSource::ScopedOverride luaSource(FieldEditAuditSource::kLua);
        const sol::protected_function_result res = run();
        if (!res.valid()) {
            const sol::error err = res;
            outError = err.what();
            return sol::protected_function();
        }
    }
    const sol::object defined = sandbox.raw_get<sol::object>(fnName);
    if (!defined.valid() || defined.get_type() != sol::type::function) {
        outError = "script does not define a global function of that name";
        return sol::protected_function();
    }
    return defined.as<sol::protected_function>();
}

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_LUA_SANDBOXED_FUNCTION_LOAD_H
