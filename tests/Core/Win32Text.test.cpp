// UTF-8 / UTF-16 at the Windows boundary: exact for a path, U+FFFD only where the text is not a path.

#include "Platform/Win32Text.h"

#include <doctest/doctest.h>

#include <string>

#if defined(_WIN32)

namespace win32 = smatchet::win32;

namespace {

const char* const kMixedUtf8 =
    "C:\\J\xC3\xB6rg \xD0\x96 \xE6\x97\xA5 \xF0\x9F\x8E\xAB"; // the last one is a pair in UTF-16
const wchar_t* const kMixedWide = L"C:\\J\x00F6rg \x0416 \x65E5 \xD83C\xDFAB";

} // namespace

TEST_SUITE("Win32Text") {

    TEST_CASE("valid text converts exactly in both directions") {
        CHECK(win32::Utf8ToWide(kMixedUtf8) == kMixedWide);
        CHECK(win32::WideToUtf8(kMixedWide) == kMixedUtf8);
        CHECK(win32::Utf8ToWideLossy(kMixedUtf8) == kMixedWide);
        CHECK(win32::WideToUtf8Lossy(kMixedWide) == kMixedUtf8);
    }

    TEST_CASE("empty text stays empty") {
        CHECK(win32::Utf8ToWide("").empty());
        CHECK(win32::WideToUtf8(L"").empty());
        CHECK(win32::Utf8ToWideLossy("").empty());
        CHECK(win32::WideToUtf8Lossy(L"").empty());
    }

    TEST_CASE("a path that is not valid UTF-8 is refused, not changed") {
        CHECK(win32::Utf8ToWide("C:\\J\xF6rg").empty());          // the ANSI byte of o-umlaut
        CHECK(win32::Utf8ToWide("C:\\cut\xE6\x97").empty());      // cut inside a character
        CHECK(win32::Utf8ToWide("C:\\x\xC0\xAFy").empty());       // an overlong slash
        CHECK(win32::Utf8ToWide("C:\\x\xED\xA0\x80y").empty());   // half of a surrogate pair
        CHECK(win32::Utf8ToWide(std::string("a\0b", 3)).empty()); // Windows would open "a"
    }

    TEST_CASE("a name with half of a surrogate pair is refused, not changed") {
        const std::wstring halfPair = {L'a', static_cast<wchar_t>(0xD83C), L'b'};
        CHECK(win32::WideToUtf8(halfPair).empty());
        CHECK(win32::WideToUtf8Lossy(halfPair) == "a\xEF\xBF\xBD"
                                                  "b");
    }

    TEST_CASE("text that is not a path keeps what can be read") {
        CHECK(win32::Utf8ToWideLossy("J\xF6rg") == L"J\xFFFDrg");
    }

    TEST_CASE("ReadString grows the buffer until the text fits") {
        const std::wstring full(1000, L'x');
        const auto copy = [&full](wchar_t* buffer, unsigned long size) {
            const std::size_t part = full.size() < size ? full.size() : size;
            full.copy(buffer, part);
            return static_cast<unsigned long>(part);
        };
        // As GetModuleFileNameW: a text cut short comes back with the size of the buffer.
        CHECK(win32::ReadString(copy) == full);
        // As GetEnvironmentVariableW: the size needed comes back, NUL included.
        CHECK(win32::ReadString([&full, &copy](wchar_t* buffer, unsigned long size) {
                  return full.size() < size ? copy(buffer, size) : static_cast<unsigned long>(full.size() + 1);
              }) == full);
        CHECK(win32::ReadString([](wchar_t*, unsigned long) { return 0ul; }).empty());
    }
}

#endif // _WIN32
