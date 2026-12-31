#pragma once

// Pure policy for the Lua function name a perf / fuzz scenario may bind as a grid cell provider
// (AppController::ScenarioRegisterLuaCachedProvider).
//
// SECURITY: the name is a `scenario.run` argument. The runner refuses the scenarios that use it to an MCP client
// and a script, and this check does not rely on that. The bound
// function is called with tracker data (issue id, field id, raw value). Only names that follow the cell
// renderer convention are accepted, so the argument cannot select an arbitrary global function.
//
// Header-only and free of Lua, so it is tested in every build configuration.

#include <cstddef>
#include <string>

namespace smatchet {
namespace lua {

/// True iff `name` is `render_` followed by at least one more character. Case-sensitive, as Lua names are.
inline bool IsScenarioProviderNameAllowed(const std::string& name) {
    static const char kPrefix[] = "render_";
    constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1;
    return name.size() > kPrefixLen && name.compare(0, kPrefixLen, kPrefix) == 0;
}

} // namespace lua
} // namespace smatchet
