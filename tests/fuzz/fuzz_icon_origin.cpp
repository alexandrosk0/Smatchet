// libFuzzer driver for the priority-icon same-origin confinement (SmatchetFieldIconRender_detail.cpp,
// CPP_CODE_AUDIT.md #14, #2560): ParseHttpOrigin, IconUrlHostAllowed, ResolveJiraIconUrlReference,
// EnsureSiteOrigin and DescribeIconUrlRefusal. The tracker supplies the `iconUrl` and the user's saved domain
// is the site, so a URL this layer accepts is fetched unauthenticated: a parser differential here is an SSRF.
//
// Input: "<domain>\n<iconUrl>" when the bytes hold a newline, else the whole input is the iconUrl against a fixed
// site. Besides ASan/UBSan, the driver asserts (abort on violation, so libFuzzer records the input):
//   - an accepted URL carries no backslash anywhere, and its authority (between "://" and the first '/', '?' or
//     '#') holds no '@', '%', whitespace or control byte; its parsed origin equals the site's;
//   - ResolveJiraIconUrlReference returns empty, a URL IconUrlHostAllowed accepts, or (for a "/path" reference)
//     the site origin joined with that path;
//   - DescribeIconUrlRefusal is empty exactly when the reference resolves;
//   - a parsed origin has scheme http or https, a non-empty lowercase host and a port in 1..65535;
//   - EnsureSiteOrigin is idempotent.
#include "SmatchetFieldIconRender_detail.h"
#include "StringUtil.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace {

using namespace SmatchetFieldIconRender::detail;

void Require(bool condition) {
    if (!condition) {
        std::abort();
    }
}

void CheckOriginShape(const HttpOrigin& o) {
    Require(o.Scheme == "http" || o.Scheme == "https");
    Require(!o.Host.empty());
    Require(o.Port >= 1 && o.Port <= 65535);
    for (const char c : o.Host) {
        Require(!(c >= 'A' && c <= 'Z'));
    }
}

bool SameOrigin(const HttpOrigin& a, const HttpOrigin& b) {
    return a.Scheme == b.Scheme && a.Host == b.Host && a.Port == b.Port;
}

// The authority of an http(s) URL as ParseHttpOrigin reads it, assuming a "scheme://" prefix.
std::string AuthorityOf(const std::string& url) {
    const std::size_t start = url.find("://");
    if (start == std::string::npos) {
        return std::string();
    }
    const std::size_t from = start + 3;
    const std::size_t end = url.find_first_of("/?#", from);
    return url.substr(from, end == std::string::npos ? std::string::npos : end - from);
}

void CheckAccepted(const std::string& url, const std::string& domain) {
    if (!IconUrlHostAllowed(url, domain)) {
        return;
    }
    Require(url.find('\\') == std::string::npos);
    for (const char c : AuthorityOf(url)) {
        const unsigned char u = static_cast<unsigned char>(c);
        Require(c != '@' && c != '%' && u > 0x20 && u < 0x7f);
    }
    HttpOrigin icon;
    HttpOrigin site;
    Require(ParseHttpOrigin(url, icon));
    Require(ParseHttpOrigin(EnsureSiteOrigin(domain), site));
    Require(SameOrigin(icon, site));
}

void CheckResolve(const std::string& iconUrl, const std::string& domain) {
    const std::string resolved = ResolveJiraIconUrlReference(iconUrl, domain);
    Require(DescribeIconUrlRefusal(iconUrl, domain).empty() == !resolved.empty());
    if (resolved.empty()) {
        return;
    }
    if (IconUrlHostAllowed(resolved, domain)) {
        CheckAccepted(resolved, domain);
        return;
    }
    // Not accepted as an absolute same-origin URL: only a site-relative "/path" join may come back.
    const std::string trimmed = TrimCopyAsciiWhitespace(iconUrl);
    Require(!trimmed.empty() && trimmed[0] == '/' && trimmed.rfind("//", 0) != 0);
    Require(resolved == JoinDomainAndPath(EnsureSiteOrigin(domain), trimmed));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string input(reinterpret_cast<const char*>(data), size);
    const std::size_t newline = input.find('\n');
    const std::string domain =
        newline == std::string::npos ? std::string("https://jira.example.com") : input.substr(0, newline);
    const std::string iconUrl = newline == std::string::npos ? input : input.substr(newline + 1);

    HttpOrigin parsed;
    if (ParseHttpOrigin(iconUrl, parsed)) {
        CheckOriginShape(parsed);
    }
    const std::string site = EnsureSiteOrigin(domain);
    Require(EnsureSiteOrigin(site) == site);
    if (ParseHttpOrigin(site, parsed)) {
        CheckOriginShape(parsed);
    }

    CheckAccepted(iconUrl, domain);
    CheckResolve(iconUrl, domain);
    // The domain itself as an icon URL: a site always accepts its own origin when that origin parses.
    if (ParseHttpOrigin(site, parsed)) {
        Require(IconUrlHostAllowed(site, domain));
    }
    (void)ExtractUrlHost(iconUrl);
    return 0;
}
