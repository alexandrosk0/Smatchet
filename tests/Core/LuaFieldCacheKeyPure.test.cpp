#include <doctest/doctest.h>

#include "LuaFieldCacheKeyPure.h"

#include <string>

using smatchet::lua::LuaFieldCacheKeyMatches;
using smatchet::lua::MakeLuaFieldCacheKey;

TEST_CASE("LuaFieldCacheKey: one ticket and field drawn in two panes has two entries") {
    CHECK(MakeLuaFieldCacheKey("A-1", "progress", 7) == MakeLuaFieldCacheKey("A-1", "progress", 7));
    CHECK(MakeLuaFieldCacheKey("A-1", "progress", 7) != MakeLuaFieldCacheKey("A-1", "progress", 8));
}

TEST_CASE("LuaFieldCacheKeyMatches: invalidation finds an entry whatever pane drew it") {
    const std::string a1 = "A-1";
    const std::string a = "A";
    const std::string progress = "progress";
    const std::string prog = "prog";
    // Place ids with zero bytes must not be read as separators.
    for (const std::uint32_t place : {0u, 7u, 0x00ff0000u, 0xffffffffu}) {
        CAPTURE(place);
        const std::string key = MakeLuaFieldCacheKey(a1, progress, place);
        CHECK(LuaFieldCacheKeyMatches(key, &a1, &progress));
        CHECK(LuaFieldCacheKeyMatches(key, &a1, nullptr));
        CHECK(LuaFieldCacheKeyMatches(key, nullptr, &progress));
        CHECK_FALSE(LuaFieldCacheKeyMatches(key, &a, nullptr));
        CHECK_FALSE(LuaFieldCacheKeyMatches(key, nullptr, &prog));
    }
    CHECK_FALSE(LuaFieldCacheKeyMatches("broken", nullptr, nullptr));
}
