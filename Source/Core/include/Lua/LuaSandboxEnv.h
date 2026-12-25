#ifndef SMATCHET_LUA_SANDBOX_ENV_H
#define SMATCHET_LUA_SANDBOX_ENV_H

// The Lua sandbox: what a script may reach, and how the host loads script text.
//
// Rules for binding authors: docs/guides/lua.md § 5. Header-only (sol2 + Lua only, no ImGui) so the
// sandbox contract is tested directly by tests/Lua/LuaSandbox.test.cpp against the code that ships.
//
// Three layers, each of which holds without the others:
//
//  1. HardenLuaGlobals removes from the REAL global table the primitives no script needs and a hostile
//     one wants: `dofile` / `loadfile` / `loadstring` (read and run any file), `string.dump` (produce
//     bytecode) and binary-chunk loading through `load`. Lua 5.3 does not verify bytecode, so a script
//     that can load a crafted binary chunk can corrupt memory and run native code. A state that has
//     `load` keeps it for source text only; InitLuaCore has already removed it from the app's states.
//
//  2. CreateSandboxEnvironment builds the environment a script runs in. It falls back to the real
//     globals for reads, so every global that must not be reachable is shadowed with `false`, and `_G`
//     is shadowed with the sandbox itself. Without that last line `_G` resolves to the real global
//     table and `_G.load`, `_G.setmetatable`, `_G.rawset(_G, ...)` undo every other block.
//
//  3. kLuaSourceTextOnly is passed to every host-side load (`load`, `load_buffer`, `load_file`,
//     `script_file`). sol2's default mode accepts a binary chunk, so a script FILE that starts with the
//     bytecode signature would otherwise skip layer 1 entirely.

// GCC 13+ / sol2 v2.20.6: sol2 reaches for std::numeric_limits<std::size_t>::max without including
// <limits>. Mirror AppController.h's ordering (limits + cstdint BEFORE sol/sol.hpp).
#include <limits>
#include <cstdint>

#include <sol/sol.hpp>

#include <string>

namespace smatchet {
namespace lua {

/// The load mode for every host-side load of script text: source only, never a precompiled chunk.
constexpr sol::load_mode kLuaSourceTextOnly = sol::load_mode::text;

/// Call once per state, right after the standard libraries are opened and before any script runs.
/// Idempotent.
inline void HardenLuaGlobals(sol::state& state) {
    // The host loads files through the C API (kLuaSourceTextOnly), never through these.
    state["dofile"] = sol::lua_nil;
    state["loadfile"] = sol::lua_nil;
    state["loadstring"] = sol::lua_nil; // absent in 5.3; cleared in case a compat layer adds it
    sol::object stringLib = state["string"];
    if (stringLib.is<sol::table>()) {
        // Also reachable as `("").dump` through the string metatable, which no environment can shadow.
        stringLib.as<sol::table>()["dump"] = sol::lua_nil;
    }
    // `load` keeps working for source text; the mode argument a script passes is ignored. The `select`
    // test keeps the difference between "no environment given" (the chunk gets the caller's globals) and
    // an explicit environment, nil included.
    static const char kTextOnlyLoad[] = "local real_load, select = load, select\n"
                                        "if real_load == nil then return end\n"
                                        "load = function(chunk, chunkname, _mode, ...)\n"
                                        "    if select('#', ...) == 0 then\n"
                                        "        return real_load(chunk, chunkname, 't')\n"
                                        "    end\n"
                                        "    return real_load(chunk, chunkname, 't', (...))\n"
                                        "end\n";
    sol::object marker = state["__smatchet_load_text_only"];
    if (marker.is<bool>() && marker.as<bool>()) {
        return; // already wrapped: wrapping twice would only nest the same check
    }
    const sol::protected_function_result wrapped =
        state.safe_script(kTextOnlyLoad, sol::script_pass_on_error, "=smatchet.harden", kLuaSourceTextOnly);
    if (wrapped.valid()) {
        state["__smatchet_load_text_only"] = true;
    } else {
        // Could not install the wrapper: fail closed, no `load` at all.
        state["load"] = sol::lua_nil;
    }
}

/// A fresh environment for one script run. Reads fall back to the real globals (the API tables the
/// host registered), so each name below is shadowed with `false`: assigning nil would remove the shadow
/// and let the lookup fall through to the real function, and `false` makes a call fail with "attempt
/// to call a boolean value".
inline sol::environment CreateSandboxEnvironment(sol::state& lua) {
    sol::environment sandbox(lua, sol::create, lua.globals());
    const auto block = [&](const char* name) { sandbox[name] = false; };
    // Primitives that load or execute external code.
    block("dofile");
    block("loadfile");
    block("load");
    block("loadstring");
    block("require");
    block("collectgarbage");
    block("io");      // file / process I/O
    block("package"); // module loader (could load shared libraries)
    block("debug");   // bytecode / locals introspection
    // A per-sandbox copy of `string`, so a script cannot replace a string function for the scripts that
    // run after it on the same state. `dump` is left out here as well as removed by HardenLuaGlobals.
    sol::table stringSafe = lua.create_table();
    sol::object stringGlobal = lua.globals()["string"];
    if (stringGlobal.is<sol::table>()) {
        for (auto& kv : stringGlobal.as<sol::table>()) {
            if (kv.first.is<std::string>() && kv.first.as<std::string>() == "dump") {
                continue;
            }
            stringSafe[kv.first] = kv.second;
        }
    }
    sandbox["string"] = stringSafe;
    // Metatable and raw-table accessors: with these a script rewrites the bindings other scripts see.
    block("setmetatable");
    block("getmetatable");
    block("rawset");
    block("rawget");
    block("rawequal");
    block("rawlen");
    // `_G` is a field of the real global table that points back at it. Shadow it with the sandbox so
    // `_G.load`, `_G.setmetatable` and `_G.rawset(_G, ...)` see the blocks above, not the originals.
    sandbox["_G"] = sandbox;
    // `os` is not blocked: InitLuaCore replaces the standard library with a time/date whitelist.
    return sandbox;
}

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_LUA_SANDBOX_ENV_H
