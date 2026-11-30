#include "SmatchetFieldIconRender_detail.h"

#include "JsonParseUtil.h"
#include "Sha256.h"
#include "StringUtil.h"
#include "TrackerHttpPure.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <functional>
#include <unordered_set>

namespace SmatchetFieldIconRender {
namespace detail {

std::string JoinDomainAndPath(std::string domain, const std::string& path) {
    domain = TrimCopyAsciiWhitespace(domain);
    while (!domain.empty() && (domain.back() == '/' || domain.back() == '\\')) {
        domain.pop_back();
    }
    if (path.empty()) {
        return domain;
    }
    if (path[0] == '/') {
        return domain + path;
    }
    return domain + "/" + path;
}

std::string EnsureSiteOrigin(std::string domain) {
    // isspace trim: the same set ShouldUpgradeCleartextBase trims, so the prefix it tests is the one sliced below.
    domain = TrimCopyIsspace(domain);
    // Whitespace that the slashes hid ("host \/") goes too, so the result is already trimmed and a second call
    // returns it unchanged (found by fuzz_icon_origin).
    while (!domain.empty() && (domain.back() == '/' || domain.back() == '\\' ||
                               std::isspace(static_cast<unsigned char>(domain.back())) != 0)) {
        domain.pop_back();
    }
    if (domain.empty()) {
        return domain;
    }
    if (domain.find("://") == std::string::npos) {
        return "https://" + domain;
    }
    // The tracker never talks cleartext to a non-loopback host (NormalizeBaseUrl upgrades such a base), so
    // the icon origin is the upgraded one too: the site's own https icons must match it (#2560 review).
    if (ToLowerAsciiCopy(domain.substr(0, 7)) == "http://" && TrackerHttpPure::ShouldUpgradeCleartextBase(domain)) {
        return "https://" + domain.substr(7);
    }
    return domain;
}

bool SlugIsKnown(const std::string& s) {
    static const std::unordered_set<std::string> kKnown = {"blocker", "critical", "high",   "highest", "low",
                                                           "lowest",  "major",    "medium", "minor",   "trivial"};
    return kKnown.find(s) != kKnown.end();
}

std::string NormalizeSlugFromLabel(std::string label) {
    label = ToLowerAsciiCopy(TrimCopyAsciiWhitespace(label));
    std::replace_if(label.begin(), label.end(), [](char c) { return c == ' ' || c == '-' || c == '_'; }, ' ');
    // collapse spaces -> single space then replace with nothing for "aggregate" style? use first token only
    std::string compact;
    for (size_t i = 0; i < label.size(); ++i) {
        if (label[i] == ' ') {
            continue;
        }
        compact.push_back(label[i]);
    }
    if (SlugIsKnown(compact)) {
        return compact;
    }
    // try original spaced lower e.g. "wont fix" not in list — try label as single token lower
    label = ToLowerAsciiCopy(TrimCopyAsciiWhitespace(label));
    std::replace(label.begin(), label.end(), ' ', '_');
    if (SlugIsKnown(label)) {
        return label;
    }
    return {};
}

namespace {

bool IsLdhChar(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.'; }

bool IsIpv6LiteralChar(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == ':' || c == '.'; }

// Port digits after the ':' of an authority: 1-5 decimal digits naming 1..65535, nothing else.
bool ParsePortDigits(const std::string& digits, int& out) {
    if (digits.empty() || digits.size() > 5) {
        return false;
    }
    int value = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10 + (c - '0');
    }
    if (value < 1 || value > 65535) {
        return false;
    }
    out = value;
    return true;
}

// Host (lowercased) and port of `authority`, which has already been screened for '@', '\',
// '%', whitespace and control characters. `defaultPort` applies when no port is written.
bool ParseHostAndPort(const std::string& authority, int defaultPort, std::string& host, int& port) {
    std::string rest;
    if (!authority.empty() && authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos || close == 1) {
            return false;
        }
        host = authority.substr(0, close + 1);
        for (std::size_t i = 1; i < close; ++i) {
            if (!IsIpv6LiteralChar(host[i])) {
                return false;
            }
        }
        rest = authority.substr(close + 1);
    } else {
        const std::size_t colon = authority.find(':');
        host = authority.substr(0, colon);
        if (host.empty() || host.front() == '.' || host.back() == '.') {
            return false;
        }
        for (const char c : host) {
            if (!IsLdhChar(c)) {
                return false;
            }
        }
        rest = colon == std::string::npos ? std::string() : authority.substr(colon);
    }
    if (rest.empty()) {
        port = defaultPort;
        return true;
    }
    return rest.front() == ':' && ParsePortDigits(rest.substr(1), port);
}

} // namespace

bool ParseHttpOrigin(const std::string& url, HttpOrigin& out) {
    // A backslash is a path separator to a WHATWG parser and an ordinary character to ours: with
    // one in play the two can disagree on the host ("https://evil.com\@site/" is evil.com to a
    // browser, site to a naive split), so no icon URL carrying one is trusted (#2560).
    if (url.find('\\') != std::string::npos) {
        return false;
    }
    const std::string lower = ToLowerAsciiCopy(url);
    std::string scheme;
    int defaultPort = 0;
    if (lower.rfind("https://", 0) == 0) {
        scheme = "https";
        defaultPort = 443;
    } else if (lower.rfind("http://", 0) == 0) {
        scheme = "http";
        defaultPort = 80;
    } else {
        return false;
    }
    const std::size_t authorityStart = scheme.size() + 3;
    std::size_t authorityEnd = lower.find_first_of("/?#", authorityStart);
    if (authorityEnd == std::string::npos) {
        authorityEnd = lower.size();
    }
    const std::string authority = lower.substr(authorityStart, authorityEnd - authorityStart);
    // Userinfo has no place in an icon URL, and "own-host@evil" / "own-host:443@evil" shapes are
    // the classic way to make the checked host differ from the connected one: refuse any '@'.
    for (const char c : authority) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '@' || c == '%' || u <= 0x20 || u >= 0x7f) {
            return false;
        }
    }
    std::string host;
    int port = 0;
    if (!ParseHostAndPort(authority, defaultPort, host, port)) {
        return false;
    }
    out.Scheme = std::move(scheme);
    out.Host = std::move(host);
    out.Port = port;
    return true;
}

std::string ExtractUrlHost(const std::string& url) {
    HttpOrigin origin;
    return ParseHttpOrigin(url, origin) ? origin.Host : std::string();
}

bool IconUrlHostAllowed(const std::string& absoluteUrl, const std::string& jiraDomain) {
    HttpOrigin icon;
    HttpOrigin site;
    if (!ParseHttpOrigin(absoluteUrl, icon) || !ParseHttpOrigin(EnsureSiteOrigin(jiraDomain), site)) {
        return false; // not a well-formed absolute URL, or no usable site — reject rather than guess
    }
    // Same origin in full: another port on the tracker's host is another service (#2560).
    return icon.Scheme == site.Scheme && icon.Host == site.Host && icon.Port == site.Port;
}

std::string ResolveJiraIconUrlReference(const std::string& iconUrl, const std::string& jiraDomain) {
    const std::string t = TrimCopyAsciiWhitespace(iconUrl);
    if (t.empty()) {
        return std::string();
    }
    if (t.rfind("https://", 0) == 0 || t.rfind("http://", 0) == 0) {
        return IconUrlHostAllowed(t, jiraDomain) ? t : std::string();
    }
    if (t.rfind("//", 0) == 0) {
        // Protocol-relative: it takes the site's own scheme, as a browser resolves it against the site.
        HttpOrigin site;
        if (!ParseHttpOrigin(EnsureSiteOrigin(jiraDomain), site)) {
            return std::string();
        }
        const std::string absolute = site.Scheme + ":" + t;
        return IconUrlHostAllowed(absolute, jiraDomain) ? absolute : std::string();
    }
    if (!t.empty() && t[0] == '/') {
        // Relative — same-origin by construction. The saved domain is a bare host, so it needs its scheme here:
        // a scheme-less result is read as a local file path and the icon is never fetched (#2558).
        const std::string origin = EnsureSiteOrigin(jiraDomain);
        return origin.empty() ? std::string() : JoinDomainAndPath(origin, t);
    }
    return std::string();
}

namespace {

// The scheme `t` is written with, lowercased, or empty when it has none. RFC 3986 scheme characters before the
// first ':', which must come before any '/', '?' or '#'. "host.example:8080/x" is a host and port, not a scheme:
// a dotted prefix only counts as a scheme when "//" follows it.
std::string WrittenScheme(const std::string& t) {
    const std::size_t colon = t.find(':');
    if (colon == std::string::npos || colon == 0 || t.find_first_of("/?#") < colon) {
        return std::string();
    }
    if (std::isalpha(static_cast<unsigned char>(t[0])) == 0) {
        return std::string();
    }
    for (std::size_t i = 1; i < colon; ++i) {
        const char c = t[i];
        if (std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '+' && c != '-' && c != '.') {
            return std::string();
        }
    }
    const std::string scheme = t.substr(0, colon);
    if (scheme.find('.') != std::string::npos && t.compare(colon + 1, 2, "//") != 0) {
        return std::string();
    }
    return ToLowerAsciiCopy(scheme);
}

} // namespace

std::string DescribeIconUrlRefusal(const std::string& iconUrl, const std::string& jiraDomain) {
    if (!ResolveJiraIconUrlReference(iconUrl, jiraDomain).empty()) {
        return std::string();
    }
    const std::string t = TrimCopyAsciiWhitespace(iconUrl);
    if (t.empty()) {
        return "the iconUrl is empty";
    }
    // The shape of the reference first: these are refused whatever the saved domain is, so the domain must not
    // be blamed for them.
    const std::string scheme = WrittenScheme(t);
    if (!scheme.empty()) {
        if (scheme != "http" && scheme != "https") {
            return "scheme '" + scheme + "' is not http(s)";
        }
        if (t.compare(0, scheme.size(), scheme) != 0) {
            return "scheme '" + t.substr(0, scheme.size()) + "' must be written in lowercase";
        }
        if (t.compare(scheme.size(), 3, "://") != 0) {
            return "scheme '" + scheme + ":' is not followed by '//'";
        }
    } else if (t[0] != '/') {
        return "a bare relative reference (no scheme and no leading '/')";
    }
    HttpOrigin site;
    if (!ParseHttpOrigin(EnsureSiteOrigin(jiraDomain), site)) {
        return "the saved tracker domain is not a usable http(s) origin";
    }
    std::string absolute;
    if (!scheme.empty()) {
        absolute = t;
    } else if (t.rfind("//", 0) == 0) {
        absolute = site.Scheme + ":" + t;
    } else {
        // A "/path" reference joins any non-empty site origin, so it is refused only with no site at all, which
        // the check above has already reported.
        return "the site-relative path could not be joined to the site origin";
    }
    HttpOrigin icon;
    if (!ParseHttpOrigin(absolute, icon)) {
        return "not a plain http(s) origin (userinfo, a backslash, '%', whitespace or a control byte, or a bad host "
               "or port)";
    }
    if (icon.Scheme != site.Scheme) {
        return "scheme '" + icon.Scheme + "' differs from the site's '" + site.Scheme + "'";
    }
    if (icon.Host != site.Host) {
        return "host '" + icon.Host + "' differs from the site's '" + site.Host + "'";
    }
    return "port " + std::to_string(icon.Port) + " differs from the site's " + std::to_string(site.Port);
}

std::string ResolveSlugFallbackIconUrl(const std::string& slug, const std::string& jiraDomain) {
    const std::string origin = EnsureSiteOrigin(jiraDomain);
    if (slug.empty() || origin.empty()) {
        return std::string();
    }
    return JoinDomainAndPath(origin, std::string("/images/icons/priorities/") + slug + ".png");
}

bool ParsePriorityJson(const std::string& raw, std::string& outIconUrl, std::string& outLabel, std::string& outSlug) {
    outIconUrl.clear();
    outLabel.clear();
    outSlug.clear();
    const std::string trimmed = TrimCopyAsciiWhitespace(raw);
    if (trimmed.empty()) {
        return false;
    }
    nlohmann::json j;
    if (!TryParseJsonMaybeDoubleEncoded(trimmed, j) || !j.is_object()) {
        outLabel = trimmed;
        outSlug = NormalizeSlugFromLabel(outLabel);
        return !outSlug.empty() || !outLabel.empty();
    }
    if (j.contains("iconUrl") && j["iconUrl"].is_string()) {
        outIconUrl = j["iconUrl"].get<std::string>();
    }
    if (j.contains("name") && j["name"].is_string()) {
        outLabel = j["name"].get<std::string>();
    } else if (j.contains("value") && j["value"].is_string()) {
        outLabel = j["value"].get<std::string>();
    }
    if (!outLabel.empty()) {
        outSlug = NormalizeSlugFromLabel(outLabel);
    }
    return !outIconUrl.empty() || !outSlug.empty() || !outLabel.empty();
}

std::string UrlToCacheFileName(const std::string& url) { return "icon_" + smatchet::hashing::Sha256Hex(url) + ".bin"; }

namespace {

bool IsLowerHexRun(const std::string& s, std::size_t from, std::size_t to) {
    for (std::size_t i = from; i < to; ++i) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

// "icon_" + `hexLen` lowercase hex digits + ".bin"; `minHex`..`maxHex` bounds the digit count.
bool MatchesIconName(const std::string& name, std::size_t minHex, std::size_t maxHex) {
    constexpr std::size_t kPrefix = 5; // "icon_"
    constexpr std::size_t kSuffix = 4; // ".bin"
    if (name.size() < kPrefix + minHex + kSuffix || name.size() > kPrefix + maxHex + kSuffix ||
        name.compare(0, kPrefix, "icon_") != 0 || name.compare(name.size() - kSuffix, kSuffix, ".bin") != 0) {
        return false;
    }
    return IsLowerHexRun(name, kPrefix, name.size() - kSuffix);
}

} // namespace

bool IsIconCacheFileName(const std::string& name) { return MatchesIconName(name, 64, 64); }

bool IsLegacyIconCacheFileName(const std::string& name) { return MatchesIconName(name, 1, 16); }

} // namespace detail
} // namespace SmatchetFieldIconRender
