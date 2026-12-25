#ifndef SMATCHET_LUA_ARG_CHECK_H
#define SMATCHET_LUA_ARG_CHECK_H

// Type checks for what a script hands to a binding.
//
// sol2 2.20.6 does not check a function's arguments in a release build: a glue that declares `sol::table`
// or `CachedTicket&` receives whatever the script passed, reinterpreted. Its own test for a table
// (`is<sol::table>()`, `sol::optional<sol::table>`) also accepts any userdata, and walking a userdata with
// for_each reads memory that is not a table. So a glue takes such an argument as `sol::object` and passes
// it through one of these. (SOL_SAFE_FUNCTION_CALLS is not used instead: it also refuses a number where a
// binding takes a string, which scripts rely on, e.g. `ticket:set_field("points", 3)`.)

// <limits> + <cstdint> before sol/sol.hpp: see LuaHookGuard.h.
#include <limits>
#include <cstdint>

#include <sol/sol.hpp>

#include <cstddef>
#include <stdexcept>
#include <string>

// The `self` of a usertype method (`ticket.get_field(...)` called with a dot) is checked by sol2 itself,
// under this switch. The root CMakeLists.txt sets it for every target that compiles sol2.
#if !defined(SOL_SAFE_USERTYPE) || !SOL_SAFE_USERTYPE
#error "SOL_SAFE_USERTYPE must be on: without it a script can call a method on a value of another type"
#endif

namespace smatchet {
namespace lua {

/// True for a real Lua table; false for a userdata, which sol2's own check lets through.
inline bool IsLuaTable(const sol::object& value) { return value.valid() && value.get_type() == sol::type::table; }

// These throw std::runtime_error, which sol2 turns into a Lua error with the same text. After luaL_error the
// script would see only "caught (...) exception". Call them from inside a binding only.

/// `value` as a table, or an error that names the function.
inline sol::table RequireTableArg(const sol::object& value, const char* function) {
    if (!IsLuaTable(value)) {
        throw std::runtime_error(std::string(function) + ": expected a table");
    }
    return value.as<sol::table>();
}

/// `value` as text, or an error that names the function. Without it sol2 hands over an empty string for nil or
/// a table, and an empty string clears a field.
inline std::string RequireTextArg(const sol::object& value, const char* function) {
    const sol::type type = value.valid() ? value.get_type() : sol::type::none;
    if (type != sol::type::string && type != sol::type::number) {
        throw std::runtime_error(std::string(function) + ": expected a string or a number");
    }
    return value.as<std::string>();
}

/// `value` as a `T`, or an error that names the function. The reference lives as long as `value`.
template <typename T> T& RequireUsertypeArg(const sol::object& value, const char* function) {
    if (!value.valid() || value.get_type() != sol::type::userdata || !value.is<T>()) {
        throw std::runtime_error(std::string(function) + ": wrong 'self', call it with ':'");
    }
    return value.as<T&>();
}

/// True when every `%x` in `format` is a strftime conversion this C runtime knows. The runtime's own flag for
/// a number without leading zeros is accepted too (`%#d` on Windows, `%-d` elsewhere).
inline bool IsPortableDateFormat(const std::string& format) {
    static const std::string kConversions("aAbBcCdDeFgGhHIjmMnprRStTuUVwWxXyYzZ%");
#if defined(_WIN32)
    const char noPadding = '#';
#else
    const char noPadding = '-';
#endif
    for (std::size_t i = format.find('%'); i != std::string::npos; i = format.find('%', i + 2)) {
        if (i + 1 < format.size() && format[i + 1] == noPadding) {
            ++i;
        }
        if (i + 1 >= format.size() || kConversions.find(format[i + 1]) == std::string::npos) {
            return false;
        }
    }
    return true;
}

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_LUA_ARG_CHECK_H
