// LuaSandboxedFunctionLoad — running a consent-checked script in a sandbox to get one function from it.
// The sandbox here has the production shape (an environment over the globals, blocked names set to
// false); the real one is built by CreateSandboxEnvironment in a TU that needs ImGui.

#include "LuaHostFixture.h"

#include <doctest/doctest.h>

#include "FieldEditAuditSource.h"
#include "Lua/LuaSandboxedFunctionLoad.h"

#include <string>

using smatchet::lua::LoadSandboxedFunction;
using smatchet_test::LuaHostFixture;

namespace {
sol::environment MakeSandbox(sol::state& lua) {
    sol::environment sandbox(lua, sol::create, lua.globals());
    sandbox["dofile"] = false;
    return sandbox;
}
} // namespace

TEST_CASE("LoadSandboxedFunction returns the script's function and leaves the globals alone") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    std::string err = "stale";
    sol::protected_function fn;
    {
        sol::environment sandbox = MakeSandbox(lua);
        fn = LoadSandboxedFunction(
            lua, sandbox,
            "local n = 40\nfunction render_a(x) return helper(x) + n end\nfunction helper(x) return x end", "a.lua",
            "render_a", err);
    }
    lua.collect_garbage(); // the function alone must keep its environment alive
    REQUIRE(fn.valid());
    CHECK(err.empty());
    const sol::protected_function_result res = fn(2);
    REQUIRE(res.valid());
    CHECK_EQ(res.get<int>(), 42);
    CHECK_FALSE(lua["render_a"].valid());
    CHECK_FALSE(lua["helper"].valid());
}

TEST_CASE("LoadSandboxedFunction blocks what the sandbox blocks") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    sol::environment sandbox = MakeSandbox(lua);
    std::string err;
    CHECK_FALSE(
        LoadSandboxedFunction(lua, sandbox, "dofile('x')\nfunction render_a() end", "a.lua", "render_a", err).valid());
    CHECK_FALSE(err.empty());
}

TEST_CASE("LoadSandboxedFunction does not return a function inherited from the globals") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    REQUIRE(lua.safe_script("function render_global() end", sol::script_pass_on_error).valid());
    sol::environment sandbox = MakeSandbox(lua);
    std::string err;
    CHECK_FALSE(LoadSandboxedFunction(lua, sandbox, "local x = 1", "a.lua", "render_global", err).valid());
    CHECK(err.find("does not define") != std::string::npos);
}

TEST_CASE("LoadSandboxedFunction keeps writes through _G in the sandbox") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    sol::environment sandbox = MakeSandbox(lua);
    std::string err;
    const sol::protected_function fn = LoadSandboxedFunction(
        lua, sandbox, "_G.leaked = 1\nfunction _G.render_a() return 7 end", "a.lua", "render_a", err);
    REQUIRE(fn.valid());
    CHECK_EQ(fn().get<int>(), 7);
    CHECK_FALSE(lua["render_a"].valid());
    CHECK_FALSE(lua["leaked"].valid());
}

TEST_CASE("LoadSandboxedFunction gives the script its own copy of the library tables") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    sol::environment sandbox = MakeSandbox(lua);
    std::string err;
    const sol::protected_function fn = LoadSandboxedFunction(
        lua, sandbox,
        "table.insert = nil\nstring.upper = nil\nmath.floor = function() return -1 end\n_G.math.pi = 3\nos.time = nil\n"
        "function render_a() return math.floor(2.5) + #table.concat({'a', 'b'}) end",
        "a.lua", "render_a", err);
    REQUIRE(fn.valid());
    CHECK_EQ(fn().get<int>(), 1); // the script sees its own changes
    const sol::protected_function_result after =
        lua.safe_script("return type(table.insert) == 'function' and type(string.upper) == 'function' and "
                        "math.floor(2.5) == 2 and math.pi > 3.1 and "
                        "type(os.time) == 'function'",
                        sol::script_pass_on_error);
    REQUIRE(after.valid());
    CHECK(after.get<bool>());
}

TEST_CASE("LoadSandboxedFunction reports a syntax error against the path") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    sol::environment sandbox = MakeSandbox(lua);
    std::string err;
    CHECK_FALSE(LoadSandboxedFunction(lua, sandbox, "function (", "dir/a.lua", "render_a", err).valid());
    CHECK(err.find("dir/a.lua:1:") != std::string::npos);
}

TEST_CASE("LoadSandboxedFunction refuses a precompiled chunk") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    sol::environment sandbox = MakeSandbox(lua);
    const sol::protected_function_result dumped =
        lua.safe_script("return string.dump(function() end)", sol::script_pass_on_error);
    REQUIRE(dumped.valid());
    std::string err;
    CHECK_FALSE(LoadSandboxedFunction(lua, sandbox, dumped.get<std::string>(), "a.lua", "render_a", err).valid());
    CHECK(err.find("binary chunk") != std::string::npos);
}

TEST_CASE("LoadSandboxedFunction audits what the script does while it loads as Lua") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    std::string seen;
    lua.set_function("record_source", [&seen]() { seen = FieldEditAuditSource::Current(); });
    sol::environment sandbox = MakeSandbox(lua);
    const std::string before = FieldEditAuditSource::Current();
    REQUIRE(before != FieldEditAuditSource::kLua);
    std::string err;
    CHECK(LoadSandboxedFunction(lua, sandbox, "record_source()\nfunction render_a() end", "a.lua", "render_a", err)
              .valid());
    CHECK_EQ(seen, std::string(FieldEditAuditSource::kLua));
    CHECK_EQ(std::string(FieldEditAuditSource::Current()), before);
}

TEST_CASE("LoadSandboxedFunction stops a runaway script and removes its hook") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    sol::environment sandbox = MakeSandbox(lua);
    std::string err;
    CHECK_FALSE(LoadSandboxedFunction(lua, sandbox, "while true do end", "a.lua", "render_a", err, 1000).valid());
    CHECK(err.find("timeout") != std::string::npos);
    CHECK(lua_gethook(lua.lua_state()) == nullptr);
}

TEST_CASE("LoadSandboxedFunction keeps the hook of the script that called it") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();
    sol::environment sandbox = MakeSandbox(lua);
    std::string err;
    fx.InstallInstructionCountTimeout(1000);
    const lua_Hook outer = lua_gethook(lua.lua_state());
    REQUIRE(outer != nullptr);
    CHECK(LoadSandboxedFunction(lua, sandbox, "function render_a() end", "a.lua", "render_a", err).valid());
    CHECK(lua_gethook(lua.lua_state()) == outer);
    CHECK_EQ(lua_gethookcount(lua.lua_state()), 1000); // not renewed to the default budget
    CHECK_FALSE(LoadSandboxedFunction(lua, sandbox, "while true do end", "a.lua", "render_b", err).valid());
    fx.ClearInstructionCountTimeout();
}
