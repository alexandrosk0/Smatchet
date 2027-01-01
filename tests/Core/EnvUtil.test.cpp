// EnvUtil — an environment value reaches Core as UTF-8, whatever the Windows code page is.

#include "EnvUtil.h"

#include <doctest/doctest.h>

#include <cstdlib>
#include <string>

namespace {

const char* const kName = "SMATCHET_TEST_ENVUTIL";

// Set through the C runtime, which also updates the Windows environment block.
void SetWide(const wchar_t* wideValue, const char* utf8Value) {
#if defined(_WIN32)
    (void)utf8Value;
    REQUIRE(_wputenv_s(L"SMATCHET_TEST_ENVUTIL", wideValue) == 0);
#else
    (void)wideValue;
    REQUIRE((*utf8Value != '\0' ? ::setenv(kName, utf8Value, 1) : ::unsetenv(kName)) == 0);
#endif
}

struct Unset {
    Unset() = default;
    ~Unset() {
#if defined(_WIN32)
        _wputenv_s(L"SMATCHET_TEST_ENVUTIL", L"");
#else
        ::unsetenv(kName);
#endif
    }
    Unset(const Unset&) = delete;
    Unset& operator=(const Unset&) = delete;
};

} // namespace

TEST_SUITE("EnvUtil::ReadVar") {
    TEST_CASE("a value with letters of several alphabets comes back as UTF-8") {
        const Unset unset;
        SetWide(L"C:\\Users\\J\x00F6rg \x0416 \x65E5", "C:\\Users\\J\xC3\xB6rg \xD0\x96 \xE6\x97\xA5");
        CHECK(smatchet::env::ReadVar(kName) == "C:\\Users\\J\xC3\xB6rg \xD0\x96 \xE6\x97\xA5");
    }

    TEST_CASE("an ASCII value longer than 260 characters comes back whole; an unset one is empty") {
        const Unset unset;
        CHECK(smatchet::env::ReadVar(kName).empty());
        SetWide(std::wstring(1000, L'a').c_str(), std::string(1000, 'a').c_str());
        CHECK(smatchet::env::ReadVar(kName) == std::string(1000, 'a'));
    }
}
