#pragma once

// Reads Jira issue links out of dropped or pasted text and decides what a link gesture may do with them
// (docs/work/items/02-jira-link-drop-paste-view). Pure: no ImGui, no I/O, no logging, no configuration type.
//
// Every input is untrusted: the text was written by whoever sent the message or built the page it was copied
// from. The rules that follow from that are all here, so one unit can be tested and fuzzed.
// - Caps come first. The text, the number of URLs, each URL and each key are bounded before anything is parsed.
// - The host of a link is read by a strict grammar of its own (ParseHttpsAuthority), never by the lenient URL
//   reader the field editors use. A link that fails the grammar is not a Jira link at all.
// - A link can name a host, but only PlanGesture's table says whether the saved account may be used there.
//
// Callers pass on only the fields of a GesturePlan. No string taken from a link reaches the configuration, a
// dialog, a message or the log except GesturePlan::Authority, OtherSiteHosts and Keys, which passed the grammar.

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace jira_links {

constexpr std::size_t kMaxTextBytes = 64 * 1024; ///< only this much of the text is read
constexpr std::size_t kMaxUrls = 200;            ///< URL tokens examined, http and https alike
constexpr std::size_t kMaxUrlTokenBytes = 8192;  ///< a longer URL is counted NotJira and never parsed
constexpr std::size_t kMaxJqlBytes = 511;        ///< the complete saved query (the Views editor's buffer)
constexpr std::size_t kMaxAuthorityBytes = 253;
constexpr std::size_t kMaxKeyPrefixBytes = 64; ///< before the dash
constexpr std::size_t kMaxKeyDigits = 10;      ///< after the dash
constexpr std::size_t kMaxReportedHosts = 3;   ///< other-site hosts named in the result

/// One https URL whose authority passed the grammar and whose path or query names one issue.
struct JiraLink {
    std::string Authority; ///< lower-case host, with ":port" when the URL had one
    std::string Key;       ///< upper-case, "PROJ-12"
};

struct ParsedLinks {
    std::vector<JiraLink> Links; ///< in text order
    std::size_t NotJira = 0;     ///< URL tokens that are not Jira links (http, bad authority, no key, too long)
    bool TextTruncated = false;  ///< the text was longer than kMaxTextBytes, or was already cut by the sender
    bool UrlCapHit = false;      ///< more than kMaxUrls URL tokens were present
};

/// Finds the Jira links in [text, text + len). Reads at most kMaxTextBytes; a URL that reaches the cut of a
/// truncated text is dropped, because its end is unknown, and is not counted in NotJira (TextTruncated reports
/// it). `truncatedAtSource` says the caller already cut the text (a drop decoder does); a sender that cut after
/// a whole URL ends the text with a newline. Linear in the bytes read; a null `text` reads as empty.
ParsedLinks ParseLinkText(const char* text, std::size_t len, bool truncatedAtSource);

/// The authority of an https URL, by a strict grammar. `url` must start with "https://" (any case). The
/// authority ends at the first '/', '?' or '#', or at the end of `url`. Its bytes may only be a-z A-Z 0-9
/// '.' '-' ':'. False for: an empty or over-long authority; an empty label (a leading dot, "..", a trailing
/// dot); a label over 63 bytes or with a '-' at either end; more than one ':'; a port outside 1-65535 or
/// written with a leading zero.
/// So user-info ('@'), '%', a backslash, brackets and non-ASCII bytes all fail. Fills the lower-cased authority.
bool ParseHttpsAuthority(const std::string& url, std::string& outAuthority);

/// True for exactly "<label>.atlassian.net": one label of a-z 0-9 '-' (1-63 bytes, no '-' at either end, not
/// starting "xn--"), then the literal suffix, lower case, no port.
bool IsAtlassianCloudAuthority(const std::string& authority);

/// A configured site's Domain reduced the way a link's authority is: surrounding spaces, a scheme, a path and
/// trailing dots removed, lower-cased, the port kept. Empty when what is left does not pass the grammar.
std::string ConfiguredSiteAuthority(const std::string& configuredDomain);

struct SiteRow {
    std::string Authority;          ///< ConfiguredSiteAuthority of the row's Domain
    bool HasOwnCredentials = false; ///< the row has its own e-mail and token (it does not inherit the first site's)
};

/// The configured Jira sites, in configuration order (row 0 is the first site).
struct SiteTable {
    std::vector<SiteRow> Sites;
    int ActiveIndex = -1;                 ///< the active site's row, -1 when Jira has no site
    bool FirstSiteHasCredentials = false; ///< row 0 has a domain, an e-mail and a token
};

enum class SiteAction : unsigned char {
    None,            ///< the text held no Jira link
    OpenOnActive,    ///< the chosen site is the active one
    SwitchToKnown,   ///< a configured site that is not active: switch to it
    OfferAddSite,    ///< an unknown Atlassian Cloud site: ask, then add it reusing the first site's account
    PreferencesOnly, ///< nothing may be done from a link; the user is pointed at Preferences (see the reason)
};

enum class PreferencesReason : unsigned char {
    None,
    NotCloud,          ///< an unknown site that is not an Atlassian Cloud host
    FirstSiteNotCloud, ///< the account that would be reused belongs to a site that is not Atlassian's
    NoFirstSite,       ///< Jira has no first site with a domain, an e-mail and a token
    KnownWouldInherit, ///< a configured, non-Cloud site with no credentials of its own
    AmbiguousSite,     ///< the host is configured, but not as exactly one row the link names (another port, a repeat)
};

struct GesturePlan {
    SiteAction Action = SiteAction::None;
    PreferencesReason Reason = PreferencesReason::None;
    std::string Authority;                   ///< the chosen site
    int SiteIndex = -1;                      ///< its row when it is configured, else -1
    std::vector<std::string> Keys;           ///< kept keys of the chosen site, de-duplicated, first-seen order
    std::string Jql;                         ///< BuildKeyInJql(Keys); at most kMaxJqlBytes
    std::size_t KeysOverCap = 0;             ///< distinct keys of the chosen site that did not fit the query
    std::size_t OtherSiteLinks = 0;          ///< Jira links on other sites
    std::vector<std::string> OtherSiteHosts; ///< the first kMaxReportedHosts distinct ones
    std::size_t NotJira = 0;
    bool TextTruncated = false;
    bool UrlCapHit = false;
};

/// Picks the one site a gesture opens and what may be done there. The active site wins when any link is on it,
/// else the site of the first link. Whether a site is an Atlassian Cloud host is decided here, from its
/// authority, never taken from the caller. The action follows this table, top to bottom:
///   configured and active                                           OpenOnActive
///   its host is configured with another port, or more than once     PreferencesOnly / AmbiguousSite
///   configured, with its own credentials                            SwitchToKnown
///   configured, inherits, not an Atlassian Cloud host               PreferencesOnly / KnownWouldInherit
///   configured, inherits, Cloud, the first site is not Cloud        PreferencesOnly / FirstSiteNotCloud
///   configured, inherits, Cloud, the first site is Cloud            SwitchToKnown
///   unknown, and the first site has no domain, e-mail or token      PreferencesOnly / NoFirstSite
///   unknown, not an Atlassian Cloud host                            PreferencesOnly / NotCloud
///   unknown, Cloud, the first site is not an Atlassian Cloud host   PreferencesOnly / FirstSiteNotCloud
///   unknown, Cloud, the first site is Cloud                         OfferAddSite
/// "Inherits" means the row has no e-mail and token of its own, so the first site's would be sent to it.
GesturePlan PlanGesture(const ParsedLinks& parsed, const SiteTable& sites);

/// `key in ("A-1", "B-2")` over `keys` sorted by project and then number, so the same set of keys gives the
/// same query in any order. Always the list form. Each key goes through tracker_jql::QuoteLiteral. Empty for no
/// keys.
std::string BuildKeyInJql(const std::vector<std::string>& keys);

/// "<prefix>K-1", "<prefix>K-1, K-2" or "<prefix>K-1, K-2 +N", from the keys in the order they appeared.
std::string BuildViewName(const std::vector<std::string>& keysFirstSeen, const std::string& prefix);

} // namespace jira_links
} // namespace smatchet
