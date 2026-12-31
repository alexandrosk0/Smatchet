// LuaLibraryWork — what the string and table library functions return for ordinary scripts. These are the
// functions that loop inside a single Lua instruction, so the instruction hook does not see their work.

#include "LuaHostFixture.h"

#include "Lua/LuaHookGuard.h"

#include <doctest/doctest.h>

#include <string>

using smatchet::lua::LuaHookGuard;
using smatchet_test::LuaHostFixture;

namespace {

// Runs `code` the way the host runs a script: under the production guard. Returns what the script returned
// (a string), or the error text prefixed with "error: ".
std::string RunGuarded(sol::state& lua, const std::string& code) {
    const LuaHookGuard guard(lua);
    const sol::protected_function_result r = lua.safe_script(code, sol::script_pass_on_error);
    if (!r.valid()) {
        const sol::error err = r;
        return std::string("error: ") + err.what();
    }
    return r.get<std::string>();
}

} // namespace

TEST_CASE("Lua library work · pattern functions return what Lua documents") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    CHECK_EQ(RunGuarded(lua, "local a, b = string.find('hello world', 'o w') return a .. ',' .. b"), "5,7");
    CHECK_EQ(RunGuarded(lua, "local a, b = string.find('a.b.c', '.', 3, true) return a .. ',' .. b"), "4,4");
    CHECK_EQ(RunGuarded(lua, "return tostring(string.find('hello', 'xyz', 1, true))"), "nil");
    CHECK_EQ(RunGuarded(lua, "return tostring(string.find('hello', 'l+o$'))"), "3");
    CHECK_EQ(RunGuarded(lua, "local k, v = ('key = value'):match('^(%w+)%s*=%s*(%w+)$') return k .. '|' .. v"),
             "key|value");
    CHECK_EQ(RunGuarded(lua, "return (('THE (quick) fox'):match('%((%a+)%)'))"), "quick");
    CHECK_EQ(RunGuarded(lua, "return (('f(a(b)c) tail'):match('%b()'))"), "(a(b)c)");
    CHECK_EQ(RunGuarded(lua, "return (('say hello hello twice'):match('(%a+) %1'))"), "hello");
    CHECK_EQ(RunGuarded(lua, "return (('THE (quick) fox'):gsub('%f[%a]%a+', string.lower))"), "the (quick) fox");
    CHECK_EQ(RunGuarded(lua, "return (('x = [abc-]'):match('[%[%]a-c%-]+'))"), "[abc-]");
    CHECK_EQ(RunGuarded(lua, "local s, n = ('a,b,,c'):gsub(',', ';') return s .. '/' .. n"), "a;b;;c/3");
    CHECK_EQ(RunGuarded(lua, "local out = {} for w in ('one two  three'):gmatch('%a+') do out[#out + 1] = w end "
                             "return table.concat(out, '+')"),
             "one+two+three");
    CHECK_EQ(RunGuarded(lua, "return (('aaa'):gsub('a-', 'x'))"), "xaxaxax");
    CHECK_EQ(RunGuarded(lua, "return tostring(('abc'):find('b', -10))"), "2");
    CHECK_EQ(RunGuarded(lua, "return tostring(('abc'):find('', 10))"), "nil");
}

TEST_CASE("Lua library work · plain search retries after a candidate that fails, for a needle of any length") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    CHECK_EQ(RunGuarded(lua, "local a, b = ('aab'):find('ab', 1, true) return a .. ',' .. b"), "2,3");
    CHECK_EQ(RunGuarded(lua, "local a, b = ('abcabd'):find('abd') return a .. ',' .. b"), "4,6");
    // Needles longer than 256 bytes: a match, a miss in the last byte only, and that miss followed by the match.
    const std::string longNeedle = "local n = ('k'):rep(299) .. 'Z' ";
    CHECK_EQ(RunGuarded(lua, longNeedle + "local a, b = ('xx' .. n .. 'yy'):find(n, 1, true) return a .. ',' .. b"),
             "3,302");
    CHECK_EQ(
        RunGuarded(lua, longNeedle + "return tostring((('k'):rep(299) .. 'Y' .. ('k'):rep(100)):find(n, 1, true))"),
        "nil");
    CHECK_EQ(RunGuarded(lua, longNeedle + "local a, b = (('k'):rep(299) .. 'Y' .. n):find(n, 1, true) "
                                          "return a .. ',' .. b"),
             "301,600");
    // Exactly at the 256 and 257 byte marks after the first byte.
    CHECK_EQ(RunGuarded(lua, "local n = ('q'):rep(257) return tostring((('q'):rep(256) .. 'r' .. n):find(n, 1, true))"),
             "258");
    CHECK_EQ(RunGuarded(lua, "local n = ('q'):rep(258) return tostring((('q'):rep(257) .. 'r' .. n):find(n, 1, true))"),
             "259");
}

TEST_CASE("Lua library work · table functions return what Lua documents") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    CHECK_EQ(RunGuarded(lua, "local t = {1, 2, 4} table.insert(t, 3, 3) table.insert(t, 5) "
                             "return table.concat(t, ',')"),
             "1,2,3,4,5");
    CHECK_EQ(RunGuarded(lua, "local t = {1, 2, 3, 4} local a = table.remove(t, 1) local b = table.remove(t) "
                             "return a .. '/' .. b .. '/' .. table.concat(t, ',')"),
             "1/4/2,3");
    CHECK_EQ(RunGuarded(lua, "local t = {1, 2, 3, 4, 5} table.move(t, 1, 3, 3) return table.concat(t, ',')"),
             "1,2,1,2,3");
    CHECK_EQ(RunGuarded(lua, "local t = {1, 2, 3, 4, 5} table.move(t, 3, 5, 1) return table.concat(t, ',')"),
             "3,4,5,4,5");
    CHECK_EQ(RunGuarded(lua, "local t = table.move({1, 2, 3}, 1, 3, 2, {9}) return table.concat(t, ',')"), "9,1,2,3");
    CHECK_EQ(RunGuarded(lua, "local t = table.move({1, 2, 3}, 3, 1, 1, {}) return tostring(#t)"), "0");
    CHECK_EQ(RunGuarded(lua, "local t = {5, 2, 9, 1, 5, 6} table.sort(t) return table.concat(t, ',')"), "1,2,5,5,6,9");
    CHECK_EQ(RunGuarded(lua, "local t = {'pear', 'fig', 'apple'} table.sort(t, function(a, b) return #a < #b end) "
                             "return table.concat(t, ',')"),
             "fig,pear,apple");
    CHECK(RunGuarded(lua, "table.insert({1, 2}, 5, 0) return 'no'").find("position out of bounds") !=
          std::string::npos);
}
