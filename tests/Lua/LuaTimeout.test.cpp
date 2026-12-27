// LuaTimeout.test.cpp — assert the timeout-abort-not-panic invariant: an
// infinite-loop script must be terminated by the count-hook before it can
// hang the host, AND the termination must surface as a recoverable
// protected_function_result error rather than as a Lua panic (which would
// abort() the process per sol2 defaults).
//
// The hook is the PRODUCTION one: LuaHostFixture::InstallInstructionCountTimeout
// constructs `smatchet::lua::LuaHookGuard` (Source/Core/include/Lua/LuaHookGuard.h),
// the same RAII guard AppController_LuaBindings_Draw.cpp wraps every script and
// callback invocation in. Production's default budget is 100000 instructions per
// docs/plans/active/applied/lua-recorded-cmd-list.md §LuaHookGuard Q7; these cases
// pass a much smaller count (a parameter of that guard) so the abort fires in
// milliseconds. The mechanism is therefore not mirrored but executed:
// `lua_sethook(LUA_MASKCOUNT)` + a hook that calls `luaL_error` -> Lua throws
// (Lua-as-C++ build per CMakeLists.txt:336-343) -> sol2 catches the throw inside
// pcall -> returns invalid result. The literal instruction count is not the contract.

#include "LuaHostFixture.h"

#include <doctest/doctest.h>

#include <stdexcept>
#include <string>

using smatchet_test::LuaHostFixture;

TEST_CASE("Lua timeout · infinite loop is aborted by count hook") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // 1000 instructions: long enough for short scripts to complete, short enough
    // that an unbounded loop hits the hook in a single doctest tick.
    fx.InstallInstructionCountTimeout(1000);

    sol::protected_function_result r = L.safe_script("while true do end", sol::script_pass_on_error);
    fx.ClearInstructionCountTimeout();

    // The hook fires luaL_error which becomes an invalid protected_function_result.
    // If the hook were misconfigured (e.g. count = 0, or no hook installed), this
    // would hang the test runner — doctest would time out at the harness level,
    // not at this assertion. Reaching this CHECK at all is half the proof.
    CHECK_FALSE(r.valid());
}

TEST_CASE("Lua timeout · script under budget completes normally") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // Generous budget: a 10-iteration accumulator burns ~100 instructions max.
    fx.InstallInstructionCountTimeout(100000);

    sol::protected_function_result r =
        L.safe_script("local s = 0; for i = 1, 10 do s = s + i end; return s", sol::script_pass_on_error);
    fx.ClearInstructionCountTimeout();

    REQUIRE(r.valid());
    const int sum = r.get<int>();
    CHECK_EQ(sum, 55);
}

// * doctest::test_suite("[high-risk]") — timeout-abort-not-panic invariant.
// Mutation-sanity: production's `LuaHookGuard` is the object under test here, so
// mutating it lands directly on this case. If its hook body were rewritten to call
// `lua_error` without the Lua-as-C++ build (LUAI_THROW = longjmp instead of
// `throw`), the panic handler would fire, our handler `throw std::runtime_error`s,
// and sol2's pcall catches throws from C++ but NOT longjmp — the assertions below
// (CHECK_NOTHROW + CHECK_FALSE) would fail: either the doctest binary aborts
// (longjmp through pcall is UB), or the throw escapes and CHECK_NOTHROW fires.
// Both surface as a fail rather than a silent hang.
TEST_CASE("Lua timeout · hook abort does NOT escape as exception" * doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    fx.InstallInstructionCountTimeout(500);

    // The hook's luaL_error must be caught inside pcall — not by the panic
    // handler. Wrap in CHECK_NOTHROW so the test fails loudly if the panic
    // handler ever fires (which would mean Lua-as-C++ regressed to longjmp,
    // or sol2's safe_script pipeline broke).
    sol::protected_function_result r;
    CHECK_NOTHROW(r = L.safe_script("local n = 0; while true do n = n + 1 end", sol::script_pass_on_error));

    fx.ClearInstructionCountTimeout();

    // The script was aborted, so the result is invalid.
    CHECK_FALSE(r.valid());
}

TEST_CASE("Lua timeout · hook can be reinstalled across multiple scripts") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // First script: aborts.
    fx.InstallInstructionCountTimeout(500);
    sol::protected_function_result r1 = L.safe_script("while true do end", sol::script_pass_on_error);
    fx.ClearInstructionCountTimeout();
    CHECK_FALSE(r1.valid());

    // Second script: same state, generous budget, completes.
    fx.InstallInstructionCountTimeout(100000);
    sol::protected_function_result r2 = L.safe_script("return 42", sol::script_pass_on_error);
    fx.ClearInstructionCountTimeout();
    REQUIRE(r2.valid());
    const int val = r2.get<int>();
    CHECK_EQ(val, 42);
}

// sol2 re-raises what a bound C++ function throws. Lua's own errors are C++ throws too in this build, and
// their text has to survive that: it is all a script author gets (#3289).
TEST_CASE("Lua errors · a luaL_error raised in a bound function keeps its text") {
    LuaHostFixture fx;
    sol::state& L = fx.state();
    L.set_function("reject", [](sol::this_state state) { luaL_error(state, "wait %d s", 5); });
    L.set_function("needs_number", [](sol::this_state state) { luaL_checkinteger(state, 1); });
    L.set_function("takes_number", [](int value) { return value; });

    const auto errorOf = [&L](const std::string& code) {
        sol::protected_function_result r = L.safe_script(code, sol::script_pass_on_error);
        REQUIRE_FALSE(r.valid());
        const sol::error err = r;
        return std::string(err.what());
    };

    CHECK(errorOf("reject()").find("wait 5 s") != std::string::npos);
    // A script that catches the error reads the same text.
    CHECK(errorOf("local ok, e = pcall(reject); error('caught: ' .. tostring(e))").find("caught: wait 5 s") !=
          std::string::npos);
    // Lua's own argument check names the type it wants.
    CHECK(errorOf("needs_number({})").find("number expected") != std::string::npos);
#if defined(SOL_SAFE_FUNCTION_CALLS) && SOL_SAFE_FUNCTION_CALLS
    // sol2 checks the arguments of a bound function only in a debug build.
    CHECK(errorOf("takes_number({})").find("caught (...)") == std::string::npos);
#endif
    // The error text of a script called back from C++ passes through both layers.
    L.set_function("call_back", [](sol::protected_function fn) {
        sol::protected_function_result inner = fn();
        const sol::error err = inner;
        throw std::runtime_error(err.what());
    });
    CHECK(errorOf("call_back(reject)").find("wait 5 s") != std::string::npos);
}

// The cases below use loops that end by themselves, so a script that outlasts the limit is seen as a
// completed run and never hangs the test.
TEST_CASE("Lua timeout · a script that catches the timeout") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    fx.InstallInstructionCountTimeout(1000);
    sol::protected_function_result r = L.safe_script("caught = 0\n"
                                                     "for i = 1, 50 do\n"
                                                     "    if not pcall(function() while true do end end) then\n"
                                                     "        caught = caught + 1\n"
                                                     "    end\n"
                                                     "end\n",
                                                     sol::script_pass_on_error);
    fx.ClearInstructionCountTimeout();

    // The first catch succeeds; the script is stopped at its next step, before it can count it.
    CHECK_FALSE(r.valid());
    CHECK_EQ(L["caught"].get<int>(), 0);
}

TEST_CASE("Lua timeout · an xpcall message handler") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    fx.InstallInstructionCountTimeout(1000);
    sol::protected_function_result r =
        L.safe_script("steps = 0\n"
                      "xpcall(function() while true do end end,\n"
                      "       function() for i = 1, 100000 do steps = steps + 1 end end)\n",
                      sol::script_pass_on_error);
    fx.ClearInstructionCountTimeout();

    // The handler runs under the limit that is already spent, not inside the hook, where hooks are off.
    CHECK_FALSE(r.valid());
    CHECK_EQ(L["steps"].get<int>(), 0);
}

TEST_CASE("Lua timeout · xpcall keeps its results, its arguments and its handler") {
    LuaHostFixture fx;
    sol::state& L = fx.state();
    const sol::protected_function_result r = L.safe_script(
        "local function handler(e) return 'handled ' .. tostring(e) end\n"
        "local function fail(e) error(e, 0) end\n"
        "local n = select('#', xpcall(function(...) return ... end, handler, 1, nil, nil))\n"
        "local many = {}; for i = 1, 200 do many[i] = i end\n"
        "local spread = select('#', xpcall(function() return table.unpack(many) end, handler))\n"
        "local ok, a, b = xpcall(function(x, y) return x + y, x * y end, handler, 3, 4)\n"
        "local bad, message = xpcall(fail, handler, 'boom')\n"
        "local nested = select('#', xpcall(fail, function() error('again', 0) end, 'boom'))\n"
        "local notCallable, why = xpcall(nil, handler)\n"
        "local noHandler = pcall(xpcall, fail)\n"
        "return n == 4 and spread == 201 and ok == true and a == 7 and b == 12 and bad == false and message == "
        "'handled boom'\n"
        "    and nested == 2 and notCallable == false and why:find('handled', 1, true) == 1 and noHandler == false\n",
        sol::script_pass_on_error);
    REQUIRE(r.valid());
    CHECK(r.get<bool>());
}

TEST_CASE("Lua timeout · xpcall reports a failing handler as Lua's own does") {
    const char* const kFailingHandler = "local ok, message = xpcall(error, function() error('again', 0) end, 'boom')\n"
                                        "return tostring(ok) .. ' ' .. tostring(message)\n";
    sol::state plain;
    plain.open_libraries(sol::lib::base);
    const std::string expected = plain.safe_script(kFailingHandler);

    LuaHostFixture fx;
    const std::string actual = fx.state().safe_script(kFailingHandler);
    CHECK_EQ(expected, "false error in error handling");
    CHECK_EQ(actual, expected);
}

TEST_CASE("Lua timeout · a guard inside a guarded script") {
    LuaHostFixture fx;
    sol::state& L = fx.state();
    // Stands in for a binding that runs another script or callback on the same state.
    L.set_function("nested", [&L]() { smatchet::lua::LuaHookGuard inner(L, 1000); });

    fx.InstallInstructionCountTimeout(1000);
    sol::protected_function_result r = L.safe_script("nested()\nfor i = 1, 100000 do end\n", sol::script_pass_on_error);
    fx.ClearInstructionCountTimeout();

    // The outer script's limit is still there after the inner run.
    CHECK_FALSE(r.valid());
}

TEST_CASE("Lua timeout · a spent limit stops every later run until its guard ends") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    fx.InstallInstructionCountTimeout(1000);
    CHECK_FALSE(smatchet::lua::LuaLimitReached(L.lua_state()));
    CHECK_FALSE(L.safe_script("while true do end", sol::script_pass_on_error).valid());
    CHECK(smatchet::lua::LuaLimitReached(L.lua_state()));
    CHECK_FALSE(L.safe_script("local a = 1; return a", sol::script_pass_on_error).valid());
    fx.ClearInstructionCountTimeout();

    CHECK_FALSE(smatchet::lua::LuaLimitReached(L.lua_state()));
    CHECK(L.safe_script("local a = 1; return a", sol::script_pass_on_error).valid());
}
