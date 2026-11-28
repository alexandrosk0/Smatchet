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
    // Userinfo is stripped so a "host:port@real-host" shape reports the REAL connect host.
    CHECK(ExtractUrlHost("https://jira.example.com:443@evil.com/p.png") == "evil.com");
    CHECK(ExtractUrlHost("https://user:pw@host/p") == "host");
    CHECK(ExtractUrlHost("https://user@[2001:db8::1]:443/p") == "[2001:db8::1]");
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
    // Ports are deliberately ignored on BOTH sides — same host on a non-standard port stays
    // in-origin (host-only comparison; the config domain may itself carry a port).
    CHECK(IconUrlHostAllowed("https://jira.example.com:8080/p.png", domain));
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
    CHECK(EnsureSiteOrigin("http://jira.example.com/jira") == "http://jira.example.com/jira");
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
          "http://jira.example.com/images/icons/p.png");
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
          "http://jira.example.com/images/icons/priorities/high.png");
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
