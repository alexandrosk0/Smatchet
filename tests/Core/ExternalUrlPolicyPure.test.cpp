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
using smatchet::urlpolicy::ExternalUrlVerdict;
using smatchet::urlpolicy::ExternalUrlVerdictName;
using smatchet::urlpolicy::IsExternalUrlAllowed;
using smatchet::urlpolicy::kMaxExternalUrlBytes;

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
        {"https://user:pw@example.com/", ExternalUrlVerdict::Allowed},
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
        ExternalUrlVerdict::Allowed,          ExternalUrlVerdict::Empty,       ExternalUrlVerdict::TooLong,
        ExternalUrlVerdict::ControlOrSpace,   ExternalUrlVerdict::Backslash,   ExternalUrlVerdict::NoScheme,
        ExternalUrlVerdict::SchemeNotAllowed, ExternalUrlVerdict::MissingHost, ExternalUrlVerdict::MissingAddress,
        ExternalUrlVerdict::MailtoAttachment,
    };
    for (const ExternalUrlVerdict v : all) {
        CHECK(std::string(ExternalUrlVerdictName(v)) != "unknown");
    }
}

// The Unreal plugin compiles a committed copy of the header, refreshed only when the DX12 libs are
// packaged. A policy change that forgets it would leave the plugin on the older, looser check.
TEST_CASE("ExternalUrlPolicy: the Unreal plugin's copy of the header matches the Core one") {
    const std::string core = ReadRepoFile("Source/Core/include/ExternalUrlPolicyPure.h");
    const std::string plugin =
        ReadRepoFile("Source/UnrealPlugins/SmatchetImGuiPlugin/ThirdParty/Smatchet/include/ExternalUrlPolicyPure.h");
    REQUIRE_FALSE(core.empty());
    const bool same = core == plugin;
    CHECK_MESSAGE(same, "copy Source/Core/include/ExternalUrlPolicyPure.h over the plugin's ThirdParty copy");
}
