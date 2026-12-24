#ifndef SMATCHET_LUA_LUA_OS_TIME_H
#define SMATCHET_LUA_LUA_OS_TIME_H

// `os.time` and `os.date` for the sandboxed `os` table, with the behaviour of standard Lua. Not taken from Lua's own
// library: it uses localtime/gmtime, which share one buffer between threads on some platforms, and scripts run on
// several threads here.
//
// Header-only, so the tests drive it with a plain Lua state.

#include <limits> // before sol.hpp, which uses it without including it
#include <sol/sol.hpp>

#include <cmath>
#include <climits>
#include <cstring>
#include <ctime>
#include <string>

namespace smatchet {
namespace lua {

namespace os_time_detail {

/// Broken-down form of `when`. False when the platform cannot represent it.
inline bool BreakDownTime(std::time_t when, bool utc, std::tm& out) {
    out = std::tm{};
#if defined(_WIN32)
    return (utc ? gmtime_s(&out, &when) : localtime_s(&out, &when)) == 0;
#else
    return (utc ? gmtime_r(&when, &out) : localtime_r(&when, &out)) != nullptr;
#endif
}

/// Length of the C99 conversion that starts after a '%' (1 or 2), or 0 for anything else. strftime must never see
/// another one: the Windows runtime ends the process on it.
inline std::size_t ConversionLength(const char* spec, std::size_t available) {
    const auto isOneOf = [](char c, const char* set) { return c != '\0' && std::strchr(set, c) != nullptr; };
    if (available >= 1 && isOneOf(spec[0], "aAbBcCdDeFgGhHIjmMnprRStTuUVwWxXyYzZ%")) {
        return 1;
    }
    if (available >= 2 &&
        ((spec[0] == 'E' && isOneOf(spec[1], "cCxXyY")) || (spec[0] == 'O' && isOneOf(spec[1], "deHImMSuUVwWy")))) {
        return 2;
    }
    return 0;
}

inline void SetIntField(lua_State* L, const char* key, lua_Integer value) {
    lua_pushinteger(L, value);
    lua_setfield(L, -2, key);
}

/// Writes every date field into the table on top of the stack.
inline void SetDateFields(lua_State* L, const std::tm& tm) {
    SetIntField(L, "sec", tm.tm_sec);
    SetIntField(L, "min", tm.tm_min);
    SetIntField(L, "hour", tm.tm_hour);
    SetIntField(L, "day", tm.tm_mday);
    SetIntField(L, "month", tm.tm_mon + 1);
    SetIntField(L, "year", static_cast<lua_Integer>(tm.tm_year) + 1900);
    SetIntField(L, "wday", tm.tm_wday + 1);
    SetIntField(L, "yday", tm.tm_yday + 1);
    if (tm.tm_isdst >= 0) {
        lua_pushboolean(L, tm.tm_isdst);
        lua_setfield(L, -2, "isdst");
    }
}

/// One number of the date table at index 1, minus `offset`. `fallback` < 0 makes the field mandatory.
inline int GetIntField(lua_State* L, const char* key, int fallback, int offset) {
    constexpr lua_Integer kMaxField = INT_MAX / 2;
    const int type = lua_getfield(L, 1, key);
    int isInteger = 0;
    const lua_Integer value = lua_tointegerx(L, -1, &isInteger);
    lua_pop(L, 1);
    if (isInteger == 0) {
        if (type != LUA_TNIL) {
            return luaL_error(L, "field '%s' is not an integer", key);
        }
        if (fallback < 0) {
            return luaL_error(L, "field '%s' missing in date table", key);
        }
        return fallback;
    }
    if (value < -kMaxField || value > kMaxField) {
        return luaL_error(L, "field '%s' is out-of-bound", key);
    }
    return static_cast<int>(value) - offset;
}

/// The time argument at `index`; a fraction of a second is dropped.
inline std::time_t CheckTime(lua_State* L, int index) {
    if (lua_isinteger(L, index) != 0) {
        return static_cast<std::time_t>(lua_tointeger(L, index));
    }
    const lua_Number seconds = std::floor(luaL_checknumber(L, index));
    constexpr lua_Number kLimit = 9007199254740992.0; // every whole number up to here is exact in a double
    if (!(seconds >= -kLimit && seconds <= kLimit)) {
        luaL_argerror(L, index, "time out-of-bounds");
    }
    return static_cast<std::time_t>(seconds);
}

} // namespace os_time_detail

/// os.time([table])
inline int LuaOsTime(lua_State* L) {
    if (lua_isnoneornil(L, 1)) {
        lua_pushinteger(L, static_cast<lua_Integer>(std::time(nullptr)));
        return 1;
    }
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 1);
    std::tm tm{};
    tm.tm_year = os_time_detail::GetIntField(L, "year", -1, 1900);
    tm.tm_mon = os_time_detail::GetIntField(L, "month", -1, 1);
    tm.tm_mday = os_time_detail::GetIntField(L, "day", -1, 0);
    tm.tm_hour = os_time_detail::GetIntField(L, "hour", 12, 0);
    tm.tm_min = os_time_detail::GetIntField(L, "min", 0, 0);
    tm.tm_sec = os_time_detail::GetIntField(L, "sec", 0, 0);
    tm.tm_isdst = lua_getfield(L, 1, "isdst") == LUA_TNIL ? -1 : lua_toboolean(L, -1);
    lua_pop(L, 1);
    const std::time_t when = std::mktime(&tm);
    if (when == static_cast<std::time_t>(-1)) {
        return luaL_error(L, "time result cannot be represented in this installation");
    }
    os_time_detail::SetDateFields(L, tm); // mktime put every field in its normal range, as standard Lua reports back
    lua_pushinteger(L, static_cast<lua_Integer>(when));
    return 1;
}

/// os.date([format [, time]])
inline int LuaOsDate(lua_State* L) {
    std::size_t length = 0;
    const char* format = luaL_optlstring(L, 1, "%c", &length);
    const std::time_t when = lua_isnoneornil(L, 2) ? std::time(nullptr) : os_time_detail::CheckTime(L, 2);
    const char* const end = format + length;
    const bool utc = format != end && *format == '!';
    if (utc) {
        ++format;
    }
    std::tm tm{};
    if (!os_time_detail::BreakDownTime(when, utc, tm)) {
        return luaL_error(L, "date result cannot be represented in this installation");
    }
    if (end - format >= 2 && format[0] == '*' && format[1] == 't') {
        lua_createtable(L, 0, 9);
        os_time_detail::SetDateFields(L, tm);
        return 1;
    }
    std::string out;
    while (format != end) {
        if (*format != '%') {
            out.push_back(*format++);
            continue;
        }
        ++format;
        const std::size_t spec = os_time_detail::ConversionLength(format, static_cast<std::size_t>(end - format));
        if (spec == 0) {
            return luaL_argerror(L, 1, "invalid conversion specifier in the date format");
        }
        const char conversion[4] = {'%', format[0], spec == 2 ? format[1] : '\0', '\0'};
        char piece[256];
        out.append(piece, std::strftime(piece, sizeof(piece), conversion, &tm));
        format += spec;
    }
    lua_pushlstring(L, out.data(), out.size());
    return 1;
}

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_LUA_LUA_OS_TIME_H
