#pragma once

// Reads Jira issue links out of dropped or pasted text and decides what a link gesture may do with them
// (docs/work/closed/02-jira-link-drop-paste-view.md). Pure: no ImGui, no I/O, no logging, no configuration type.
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
//
// Bare issue keys, such as BLOOP-109 (design C10), name no host. ParseLinkText reads them into
// ParsedLinks::BareKeys. ResolveBareKeys then places each one on a configured site that is known to have its
// project, as a JiraLink that carries that row's authority and FromBareKey. So a key never names a host and never
// offers Add site, and the planner below needs no second path for it.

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
constexpr std::size_t kMaxBareKeys = 200;      ///< bare keys examined; a further one sets BareKeyCapHit

/// One https URL whose authority passed the grammar and whose path or query names one issue.
struct JiraLink {
    std::string Authority; ///< lower-case host, with ":port" when the URL had one
    std::string Key;       ///< upper-case, "PROJ-12"
    /// Placed by ResolveBareKeys from a bare key: Authority is a configured row's, never read from the text.
    bool FromBareKey = false;
};

struct ParsedLinks {
    std::vector<JiraLink> Links; ///< in text order
    std::size_t NotJira = 0;     ///< URL tokens that are not Jira links (http, bad authority, no key, too long)
    bool TextTruncated = false;  ///< the text was longer than kMaxTextBytes, or was already cut by the sender
    bool UrlCapHit = false;      ///< more than kMaxUrls URL tokens were present
    /// Upper-case keys written without a link, in text order, repeats kept (see ParseLinkText). ResolveBareKeys
    /// moves them into Links (or counts them as not opened) and leaves this empty.
    std::vector<std::string> BareKeys;
    bool BareKeyCapHit = false; ///< more than kMaxBareKeys bare keys were present
    /// The text held at least one bare key and nothing but bare keys and their separators (white space, commas,
    /// semicolons, the wrapping brackets and quotes, sentence punctuation): a pasted list of keys, not prose.
    bool BareKeysOnly = false;
};

/// Finds the Jira links and the bare issue keys in [text, text + len). Reads at most kMaxTextBytes; a URL that reaches
/// the cut of a truncated text is dropped, because its end is unknown, and is not counted in NotJira (TextTruncated
/// reports it). A bare key is `[A-Z][A-Z0-9_]*-[0-9]+` (key shape and bounds as a link's key) standing alone: the byte
/// before it is the start, a byte <= 0x20 or one of `( [ { < " ' , ; :`, and the byte after it is the end, a
/// byte <= 0x20 or one of `) ] } > " ' , ; : ! ?`, or a '.' at the end or before a byte <= 0x20. A key inside a
/// URL token, a word, a path or a longer dashed token is not one; one that touches the cut of a truncated text is
/// dropped like a URL. `truncatedAtSource` says the caller already cut the text (a drop decoder does); a sender that
/// cut after a whole URL ends the text with a newline. Linear in the bytes read; a null `text` reads as empty.
ParsedLinks ParseLinkText(const char* text, std::size_t len, bool truncatedAtSource);

/// The project part of an issue key: "BLOOP" for "BLOOP-109". Empty when `key` has no '-'.
std::string ProjectOfKey(const std::string& key);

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
    /// Bare-key rows left out because the configuration changed since ResolveBareKeys placed them: their site is
    /// no longer a configured row. They are never turned into an Add site offer.
    std::size_t BareKeysDropped = 0;
    bool TextTruncated = false;
    bool UrlCapHit = false;
};

/// The site a gesture with these links would open: the active site when any link is on it, else the first link's.
/// Empty when `parsed.Links` is empty. PlanGesture and ResolveBareKeys both use this one rule.
std::string ChooseSiteAuthority(const ParsedLinks& parsed, const SiteTable& sites);

/// What a link may do with the configured row `siteIndex` that is not the active one (the table below, from
/// "configured, with its own credentials" down). `ambiguous` is FindSite's flag for the row. Action is
/// SwitchToKnown or PreferencesOnly with its Reason.
struct KnownSiteResult {
    SiteAction Action = SiteAction::PreferencesOnly;
    PreferencesReason Reason = PreferencesReason::None;
};
KnownSiteResult KnownSiteVerdict(const SiteTable& sites, int siteIndex, bool ambiguous);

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

/// The projects one configured site is known to have, among the ones asked about (a lookup's answer).
struct SiteProjects {
    std::string Authority;             ///< ConfiguredSiteAuthority of the row
    std::vector<std::string> Projects; ///< upper-case project keys, e.g. "BLOOP"
};

struct BareKeyResolution {
    std::size_t NotOpened = 0;       ///< bare keys no usable site is known to have a project for
    std::string FirstUnknownProject; ///< the project part of the first of them ("" when none)
};

/// Places `parsed.BareKeys` (spec B6.4) and empties it. With no link in the text, a key goes to the active site
/// when that is known to have its project, else to the first configured row in table order that is known to have
/// it and that a link could switch to (KnownSiteVerdict), else to the first row known to have it. With links, a
/// key joins ChooseSiteAuthority's site only when that site is known to have its project. A placed key is
/// appended to `parsed.Links` (links first, bare keys after, each in text order) with the row's authority and
/// FromBareKey. A key nobody is known to have a project for is counted, never opened.
BareKeyResolution ResolveBareKeys(ParsedLinks& parsed, const SiteTable& sites, const std::vector<SiteProjects>& known);

/// `key in ("A-1", "B-2")` over `keys` sorted by project and then number, so the same set of keys gives the
/// same query in any order. Always the list form. Each key goes through tracker_jql::QuoteLiteral. Empty for no
/// keys.
std::string BuildKeyInJql(const std::vector<std::string>& keys);

/// "<prefix>K-1", "<prefix>K-1, K-2" or "<prefix>K-1, K-2 +N", from the keys in the order they appeared.
std::string BuildViewName(const std::vector<std::string>& keysFirstSeen, const std::string& prefix);

} // namespace jira_links
} // namespace smatchet
