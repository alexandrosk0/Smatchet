// LuaOsTime.test.cpp — os.time and os.date of the script sandbox (Lua/LuaOsTime.h), through the real InitLuaCore: the
// forms standard Lua has, and an error instead of a bad strftime call for the ones it does not.

#include "ILuaBindingHost.h"
#include "FakeLuaBindingHost.h"

#include <doctest/doctest.h>

#include <string>

namespace {

struct Sandbox {
    smatchet_tests::FakeLuaBindingHost Host;
    sol::state Lua;
    Sandbox() { smatchet::lua::InitLuaCore(Lua, &Host); }

    std::string Eval(const std::string& expression) {
        const auto result = Lua.safe_script("return tostring(" + expression + ")", sol::script_pass_on_error);
        if (!result.valid()) {
            const sol::error error = result;
            return std::string("error: ") + error.what();
        }
        return result.get<std::string>();
    }
    bool Fails(const std::string& expression, const std::string& reason) {
        const std::string text = Eval(expression);
        return text.rfind("error: ", 0) == 0 && text.find(reason) != std::string::npos;
    }
};

} // namespace

TEST_CASE("os.time reads a date table") {
    Sandbox s;
    CHECK(s.Eval("os.time({year=2026,month=1,day=2}) - os.time({year=2026,month=1,day=1})") == "86400");
    CHECK(s.Eval("os.time({year=2026,month=1,day=1,hour=13}) - os.time({year=2026,month=1,day=1})") == "3600");
    CHECK(s.Eval("os.date('%Y-%m-%d', os.time({year=2026,month=1,day=32}))") == "2026-02-01");
    CHECK(s.Eval("os.difftime(os.time(), os.time({year=2020,month=1,day=1})) > 0") == "true");
    CHECK(s.Eval("math.type(os.time())") == "integer");
}

TEST_CASE("os.time refuses a date table it cannot use") {
    Sandbox s;
    CHECK(s.Fails("os.time({month=1,day=1})", "field 'year' missing"));
    CHECK(s.Fails("os.time({year='x',month=1,day=1})", "field 'year' is not an integer"));
    CHECK(s.Fails("os.time({year=1 << 40,month=1,day=1})", "field 'year' is out-of-bound"));
    CHECK(s.Fails("os.time('2026-01-01')", "table expected"));
}

TEST_CASE("os.date gives UTC for ! and a table for *t") {
    Sandbox s;
    CHECK(s.Eval("os.date('!%Y-%m-%d %H:%M:%S', 0)") == "1970-01-01 00:00:00");
    CHECK(s.Eval("os.date('!*t', 86400).day") == "2");
    CHECK(s.Eval("os.date('!*t', 86400).yday") == "2");
    CHECK(s.Eval("os.date('!*t', 0).isdst") == "false");
    CHECK(s.Eval("os.time(os.date('*t', 1700000000))") == "1700000000");
    CHECK(s.Eval("#os.date() > 0") == "true");
}

TEST_CASE("os.date keeps text and every C99 conversion") {
    Sandbox s;
    CHECK(s.Eval("os.date('!on %F at %T, 100%%', 0)") == "on 1970-01-01 at 00:00:00, 100%");
    CHECK(s.Eval("os.date('!%Ey/%Od', 0)") == "70/01");
    CHECK(s.Eval("#os.date('!a\\0b', 0)") == "3");
    CHECK(s.Eval("os.date('!%S', 1.9)") == "01"); // a computed time may have a fraction
    CHECK(s.Eval("#os.date(('x'):rep(1000))") == "1000");
}

TEST_CASE("os.date raises an error for a conversion C99 does not have") {
    Sandbox s;
    CHECK(s.Fails("os.date('%Q')", "invalid conversion specifier"));
    CHECK(s.Fails("os.date('100%')", "invalid conversion specifier"));
    CHECK(s.Fails("os.date('%E')", "invalid conversion specifier"));
    CHECK(s.Fails("os.date('%Ed')", "invalid conversion specifier"));
    CHECK(s.Fails("os.date('%\\0')", "invalid conversion specifier"));
}

TEST_CASE("os.date raises an error for a time that is out of range") {
    Sandbox s;
    CHECK(s.Fails("os.date('%c', 0/0)", "time out-of-bounds"));
    CHECK(s.Fails("os.date('%c', 1e300)", "time out-of-bounds"));
    CHECK(s.Fails("os.date('%c', math.maxinteger)", "cannot be represented"));
}
