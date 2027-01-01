#include "Platform/ExecutablePath.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

TEST_CASE("ExecutablePath: the full path of this test program") {
    const ghc::filesystem::path path(smatchet::platform::ExecutablePath());
    CHECK(path.is_absolute());
    CHECK(ghc::filesystem::is_regular_file(path));
    CHECK(path.filename().u8string().find('\0') == std::string::npos);
}
