// LuaMemoryLimit — the memory limit of the state scripts run on (Lua/LuaMemoryLimit.h).

#include "Lua/LuaHookGuard.h"
#include "Lua/LuaMemoryLimit.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

using smatchet::lua::kLuaMemoryReserveBytes;
using smatchet::lua::LimitedLuaState;
using smatchet::lua::LuaHookGuard;

namespace {

// string.rep holds its buffer and the finished string at once, so it needs twice its result.
constexpr std::size_t kLimit = 4u * 1024u * 1024u;

std::string RunLimited(sol::state& lua, const std::string& code) {
    const LuaHookGuard hook(lua);
    const sol::protected_function_result r = lua.safe_script(code, sol::script_pass_on_error);
    if (r.valid()) {
        return "ok";
    }
    const sol::error err = r;
    return err.what();
}

} // namespace

TEST_CASE("Lua memory limit · one library call cannot pass it" * doctest::test_suite("[high-risk]")) {
    LimitedLuaState lua(kLimit);
    lua.open_libraries(sol::lib::base, sol::lib::string, sol::lib::table);

    // A single instruction, so the instruction hook never gets to stop it.
    CHECK(RunLimited(lua, "s = string.rep('x', 1024 * 1024 * 1024)").find("not enough memory") != std::string::npos);
    CHECK(lua.UsedBytes() < kLimit);
    // The state is still usable.
    CHECK_EQ(RunLimited(lua, "s = string.rep('x', 1024)"), std::string("ok"));
}

TEST_CASE("Lua memory limit · what a script keeps counts, and is given back when dropped") {
    LimitedLuaState lua(kLimit);
    lua.open_libraries(sol::lib::base, sol::lib::string, sol::lib::table);

    const std::string hoard =
        "kept = kept or {}; for i = 1, 64 do kept[#kept + 1] = string.rep(tostring(#kept), 131072) end";
    CHECK(RunLimited(lua, hoard).find("not enough memory") != std::string::npos);
    CHECK(lua.UsedBytes() <= kLimit + kLuaMemoryReserveBytes);
    lua["kept"] = sol::lua_nil;
    lua.collect_garbage();
    CHECK_EQ(RunLimited(lua, "local s = string.rep('y', 1024 * 1024); return #s"), std::string("ok"));
}

TEST_CASE("Lua memory limit · catching the error does not lift it") {
    LimitedLuaState lua(kLimit);
    lua.open_libraries(sol::lib::base, sol::lib::string);
    CHECK_EQ(RunLimited(lua, "for i = 1, 5 do assert(not pcall(string.rep, 'x', 64 * 1024 * 1024)) end"),
             std::string("ok"));
    CHECK(lua.UsedBytes() < kLimit);
}

// sol2 stores a reference in a function it declares noexcept, so an error thrown there would end the process.
TEST_CASE("Lua memory limit · a full state stops the script, not the process, when a binding keeps a value" *
          doctest::test_suite("[high-risk]")) {
    std::vector<sol::function> stored;
    LimitedLuaState lua(kLimit);
    lua.open_libraries(sol::lib::base, sol::lib::string);
    lua.set_function("keep", [&stored](sol::function f) { stored.push_back(std::move(f)); });

    const std::string error = RunLimited(lua, "kept = {}\n"
                                              "local size = 65536\n"
                                              "while size > 0 do\n"
                                              "  local ok, s = pcall(string.rep, tostring(#kept), size)\n"
                                              "  if ok then kept[#kept + 1] = s else size = size // 2 end\n"
                                              "end\n"
                                              "while true do pcall(keep, function() end) end");
    CHECK(error.find("not enough memory") != std::string::npos);
    CHECK(lua.UsedBytes() <= kLimit + kLuaMemoryReserveBytes);
    stored.clear();
}

TEST_CASE("Lua memory limit · garbage alone does not stop a script") {
    LimitedLuaState lua(kLimit);
    lua.open_libraries(sol::lib::base, sol::lib::string);
    lua_gc(lua.lua_state(), LUA_GCSTOP, 0); // only the limit makes Lua collect
    CHECK_EQ(RunLimited(lua, "for i = 1, 2000 do local t = {}; for j = 1, 12 do t[j] = { i, j } end end"),
             std::string("ok"));
}

TEST_CASE("Lua memory limit · the host may allocate between runs" * doctest::test_suite("[high-risk]")) {
    LimitedLuaState lua(kLimit);
    lua.open_libraries(sol::lib::base, sol::lib::string);
    REQUIRE_EQ(RunLimited(lua, "s = string.rep('x', 1024 * 1024)"), std::string("ok"));

    // Outside a protected call a refusal would be a panic.
    const std::string big(4u * 1024u * 1024u, 'h');
    CHECK_NOTHROW(lua["fromHost"] = big);
    CHECK(lua.UsedBytes() > kLimit);
    // A script gets nothing more until the state is under its limit again.
    CHECK(RunLimited(lua, "t = string.rep('x', 1024 * 1024)") != "ok");
    lua["fromHost"] = sol::lua_nil;
    lua.collect_garbage();
    CHECK_EQ(RunLimited(lua, "s = string.rep('x', 1024 * 1024)"), std::string("ok"));
}
