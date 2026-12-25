// Values that become p4 / p4vc arguments (P4ArgumentPure.h).

#include "doctest_smatchet.h"

#include "P4ArgumentPure.h"

#include <string>

using smatchet::p4arg::IsSafeP4Argument;
using smatchet::p4arg::LocalDriveFolder;

TEST_CASE("IsSafeP4Argument takes the path, changelist and user forms p4 uses") {
    for (const char* value : {"//depot/main/a b.cpp", "//depot/a.cpp@1234", "//depot/a.cpp#head", "C:\\src\\a-b.cpp",
                              "\\\\server\\ws\\a.cpp", "a.cpp", "1234", "first.last", "caf\xc3\xa9.cpp"}) {
        CAPTURE(value);
        CHECK(IsSafeP4Argument(value));
    }
}

TEST_CASE("IsSafeP4Argument refuses options, control characters and nothing") {
    for (const char* value : {"", "-x", "--field", "-", "a\nb", "a\tb", "a\x7f"}) {
        CAPTURE(value);
        CHECK_FALSE(IsSafeP4Argument(value));
    }
    CHECK_FALSE(IsSafeP4Argument(std::string("a\0b", 3)));
}

TEST_CASE("LocalDriveFolder names only a folder on a local drive") {
    CHECK_EQ(LocalDriveFolder("C:\\src\\a.cpp"), "C:\\src");
    CHECK_EQ(LocalDriveFolder("d:/src/x/a.cpp"), "d:/src/x");
    CHECK_EQ(LocalDriveFolder("C:\\a.cpp"), "C:\\");
    for (const char* file : {"", "a.cpp", "\\\\host\\share\\a.cpp", "//host/share/a.cpp", "//depot/main/a.cpp",
                             "\\\\?\\UNC\\host\\share\\a.cpp", "C:a.cpp", "\\src\\a.cpp", "/src/a.cpp", "1:\\a.cpp"}) {
        CAPTURE(file);
        CHECK(LocalDriveFolder(file).empty());
    }
}
