// LuaConsoleLines.test.cpp — the lists behind the Scripting window stay bounded, whatever a failing script reports.

#include "LuaConsoleLines.h"

#include <doctest/doctest.h>

#include <string>

TEST_CASE("LuaConsoleLines: repeats raise a count instead of adding lines") {
    LuaConsoleLines lines(300, 1024);
    for (int i = 0; i < 2400; ++i) {
        lines.Add("cell provider failed");
    }
    REQUIRE(lines.Lines().size() == 1);
    CHECK(lines.Lines().front().Repeats == 2400);
    CHECK(lines.Lines().front().Shown() == "cell provider failed  (x2400)");

    lines.Add("another");
    lines.Add("cell provider failed");
    REQUIRE(lines.Lines().size() == 3); // only neighbours are one line, so the order of events stays readable
    CHECK(lines.Lines().back().Shown() == "cell provider failed");
}

TEST_CASE("LuaConsoleLines: a repeat asks for a new measurement") {
    LuaConsoleLines lines(300, 1024);
    lines.Add("a");
    lines.Lines().front().Width = 8.0f;
    lines.Lines().front().Height = 16.0f;
    lines.Add("a");
    CHECK(lines.Lines().front().Height == 0.0f); // "(x2)" made it wider
}

TEST_CASE("LuaConsoleLines: the oldest lines go when there are too many or they are too large") {
    LuaConsoleLines few(3, 1024);
    for (int i = 0; i < 10; ++i) {
        few.Add(std::to_string(i));
    }
    REQUIRE(few.Lines().size() == 3);
    CHECK(few.Lines().front().Text == "7");
    CHECK(few.Lines().back().Text == "9");

    LuaConsoleLines small(300, 10);
    small.Add("12345");
    small.Add("67890");
    CHECK(small.Lines().size() == 2);
    small.Add("x");
    REQUIRE(small.Lines().size() == 2);
    CHECK(small.Lines().front().Text == "67890");
    small.Add(std::string(100, 'y')); // one line larger than the limit is still shown, alone
    REQUIRE(small.Lines().size() == 1);
    CHECK(small.Lines().front().Text.size() == 100);
    small.Clear();
    small.Add("1234567890");
    small.Add("a");
    CHECK(small.Lines().size() == 1); // clearing also resets the byte count: 10 + 1 is over, so only "a" is left
}
