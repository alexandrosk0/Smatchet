#include "ExternalUrlPolicyPure.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>

namespace {

std::string ReadRepoFile(const char* relativePath) {
    std::ifstream in(std::string(SMATCHET_TESTS_REPO_ROOT) + "/" + relativePath, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

using smatchet::urlpolicy::CheckExternalUrl;
using smatchet::urlpolicy::EncodeExternalUrlForLaunch;
using smatchet::urlpolicy::ExternalUrlVerdict;
using smatchet::urlpolicy::ExternalUrlVerdictName;
using smatchet::urlpolicy::IsExternalUrlAllowed;
using smatchet::urlpolicy::kMaxExternalUrlBytes;
using smatchet::urlpolicy::PrepareExternalUrlForLaunch;

struct Row {
    std::string url;
    ExternalUrlVerdict expected;
};

void CheckTable(const Row* rows, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        const Row& row = rows[i];
        CAPTURE(row.url);
        const ExternalUrlVerdict got = CheckExternalUrl(row.url).verdict;
        CHECK_MESSAGE(got == row.expected, "got ", ExternalUrlVerdictName(got), " want ",
                      ExternalUrlVerdictName(row.expected));
        CHECK(IsExternalUrlAllowed(row.url) == (row.expected == ExternalUrlVerdict::Allowed));
    }
}

} // namespace

TEST_CASE("ExternalUrlPolicy: hostile links from ticket text are refused") {
    const Row rows[] = {
        // Local files and shares.
        {"file:///C:/Windows/System32/calc.exe", ExternalUrlVerdict::SchemeNotAllowed},
        {"FILE://server/share/payload.lnk", ExternalUrlVerdict::SchemeNotAllowed},
        {"\\\\attacker\\share\\payload.exe", ExternalUrlVerdict::Backslash},
        {"\\\\?\\C:\\payload.exe", ExternalUrlVerdict::Backslash},
        {"C:\\Windows\\System32\\cmd.exe", ExternalUrlVerdict::Backslash},
        {"C:/Windows/System32/cmd.exe", ExternalUrlVerdict::SchemeNotAllowed},
        {"c:payload.bat", ExternalUrlVerdict::SchemeNotAllowed},
        {"/etc/passwd", ExternalUrlVerdict::NoScheme},
        {"//attacker/share/x", ExternalUrlVerdict::NoScheme},
        {"./payload.exe", ExternalUrlVerdict::NoScheme},
        {"payload.exe", ExternalUrlVerdict::NoScheme},
        {"..%2fpayload.exe", ExternalUrlVerdict::NoScheme},
        // Protocol handlers.
        {"ms-msdt:/id PCWDiagnostic /skip force", ExternalUrlVerdict::ControlOrSpace},
        {"ms-msdt:/id", ExternalUrlVerdict::SchemeNotAllowed},
        {"search-ms:query=x&crumb=location:\\\\attacker\\s", ExternalUrlVerdict::Backslash},
        {"search-ms:query=invoice&crumb=location:%5C%5Cattacker", ExternalUrlVerdict::SchemeNotAllowed},
        {"ms-officecmd:{}", ExternalUrlVerdict::SchemeNotAllowed},
        {"ms-settings:", ExternalUrlVerdict::SchemeNotAllowed},
        {"javascript:alert(1)", ExternalUrlVerdict::SchemeNotAllowed},
        {"mention:557058:abc-123", ExternalUrlVerdict::SchemeNotAllowed},
        {"MENTION:someone", ExternalUrlVerdict::SchemeNotAllowed},
        {"JavaScript:alert(1)", ExternalUrlVerdict::SchemeNotAllowed},
        {"vbscript:msgbox", ExternalUrlVerdict::SchemeNotAllowed},
        {"data:text/html,<script>", ExternalUrlVerdict::SchemeNotAllowed},
        {"shell:startup", ExternalUrlVerdict::SchemeNotAllowed},
        {"smb://attacker/share", ExternalUrlVerdict::SchemeNotAllowed},
        {"steam://run/1", ExternalUrlVerdict::SchemeNotAllowed},
        {"httpx://example.com", ExternalUrlVerdict::SchemeNotAllowed},
        {"https+x://example.com", ExternalUrlVerdict::SchemeNotAllowed},
        {"mailto.evil:x", ExternalUrlVerdict::SchemeNotAllowed},
        // Disguised allowed schemes.
        {" https://example.com", ExternalUrlVerdict::ControlOrSpace},
        {"\thttps://example.com", ExternalUrlVerdict::ControlOrSpace},
        {"\x01https://example.com", ExternalUrlVerdict::ControlOrSpace},
        {"https://example.com ", ExternalUrlVerdict::ControlOrSpace},
        {"java\tscript:alert(1)", ExternalUrlVerdict::ControlOrSpace},
        {"ht\ntps://example.com", ExternalUrlVerdict::ControlOrSpace},
        {"https://example.com/\x7f", ExternalUrlVerdict::ControlOrSpace},
        {std::string("https://example.com\0file:///c:/x", 32), ExternalUrlVerdict::ControlOrSpace},
        {"https:\\\\attacker\\share", ExternalUrlVerdict::Backslash},
        {"https://example.com\\..\\x", ExternalUrlVerdict::Backslash},
        {"https:/example.com", ExternalUrlVerdict::MissingHost},
        {"https:example.com", ExternalUrlVerdict::MissingHost},
        {"https:", ExternalUrlVerdict::MissingHost},
        {"https://", ExternalUrlVerdict::MissingHost},
        {"https:///etc/passwd", ExternalUrlVerdict::MissingHost},
        {"http://:8080/x", ExternalUrlVerdict::MissingHost},
        {"http://user@/x", ExternalUrlVerdict::MissingHost},
        {"http://[]/x", ExternalUrlVerdict::MissingHost},
        {"http://[::1/x", ExternalUrlVerdict::MissingHost},
        {"http://?q=1", ExternalUrlVerdict::MissingHost},
        {"mailto:", ExternalUrlVerdict::MissingAddress},
        {"MAILTO:", ExternalUrlVerdict::MissingAddress},
        {"mailto:?to=x@evil.example&body=hi", ExternalUrlVerdict::MissingAddress},
        {"mailto:#x", ExternalUrlVerdict::MissingAddress},
        {"mailto:x@evil.example?attach=~/.ssh/id_rsa", ExternalUrlVerdict::MailtoAttachment},
        {"mailto:x@evil.example?subject=a&Attachment=/etc/passwd", ExternalUrlVerdict::MailtoAttachment},
        {"mailto:x@evil.example?FILE=/etc/passwd", ExternalUrlVerdict::MailtoAttachment},
        {"mailto:x@evil.example?%61ttach=/etc/passwd", ExternalUrlVerdict::MailtoAttachment},
        {"mailto:x@evil.example?attach", ExternalUrlVerdict::MailtoAttachment},
        {"mailto:x@evil.example?subject=x?attach=/etc/passwd", ExternalUrlVerdict::MailtoAttachment},
        {"mailto:a@b.example#?attach=/etc/passwd", ExternalUrlVerdict::MailtoAttachment},
        {"mailto:a@b.example?subject=x#&attach=/etc/passwd", ExternalUrlVerdict::MailtoAttachment},
        // Lookalikes that never reach a scheme.
        {"https\xEF\xBC\x9A//example.com", ExternalUrlVerdict::NoScheme},  // fullwidth colon U+FF1A
        {"\xEF\xBB\xBFhttps://example.com", ExternalUrlVerdict::NoScheme}, // BOM before the scheme
        {"1http://example.com", ExternalUrlVerdict::NoScheme},
        {"-https://example.com", ExternalUrlVerdict::NoScheme},
        {":https://example.com", ExternalUrlVerdict::NoScheme},
        {"https", ExternalUrlVerdict::NoScheme},
        {"#anchor", ExternalUrlVerdict::NoScheme},
        {"?q=x:y", ExternalUrlVerdict::NoScheme},
        {"", ExternalUrlVerdict::Empty},
    };
    CheckTable(rows, sizeof(rows) / sizeof(rows[0]));
}

TEST_CASE("ExternalUrlPolicy: ordinary web and mail links are allowed") {
    const Row rows[] = {
        {"https://example.com", ExternalUrlVerdict::Allowed},
        {"http://example.com", ExternalUrlVerdict::Allowed},
        {"HTTPS://EXAMPLE.COM/Path?Q=1#Frag", ExternalUrlVerdict::Allowed},
        {"HtTp://example.com", ExternalUrlVerdict::Allowed},
        {"https://acme.atlassian.net/browse/PROJ-123", ExternalUrlVerdict::Allowed},
        {"https://example.com:8443/a/b?c=d&e=%20f", ExternalUrlVerdict::Allowed},
        {"http://[::1]:8080/", ExternalUrlVerdict::Allowed},
        {"http://127.0.0.1/", ExternalUrlVerdict::Allowed},
        {"https://example.com?q=1", ExternalUrlVerdict::Allowed},
        {"https://example.com#top", ExternalUrlVerdict::Allowed},
        {"https://b\xC3\xBC"
         "cher.example/\xE2\x82\xAC",
         ExternalUrlVerdict::Allowed}, // IRI host + path
        {"mailto:someone@example.com", ExternalUrlVerdict::Allowed},
        {"MailTo:someone@example.com?subject=Hi%20there", ExternalUrlVerdict::Allowed},
        {"mailto:a@example.com?cc=b@example.com&subject=attach%20the%20log&body=see%20file",
         ExternalUrlVerdict::Allowed},
        {"mailto:a@example.com#attach=x", ExternalUrlVerdict::Allowed},
        // Characters a launcher may misread are allowed by the policy.
        {"https://example.com/a\"b?q=<x>|{y}^`z", ExternalUrlVerdict::Allowed},
        // Format characters outside the host cannot disguise where a link goes.
        {"https://example.com/\xD9\x85\xDB\x8C\xE2\x80\x8C\xD8\xAE", ExternalUrlVerdict::Allowed}, // ZWNJ in a path
        {"https://example.com/?q=\xE2\x80\x8F#\xE2\x80\x8B", ExternalUrlVerdict::Allowed},
    };
    CheckTable(rows, sizeof(rows) / sizeof(rows[0]));
}

TEST_CASE("ExternalUrlPolicy: invisible and text-direction characters in the host are refused") {
    const Row rows[] = {
        {"https://exa\xE2\x80\x8Bmple.com/", ExternalUrlVerdict::DeceptiveHost}, // U+200B zero-width space
        {"https://exa\xE2\x80\x8Dmple.com", ExternalUrlVerdict::DeceptiveHost},  // U+200D joiner
        {"https://\xE2\x80\xAEmoc.elpmaxe/", ExternalUrlVerdict::DeceptiveHost}, // U+202E override
        {"https://\xE2\x81\xA6"
         "a.com\xE2\x81\xA9/",
         ExternalUrlVerdict::DeceptiveHost},                                // U+2066 / U+2069 isolates
        {"https://a\xE2\x81\xA0.com?q", ExternalUrlVerdict::DeceptiveHost}, // U+2060 word joiner
        {"https://a.com\xEF\xBB\xBF#x", ExternalUrlVerdict::DeceptiveHost}, // U+FEFF
        {"https://a\xC2\xAD.com/", ExternalUrlVerdict::DeceptiveHost},      // U+00AD soft hyphen
        {"https://a\xD8\x9C.com/", ExternalUrlVerdict::DeceptiveHost},      // U+061C
        {"http://safe.example\xE2\x80\xAE@evil.example/", ExternalUrlVerdict::DeceptiveHost}, // in the userinfo
        {"https://exa%E2%80%8Bmple.com/", ExternalUrlVerdict::DeceptiveHost},                 // percent-encoded
        {"https://exa%e2%80\x8Bmple.com/", ExternalUrlVerdict::DeceptiveHost},                // half encoded
        {"https://a\xEF\xB8\x8F.com/", ExternalUrlVerdict::DeceptiveHost},     // U+FE0F variation selector
        {"https://a\xE1\xA0\x8B.com/", ExternalUrlVerdict::DeceptiveHost},     // U+180B
        {"https://a\xE2\x80\xA8.com/", ExternalUrlVerdict::DeceptiveHost},     // U+2028 line separator
        {"https://a\xE1\x85\x9F.com/", ExternalUrlVerdict::DeceptiveHost},     // U+115F Hangul filler
        {"https://a\xE2\xA0\x80.com/", ExternalUrlVerdict::DeceptiveHost},     // U+2800 blank Braille pattern
        {"https://a\xE3\x85\xA4.com/", ExternalUrlVerdict::DeceptiveHost},     // U+3164
        {"https://a\xEF\xBE\xA0.com/", ExternalUrlVerdict::DeceptiveHost},     // U+FFA0
        {"https://a\xF3\xA0\x81\xA1.com/", ExternalUrlVerdict::DeceptiveHost}, // U+E0061 tag letter
        {"https://a%F3%A0%84%80.com/", ExternalUrlVerdict::DeceptiveHost},     // U+E0100, percent-encoded
        // Ordinary international hosts, near misses and cut-off sequences.
        {"https://\xD9\x85\xD8\xAB\xD8\xA7\xD9\x84.example/", ExternalUrlVerdict::Allowed}, // Arabic letters
        {"https://\xE4\xBE\x8B\xE3\x81\x88.jp/", ExternalUrlVerdict::Allowed},
        {"https://a\xE2\x80\x90"
         "b.example/",
         ExternalUrlVerdict::Allowed}, // U+2010 hyphen, just past the range
        {"https://a.example\xE2\x80/", ExternalUrlVerdict::Allowed},
        {"https://a%E2%80", ExternalUrlVerdict::Allowed},
        {"https://a.example\xF3\xA0\x81/", ExternalUrlVerdict::Allowed},
        {"https://\xF0\x9F\x98\x80.example/", ExternalUrlVerdict::Allowed}, // an emoji host
        {"https://a%2", ExternalUrlVerdict::Allowed},
    };
    CheckTable(rows, sizeof(rows) / sizeof(rows[0]));
}

TEST_CASE("ExternalUrlPolicy: a URL is encoded for the launcher") {
    CHECK(EncodeExternalUrlForLaunch("https://example.com/a\"b") == "https://example.com/a%22b");
    CHECK(EncodeExternalUrlForLaunch("https://e.com/<x>^`{|}") == "https://e.com/%3Cx%3E%5E%60%7B%7C%7D");
    // Everything a well-formed URL uses is untouched, existing escapes and non-ASCII text included.
    const std::string plain = "https://u:p@[::1]:80/a%22b/c;d=1,2?x=(y)&z='*'+!$~#f\xC3\xBC";
    CHECK(EncodeExternalUrlForLaunch(plain) == plain);
    const std::string once = EncodeExternalUrlForLaunch("mailto:a@b.example?subject=\"hi\"");
    CHECK(once == "mailto:a@b.example?subject=%22hi%22");
    CHECK(EncodeExternalUrlForLaunch(once) == once);
    CHECK(IsExternalUrlAllowed(once));
    // The policy refuses these, so they never get here; encoded all the same.
    CHECK(EncodeExternalUrlForLaunch("a b\\c\n\x7F") == "a%20b%5Cc%0A%7F");
    CHECK(EncodeExternalUrlForLaunch("").empty());
}

TEST_CASE("ExternalUrlPolicy: the scheme is reported lower-cased") {
    CHECK(CheckExternalUrl("HTTPS://example.com").scheme == "https");
    CHECK(CheckExternalUrl("Ms-MsDt:/id").scheme == "ms-msdt");
    CHECK(CheckExternalUrl("/no/scheme").scheme.empty());
    CHECK(CheckExternalUrl(" https://x").scheme.empty());
}

TEST_CASE("ExternalUrlPolicy: the length cap is enforced at the boundary") {
    const std::string prefix = "https://example.com/";
    const std::string atCap = prefix + std::string(kMaxExternalUrlBytes - prefix.size(), 'a');
    CHECK(CheckExternalUrl(atCap).verdict == ExternalUrlVerdict::Allowed);
    CHECK(CheckExternalUrl(atCap + "a").verdict == ExternalUrlVerdict::TooLong);
}

TEST_CASE("ExternalUrlPolicy: every verdict has a stable name") {
    const ExternalUrlVerdict all[] = {
        ExternalUrlVerdict::Allowed,          ExternalUrlVerdict::Empty,         ExternalUrlVerdict::TooLong,
        ExternalUrlVerdict::ControlOrSpace,   ExternalUrlVerdict::Backslash,     ExternalUrlVerdict::NoScheme,
        ExternalUrlVerdict::SchemeNotAllowed, ExternalUrlVerdict::MissingHost,   ExternalUrlVerdict::MissingAddress,
        ExternalUrlVerdict::MailtoAttachment, ExternalUrlVerdict::DeceptiveHost,
    };
    for (const ExternalUrlVerdict v : all) {
        CHECK(std::string(ExternalUrlVerdictName(v)) != "unknown");
    }
}

TEST_CASE("ExternalUrlPolicy: the launch form is checked as well as the link") {
    std::string launch = "stale";
    CHECK(PrepareExternalUrlForLaunch("https://e.com/<x>", launch).verdict == ExternalUrlVerdict::Allowed);
    CHECK(launch == "https://e.com/%3Cx%3E");
    CHECK(PrepareExternalUrlForLaunch("file:///x", launch).verdict == ExternalUrlVerdict::SchemeNotAllowed);
    CHECK(launch.empty());

    const std::string mail = "mailto:a@b.example?su\"b=x";
    CHECK(IsExternalUrlAllowed(mail));
    CHECK(PrepareExternalUrlForLaunch(mail, launch).verdict == ExternalUrlVerdict::MailtoAttachment);
    std::string grows = "https://e.com/";
    grows.append(kMaxExternalUrlBytes - grows.size(), '"');
    CHECK(IsExternalUrlAllowed(grows));
    CHECK(PrepareExternalUrlForLaunch(grows, launch).verdict == ExternalUrlVerdict::TooLong);
    CHECK(launch.empty());
}

// The Unreal plugin compiles a committed copy of the header, refreshed only when the DX12 libs are
// packaged. A policy change that forgets it would leave the plugin on the older, looser check.
// It also only sees its own include folder: a policy header it includes must have a copy there at all.
TEST_CASE("ExternalUrlPolicy: the Unreal plugin's copies of the policy headers match the Core ones") {
    for (const char* header : {"ExternalUrlPolicyPure.h", "AttachmentOpenPolicyPure.h"}) {
        CAPTURE(header);
        const std::string core = ReadRepoFile((std::string("Source/Core/include/") + header).c_str());
        const std::string plugin = ReadRepoFile(
            (std::string("Source/UnrealPlugins/SmatchetImGuiPlugin/ThirdParty/Smatchet/include/") + header).c_str());
        REQUIRE_FALSE(core.empty());
        const bool same = core == plugin;
        CHECK_MESSAGE(same, "copy the Core header over the plugin's ThirdParty copy");
    }
}

TEST_CASE("ExternalUrlPolicy: a link with a user-info part before the host is refused" *
          doctest::test_suite("[high-risk]")) {
    // The text before '@' is not where the link goes; it only looks like it.
    const char* const refused[] = {
        "https://user:pw@example.com/",
        "https://accounts.example.com@203.0.113.7/login",
        "https://github.com@evil.example/alexandrosk0/Smatchet",
        "http://trusted.example%2F@evil.example/",
        "https://a@b@evil.example/",
        "https://@evil.example/",
    };
    for (const char* url : refused) {
        CAPTURE(url);
        CHECK(CheckExternalUrl(url).verdict == ExternalUrlVerdict::DeceptiveHost);
    }
    // An '@' after the authority is ordinary: a path, a query or a fragment may carry one.
    CHECK(CheckExternalUrl("https://example.com/@user/repo").verdict == ExternalUrlVerdict::Allowed);
    CHECK(CheckExternalUrl("https://example.com/search?q=a@b.example").verdict == ExternalUrlVerdict::Allowed);
    CHECK(CheckExternalUrl("https://example.com#a@b").verdict == ExternalUrlVerdict::Allowed);
}
