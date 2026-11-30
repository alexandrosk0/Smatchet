// Gap-map Tier 5 `_detail` extraction for SmatchetFieldIconRender.cpp — the pure
// untrusted-input half of the priority-icon pipeline. The load-bearing cases are the
// CPP_CODE_AUDIT.md #14 same-origin confinement (a tracker-supplied `iconUrl` must never
// resolve to a foreign host) and ParsePriorityJson over hostile/degenerate tracker values.

#include "SmatchetFieldIconRender_detail.h"

#include <doctest/doctest.h>

#include <string>

using namespace SmatchetFieldIconRender::detail;

TEST_CASE("JoinDomainAndPath — trailing separators collapse to exactly one '/'") {
    CHECK(JoinDomainAndPath("https://j.example.com/", "/images/i.png") == "https://j.example.com/images/i.png");
    CHECK(JoinDomainAndPath("https://j.example.com\\", "images/i.png") == "https://j.example.com/images/i.png");
    CHECK(JoinDomainAndPath("  https://j.example.com  ", "") == "https://j.example.com");
}

TEST_CASE("slug normalisation — separators, case, unknown labels") {
    CHECK(NormalizeSlugFromLabel("Highest") == "highest");
    CHECK(NormalizeSlugFromLabel("  BLOCKER ") == "blocker");
    // Separator-carrying labels compact to a known slug ("Lo-West" style inputs).
    CHECK(NormalizeSlugFromLabel("hi-gh") == "high");
    CHECK(NormalizeSlugFromLabel("Won't Fix").empty());
    CHECK(NormalizeSlugFromLabel("").empty());
    CHECK(SlugIsKnown("critical"));
    CHECK_FALSE(SlugIsKnown("urgent"));
}

TEST_CASE("ExtractUrlHost — host isolation incl. ports, IPv6, userinfo, and malformed inputs") {
    CHECK(ExtractUrlHost("https://J.Example.com/x/y?z") == "j.example.com");
    CHECK(ExtractUrlHost("http://host:8443/path") == "host");
    CHECK(ExtractUrlHost("https://[2001:db8::1]:8443/x") == "[2001:db8::1]");
    CHECK(ExtractUrlHost("https://host#frag") == "host");
    // Userinfo is refused outright (#2560): an icon URL never needs it, and "host:port@real-host"
    // shapes are how the checked host is made to differ from the connected one.
    CHECK(ExtractUrlHost("https://jira.example.com:443@evil.com/p.png").empty());
    CHECK(ExtractUrlHost("https://user:pw@host/p").empty());
    CHECK(ExtractUrlHost("https://user@[2001:db8::1]:443/p").empty());
    CHECK(ExtractUrlHost("no-scheme.example.com/x").empty());
    CHECK(ExtractUrlHost("").empty());
}

TEST_CASE("IconUrlHostAllowed — audit #14: only the tracker's own origin passes") {
    const std::string domain = "https://jira.example.com";
    CHECK(IconUrlHostAllowed("https://jira.example.com/images/p.png", domain));
    CHECK(IconUrlHostAllowed("https://JIRA.EXAMPLE.COM:443/images/p.png", domain));
    // The attack shape the finding documents: metadata-IP / foreign-host fetches.
    CHECK_FALSE(IconUrlHostAllowed("http://169.254.169.254/latest/meta-data/", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://evil.example.net/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com.evil.net/p.png", domain));
    // Userinfo bypass (PR #1813 review): "own-host:port@evil" must compare the REAL host.
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com:443@evil.com/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com@evil.com/p.png", domain));
    // Full origin since #2560: another port on the tracker's host is another service, so it is refused.
    // The site's own port (explicit or default) still matches.
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com:8080/p.png", domain));
    CHECK(IconUrlHostAllowed("https://jira.example.com:8080/p.png", "jira.example.com:8080"));
    CHECK(IconUrlHostAllowed("https://jira.example.com/p.png", "https://jira.example.com:443"));
    // Schemeless config domain gets the https:// default before comparison.
    CHECK(IconUrlHostAllowed("https://jira.example.com/p.png", "jira.example.com"));
    CHECK_FALSE(IconUrlHostAllowed("not-a-url", domain));
}

TEST_CASE("ResolveJiraIconUrlReference — absolute, protocol-relative, site-relative, junk") {
    const std::string domain = "https://jira.example.com";
    CHECK(ResolveJiraIconUrlReference("https://jira.example.com/i.png", domain) == "https://jira.example.com/i.png");
    CHECK(ResolveJiraIconUrlReference("https://evil.example.net/i.png", domain).empty());
    CHECK(ResolveJiraIconUrlReference("//jira.example.com/i.png", domain) == "https://jira.example.com/i.png");
    CHECK(ResolveJiraIconUrlReference("//evil.example.net/i.png", domain).empty());
    CHECK(ResolveJiraIconUrlReference("/images/icons/p.png", domain) == "https://jira.example.com/images/icons/p.png");
    CHECK(ResolveJiraIconUrlReference("images/icons/p.png", domain).empty()); // bare relative — rejected
    CHECK(ResolveJiraIconUrlReference("   ", domain).empty());
}

TEST_CASE("ParsePriorityJson — object, double-encoded, bare label, hostile junk") {
    std::string iconUrl;
    std::string label;
    std::string slug;
    {
        const char* raw = R"({"iconUrl":"https://j/i.png","name":"Highest"})";
        REQUIRE(ParsePriorityJson(raw, iconUrl, label, slug));
        CHECK(iconUrl == "https://j/i.png");
        CHECK(label == "Highest");
        CHECK(slug == "highest");
    }
    {
        // Double-encoded (a JSON string whose payload is the object) still parses.
        const std::string raw = "\"{\\\"name\\\":\\\"Low\\\"}\"";
        REQUIRE(ParsePriorityJson(raw, iconUrl, label, slug));
        CHECK(label == "Low");
        CHECK(slug == "low");
    }
    {
        // `value` is the fallback label key.
        const char* raw = R"({"value":"Medium"})";
        REQUIRE(ParsePriorityJson(raw, iconUrl, label, slug));
        CHECK(label == "Medium");
        CHECK(slug == "medium");
    }
    {
        // Bare non-JSON label degrades to label(+slug), no iconUrl.
        REQUIRE(ParsePriorityJson("Critical", iconUrl, label, slug));
        CHECK(iconUrl.empty());
        CHECK(slug == "critical");
    }
    {
        // Unknown bare label still returns true with the label preserved for the tooltip.
        REQUIRE(ParsePriorityJson("Someday", iconUrl, label, slug));
        CHECK(label == "Someday");
        CHECK(slug.empty());
    }
    {
        // Wrong-typed members are ignored rather than thrown on.
        const char* raw = R"({"iconUrl":42,"name":["x"]})";
        CHECK_FALSE(ParsePriorityJson(raw, iconUrl, label, slug));
        CHECK(iconUrl.empty());
        CHECK(label.empty());
    }
    CHECK_FALSE(ParsePriorityJson("   ", iconUrl, label, slug));
}

TEST_CASE("UrlToCacheFileName — SHA-256 of the URL, stable, distinct, filesystem-safe") {
    const std::string a = UrlToCacheFileName("https://j/i.png");
    CHECK(a == UrlToCacheFileName("https://j/i.png"));
    // Golden: icon_ + the NIST SHA-256 of the URL bytes + .bin (64-bit std::hash names collided far sooner).
    CHECK(a == "icon_c445ec32465dab4696831c7109373dad7d27a9917516186121812d182eae6e15.bin");
    CHECK(a != UrlToCacheFileName("https://j/other.png"));
    CHECK(a.find('/') == std::string::npos);
    CHECK(a.size() == 5 + 64 + 4);
}

TEST_CASE("IsIconCacheFileName / IsLegacyIconCacheFileName — exact shapes") {
    const std::string current = UrlToCacheFileName("https://j/i.png");
    CHECK(IsIconCacheFileName(current));
    CHECK_FALSE(IsLegacyIconCacheFileName(current));

    // Older builds named files after a 64-bit std::hash: icon_<1-16 hex>.bin.
    CHECK(IsLegacyIconCacheFileName("icon_1a2b3c4d5e6f7a8b.bin"));
    CHECK(IsLegacyIconCacheFileName("icon_0.bin"));
    CHECK_FALSE(IsIconCacheFileName("icon_1a2b3c4d5e6f7a8b.bin"));

    // Neither: wrong prefix/suffix, uppercase, non-hex, or a length that is neither shape.
    const std::string sixtyThree(63, 'a');
    const std::string sixtyFive(65, 'a');
    CHECK_FALSE(IsIconCacheFileName("icon_" + sixtyThree + ".bin"));
    CHECK_FALSE(IsIconCacheFileName("icon_" + sixtyFive + ".bin"));
    CHECK_FALSE(IsLegacyIconCacheFileName("icon_" + sixtyThree + ".bin"));
    CHECK_FALSE(IsLegacyIconCacheFileName("icon_" + std::string(17, 'a') + ".bin"));
    CHECK_FALSE(IsIconCacheFileName("icon_" + std::string(64, 'A') + ".bin"));
    CHECK_FALSE(IsLegacyIconCacheFileName("icon_ZZ.bin"));
    CHECK_FALSE(IsLegacyIconCacheFileName("icon_.bin"));
    CHECK_FALSE(IsLegacyIconCacheFileName("icon_ab.png"));
    CHECK_FALSE(IsLegacyIconCacheFileName("xicon_ab.bin"));
    CHECK_FALSE(IsLegacyIconCacheFileName(""));
    CHECK_FALSE(IsIconCacheFileName("icon_" + std::string(64, 'a') + ".bin.part-1-2")); // a temp sibling
}

// #2558: the Jira Domain is saved as a bare host ("yourcompany.atlassian.net", or "host/jira" with a context path),
// so the icon resolvers must add the scheme themselves — a scheme-less result is read as a local file path.
TEST_CASE("EnsureSiteOrigin — adds https:// to a bare host, keeps an explicit scheme, tidies slashes") {
    CHECK(EnsureSiteOrigin("yourcompany.atlassian.net") == "https://yourcompany.atlassian.net");
    CHECK(EnsureSiteOrigin("  yourcompany.atlassian.net/  ") == "https://yourcompany.atlassian.net");
    CHECK(EnsureSiteOrigin("jira.example.com/jira") == "https://jira.example.com/jira");
    CHECK(EnsureSiteOrigin("jira.example.com/jira//") == "https://jira.example.com/jira");
    CHECK(EnsureSiteOrigin("jira.example.com:8443") == "https://jira.example.com:8443");
    CHECK(EnsureSiteOrigin("https://jira.example.com/") == "https://jira.example.com");
    // A cleartext non-loopback site is upgraded, as the tracker itself does (NormalizeBaseUrl); loopback http stays.
    CHECK(EnsureSiteOrigin("http://jira.example.com/jira") == "https://jira.example.com/jira");
    CHECK(EnsureSiteOrigin("http://localhost:8080/jira") == "http://localhost:8080/jira");
    CHECK(EnsureSiteOrigin("HTTP://127.0.0.1:2990/jira/") == "HTTP://127.0.0.1:2990/jira");
    // Leading vertical tab / form feed is trimmed before the scheme test, so the upgrade slices the right prefix.
    CHECK(EnsureSiteOrigin("\v\fhttp://jira.example.com/jira") == "https://jira.example.com/jira");
    CHECK(EnsureSiteOrigin("\vjira.example.com") == "https://jira.example.com");
    // Whitespace hidden behind a trailing slash is stripped too, so the result is stable under a second call.
    CHECK(EnsureSiteOrigin("jira.example.com \\") == "https://jira.example.com");
    CHECK(EnsureSiteOrigin("jira.example.com\v//") == "https://jira.example.com");
    CHECK(EnsureSiteOrigin(EnsureSiteOrigin("jira.example.com /")) == EnsureSiteOrigin("jira.example.com /"));
    CHECK(EnsureSiteOrigin("").empty());
    CHECK(EnsureSiteOrigin("   ").empty());
}

TEST_CASE("ResolveJiraIconUrlReference — a scheme-less saved domain still yields an http(s) URL (#2558)") {
    // The case that used to fail: relative iconUrl on the saved bare-host form.
    CHECK(ResolveJiraIconUrlReference("/images/icons/priorities/high.svg", "yourcompany.atlassian.net") ==
          "https://yourcompany.atlassian.net/images/icons/priorities/high.svg");
    // Context path (Jira Server under /jira) and trailing slash.
    CHECK(ResolveJiraIconUrlReference("/images/icons/p.png", "jira.example.com/jira") ==
          "https://jira.example.com/jira/images/icons/p.png");
    CHECK(ResolveJiraIconUrlReference("/images/icons/p.png", "jira.example.com/jira/") ==
          "https://jira.example.com/jira/images/icons/p.png");
    // An explicit scheme is kept.
    CHECK(ResolveJiraIconUrlReference("/images/icons/p.png", "http://jira.example.com") ==
          "https://jira.example.com/images/icons/p.png");
    CHECK(ResolveJiraIconUrlReference("/images/icons/p.png", "https://jira.example.com") ==
          "https://jira.example.com/images/icons/p.png");
    // Absolute and protocol-relative iconUrls keep working against a scheme-less domain; off-origin still rejected.
    CHECK(ResolveJiraIconUrlReference("https://yourcompany.atlassian.net/i.png", "yourcompany.atlassian.net") ==
          "https://yourcompany.atlassian.net/i.png");
    CHECK(ResolveJiraIconUrlReference("//yourcompany.atlassian.net/i.png", "yourcompany.atlassian.net") ==
          "https://yourcompany.atlassian.net/i.png");
    CHECK(ResolveJiraIconUrlReference("https://evil.example.net/i.png", "yourcompany.atlassian.net").empty());
    // No configured domain: a relative reference has no origin to join, so it must not come back as a bare path.
    CHECK(ResolveJiraIconUrlReference("/images/icons/p.png", "").empty());
    CHECK(ResolveJiraIconUrlReference("/images/icons/p.png", "   ").empty());
}

TEST_CASE("ResolveSlugFallbackIconUrl — origin-qualified for scheme-less, http and https domains (#2558)") {
    CHECK(ResolveSlugFallbackIconUrl("high", "yourcompany.atlassian.net") ==
          "https://yourcompany.atlassian.net/images/icons/priorities/high.png");
    CHECK(ResolveSlugFallbackIconUrl("high", "jira.example.com/jira/") ==
          "https://jira.example.com/jira/images/icons/priorities/high.png");
    CHECK(ResolveSlugFallbackIconUrl("high", "http://jira.example.com") ==
          "https://jira.example.com/images/icons/priorities/high.png");
    CHECK(ResolveSlugFallbackIconUrl("high", "https://jira.example.com/") ==
          "https://jira.example.com/images/icons/priorities/high.png");
    CHECK(ResolveSlugFallbackIconUrl("", "jira.example.com").empty());
    CHECK(ResolveSlugFallbackIconUrl("high", "").empty());
    CHECK(ResolveSlugFallbackIconUrl("high", "   ").empty());
}

TEST_CASE("IconUrlHostAllowed — same-origin confinement holds for a padded or slash-terminated scheme-less domain") {
    const std::string padded = "  jira.example.com/  ";
    CHECK(IconUrlHostAllowed("https://jira.example.com/p.png", padded));
    CHECK_FALSE(IconUrlHostAllowed("https://evil.com/p.png", padded));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com.evil.net/p.png", padded));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com@evil.com/p.png", padded));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com:443@evil.com/p.png", padded));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com/p.png", ""));
}

// #2560: the same-origin check must not be fooled by anything a real URL parser reads differently.
TEST_CASE("IconUrlHostAllowed — parser-differential and off-origin shapes are refused (#2560)") {
    const std::string domain = "jira.example.com";
    // Backslash: a WHATWG parser treats '\' as '/', so the real host here is evil.com.
    CHECK_FALSE(IconUrlHostAllowed("https://evil.com\\@jira.example.com/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com\\@evil.com/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com/images\\p.png", domain));
    // Percent-encoding, whitespace and control characters in the authority.
    CHECK_FALSE(IconUrlHostAllowed("https://jira%2eexample.com/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com%40evil.com/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com /p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed(std::string("https://jira.example.com\t/p.png"), domain));
    CHECK_FALSE(IconUrlHostAllowed(std::string("https://jira.example.com\x7f/p.png"), domain));
    // Scheme: only http(s), and the site's own (no https -> http downgrade, no other scheme).
    CHECK_FALSE(IconUrlHostAllowed("http://jira.example.com/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("ftp://jira.example.com/p.png", domain));
    // A cleartext non-loopback site is upgraded like the tracker connection: its https icons match, http ones
    // do not; a loopback http site keeps http.
    CHECK(IconUrlHostAllowed("https://jira.internal:8080/p.png", "http://jira.internal:8080/jira"));
    CHECK_FALSE(IconUrlHostAllowed("http://jira.internal:8080/p.png", "http://jira.internal:8080/jira"));
    CHECK(IconUrlHostAllowed("http://localhost:2990/p.png", "http://localhost:2990/jira"));
    // Ports: malformed, out of range, or empty.
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com:/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com:0/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com:65536/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com:44x/p.png", domain));
    // Host shape: empty, dot-edged, or not an LDH name; IPv6 only bracketed.
    CHECK_FALSE(IconUrlHostAllowed("https:///p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://.jira.example.com/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira.example.com./p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://jira_example.com/p.png", domain));
    CHECK(IconUrlHostAllowed("https://[2001:db8::1]/p.png", "[2001:db8::1]"));
    CHECK_FALSE(IconUrlHostAllowed("https://[2001:db8::1]/p.png", domain));
    CHECK_FALSE(IconUrlHostAllowed("https://[]/p.png", "[]"));
    CHECK_FALSE(IconUrlHostAllowed("https://[2001:db8::g]/p.png", "[2001:db8::g]"));
    // Case-insensitive scheme and host still match.
    CHECK(IconUrlHostAllowed("HTTPS://JIRA.EXAMPLE.COM/p.png", domain));
}

TEST_CASE("ParseHttpOrigin — effective port and lowercasing") {
    HttpOrigin o;
    REQUIRE(ParseHttpOrigin("HTTPS://Jira.Example.COM/x?y#z", o));
    CHECK(o.Scheme == "https");
    CHECK(o.Host == "jira.example.com");
    CHECK(o.Port == 443);
    REQUIRE(ParseHttpOrigin("http://host", o));
    CHECK(o.Port == 80);
    REQUIRE(ParseHttpOrigin("http://host:8080?q", o));
    CHECK(o.Port == 8080);
    REQUIRE(ParseHttpOrigin("https://[2001:DB8::1]:8443/x", o));
    CHECK(o.Host == "[2001:db8::1]");
    CHECK(o.Port == 8443);
    CHECK_FALSE(ParseHttpOrigin("host/path", o));
    CHECK_FALSE(ParseHttpOrigin("", o));
}

TEST_CASE("ResolveJiraIconUrlReference — protocol-relative takes the site's scheme (#2560)") {
    CHECK(ResolveJiraIconUrlReference("//jira.internal:8080/p.png", "http://jira.internal:8080") ==
          "https://jira.internal:8080/p.png");
    CHECK(ResolveJiraIconUrlReference("//localhost:2990/p.png", "http://localhost:2990") ==
          "http://localhost:2990/p.png");
    CHECK(ResolveJiraIconUrlReference("//jira.example.com/p.png", "jira.example.com") ==
          "https://jira.example.com/p.png");
    CHECK(ResolveJiraIconUrlReference("//evil.com\\@jira.example.com/p.png", "jira.example.com").empty());
    CHECK(ResolveJiraIconUrlReference("//jira.example.com/p.png", "").empty());
}

TEST_CASE("DescribeIconUrlRefusal — empty exactly when the reference resolves, else names what differs") {
    const std::string domain = "https://jira.example.com";
    CHECK(DescribeIconUrlRefusal("https://jira.example.com/p.png", domain).empty());
    CHECK(DescribeIconUrlRefusal("//jira.example.com/p.png", domain).empty());
    CHECK(DescribeIconUrlRefusal("/images/p.png", domain).empty());

    CHECK(DescribeIconUrlRefusal("   ", domain) == "the iconUrl is empty");
    CHECK(DescribeIconUrlRefusal("https://jira.example.com/p.png", "") ==
          "the saved tracker domain is not a usable http(s) origin");
    CHECK(DescribeIconUrlRefusal("images/p.png", domain).find("bare relative") != std::string::npos);
    CHECK(DescribeIconUrlRefusal("https://jira.example.com@evil.com/p.png", domain).find("not a plain") !=
          std::string::npos);
    CHECK(DescribeIconUrlRefusal("http://jira.example.com/p.png", domain) ==
          "scheme 'http' differs from the site's 'https'");
    CHECK(DescribeIconUrlRefusal("https://evil.example.net/p.png", domain) ==
          "host 'evil.example.net' differs from the site's 'jira.example.com'");
    CHECK(DescribeIconUrlRefusal("https://jira.example.com:8443/p.png", domain) ==
          "port 8443 differs from the site's 443");
    CHECK(DescribeIconUrlRefusal("//evil.example.net/p.png", domain).find("host 'evil.example.net'") !=
          std::string::npos);
}

TEST_CASE("DescribeIconUrlRefusal — names the reference's own shape before blaming the site domain") {
    const std::string domain = "https://jira.example.com";
    // A non-http(s) scheme is not a "bare relative reference".
    CHECK(DescribeIconUrlRefusal("ftp://jira.example.com/p.png", domain) == "scheme 'ftp' is not http(s)");
    CHECK(DescribeIconUrlRefusal("data:image/png;base64,AAAA", domain) == "scheme 'data' is not http(s)");
    CHECK(DescribeIconUrlRefusal("javascript:alert(1)", domain) == "scheme 'javascript' is not http(s)");
    // ResolveJiraIconUrlReference matches the scheme in lowercase only; say so rather than "no scheme".
    CHECK(DescribeIconUrlRefusal("HTTPS://jira.example.com/p.png", domain) ==
          "scheme 'HTTPS' must be written in lowercase");
    CHECK(DescribeIconUrlRefusal("https:/jira.example.com/p.png", domain) == "scheme 'https:' is not followed by '//'");
    // A host and port with no scheme is a bare relative reference, not a scheme named after the host.
    CHECK(DescribeIconUrlRefusal("jira.example.com:8080/p.png", domain).find("bare relative") != std::string::npos);
    // These are refused whatever the domain is, so an unusable domain is not the reason given for them.
    CHECK(DescribeIconUrlRefusal("images/p.png", "").find("bare relative") != std::string::npos);
    CHECK(DescribeIconUrlRefusal("ftp://jira.example.com/p.png", "") == "scheme 'ftp' is not http(s)");
    // The domain is still the reason when the reference itself is well formed.
    CHECK(DescribeIconUrlRefusal("//jira.example.com/p.png", "") ==
          "the saved tracker domain is not a usable http(s) origin");
    CHECK(DescribeIconUrlRefusal("/images/p.png", "") == "the saved tracker domain is not a usable http(s) origin");
}
