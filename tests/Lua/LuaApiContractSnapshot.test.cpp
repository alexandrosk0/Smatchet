// Frozen contract surface: the Lua API a script sees (release gate R6, tests/contracts/README.md).
//
// The entries come from a live state that only the production `smatchet::lua::InitLuaCore` has set up (the
// libraries it opens, the hardening it applies, the API it registers), and from the production sandbox
// environment (`CreateSandboxEnvironment`): which global names a script may reach, and the members of the
// tables the sandbox hands it. Only names and Lua types are recorded, never a value, so the file is the same
// on every platform.
//
// Not reachable from this binary, and so not in the snapshot: the bindings `AppController::Impl::InitLuaUi`
// adds (`imgui`, `ai`, `SmatchetDrawList`, the working `ui.*`), which need the ImGui build, and data members
// of a bound type (`Ticket.id`), which sol2 resolves inside `__index` and does not list.

#include "FakeLuaBindingHost.h"

#include "ContractSnapshotDoctest.h"
#include "ILuaBindingHost.h"
#include "Lua/LuaMemoryLimit.h"
#include "Lua/LuaSandboxEnv.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <set>
#include <stdexcept>
#include <string>

using smatchet_tests::contract::CheckAgainstCheckedInSnapshot;
using smatchet_tests::contract::Entries;
using smatchet_tests::contract::Surface;

namespace {

// Nested API tables are walked this deep: `smatchet.x` is depth 1. The registered tables are flat today, so a
// deeper table shows up as a new `table` member first, and then as its own members.
const int kMaxTableDepth = 3;

// A name a script can write as an identifier, and not one of the host's or sol2's own bookkeeping keys
// (`__smatchet_app`, `__gc`, `sol.*` — the last of which carries an address).
bool IsScriptVisibleName(const std::string& name) {
    if (name.empty() || (name.size() >= 2 && name[0] == '_' && name[1] == '_')) {
        return false;
    }
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        const bool digit = c >= '0' && c <= '9';
        if (!letter && !(digit && i > 0)) {
            return false;
        }
    }
    return true;
}

const char* LuaTypeName(sol::type type) {
    switch (type) {
    case sol::type::lua_nil:
        return "nil";
    case sol::type::boolean:
        return "boolean";
    case sol::type::number:
        return "number";
    case sol::type::string:
        return "string";
    case sol::type::function:
        return "function";
    case sol::type::table:
        return "table";
    case sol::type::userdata:
    case sol::type::lightuserdata:
        return "userdata";
    case sol::type::thread:
        return "thread";
    default:
        return "other";
    }
}

// Adds `member <path>.<key> => <type>` for every script-visible key of `table`, then walks the tables among
// them. `seen` holds the tables already walked, so `_G` and any table reachable twice is listed once.
void AppendMembers(const sol::table& table, const std::string& path, int depth, std::set<const void*>& seen,
                   Entries& out) {
    if (depth > kMaxTableDepth || !seen.insert(table.pointer()).second) {
        return;
    }
    for (const auto& member : table) {
        if (member.first.get_type() != sol::type::string) {
            continue;
        }
        const std::string key = member.first.as<std::string>();
        if (!IsScriptVisibleName(key)) {
            continue;
        }
        const std::string memberPath = path + "." + key;
        const sol::type type = member.second.get_type();
        out["member " + memberPath] = LuaTypeName(type);
        if (type == sol::type::table) {
            AppendMembers(member.second.as<sol::table>(), memberPath, depth + 1, seen, out);
        }
    }
}

// A name the sandbox shadows with `false` cannot be called or indexed by a script.
bool BlockedInSandbox(const sol::environment& sandbox, const std::string& name) {
    const sol::object shadow = sandbox.raw_get<sol::object>(name);
    return shadow.is<bool>() && !shadow.as<bool>();
}

// The table whose members a script reads under `name`: the sandbox's own copy when it made one, else the
// global the lookup falls through to.
sol::table TableSeenByScripts(const sol::environment& sandbox, const std::string& name, const sol::table& global) {
    const sol::object own = sandbox.raw_get<sol::object>(name);
    return own.get_type() == sol::type::table ? own.as<sol::table>() : global;
}

Entries LuaApiEntries() {
    // A bare state: every library and every hardening step below comes from InitLuaCore, so one it stops
    // doing shows in the entries. (LuaHostFixture opens the same libraries itself and would hide that.)
    smatchet::lua::LimitedLuaState state;
    state.set_panic([](lua_State* L) -> int {
        const char* message = lua_tostring(L, -1);
        throw std::runtime_error(message != nullptr ? message : "lua panic");
    });
    smatchet_tests::FakeLuaBindingHost host;
    smatchet::lua::InitLuaCore(state, &host);
    host.AttachState(state);
    // Built after the host registered its API, as production does: the sandbox copies the tables it finds.
    const sol::environment sandbox = smatchet::lua::CreateSandboxEnvironment(state);

    Entries entries;
    const sol::table globals = state.globals();
    std::set<const void*> seen;
    seen.insert(globals.pointer());
    seen.insert(sandbox.pointer());
    for (const auto& global : globals) {
        if (global.first.get_type() != sol::type::string) {
            continue;
        }
        const std::string name = global.first.as<std::string>();
        if (!IsScriptVisibleName(name)) {
            continue;
        }
        const sol::type type = global.second.get_type();
        const bool blocked = BlockedInSandbox(sandbox, name);
        entries["global " + name] = std::string(LuaTypeName(type)) + " sandbox=" + (blocked ? "blocked" : "visible");
        if (type != sol::type::table) {
            continue;
        }
        const sol::table table = global.second.as<sol::table>();
        if (table.pointer() == globals.pointer()) {
            continue; // a second name for the globals themselves; their members are the `global` entries
        }
        // A blocked table is still listed: it is a bound type, and scripts call its methods on the objects the
        // API returns.
        AppendMembers(blocked ? table : TableSeenByScripts(sandbox, name, table), name, 1, seen, entries);
    }
    return entries;
}

} // namespace

TEST_CASE("contract snapshot: the Lua API is the checked-in one") {
    const Entries entries = LuaApiEntries();

    // InitLuaCore opened the libraries and hardened them; nothing else in this test does.
    CHECK(entries.count("member math.floor") == 1);
    CHECK(entries.count("member string.format") == 1);
    CHECK(entries.count("member string.dump") == 0);
    CHECK(entries.count("global dofile") == 0);
    // The walk reached the registered API and the sandbox verdicts, not just the standard libraries.
    CHECK(entries.count("member smatchet.get_ticket") == 1);
    CHECK(entries.count("member tracker.create_issue") == 1);
    CHECK(entries.count("member commands.invoke") == 1);
    CHECK(entries.count("member mcp.register_tool") == 1);
    CHECK(entries.count("member Ticket.get_field") == 1);
    REQUIRE(entries.count("global load") == 1);
    CHECK(entries.at("global load") == "function sandbox=blocked");
    REQUIRE(entries.count("global smatchet") == 1);
    CHECK(entries.at("global smatchet") == "table sandbox=visible");
    // The host's own keys and sol2's registry names (one holds an address) stay out.
    for (const auto& entry : entries) {
        CHECK_MESSAGE(entry.first.find("__") == std::string::npos, entry.first);
        CHECK_MESSAGE(entry.first.find("sol.") == std::string::npos, entry.first);
    }

    Surface surface;
    surface.Name = "lua-api";
    surface.FileName = "lua-api.snap";
    surface.Profile = "SmatchetLuaTests; a bare state set up by smatchet::lua::InitLuaCore, and the sandbox from "
                      "CreateSandboxEnvironment (the ImGui-side bindings of InitLuaUi are not in this binary)";
    surface.MinEntries = 100;
    CheckAgainstCheckedInSnapshot(surface, entries);
}

TEST_CASE("contract snapshot: the Lua name filter keeps identifiers and drops bookkeeping keys") {
    CHECK(IsScriptVisibleName("smatchet"));
    CHECK(IsScriptVisibleName("_VERSION"));
    CHECK(IsScriptVisibleName("get_field2"));
    CHECK_FALSE(IsScriptVisibleName(""));
    CHECK_FALSE(IsScriptVisibleName("__smatchet_app"));
    CHECK_FALSE(IsScriptVisibleName("__gc"));
    CHECK_FALSE(IsScriptVisibleName("sol.gc@94370946466144"));
    CHECK_FALSE(IsScriptVisibleName("2fast"));
}
