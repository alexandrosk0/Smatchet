#pragma once

// Pure, ImGui/cpr-free resolution helpers extracted from SmatchetFieldIconRender.cpp
// (gap-map Tier 5 `_detail` pattern). This is the untrusted-input half of the priority-icon
// pipeline: tracker-supplied priority JSON parsing, slug normalisation, and the
// CPP_CODE_AUDIT.md #14 same-origin confinement that keeps a hostile `iconUrl` from steering
// the icon HTTP GET at an arbitrary host. The I/O shell (texture cache, cpr fetch, ImGui
// draw) stays in SmatchetFieldIconRender.cpp.

#include <cstddef>
#include <string>

namespace SmatchetFieldIconRender {
namespace detail {

/** `domain` with trailing slashes/backslashes stripped, joined with `path` by exactly one '/'. */
std::string JoinDomainAndPath(std::string domain, const std::string& path);

/** The tracker site as an origin the icon fetch can use: trimmed, trailing slashes/backslashes stripped, and
 *  `https://` prefixed when the saved domain carries no scheme (the Jira Domain field is saved as a bare host,
 *  e.g. "yourcompany.atlassian.net", or "host/jira" with a context path). A domain that already holds "://"
 *  (an explicit `http://` or `https://`) is kept as is, except that a cleartext `http://` to a non-loopback host
 *  is upgraded to `https://`, as NormalizeBaseUrl does for the tracker connection itself, so the icon origin is
 *  the one the tracker really uses. Empty in, empty out. Same rule IconUrlHostAllowed applies. */
std::string EnsureSiteOrigin(std::string domain);

/** True when `s` is one of the known Jira priority slugs (blocker, critical, high, …). */
bool SlugIsKnown(const std::string& s);

/** Known priority slug derived from a human label ("Won't Fix", "high", "In-Progress" style
 *  separators tolerated), or empty when the label maps to no known slug. */
std::string NormalizeSlugFromLabel(std::string label);

/** Origin of an absolute http(s) URL: lowercase scheme and host, and the effective port (the
 *  explicit one, else 80 / 443). */
struct HttpOrigin {
    std::string Scheme;
    std::string Host;
    int Port = 0;
};

/** Strict origin parse for the icon same-origin check (CPP_CODE_AUDIT.md #14, #2560). True and
 *  `out` filled only for `http://` or `https://` followed by a plain authority that ends at the
 *  first '/', '?' or '#': an LDH host name or a bracketed IPv6 literal, then an optional
 *  ":<1..65535>" port. Anything a URL parser could read differently is refused rather than
 *  guessed at: userinfo ('@'), a backslash anywhere in the URL, '%', whitespace or control
 *  characters in the authority, an empty port. Not a general URL parser. */
bool ParseHttpOrigin(const std::string& url, HttpOrigin& out);

/** Lowercased host of `url` per ParseHttpOrigin, or empty when it does not parse. */
std::string ExtractUrlHost(const std::string& url);

/** True when `absoluteUrl` has the Jira site's origin: same scheme, host and effective port as
 *  EnsureSiteOrigin(jiraDomain), both parsed by ParseHttpOrigin. CPP_CODE_AUDIT.md #14: a
 *  malicious/compromised tracker's priority `iconUrl` must not be able to drive the icon fetch
 *  at another host, or at another service on the tracker's host (e.g. the cloud-metadata IP). */
bool IconUrlHostAllowed(const std::string& absoluteUrl, const std::string& jiraDomain);

/** Absolute URL from a Jira `iconUrl` (same-origin enforced via IconUrlHostAllowed, including
 *  the protocol-relative `//host/...` shape), or a `/...` reference joined with the Jira site
 *  domain. Empty when the reference is empty, malformed, or off-origin. */
std::string ResolveJiraIconUrlReference(const std::string& iconUrl, const std::string& jiraDomain);

/** Why ResolveJiraIconUrlReference(iconUrl, jiraDomain) refuses `iconUrl`, as one short sentence for a trace
 *  line (which part of the origin differs, or which shape is refused). Empty exactly when the reference resolves.
 *  Diagnostics only: the decision is ResolveJiraIconUrlReference's. */
std::string DescribeIconUrlRefusal(const std::string& iconUrl, const std::string& jiraDomain);

/** Same-origin fallback icon URL the Jira admin priorities page serves for a known slug:
 *  `<site origin>/images/icons/priorities/<slug>.png`. Empty when the domain or the slug is empty. */
std::string ResolveSlugFallbackIconUrl(const std::string& slug, const std::string& jiraDomain);

/** Parse a tracker-supplied priority cell value: a (possibly double-encoded) JSON object with
 *  `iconUrl` + `name`/`value`, or a bare label. Returns false only when nothing usable was
 *  extracted; a non-JSON value degrades to label(+slug). */
bool ParsePriorityJson(const std::string& raw, std::string& outIconUrl, std::string& outLabel, std::string& outSlug);

/** Stable on-disk cache filename for a fetched icon URL: "icon_" + SHA-256 hex of the URL + ".bin". The
 *  full digest (64 lowercase hex digits) makes a collision between two URLs infeasible, unlike the
 *  64-bit std::hash names older builds wrote. */
std::string UrlToCacheFileName(const std::string& url);

/** True for exactly the shape UrlToCacheFileName produces (the prune only ever deletes such names). */
bool IsIconCacheFileName(const std::string& name);

/** True for a name older builds wrote ("icon_" + 1-16 lowercase hex digits + ".bin"): never read again,
 *  deleted by the prune. */
bool IsLegacyIconCacheFileName(const std::string& name);

} // namespace detail
} // namespace SmatchetFieldIconRender
