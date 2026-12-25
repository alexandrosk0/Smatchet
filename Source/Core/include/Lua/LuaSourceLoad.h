#ifndef SMATCHET_LUA_SOURCE_LOAD_H
#define SMATCHET_LUA_SOURCE_LOAD_H

// How the host compiles a script file whose bytes it has already read.

// <limits> + <cstdint> before sol/sol.hpp: see LuaHookGuard.h.
#include <limits>
#include <cstdint>

#include <sol/sol.hpp>

#include "Lua/LuaSandboxEnv.h"
#include "LuaScriptConsent.h"

#include <string>

namespace smatchet {
namespace lua {

/// Compiles the bytes read from `path`, which only labels error messages: nothing here opens the file, so
/// the bytes the caller consent-checked are the bytes that run. A BOM and a shebang line are handled as
/// luaL_loadfilex does. Source text only: a precompiled chunk is refused, because Lua does not verify
/// bytecode and nobody can review it before approving.
inline sol::load_result LoadLuaSourceBytes(sol::state& lua, const std::string& scriptBytes, const std::string& path) {
    const std::string chunk = smatchet::lua_consent::LuaChunkTextForLoad(scriptBytes);
    return lua.load_buffer(chunk.data(), chunk.size(), "@" + path, kLuaSourceTextOnly);
}

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_LUA_SOURCE_LOAD_H
