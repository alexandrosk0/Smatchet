// U8HexEscapeGuard tests (#2671) — MSVC encodes a \xNN escape inside a u8"" literal as the UTF-8 of code point
// U+00NN instead of the raw byte (warning C5321, once silenced by /wd5321 in CMakeLists.txt), so u8"\xE2\x97\x8F REC"
// became six bytes of mojibake on Windows while Clang and GCC kept the intended three. Plain literals keep a numeric
// escape as the exact byte on every compiler, and a u8 literal may spell the character itself; only the mix is
// unportable. Octal escapes (\342) are treated like \x ones.
//
// The guard scans every string literal under Source/ (adjacent literals joined, comments skipped) and fails on any
// u8 literal holding a \x or octal escape of 0x80 or above, so the Linux rigs catch what MSVC's C5321 /WX error only
// reports on the Windows build.

#include "SmatchetLocalization.h"
#include "source_literal_scan.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace fs = ghc::filesystem;

using source_literal_scan::ExtractLiterals;
using source_literal_scan::ForEachSourceFile;
using source_literal_scan::Literal;
using source_literal_scan::ReadFile;

namespace {

struct LanguageResetGuard {
    ~LanguageResetGuard() { SmatchetLocalization::SetLanguageWithoutOverrides("en-US"); }
};

// The exact bytes of "\xE2\x97\x8F REC" (U+25CF BLACK CIRCLE = E2 97 8F, a space, "REC"). A plain literal keeps
// every \x escape as that byte on every compiler.
const char* const kRecBytes = "\xE2\x97\x8F REC";

bool Flagged(const std::string& src) {
    for (const Literal& lit : ExtractLiterals(src)) {
        if (lit.U8 && lit.HighEscape) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("U8 numeric escapes: the recording labels are the exact bullet + REC bytes in every language (#2671)") {
    REQUIRE(std::strlen(kRecBytes) == 7);
    LanguageResetGuard reset;
    for (const char* lang : {"en-US", "fr-FR"}) {
        CAPTURE(lang);
        SmatchetLocalization::SetLanguageWithoutOverrides(lang);
        CHECK(std::strcmp(SmatchetLocalization::T("whisper.statusBar.recording", kRecBytes), kRecBytes) == 0);
        CHECK(std::strcmp(SmatchetLocalization::T("whisper.overlay.recordingLabel", kRecBytes), kRecBytes) == 0);
    }
}

TEST_CASE("U8 numeric escapes: the scanner flags only a u8 literal with a \\x or octal escape of 0x80 or above") {
    CHECK(Flagged("auto a = u8\"\\xE2\\x97\\x8F REC\";\n"));
    CHECK(Flagged("auto a = u8\"x\\x0080y\";\n"));                    // every hex digit belongs to the escape
    CHECK(Flagged("auto a = u8\"Pr\\xC3\\xA9\"\n         \"f\";\n")); // u8 piece of a joined run
    CHECK(Flagged("auto a = \"Pr\"\n         u8\"\\xC3\\xA9f\";\n")); // u8 on a later piece
    CHECK(Flagged("auto a = \"\\xC3\\xA9\" u8\"f\";\n"));             // high escape in the plain piece of a u8 run
    CHECK(Flagged("auto a = u8\"\\342\\227\\217 REC\";\n"));          // octal escapes, same re-encoding
    CHECK(Flagged("auto a = u8\"\\200\";\n"));                        // octal 0200 = 0x80

    CHECK_FALSE(Flagged("auto a = \"\\xE2\\x97\\x8F REC\";\n"));        // plain literal keeps the bytes
    CHECK_FALSE(Flagged("auto a = u8\"\xE2\x97\x8F REC\";\n"));         // u8 spelling the character itself
    CHECK_FALSE(Flagged("auto a = u8\"tab\\x09 del\\x7F\";\n"));        // below 0x80 is ASCII either way
    CHECK_FALSE(Flagged("auto a = u8\"nul\\0 del\\177 sp\\0400\";\n")); // \0400 is \040 then '0'
    CHECK_FALSE(Flagged("auto a = u8R\"(\\xE2)\";\n"));                 // raw strings hold no escapes
    CHECK_FALSE(Flagged("// u8\"\\xE2\"\n/* u8\"\\xC3\" */\n"));        // comments
    CHECK_FALSE(Flagged("auto a = mu8\"\\xE2\";\n"));                   // not a u8 prefix
    CHECK_FALSE(Flagged("auto a = u8\"\\\\xE2\";\n"));                  // an escaped backslash, then plain text
}

TEST_CASE("U8 numeric escapes: no u8 literal in Source/ holds a \\x or octal escape of 0x80 or above (#2671)") {
    const fs::path root(SMATCHET_TESTS_REPO_ROOT);
    const fs::path source = root / "Source";
    REQUIRE(fs::is_directory(source));

    std::size_t u8Literals = 0;
    std::vector<std::string> failures;
    ForEachSourceFile(source, [&](const fs::path& p) {
        for (const Literal& lit : ExtractLiterals(ReadFile(p))) {
            u8Literals += lit.U8 ? 1 : 0;
            if (lit.U8 && lit.HighEscape) {
                failures.push_back(
                    fs::relative(p, root).generic_string() + ":" + std::to_string(lit.Line) +
                    ": u8 literal with a numeric escape >= 0x80 (MSVC re-encodes it; drop u8 or spell the "
                    "character)");
            }
        }
    });

    // The scan must actually reach the tree: the localization table alone holds hundreds of u8 literals.
    MESSAGE("u8 literals scanned: " << u8Literals);
    CHECK(u8Literals >= 200);
    for (const std::string& failure : failures) {
        MESSAGE(failure);
    }
    CHECK(failures.empty());
}
