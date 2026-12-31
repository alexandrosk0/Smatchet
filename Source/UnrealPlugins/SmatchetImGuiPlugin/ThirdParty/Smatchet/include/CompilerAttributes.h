#pragma once

// Compiler attributes that C++14 has no spelling for. No includes and no types, so every target (standalone, DX12,
// Android, the Unreal plugin) can include it.

/**
 * SMATCHET_PRINTF_LIKE marks a printf-like variadic function, so that Clang and GCC check the arguments of every call
 * against its format string. @p fmtIndex and @p firstArgIndex count parameters from 1; `this` is parameter 1 of a
 * non-static member function.
 *
 * MSVC has no equivalent in a normal build: C4473 and C4477 check calls to the C runtime's own functions only.
 * Windows-only code is checked by the clang-cl builds.
 *
 * On MinGW, GCC reads plain `printf` as the old Microsoft format set, which has no `%zu`, so it needs `gnu_printf`.
 *
 * SMATCHET_FORMAT_ARG marks a function that returns a format string with the same conversions as its parameter
 * @p fmtIndex. A printf-like call that is given the result is then checked against that parameter.
 */
#if defined(__MINGW32__) && !defined(__clang__)
#define SMATCHET_PRINTF_LIKE(fmtIndex, firstArgIndex) __attribute__((format(gnu_printf, fmtIndex, firstArgIndex)))
#define SMATCHET_FORMAT_ARG(fmtIndex) __attribute__((format_arg(fmtIndex)))
#elif defined(__clang__) || defined(__GNUC__)
#define SMATCHET_PRINTF_LIKE(fmtIndex, firstArgIndex) __attribute__((format(printf, fmtIndex, firstArgIndex)))
#define SMATCHET_FORMAT_ARG(fmtIndex) __attribute__((format_arg(fmtIndex)))
#else
#define SMATCHET_PRINTF_LIKE(fmtIndex, firstArgIndex)
#define SMATCHET_FORMAT_ARG(fmtIndex)
#endif

/**
 * SMATCHET_NODISCARD marks a function, or a class returned by value, whose result must be used. Write it first in a
 * function declaration (before `static` or `virtual`) and between `class` and the name of a class. A `(void)` cast
 * discards on purpose.
 *
 * Clang warns about `[[nodiscard]]` before C++17, and GCC's `warn_unused_result` ignores a `(void)` cast and cannot
 * mark a class, so each compiler gets its own spelling. MSVC has none in C++14 mode.
 */
#if defined(__clang__)
#define SMATCHET_NODISCARD __attribute__((warn_unused_result))
#elif defined(__GNUC__)
#define SMATCHET_NODISCARD [[nodiscard]]
#else
#define SMATCHET_NODISCARD
#endif
