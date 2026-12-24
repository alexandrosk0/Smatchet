#pragma once

// A text argument of a Lua binding. It takes a number too, written the way Lua writes it, because Lua itself takes one
// wherever it wants text, and scripts pass counts and field values without `tostring`. Every other type is refused,
// where a plain std::string parameter refuses numbers as well.

#ifndef SMATCHET_LUA_LUA_TEXT_H
#define SMATCHET_LUA_LUA_TEXT_H

#include <cstddef>
#include <limits> // before sol.hpp, which uses it without including it
#include <string>
#include <type_traits>
#include <utility>

#include <sol/sol.hpp>

namespace smatchet {
namespace lua {

struct LuaText {
    std::string Value;
};

} // namespace lua
} // namespace smatchet

namespace sol {

template <> struct lua_type_of<smatchet::lua::LuaText> : std::integral_constant<type, type::string> {};

namespace stack {

template <> struct checker<smatchet::lua::LuaText, type::string> {
    template <typename Handler> static bool check(lua_State* L, int index, Handler&& handler, record& tracking) {
        tracking.use(1);
        const type actual = type_of(L, index);
        if (actual == type::string || actual == type::number) {
            return true;
        }
        std::forward<Handler>(handler)(L, index, type::string, actual, "text or a number is needed here");
        return false;
    }
};

template <> struct getter<smatchet::lua::LuaText> {
    static smatchet::lua::LuaText get(lua_State* L, int index, record& tracking) {
        tracking.use(1);
        smatchet::lua::LuaText text;
        lua_pushvalue(L, index); // converting works on a copy, so the script's own value stays a number
        std::size_t length = 0;
        const char* const bytes = lua_tolstring(L, -1, &length);
        if (bytes != nullptr) {
            text.Value.assign(bytes, length);
        }
        lua_pop(L, 1);
        return text;
    }
};

} // namespace stack
} // namespace sol

#endif // SMATCHET_LUA_LUA_TEXT_H
