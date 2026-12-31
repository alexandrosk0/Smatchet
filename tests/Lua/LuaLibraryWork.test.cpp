// LuaLibraryWork — the string and table library functions that loop inside a single Lua instruction, where
// the instruction hook does not see their work: what they return for ordinary scripts, and the work limit
// (Lua/LuaWorkBudget.h) that stops a run which asks too much of them.

#include "LuaHostFixture.h"

#include "Lua/LuaHookGuard.h"

#include <doctest/doctest.h>

#include <set>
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

// The cases below run under a small work budget so that a stop takes microseconds. Production's default is
// smatchet::lua::kLuaWorkBudget.
namespace {

constexpr long long kSmallWorkBudget = 200000;

std::string RunWithWork(sol::state& lua, const std::string& code, long long workBudget = kSmallWorkBudget) {
    const LuaHookGuard guard(lua, smatchet::lua::kLuaHookInstructionBudget, workBudget);
    const sol::protected_function_result r = lua.safe_script(code, sol::script_pass_on_error);
    if (!r.valid()) {
        const sol::error err = r;
        return std::string("error: ") + err.what();
    }
    return r.get<std::string>();
}

bool StoppedByLimit(const std::string& outcome) {
    return outcome.find("Script execution timeout exceeded.") != std::string::npos;
}

} // namespace

TEST_CASE("Lua library work · a pattern that keeps retrying is stopped" * doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    // One instruction each. Reaching the CHECK at all is half the proof: without the limit the first one
    // does not come back.
    CHECK(StoppedByLimit(RunWithWork(lua, "return tostring(string.find(('a'):rep(100000), ('a*'):rep(20) .. 'b'))")));
    CHECK(StoppedByLimit(RunWithWork(lua, "return tostring(string.match(('a'):rep(100000), ('a-'):rep(20) .. 'b'))")));
    CHECK(StoppedByLimit(RunWithWork(lua, "return (string.gsub(('a'):rep(100000), ('a*'):rep(20) .. 'b', ''))")));
    CHECK(StoppedByLimit(RunWithWork(lua, "for w in string.gmatch(('a'):rep(100000), ('a*'):rep(20) .. 'b') do end "
                                          "return 'done'")));
    // A long character set is walked once per subject character.
    CHECK(StoppedByLimit(RunWithWork(lua, "return tostring(string.find(('x'):rep(100000), "
                                          "'[' .. ('a'):rep(100000) .. ']'))")));
    // A balanced match and a back-reference tried at every position.
    CHECK(StoppedByLimit(RunWithWork(lua, "return tostring(string.find(('('):rep(100000), '%b()'))")));
    CHECK(StoppedByLimit(RunWithWork(lua, "return tostring(string.find(('a'):rep(100000), "
                                          "'(' .. ('a'):rep(40000) .. ')%1b'))")));
}

TEST_CASE("Lua library work · a plain search that almost matches everywhere is stopped" *
          doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    CHECK(StoppedByLimit(
        RunWithWork(lua, "return tostring(string.find(('a'):rep(400000), ('a'):rep(200000) .. 'b', 1, true))")));
    // No special characters: `find` takes the plain path without being asked.
    CHECK(
        StoppedByLimit(RunWithWork(lua, "return tostring(string.find(('a'):rep(400000), ('a'):rep(200000) .. 'b'))")));
}

TEST_CASE("Lua library work · table functions over a made-up range are stopped before they start" *
          doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    CHECK(StoppedByLimit(RunWithWork(lua, "table.move({}, 1, 1000000000000000, 2) return 'done'")));
    CHECK(StoppedByLimit(RunWithWork(lua, "table.move({}, math.mininteger + 1, -1, 1, {}) return 'done'")));
    // A table whose length is huge without holding much: sixty keys, filled from the top down.
    const std::string sparse = "local t = {} for k = 59, 0, -1 do t[1 << k] = true end ";
    CHECK_EQ(RunWithWork(lua, sparse + "return tostring(#t)"), "576460752303423488");
    CHECK(StoppedByLimit(RunWithWork(lua, sparse + "table.insert(t, 1, true) return 'done'")));
    CHECK(StoppedByLimit(RunWithWork(lua, sparse + "table.remove(t, 1) return 'done'")));
    // The table is still what it was: nothing moved before the stop.
    CHECK_EQ(RunWithWork(lua, "local t = {1, 2, 3} pcall(table.move, t, 1, 1000000000000000, 2) return 'unreached'")
                 .find("error: "),
             0u);
    CHECK(StoppedByLimit(RunWithWork(lua, "local t = table.pack(string.byte(('x'):rep(100000), 1, -1)) "
                                          "table.sort(t) return 'done'")));
}

TEST_CASE("Lua library work · the budget is shared by the whole run, and pcall does not lift it") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    // Each call is well under the budget; together they are not.
    CHECK(StoppedByLimit(RunWithWork(lua, "local s = ('a'):rep(50000) for i = 1, 100 do string.find(s, 'a*b') end "
                                          "return 'done'")));
    // Caught once, the script is stopped again at its next step.
    CHECK(StoppedByLimit(RunWithWork(lua, "pcall(string.find, ('a'):rep(100000), ('a*'):rep(20) .. 'b') "
                                          "local n = 0 for i = 1, 10 do n = n + i end return tostring(n)")));
    CHECK(StoppedByLimit(RunWithWork(lua, "pcall(table.move, {}, 1, 1000000000000000, 2) "
                                          "return (string.gsub('abc', 'b', 'x'))")));
}

TEST_CASE("Lua library work · each run starts with a full budget, and host work is not limited") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    CHECK(StoppedByLimit(RunWithWork(lua, "return tostring(string.find(('a'):rep(100000), ('a*'):rep(20) .. 'b'))")));
    CHECK_EQ(RunWithWork(lua, "return (string.gsub('a,b,c', ',', ';'))"), "a;b;c");

    // An iterator made in one run and kept: its work is charged to the run that steps it.
    CHECK_EQ(RunWithWork(lua, "kept = string.gmatch(('a'):rep(100000), ('a*'):rep(20) .. 'b') return 'made'"), "made");
    CHECK(StoppedByLimit(RunWithWork(lua, "kept() return 'done'")));

    // Outside a guard nothing is charged: the host may run library functions of any size.
    sol::protected_function_result r =
        lua.safe_script("local t = table.pack(string.byte(('x'):rep(100000), 1, -1)) table.sort(t) "
                        "return select(2, string.gsub(('a'):rep(300000), 'a', 'b'))",
                        sol::script_pass_on_error);
    REQUIRE(r.valid());
    CHECK_EQ(r.get<int>(), 300000);
}

TEST_CASE("Lua library work · ordinary heavy use fits the production budget") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    // A megabyte of text searched and rewritten, and a table of 50000 numbers sorted, in one run.
    CHECK_EQ(RunGuarded(lua, "local text = ('The quick brown fox jumps over the lazy dog. '):rep(23000) "
                             "local _, words = text:gsub('%a+', '%0') "
                             "local a = text:find('lazy cat', 1, true) "
                             "local t = table.pack(string.byte(text, 1, 50000)) table.sort(t) "
                             "for i = 1, 20 do table.insert(t, 1, i) end "
                             "return words .. '/' .. tostring(a) .. '/' .. #t"),
             "207000/nil/50020");
}

namespace {

// How long one call of a standard library function can run.
enum class Cost {
    kFixed,   // set by the number of arguments or a small constant
    kMemory,  // one pass over data the script holds or builds, which the memory limit caps
    kCharged, // loops over a length the script chooses: charges the work budget
    kRunsLua, // its time is spent in Lua code it calls, which the instruction hook counts
};

struct LibraryFunction {
    const char* name;
    Cost cost;
};

// Every standard library function a script can reach on the fixture's state, which opens the libraries
// production opens. A function Lua or the host adds must be classified here before it ships; one that loops
// over a script-chosen length must charge the budget. kMemory bounds one call, not a run that repeats it.
const LibraryFunction kLibraryFunctions[] = {
    {"assert", Cost::kFixed},          {"collectgarbage", Cost::kMemory}, // blocked in the sandbox environment
    {"error", Cost::kFixed},           {"getmetatable", Cost::kFixed},    {"ipairs", Cost::kFixed},
    {"load", Cost::kMemory},           {"next", Cost::kMemory}, // skips the emptied slots of a table
    {"pairs", Cost::kFixed},           {"pcall", Cost::kRunsLua},         {"print", Cost::kMemory},
    {"rawequal", Cost::kMemory},       {"rawget", Cost::kFixed},          {"rawlen", Cost::kFixed},
    {"rawset", Cost::kFixed},          {"select", Cost::kFixed},          {"setmetatable", Cost::kFixed},
    {"tonumber", Cost::kMemory},       {"tostring", Cost::kMemory},       {"type", Cost::kFixed},
    {"xpcall", Cost::kRunsLua},        {"math.abs", Cost::kFixed},        {"math.acos", Cost::kFixed},
    {"math.asin", Cost::kFixed},       {"math.atan", Cost::kFixed},       {"math.ceil", Cost::kFixed},
    {"math.cos", Cost::kFixed},        {"math.deg", Cost::kFixed},        {"math.exp", Cost::kFixed},
    {"math.floor", Cost::kFixed},      {"math.fmod", Cost::kFixed},       {"math.log", Cost::kFixed},
    {"math.max", Cost::kFixed},        {"math.min", Cost::kFixed},        {"math.modf", Cost::kFixed},
    {"math.rad", Cost::kFixed},        {"math.random", Cost::kFixed},     {"math.randomseed", Cost::kFixed},
    {"math.sin", Cost::kFixed},        {"math.sqrt", Cost::kFixed},       {"math.tan", Cost::kFixed},
    {"math.tointeger", Cost::kFixed},  {"math.type", Cost::kFixed},       {"math.ult", Cost::kFixed},
    {"os.clock", Cost::kFixed},        {"os.difftime", Cost::kFixed},     {"os.time", Cost::kFixed},
    {"string.byte", Cost::kMemory},    {"string.char", Cost::kFixed},     {"string.find", Cost::kCharged},
    {"string.format", Cost::kMemory},  {"string.gmatch", Cost::kCharged}, {"string.gsub", Cost::kCharged},
    {"string.len", Cost::kFixed},      {"string.lower", Cost::kMemory},   {"string.match", Cost::kCharged},
    {"string.pack", Cost::kMemory},    {"string.packsize", Cost::kFixed}, {"string.rep", Cost::kMemory},
    {"string.reverse", Cost::kMemory}, {"string.sub", Cost::kMemory},     {"string.unpack", Cost::kMemory},
    {"string.upper", Cost::kMemory},   {"table.concat", Cost::kCharged},  {"table.insert", Cost::kCharged},
    {"table.move", Cost::kCharged},    {"table.pack", Cost::kFixed},      {"table.remove", Cost::kCharged},
    {"table.sort", Cost::kCharged},    {"table.unpack", Cost::kFixed},
};

// A script that drives each charged function over more work than the small budget allows.
const char* OverBudgetScript(const std::string& name) {
    if (name == "string.find") {
        return "string.find(('a'):rep(100000), ('a*'):rep(20) .. 'b')";
    }
    if (name == "string.match") {
        return "string.match(('a'):rep(100000), ('a*'):rep(20) .. 'b')";
    }
    if (name == "string.gmatch") {
        return "string.gmatch(('a'):rep(100000), ('a*'):rep(20) .. 'b')()";
    }
    if (name == "string.gsub") {
        return "string.gsub(('a'):rep(100000), ('a*'):rep(20) .. 'b', '')";
    }
    if (name == "table.concat") {
        return "table.concat({}, '', 1, 1000000000000000)";
    }
    if (name == "table.insert") {
        return "table.insert(table.pack(string.byte(('x'):rep(100000), 1, -1)), 1, 0)";
    }
    if (name == "table.remove") {
        return "table.remove(table.pack(string.byte(('x'):rep(100000), 1, -1)), 1)";
    }
    if (name == "table.move") {
        return "table.move({}, 1, 1000000000000000, 2)";
    }
    if (name == "table.sort") {
        return "table.sort(table.pack(string.byte(('x'):rep(100000), 1, -1)))";
    }
    return nullptr;
}

std::set<std::string> ReachableLibraryFunctions(sol::state& lua) {
    std::set<std::string> names;
    const auto collect = [&names](const sol::table& from, const std::string& prefix) {
        for (const auto& entry : from) {
            if (entry.first.get_type() != sol::type::string || entry.second.get_type() != sol::type::function) {
                continue;
            }
            const std::string name = entry.first.as<std::string>();
            if (name.compare(0, 4, "sol.") != 0) { // sol2 keeps helpers of its own in the globals
                names.insert(prefix + name);
            }
        }
    };
    collect(lua.globals(), "");
    for (const char* library : {"string", "table", "math", "os"}) {
        const sol::object table = lua[library];
        REQUIRE(table.is<sol::table>());
        collect(table.as<sol::table>(), std::string(library) + ".");
    }
    return names;
}

} // namespace

TEST_CASE("Lua library work · every reachable library function has a known cost" * doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    std::set<std::string> classified;
    for (const LibraryFunction& function : kLibraryFunctions) {
        classified.insert(function.name);
    }
    const std::set<std::string> reachable = ReachableLibraryFunctions(lua);
    for (const std::string& name : reachable) {
        CHECK_MESSAGE(classified.count(name) == 1u, "not classified: ", name);
    }
    for (const std::string& name : classified) {
        CHECK_MESSAGE(reachable.count(name) == 1u, "classified but not reachable: ", name);
    }
}

TEST_CASE("Lua library work · every function classified as charged is stopped over budget" *
          doctest::test_suite("[high-risk]")) {
    for (const LibraryFunction& function : kLibraryFunctions) {
        if (function.cost != Cost::kCharged) {
            continue;
        }
        CAPTURE(function.name);
        const char* script = OverBudgetScript(function.name);
        REQUIRE(script != nullptr);
        LuaHostFixture fx;
        CHECK(StoppedByLimit(RunWithWork(fx.state(), std::string(script) + " return 'done'")));
    }
}

TEST_CASE("Lua library work · the less common matcher paths are charged too" * doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    // A frontier tests its set without going through the single-character match.
    CHECK(StoppedByLimit(RunWithWork(lua, "return tostring(string.find(('x'):rep(100000), "
                                          "'%f[' .. ('a'):rep(100000) .. ']'))")));
    // A long set costs a walk to its end even on an empty subject.
    CHECK(StoppedByLimit(RunWithWork(lua, "local set = '[' .. ('a'):rep(1000000) .. ']' "
                                          "for i = 1, 100 do string.find('', set) end return 'done'")));
    // A replacement text that names an empty capture many times builds nothing, and is walked per match.
    CHECK(StoppedByLimit(RunWithWork(lua, "return (string.gsub(('a'):rep(200000), '(b*)', ('%1'):rep(200000)))")));
    // A built-in function as the replacement runs no Lua instructions.
    CHECK(StoppedByLimit(RunWithWork(lua, "return (string.gsub(('a'):rep(300000), '()', math.abs))")));
    // A built-in function as the order function runs no Lua instructions.
    CHECK(StoppedByLimit(RunWithWork(lua, "local a = ('k'):rep(100000) local t = {} for i = 1, 64 do t[i] = a end "
                                          "table.sort(t, string.upper) return 'done'")));
    // Short strings in a long table still cost a compare each.
    CHECK(StoppedByLimit(RunWithWork(lua, "local a, b = ('k'):rep(200) .. 'a', ('k'):rep(200) .. 'b' "
                                          "local t = table.pack(a, b) "
                                          "for i = 1, 12 do table.move(t, 1, #t, #t + 1) end "
                                          "table.sort(t) return 'done'")));
    // A replacement table, and a concat of many numbers: each element is looked up or converted.
    CHECK(StoppedByLimit(RunWithWork(lua, "return (string.gsub(('a'):rep(100000), '.', {a = 0.5}))")));
    CHECK(StoppedByLimit(RunWithWork(lua, "local t = {0.5} for i = 1, 14 do table.move(t, 1, #t, #t + 1) end "
                                          "return table.concat(t)")));
    // A long pattern is read before any matching, and an unclosed set is read to its end.
    CHECK(StoppedByLimit(RunWithWork(lua, "local p = ('b'):rep(1000000) for i = 1, 10 do string.find('', p) end "
                                          "return 'done'")));
    CHECK(StoppedByLimit(RunWithWork(lua, "local p = '[' .. ('b'):rep(1000000) "
                                          "for i = 1, 10 do pcall(string.find, 'x', p) end return 'done'")));
    // A sort of few elements whose comparisons each read two long strings.
    CHECK(StoppedByLimit(RunWithWork(lua, "local a, b = ('k'):rep(8000000) .. 'a', ('k'):rep(8000000) .. 'b' "
                                          "local t = {} for i = 1, 64 do t[i] = (i % 2 == 0) and a or b end "
                                          "table.sort(t) return 'done'")));
}

TEST_CASE("Lua library work · calls that used to loop over nothing return at once") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    CHECK_EQ(RunGuarded(lua, "return '<' .. string.rep('', math.maxinteger) .. '>'"), "<>");
    CHECK_EQ(RunGuarded(lua, "return '<' .. string.rep('', math.maxinteger, '') .. '>'"), "<>");
    CHECK_EQ(RunGuarded(lua, "return string.rep('', 5, ',')"), ",,,,");
    CHECK_EQ(RunGuarded(lua, "return string.rep('ab', 3, '-')"), "ab-ab-ab");
    // A back-reference to a position capture never matches; it is not work.
    CHECK_EQ(RunGuarded(lua, "return tostring(string.find('abc', '()%1'))"), "nil");
}

TEST_CASE("Lua library work · an iterator that failed can be stepped again safely" *
          doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    // Each step ends in "pattern too complex". The depth limit must hold on every step, not only the first.
    CHECK_EQ(RunGuarded(lua,
                        "local it = string.gmatch(('a'):rep(300000), ('a?'):rep(300000) .. 'b') "
                        "local out = {} for i = 1, 4 do local ok, err = pcall(it) "
                        "out[i] = tostring(ok) .. ':' .. tostring(string.find(err, 'too complex', 1, true) ~= nil) end "
                        "return table.concat(out, ' ')"),
             "false:true false:true false:true false:true");
}

TEST_CASE("Lua library work · splitting a text line by line fits the production budget") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    CHECK_EQ(RunGuarded(lua, "local text = (('x'):rep(49) .. '\\n'):rep(9000) local pos, lines = 1, 0 "
                             "while true do local at = text:find('\\n', pos, true) if not at then break end "
                             "lines = lines + 1 pos = at + 1 end return tostring(lines)"),
             "9000");
}

TEST_CASE("Lua library work · sorting a few thousand long lines fits the production budget") {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    CHECK_EQ(RunGuarded(lua,
                        "local t = {} for i = 1, 5000 do t[i] = ('line '):rep(60) .. tostring((i * 7919) % 5000) end "
                        "table.sort(t) return tostring(#t) .. '/' .. tostring(t[1] < t[5000])"),
             "5000/true");
}

TEST_CASE("Lua library work · a spent budget stops the run under a hook that does not raise by itself" *
          doctest::test_suite("[high-risk]")) {
    LuaHostFixture fx;
    sol::state& lua = fx.state();

    // An automation job has a hook of its own, which lets the script run on. Catching the error must not.
    const smatchet::lua::LuaWorkScope work(lua.lua_state(), kSmallWorkBudget);
    lua_sethook(lua.lua_state(), [](lua_State*, lua_Debug*) {}, LUA_MASKCOUNT, 1000);
    const sol::protected_function_result r =
        lua.safe_script("pcall(string.find, ('a'):rep(100000), ('a*'):rep(20) .. 'b') "
                        "local n = 0 for i = 1, 1000 do n = n + i end return 'done'",
                        sol::script_pass_on_error);
    const bool stopped = !r.valid();
    const bool reached = smatchet::lua::LuaLimitReached(lua.lua_state());
    lua_sethook(lua.lua_state(), nullptr, 0, 0);
    CHECK(stopped);
    CHECK(reached);
}
