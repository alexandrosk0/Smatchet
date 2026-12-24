// LuaScenarioProviderNamePure — which Lua function names a scenario may bind as a cell provider.

#include <doctest/doctest.h>

#include "LuaScenarioProviderNamePure.h"

#include <string>

using smatchet::lua::IsScenarioProviderNameAllowed;

TEST_CASE("IsScenarioProviderNameAllowed accepts render_ names, both scenario defaults included") {
    CHECK(IsScenarioProviderNameAllowed("render_fuzz_cell"));
    CHECK(IsScenarioProviderNameAllowed("render_priority_cell"));
    CHECK(IsScenarioProviderNameAllowed("render_x"));
}

TEST_CASE("IsScenarioProviderNameAllowed refuses every other name") {
    CHECK_FALSE(IsScenarioProviderNameAllowed(""));
    CHECK_FALSE(IsScenarioProviderNameAllowed("dofile"));
    CHECK_FALSE(IsScenarioProviderNameAllowed("load"));
    CHECK_FALSE(IsScenarioProviderNameAllowed("print"));
}

TEST_CASE("IsScenarioProviderNameAllowed refuses near misses of the prefix") {
    CHECK_FALSE(IsScenarioProviderNameAllowed("render"));
    CHECK_FALSE(IsScenarioProviderNameAllowed("render_")); // the prefix alone names nothing
    CHECK_FALSE(IsScenarioProviderNameAllowed("Render_cell"));
    CHECK_FALSE(IsScenarioProviderNameAllowed(" render_cell"));
    CHECK_FALSE(IsScenarioProviderNameAllowed("my_render_cell"));
    CHECK_FALSE(IsScenarioProviderNameAllowed(std::string("\0render_cell", 12)));
}
