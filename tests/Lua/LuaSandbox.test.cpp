// LuaSandbox.test.cpp — assert the sandbox closure invariant: a script running
// in the same library subset that production's `AppController::InitLuaCore`
// opens (see AppController_LuaBindings.cpp:725-755) cannot reach the
// host-process surface (filesystem, subprocess, env, dynamic code load).
//
// This is a CONTRACT test, not an INTEGRATION test — `InitLuaCore` is Class C
// per _plan-locks § Phase 6 (binding TU includes "imgui.h" + the
// `__smatchet_app = this` capture). LuaHostFixture mirrors the same lib
// opens + os whitelist so the sandbox invariant is asserted at the sol2 layer
// rather than by linking the binding TU.

#include "LuaHostFixture.h"

#include <doctest/doctest.h>

#include <string>

using smatchet_test::LuaHostFixture;

namespace {

// Returns true if the Lua expression evaluates to `nil`. Used for the "global
// is not exposed" assertions — production's sandbox closure is "we never opened
// the library", which manifests in Lua as the global table entry being absent
// (i.e. nil), NOT as a thrown error.
bool ExprIsNil(sol::state& L, const std::string& expr) {
    sol::protected_function_result r = L.safe_script(std::string("return ") + expr,
                                                     sol::script_pass_on_error);
    if (!r.valid()) {
        return false;
    }
    sol::object obj = r;
    return !obj.valid() || obj.get_type() == sol::type::lua_nil;
}

} // namespace

TEST_CASE("Lua sandbox · subprocess-execution globals are absent") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // os.execute would let a script shell out (`os.execute("rm -rf /")` family).
    // Production whitelists os to {time, clock, difftime, date}; execute is not
    // in that list and so resolves to nil.
    CHECK(ExprIsNil(L, "os.execute"));
    CHECK(ExprIsNil(L, "os.remove"));
    CHECK(ExprIsNil(L, "os.rename"));
    CHECK(ExprIsNil(L, "os.exit"));
    CHECK(ExprIsNil(L, "os.getenv"));
    CHECK(ExprIsNil(L, "os.setlocale"));
    CHECK(ExprIsNil(L, "os.tmpname"));
}

TEST_CASE("Lua sandbox · filesystem-access globals are absent") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // The `io` library (open / read / write / lines / etc.) is never opened.
    CHECK(ExprIsNil(L, "io"));
    CHECK(ExprIsNil(L, "io and io.open"));
    CHECK(ExprIsNil(L, "io and io.read"));
    CHECK(ExprIsNil(L, "io and io.lines"));
    CHECK(ExprIsNil(L, "io and io.popen"));
}

TEST_CASE("Lua sandbox · dynamic code-load globals are absent") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // require / package come from sol::lib::package which production does NOT open.
    // dofile / loadfile come from sol::lib::base BUT production's base lib open
    // documents that scripts never use these — they read files at C++-level only.
    // sol::lib::base unfortunately exposes them; assert their presence to
    // document the gap, then expect them to *fail* with the empty package.path.
    CHECK(ExprIsNil(L, "require"));
    CHECK(ExprIsNil(L, "package"));
    // HardenLuaGlobals removes the file loaders and the bytecode dumper from the real globals.
    CHECK(ExprIsNil(L, "dofile"));
    CHECK(ExprIsNil(L, "loadfile"));
    CHECK(ExprIsNil(L, "loadstring"));
    CHECK(ExprIsNil(L, "string.dump"));
    CHECK(ExprIsNil(L, "(\"\").dump")); // the string metatable reaches the same table
}

// Helper: extract a string return from a sol::protected_function_result. sol2's
// implicit conversion ambiguates against std::string's multiple ctors under GCC
// 16, so we go through .get<std::string>() explicitly.
namespace {
std::string ResultAsString(sol::protected_function_result& r) {
    return r.get<std::string>();
}
} // namespace

// * doctest::test_suite("[high-risk]") — sandbox closure invariant. If production's
// `state.open_libraries(sol::lib::os)` ever creeps back in (a refactor mistake),
// this test fails on the very first assertion. Mutation-sanity (deferred prod
// mutation, taxonomy path 2): replacing the production InitLuaCore `osSafe` table
// with `state.open_libraries(sol::lib::os)` would expose `os.execute` -- the
// `CHECK(ExprIsNil(L, "os.execute"))` above forces the test to fail.
TEST_CASE("Lua sandbox · allowed globals are present" * doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // The libs production DOES open: base, string, table, math.
    sol::protected_function_result r1 = L.safe_script("return type(tostring)");
    REQUIRE(r1.valid());
    CHECK_EQ(ResultAsString(r1), std::string("function"));

    sol::protected_function_result r2 = L.safe_script("return type(string.format)");
    REQUIRE(r2.valid());
    CHECK_EQ(ResultAsString(r2), std::string("function"));

    sol::protected_function_result r3 = L.safe_script("return type(table.concat)");
    REQUIRE(r3.valid());
    CHECK_EQ(ResultAsString(r3), std::string("function"));

    sol::protected_function_result r4 = L.safe_script("return type(math.floor)");
    REQUIRE(r4.valid());
    CHECK_EQ(ResultAsString(r4), std::string("function"));

    // pairs / ipairs / type / tostring / tonumber are part of base.
    sol::protected_function_result r5 = L.safe_script("return type(pairs)");
    REQUIRE(r5.valid());
    CHECK_EQ(ResultAsString(r5), std::string("function"));

    sol::protected_function_result r6 = L.safe_script("return type(ipairs)");
    REQUIRE(r6.valid());
    CHECK_EQ(ResultAsString(r6), std::string("function"));
}

TEST_CASE("Lua sandbox · whitelisted os.* members work") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // The four whitelisted os fns must exist and be callable.
    sol::protected_function_result r1 = L.safe_script("return type(os.time)");
    REQUIRE(r1.valid());
    CHECK_EQ(ResultAsString(r1), std::string("function"));

    sol::protected_function_result r2 = L.safe_script("return type(os.clock)");
    REQUIRE(r2.valid());
    CHECK_EQ(ResultAsString(r2), std::string("function"));

    sol::protected_function_result r3 = L.safe_script("return type(os.difftime)");
    REQUIRE(r3.valid());
    CHECK_EQ(ResultAsString(r3), std::string("function"));

    sol::protected_function_result r4 = L.safe_script("local t = os.time(); return type(t)");
    REQUIRE(r4.valid());
    CHECK_EQ(ResultAsString(r4), std::string("number"));
}

TEST_CASE("Lua sandbox · script syntax error returns recoverable result, not panic") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // The panic handler installed in LuaHostFixture throws std::runtime_error.
    // A malformed script should NEVER reach panic — sol's safe_script wraps the
    // parse + run in pcall and returns an invalid protected_function_result.
    sol::protected_function_result r = L.safe_script("invalid lua syntax {{{",
                                                     sol::script_pass_on_error);
    CHECK_FALSE(r.valid());
}

TEST_CASE("Lua sandbox · runtime error in script returns recoverable result") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // Indexing nil is a runtime error. Must be catchable by the host.
    sol::protected_function_result r = L.safe_script("local x = nil; return x.y",
                                                     sol::script_pass_on_error);
    CHECK_FALSE(r.valid());
}

// ---------------------------------------------------------------------------
// The sandbox ENVIRONMENT (smatchet::lua::CreateSandboxEnvironment) — the shipping code, not a mirror.
// A script runs with this environment; reads fall back to the real globals, so every escape below is a
// way of reaching a real global the environment shadows.
// ---------------------------------------------------------------------------
namespace {

struct SandboxRun {
    bool loaded = false;
    bool ok = false;
    std::string text; // the returned string, or the error message
};

// Runs `code` the way the host runs a snippet: source-text-only load, sandbox environment.
SandboxRun RunSandboxed(sol::state& L, const std::string& code) {
    SandboxRun out;
    sol::environment sandbox = smatchet::lua::CreateSandboxEnvironment(L);
    sol::load_result chunk = L.load(code, "sandbox.probe", smatchet::lua::kLuaSourceTextOnly);
    if (!chunk.valid()) {
        sol::error err = chunk;
        out.text = err.what();
        return out;
    }
    out.loaded = true;
    sol::protected_function fn = chunk;
    sol::set_environment(sandbox, fn);
    sol::protected_function_result r = fn();
    if (!r.valid()) {
        sol::error err = r;
        out.text = err.what();
        return out;
    }
    out.ok = true;
    sol::object value = r;
    if (value.is<std::string>()) {
        out.text = value.as<std::string>();
    }
    return out;
}

} // namespace

TEST_CASE("Lua sandbox env · _G is the sandbox, not the real global table" * doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // Each of these reached the real function before `_G` was shadowed: `_G` is a field of the real
    // global table that points back at it, so `_G.<blocked name>` skipped every shadow.
    const char* const escapes[] = {
        "return _G.load('return 1')()",   "return _G.dofile('x.lua')",         "return _G.loadfile('x.lua')",
        "return _G.setmetatable({}, {})", "return _G.getmetatable('')",        "return _G.rawset(_G, 'print', nil)",
        "return _G.rawget(_G, 'load')",   "return _G.collectgarbage('count')", "return _G._G._G.load('return 1')()",
        "return _G.require('os')",
    };
    for (const char* code : escapes) {
        CAPTURE(code);
        const SandboxRun run = RunSandboxed(L, code);
        REQUIRE(run.loaded);
        CHECK_FALSE(run.ok);
    }

    // The blocked names read as `false` through `_G` too, never as the real function.
    const SandboxRun kinds = RunSandboxed(
        L, "return type(_G.load) .. ',' .. type(_G.setmetatable) .. ',' .. type(_G.rawset) .. ',' .. type(_G.io)");
    REQUIRE(kinds.ok);
    CHECK(kinds.text == "boolean,boolean,boolean,boolean");
}

TEST_CASE("Lua sandbox env · a write through _G stays in the sandbox") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    const SandboxRun write = RunSandboxed(L, "_G.tostring = 1; _G.planted = 'x'; return type(tostring)");
    REQUIRE(write.ok);
    CHECK(write.text == "number"); // the script sees its own write...

    // ...and neither the real globals nor the next sandbox do.
    sol::object realTostring = L["tostring"];
    CHECK(realTostring.get_type() == sol::type::function);
    sol::object planted = L["planted"];
    CHECK(planted.get_type() == sol::type::lua_nil);
    const SandboxRun next = RunSandboxed(L, "return type(tostring) .. ',' .. type(planted)");
    REQUIRE(next.ok);
    CHECK(next.text == "function,nil");
}

TEST_CASE("Lua sandbox env · no bytecode in or out" * doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    // Out: nothing produces a binary chunk, neither `string.dump` nor the string metatable.
    CHECK_FALSE(RunSandboxed(L, "return string.dump(function() end)").ok);
    CHECK_FALSE(RunSandboxed(L, "return (\"\").dump(function() end)").ok);

    // In, host side: a buffer that starts with the precompiled-chunk signature is refused at load.
    const std::string signature("\x1bLuaS\x00\x19\x93\r\n\x1a\n", 12);
    const sol::load_result binary =
        L.load_buffer(signature.data(), signature.size(), "binary", smatchet::lua::kLuaSourceTextOnly);
    CHECK_FALSE(binary.valid());

    // In, script side: the real `load` (what unsandboxed, user-approved hook scripts see) takes source
    // text only, whatever mode the caller asks for.
    sol::protected_function_result viaLoad =
        L.safe_script("local f, err = load('\\27LuaS', 'chunk', 'b'); return f == nil and tostring(err) or 'loaded'",
                      sol::script_pass_on_error, "load.probe", smatchet::lua::kLuaSourceTextOnly);
    REQUIRE(viaLoad.valid());
    const std::string refusal = viaLoad.get<std::string>();
    CHECK(refusal.find("binary") != std::string::npos);
}

TEST_CASE("Lua sandbox env · real load still compiles source text and keeps its environment rules") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    sol::protected_function_result plain = L.safe_script("return load('return 6 * 7')()", sol::script_pass_on_error,
                                                         "load.text", smatchet::lua::kLuaSourceTextOnly);
    REQUIRE(plain.valid());
    CHECK(plain.get<int>() == 42);

    // An explicit environment is still honoured (4th argument), a missing one still means "globals".
    sol::protected_function_result withEnv =
        L.safe_script("return load('return x', 'c', 't', { x = 5 })()", sol::script_pass_on_error, "load.env",
                      smatchet::lua::kLuaSourceTextOnly);
    REQUIRE(withEnv.valid());
    CHECK(withEnv.get<int>() == 5);

    // Hardening twice changes nothing (InitLuaCore may run again on a reused state).
    smatchet::lua::HardenLuaGlobals(L);
    sol::protected_function_result again = L.safe_script("return load('return 1 + 1')()", sol::script_pass_on_error,
                                                         "load.again", smatchet::lua::kLuaSourceTextOnly);
    REQUIRE(again.valid());
    CHECK(again.get<int>() == 2);
}

TEST_CASE("Lua sandbox env · ordinary scripts are unaffected") {
    LuaHostFixture fx;
    sol::state& L = fx.state();

    const SandboxRun run =
        RunSandboxed(L, "local parts = {}\n"
                        "for i = 1, 3 do parts[#parts + 1] = string.format('%d', i) end\n"
                        "local ok = pcall(function() error('x') end)\n"
                        "return table.concat(parts, ',') .. ' ' .. tostring(math.floor(2.5)) .. ' ' ..\n"
                        "       type(os.time()) .. ' ' .. tostring(ok) .. ' ' .. ('abc'):upper()");
    REQUIRE(run.ok);
    CHECK(run.text == "1,2,3 2 number false ABC");
}

TEST_CASE("Lua sandbox env · a script cannot change an API or library table for the next script" *
          doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& L = fx.state();
    sol::table api = L.create_table();
    api.set_function("name", []() { return std::string("host"); });
    L["tracker"] = api;

    // The script's own change works for itself...
    const SandboxRun change = RunSandboxed(L, "tracker.name = function() return 'script' end\n"
                                              "tracker.extra = 1\n"
                                              "table.concat = function() return 'script' end\n"
                                              "math.floor = nil; os.time = nil; string.upper = nil\n"
                                              "return tracker.name() .. table.concat({})");
    REQUIRE(change.ok);
    CHECK(change.text == "scriptscript");

    // ...and is gone for the next one.
    const SandboxRun next =
        RunSandboxed(L, "return tracker.name() .. ',' .. type(tracker.extra) .. ',' .. table.concat({ 'a', 'b' }) ..\n"
                        "       ',' .. type(math.floor) .. ',' .. type(os.time) .. ',' .. string.upper('x')");
    REQUIRE(next.ok);
    CHECK(next.text == "host,nil,ab,function,function,X");
}
