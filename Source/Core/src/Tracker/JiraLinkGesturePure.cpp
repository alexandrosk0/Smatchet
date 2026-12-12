#include "Tracker/JiraLinkGesturePure.h"

#include "StringUtil.h"
#include "Tracker/JqlEscape.h"
#include "Tracker/TrackerFieldValueParseExplain.h"

#include <algorithm>
#include <set>

namespace smatchet {
namespace jira_links {

namespace {

const char kHttps[] = "https://";
const char kHttp[] = "http://";
const std::size_t kHttpsLen = sizeof(kHttps) - 1;
const std::size_t kHttpLen = sizeof(kHttp) - 1;
const char kCloudSuffix[] = ".atlassian.net";
const std::size_t kCloudSuffixLen = sizeof(kCloudSuffix) - 1;
const std::size_t kMaxLabelBytes = 63;

bool IsDigit(char c) { return c >= '0' && c <= '9'; }
bool IsLower(char c) { return c >= 'a' && c <= 'z'; }
bool IsUpper(char c) { return c >= 'A' && c <= 'Z'; }
bool IsAlnum(char c) { return IsDigit(c) || IsLower(c) || IsUpper(c); }
char ToLower(char c) { return IsUpper(c) ? static_cast<char>(c - 'A' + 'a') : c; }

/// True when [text, text + len) starts with `prefix` (lower case), compared without regard to ASCII case.
bool StartsWithNoCase(const char* text, std::size_t len, const char* prefix, std::size_t prefixLen) {
    if (len < prefixLen) {
        return false;
    }
    for (std::size_t i = 0; i < prefixLen; ++i) {
        if (ToLower(text[i]) != prefix[i]) {
            return false;
        }
    }
    return true;
}

/// A byte that ends a URL inside free text: whitespace, a control byte or NUL, any non-ASCII byte, or one of
/// the brackets and quotes that text formats wrap links in.
bool EndsUrlToken(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u <= 0x20 || u >= 0x7F) {
        return true;
    }
    switch (c) {
    case '<':
    case '>':
    case '"':
    case '\'':
    case '`':
    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
    case '|':
        return true;
    default:
        return false;
    }
}

/// Punctuation that follows a link in a sentence and is not part of it.
bool IsTrailingPunctuation(char c) { return c == '.' || c == ',' || c == ';' || c == ':' || c == '!' || c == '?'; }

/// One host label: 1-63 bytes of letters, digits and '-', with no '-' at either end.
bool ValidHostLabel(const std::string& host, std::size_t begin, std::size_t end) {
    if (end <= begin || end - begin > kMaxLabelBytes || host[begin] == '-' || host[end - 1] == '-') {
        return false;
    }
    for (std::size_t i = begin; i < end; ++i) {
        if (!IsAlnum(host[i]) && host[i] != '-') {
            return false;
        }
    }
    return true;
}

/// Every label of `host` is valid; an empty host, a leading dot, ".." and a trailing dot all fail.
bool ValidHost(const std::string& host) {
    std::size_t begin = 0;
    while (true) {
        const std::size_t dot = host.find('.', begin);
        const std::size_t end = dot == std::string::npos ? host.size() : dot;
        if (!ValidHostLabel(host, begin, end)) {
            return false;
        }
        if (dot == std::string::npos) {
            return true;
        }
        begin = dot + 1;
    }
}

/// 1-5 digits naming a port from 1 to 65535, with no leading zero (one spelling per port).
bool ValidPort(const std::string& port) {
    if (port.empty() || port.size() > 5 || port[0] == '0') {
        return false;
    }
    unsigned long value = 0;
    for (char c : port) {
        if (!IsDigit(c)) {
            return false;
        }
        value = value * 10 + static_cast<unsigned long>(c - '0');
    }
    return value >= 1 && value <= 65535;
}

/// The grammar of ParseHttpsAuthority on the authority alone ("host" or "host:port"). Lower-cases on success.
bool NormalizeAuthority(const std::string& raw, std::string& out) {
    out.clear();
    if (raw.empty() || raw.size() > kMaxAuthorityBytes) {
        return false;
    }
    const std::size_t colon = raw.find(':');
    const std::string host = raw.substr(0, colon);
    if (!ValidHost(host)) {
        return false;
    }
    if (colon != std::string::npos && !ValidPort(raw.substr(colon + 1))) {
        return false;
    }
    out = ToLowerAsciiCopy(raw);
    return true;
}

/// The end of the authority that starts at `begin`: the first '/', '?' or '#', or the end of `url`.
std::size_t AuthorityEnd(const std::string& url, std::size_t begin) {
    const std::size_t end = url.find_first_of("/?#", begin);
    return end == std::string::npos ? url.size() : end;
}

/// True when `needle` occurs in `path` and ends on a segment boundary (the end of `path` or a '/').
bool HasWholeSegments(const std::string& path, const std::string& needle) {
    for (std::size_t at = path.find(needle); at != std::string::npos; at = path.find(needle, at + 1)) {
        const std::size_t end = at + needle.size();
        if (end == path.size() || path[end] == '/') {
            return true;
        }
    }
    return false;
}

/// True when `key` sits where Jira puts an issue key in what follows the authority: right after a "browse" or
/// "issues" path segment, anywhere in a service-desk path, or as the board's "selectedIssue" query parameter.
/// The key reader also accepts other trackers' routes ("/issue/KEY"), which are not Jira links. `key` is upper
/// case; the URL is compared without regard to ASCII case.
bool KeyOnJiraRoute(const std::string& url, std::size_t authorityEnd, const std::string& key) {
    const std::size_t fragment = url.find('#', authorityEnd);
    const std::string rest = ToUpperAsciiCopy(
        url.substr(authorityEnd, fragment == std::string::npos ? std::string::npos : fragment - authorityEnd));
    const std::size_t queryAt = rest.find('?');
    const std::string path = rest.substr(0, queryAt);
    if (HasWholeSegments(path, "/BROWSE/" + key) || HasWholeSegments(path, "/ISSUES/" + key) ||
        HasWholeSegments(path, "/SERVICEDESK")) {
        return true;
    }
    if (queryAt == std::string::npos) {
        return false;
    }
    const std::string query = "&" + rest.substr(queryAt + 1) + "&";
    return query.find("&SELECTEDISSUE=" + key + "&") != std::string::npos;
}

bool KeyWithinBounds(const std::string& key) {
    const std::size_t dash = key.find('-');
    return dash != std::string::npos && dash <= kMaxKeyPrefixBytes && key.size() - dash - 1 <= kMaxKeyDigits;
}

/// Reads one https URL token. False when it is not a Jira link.
bool ReadJiraLink(const std::string& token, JiraLink& out) {
    if (!ParseHttpsAuthority(token, out.Authority)) {
        return false;
    }
    const TrackerParseExplain::IssueReferenceParse ref = TrackerParseExplain::ParseIssueReference(token);
    if (!ref.Ok || !ref.FromUrl || !TrackerParseExplain::LooksLikeProjectIssueKey(ref.Key) ||
        !KeyWithinBounds(ref.Key)) {
        return false;
    }
    out.Key = ToUpperAsciiCopy(ref.Key);
    return KeyOnJiraRoute(token, AuthorityEnd(token, kHttpsLen), out.Key);
}

/// The host of an authority, without its port.
std::string HostOf(const std::string& authority) { return authority.substr(0, authority.find(':')); }

/// The row whose authority equals `authority`, or -1. `outAmbiguous` is set when the configuration cannot name
/// that row by host alone: the authority repeats, or another row has the same host with another port.
int FindSite(const SiteTable& sites, const std::string& authority, bool& outAmbiguous) {
    outAmbiguous = false;
    int found = -1;
    const std::string host = HostOf(authority);
    for (std::size_t i = 0; i < sites.Sites.size(); ++i) {
        const std::string& row = sites.Sites[i].Authority;
        if (row.empty() || HostOf(row) != host) {
            continue;
        }
        if (row != authority || found >= 0) {
            outAmbiguous = true;
        }
        if (row == authority && found < 0) {
            found = static_cast<int>(i);
        }
    }
    return found;
}

bool LinkOnActiveSite(const ParsedLinks& parsed, const SiteTable& sites) {
    if (sites.ActiveIndex < 0 || static_cast<std::size_t>(sites.ActiveIndex) >= sites.Sites.size()) {
        return false;
    }
    const std::string& active = sites.Sites[static_cast<std::size_t>(sites.ActiveIndex)].Authority;
    if (active.empty()) {
        return false;
    }
    for (const JiraLink& link : parsed.Links) {
        if (link.Authority == active) {
            return true;
        }
    }
    return false;
}

/// Bytes BuildKeyInJql produces for `count` keys whose lengths sum to `keyBytes`: `key in (` + `)`, each key in
/// quotes, ", " between keys. Valid keys hold nothing QuoteLiteral escapes.
std::size_t KeyInJqlBytes(std::size_t count, std::size_t keyBytes) {
    return count == 0 ? 0 : 9 + keyBytes + 2 * count + 2 * (count - 1);
}

/// Splits the links between the chosen site (its keys, capped by the query budget) and the others.
void CollectKeysAndOthers(const ParsedLinks& parsed, GesturePlan& plan) {
    std::set<std::string> seenKeys;
    std::set<std::string> seenHosts;
    std::size_t keyBytes = 0;
    for (const JiraLink& link : parsed.Links) {
        if (link.Authority != plan.Authority) {
            ++plan.OtherSiteLinks;
            if (seenHosts.insert(link.Authority).second && plan.OtherSiteHosts.size() < kMaxReportedHosts) {
                plan.OtherSiteHosts.push_back(link.Authority);
            }
            continue;
        }
        if (!seenKeys.insert(link.Key).second) {
            continue;
        }
        if (KeyInJqlBytes(plan.Keys.size() + 1, keyBytes + link.Key.size()) > kMaxJqlBytes) {
            ++plan.KeysOverCap;
            continue;
        }
        keyBytes += link.Key.size();
        plan.Keys.push_back(link.Key);
    }
}

void DecideKnownSite(const SiteTable& sites, bool ambiguous, GesturePlan& plan) {
    if (plan.SiteIndex == sites.ActiveIndex) {
        plan.Action = SiteAction::OpenOnActive;
        return;
    }
    const KnownSiteResult verdict = KnownSiteVerdict(sites, plan.SiteIndex, ambiguous);
    plan.Action = verdict.Action;
    plan.Reason = verdict.Reason;
}

void DecideUnknownSite(const SiteTable& sites, bool ambiguous, GesturePlan& plan) {
    plan.Action = SiteAction::PreferencesOnly;
    if (ambiguous) {
        plan.Reason = PreferencesReason::AmbiguousSite;
    } else if (sites.Sites.empty() || !sites.FirstSiteHasCredentials) {
        plan.Reason = PreferencesReason::NoFirstSite;
    } else if (!IsAtlassianCloudAuthority(plan.Authority)) {
        plan.Reason = PreferencesReason::NotCloud;
    } else if (!IsAtlassianCloudAuthority(sites.Sites.front().Authority)) {
        plan.Reason = PreferencesReason::FirstSiteNotCloud;
    } else {
        plan.Action = SiteAction::OfferAddSite;
    }
}

/// A byte that may stand between bare keys, or wrap one, without being text of its own: white space and control
/// bytes, a comma or semicolon, the brackets and quotes text puts around a key, and sentence punctuation.
bool IsKeyListSeparator(char c) {
    if (static_cast<unsigned char>(c) <= 0x20) {
        return true;
    }
    switch (c) {
    case ',':
    case ';':
    case ':':
    case '.':
    case '!':
    case '?':
    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
    case '<':
    case '>':
    case '"':
    case '\'':
        return true;
    default:
        return false;
    }
}

/// The byte before a bare key: the start of the text, white space or a control byte, or an opening wrapper.
bool BareKeyBoundaryBefore(const char* text, std::size_t at) {
    if (at == 0 || static_cast<unsigned char>(text[at - 1]) <= 0x20) {
        return true;
    }
    switch (text[at - 1]) {
    case '(':
    case '[':
    case '{':
    case '<':
    case '"':
    case '\'':
    case ',':
    case ';':
    case ':':
        return true;
    default:
        return false;
    }
}

/// The byte after a bare key: the end, white space or a control byte, a closing wrapper or a separator, or a '.'
/// that ends the text or a sentence ("BLOOP-109." but not "BLOOP-109.txt" or "BLOOP-109.5").
bool BareKeyBoundaryAfter(const char* text, std::size_t len, std::size_t at) {
    if (at >= len || static_cast<unsigned char>(text[at]) <= 0x20) {
        return true;
    }
    switch (text[at]) {
    case ')':
    case ']':
    case '}':
    case '>':
    case '"':
    case '\'':
    case ',':
    case ';':
    case ':':
    case '!':
    case '?':
        return true;
    case '.':
        return at + 1 >= len || static_cast<unsigned char>(text[at + 1]) <= 0x20;
    default:
        return false;
    }
}

/// Reads a bare key that starts at text[at] (spec B6.1). False when none starts there. True when one does, with
/// `end` after it: it is added to `out.BareKeys`, unless it reaches the cut of a truncated text (its end is unknown,
/// so it is dropped as a URL is) or the cap is hit (`BareKeyCapHit`). Looks ahead at most kMaxKeyPrefixBytes +
/// kMaxKeyDigits + 3 bytes, and only from a byte that follows a boundary, so a whole text costs linear time.
bool ReadBareKeyAt(const char* text, std::size_t len, std::size_t at, ParsedLinks& out, std::size_t& end) {
    if (!IsUpper(text[at]) || !BareKeyBoundaryBefore(text, at)) {
        return false;
    }
    std::size_t dash = at;
    const std::size_t prefixLimit = std::min(len, at + kMaxKeyPrefixBytes + 1);
    while (dash < prefixLimit && (IsUpper(text[dash]) || IsDigit(text[dash]) || text[dash] == '_')) {
        ++dash;
    }
    if (dash >= len || text[dash] != '-' || dash - at > kMaxKeyPrefixBytes) {
        return false;
    }
    std::size_t digitsEnd = dash + 1;
    const std::size_t digitLimit = std::min(len, digitsEnd + kMaxKeyDigits + 1);
    while (digitsEnd < digitLimit && IsDigit(text[digitsEnd])) {
        ++digitsEnd;
    }
    if (digitsEnd == dash + 1 || digitsEnd - dash - 1 > kMaxKeyDigits || !BareKeyBoundaryAfter(text, len, digitsEnd)) {
        return false;
    }
    std::string key(text + at, digitsEnd - at);
    if (!TrackerParseExplain::LooksLikeProjectIssueKey(key)) {
        return false;
    }
    end = digitsEnd;
    // Its end is unknown when it touches the cut, or when only a '.' follows it ("BLOOP-109." may have been
    // "BLOOP-109.txt"); TextTruncated reports the loss.
    if (out.TextTruncated && (digitsEnd == len || (text[digitsEnd] == '.' && digitsEnd + 1 == len))) {
        return true;
    }
    if (out.BareKeys.size() >= kMaxBareKeys) {
        out.BareKeyCapHit = true;
        return true;
    }
    out.BareKeys.push_back(std::move(key));
    return true;
}

/// Reads the URL token that starts at text[at] (`https` says which scheme) and moves `at` past it. `keyFreeUntil`
/// becomes the end of the white-space-delimited word the URL sits in: what follows the URL inside that word (a
/// bracket, a quote, a non-ASCII byte and more of the address) is still the URL's, so no bare key is read from it.
/// False when the URL cap was hit, which ends the scan.
bool ReadUrlToken(const char* text, std::size_t len, bool https, std::size_t& at, std::size_t& urls, ParsedLinks& out,
                  std::size_t& keyFreeUntil) {
    std::size_t end = at + (https ? kHttpsLen : kHttpLen);
    while (end < len && !EndsUrlToken(text[end])) {
        ++end;
    }
    const bool reachesCut = end == len && out.TextTruncated;
    std::size_t tokenEnd = end;
    while (tokenEnd > at && IsTrailingPunctuation(text[tokenEnd - 1])) {
        --tokenEnd;
    }
    if (++urls > kMaxUrls) {
        out.UrlCapHit = true;
        return false;
    }
    JiraLink link;
    if (reachesCut) {
        // Its end is unknown, so it is neither opened nor called "not a Jira link"; TextTruncated reports it.
    } else if (https && tokenEnd - at <= kMaxUrlTokenBytes &&
               ReadJiraLink(std::string(text + at, tokenEnd - at), link)) {
        out.Links.push_back(std::move(link));
    } else {
        ++out.NotJira;
    }
    at = end;
    // The word's end is found once: a later URL in the same word starts from where the last scan stopped.
    keyFreeUntil = std::max(end, keyFreeUntil);
    while (keyFreeUntil < len && static_cast<unsigned char>(text[keyFreeUntil]) > 0x20) {
        ++keyFreeUntil;
    }
    return true;
}

/// Whether the site `authority` is known to have `project` (`known` holds one entry per authority).
bool SiteKnowsProject(const std::vector<SiteProjects>& known, const std::string& authority,
                      const std::string& project) {
    for (const SiteProjects& entry : known) {
        if (entry.Authority == authority) {
            return std::find(entry.Projects.begin(), entry.Projects.end(), project) != entry.Projects.end();
        }
    }
    return false;
}

/// "PROJ-12" split for sorting: by project, then by number (shorter digit runs first, then by digits).
bool KeyLess(const std::string& a, const std::string& b) {
    const std::size_t da = a.find('-');
    const std::size_t db = b.find('-');
    const int project = a.compare(0, da, b, 0, db);
    if (project != 0) {
        return project < 0;
    }
    if (a.size() - da != b.size() - db) {
        return a.size() - da < b.size() - db;
    }
    return a < b;
}

} // namespace

bool ParseHttpsAuthority(const std::string& url, std::string& outAuthority) {
    outAuthority.clear();
    if (!StartsWithNoCase(url.data(), url.size(), kHttps, kHttpsLen)) {
        return false;
    }
    const std::size_t end = AuthorityEnd(url, kHttpsLen);
    return NormalizeAuthority(url.substr(kHttpsLen, end - kHttpsLen), outAuthority);
}

bool IsAtlassianCloudAuthority(const std::string& authority) {
    if (authority.size() <= kCloudSuffixLen || authority.size() > kMaxLabelBytes + kCloudSuffixLen ||
        authority.compare(authority.size() - kCloudSuffixLen, kCloudSuffixLen, kCloudSuffix) != 0) {
        return false;
    }
    const std::size_t labelLen = authority.size() - kCloudSuffixLen;
    if (authority[0] == '-' || authority[labelLen - 1] == '-' || authority.compare(0, 4, "xn--") == 0) {
        return false;
    }
    for (std::size_t i = 0; i < labelLen; ++i) {
        if (!IsLower(authority[i]) && !IsDigit(authority[i]) && authority[i] != '-') {
            return false;
        }
    }
    return true;
}

std::string ConfiguredSiteAuthority(const std::string& configuredDomain) {
    std::string s = TrimCopyAsciiWhitespace(configuredDomain);
    if (StartsWithNoCase(s.data(), s.size(), kHttps, kHttpsLen)) {
        s.erase(0, kHttpsLen);
    } else if (StartsWithNoCase(s.data(), s.size(), kHttp, kHttpLen)) {
        s.erase(0, kHttpLen);
    }
    s.resize(AuthorityEnd(s, 0));
    const std::size_t colon = s.find(':');
    std::string host = s.substr(0, colon);
    while (!host.empty() && host.back() == '.') {
        host.pop_back();
    }
    std::string authority;
    if (!NormalizeAuthority(colon == std::string::npos ? host : host + s.substr(colon), authority)) {
        return std::string();
    }
    return authority;
}

ParsedLinks ParseLinkText(const char* text, std::size_t len, bool truncatedAtSource) {
    ParsedLinks out;
    if (text == nullptr) {
        len = 0;
    }
    out.TextTruncated = truncatedAtSource || len > kMaxTextBytes;
    len = std::min(len, kMaxTextBytes);
    std::size_t urls = 0;
    std::size_t i = 0;
    std::size_t keyFreeUntil = 0; // bytes before this belong to a URL's word: no bare key is read from them
    bool otherContent = false;    // a URL or any byte that is not a bare key or one of its separators
    while (i < len) {
        const bool atWordStart = i == 0 || !IsAlnum(text[i - 1]);
        const bool https = atWordStart && StartsWithNoCase(text + i, len - i, kHttps, kHttpsLen);
        if (https || (atWordStart && StartsWithNoCase(text + i, len - i, kHttp, kHttpLen))) {
            otherContent = true;
            if (!ReadUrlToken(text, len, https, i, urls, out, keyFreeUntil)) {
                break;
            }
            continue;
        }
        std::size_t keyEnd = i;
        if (i >= keyFreeUntil && ReadBareKeyAt(text, len, i, out, keyEnd)) {
            i = keyEnd;
            continue;
        }
        otherContent = otherContent || !IsKeyListSeparator(text[i]);
        ++i;
    }
    out.BareKeysOnly = !otherContent && !out.BareKeys.empty() && out.Links.empty() && out.NotJira == 0;
    return out;
}

std::string ProjectOfKey(const std::string& key) {
    const std::size_t dash = key.find('-');
    return dash == std::string::npos ? std::string() : key.substr(0, dash);
}

std::string ChooseSiteAuthority(const ParsedLinks& parsed, const SiteTable& sites) {
    if (parsed.Links.empty()) {
        return std::string();
    }
    if (LinkOnActiveSite(parsed, sites)) {
        return sites.Sites[static_cast<std::size_t>(sites.ActiveIndex)].Authority;
    }
    return parsed.Links.front().Authority;
}

KnownSiteResult KnownSiteVerdict(const SiteTable& sites, int siteIndex, bool ambiguous) {
    KnownSiteResult out;
    if (siteIndex < 0 || static_cast<std::size_t>(siteIndex) >= sites.Sites.size()) {
        out.Reason = PreferencesReason::AmbiguousSite;
        return out;
    }
    const SiteRow& row = sites.Sites[static_cast<std::size_t>(siteIndex)];
    if (ambiguous) {
        out.Reason = PreferencesReason::AmbiguousSite;
    } else if (row.HasOwnCredentials) {
        out.Action = SiteAction::SwitchToKnown;
    } else if (!IsAtlassianCloudAuthority(row.Authority)) {
        out.Reason = PreferencesReason::KnownWouldInherit;
    } else if (!IsAtlassianCloudAuthority(sites.Sites.front().Authority)) {
        out.Reason = PreferencesReason::FirstSiteNotCloud;
    } else {
        out.Action = SiteAction::SwitchToKnown;
    }
    return out;
}

namespace {

/// True when a link could open `row` of `sites`: it is the active row, or a link would switch to it.
bool RowUsableFromKey(const SiteTable& sites, std::size_t row) {
    if (static_cast<int>(row) == sites.ActiveIndex) {
        return true;
    }
    bool ambiguous = false;
    const int found = FindSite(sites, sites.Sites[row].Authority, ambiguous);
    return found == static_cast<int>(row) &&
           KnownSiteVerdict(sites, found, ambiguous).Action == SiteAction::SwitchToKnown;
}

/// The authority a bare key of `project` goes to when the text holds no link (spec B6.4), or empty.
std::string SiteForBareKey(const SiteTable& sites, const std::vector<SiteProjects>& known, const std::string& project) {
    std::string fallback;
    for (std::size_t pass = 0; pass < 2; ++pass) {
        // pass 0: the active row; pass 1: every row in table order, preferring one a link could open.
        for (std::size_t i = 0; i < sites.Sites.size(); ++i) {
            const std::string& authority = sites.Sites[i].Authority;
            const bool candidate = pass == 0 ? static_cast<int>(i) == sites.ActiveIndex : true;
            if (!candidate || authority.empty() || !SiteKnowsProject(known, authority, project)) {
                continue;
            }
            if (pass == 0 || RowUsableFromKey(sites, i)) {
                return authority;
            }
            if (fallback.empty()) {
                fallback = authority;
            }
        }
    }
    return fallback;
}

} // namespace

BareKeyResolution ResolveBareKeys(ParsedLinks& parsed, const SiteTable& sites, const std::vector<SiteProjects>& known) {
    BareKeyResolution result;
    const std::vector<std::string> keys = std::move(parsed.BareKeys);
    parsed.BareKeys.clear();
    const std::string chosen = ChooseSiteAuthority(parsed, sites); // empty when the text holds no link
    for (const std::string& key : keys) {
        const std::string project = ProjectOfKey(key);
        std::string authority;
        if (!chosen.empty()) {
            authority = SiteKnowsProject(known, chosen, project) ? chosen : std::string();
        } else {
            authority = SiteForBareKey(sites, known, project);
        }
        if (authority.empty()) {
            ++result.NotOpened;
            if (result.FirstUnknownProject.empty()) {
                result.FirstUnknownProject = project;
            }
            continue;
        }
        JiraLink link;
        link.Authority = authority;
        link.Key = key;
        link.FromBareKey = true;
        parsed.Links.push_back(std::move(link));
    }
    return result;
}

namespace {

/// `parsed` without the bare-key rows whose site is no longer a configured row (the configuration changed since
/// ResolveBareKeys placed them), so no key can lead to an Add site offer. `dropped` counts them.
ParsedLinks WithoutOrphanedBareKeys(const ParsedLinks& parsed, const SiteTable& sites, std::size_t& dropped) {
    ParsedLinks kept = parsed;
    kept.Links.clear();
    for (const JiraLink& link : parsed.Links) {
        bool ambiguous = false;
        if (link.FromBareKey && FindSite(sites, link.Authority, ambiguous) < 0) {
            ++dropped;
        } else {
            kept.Links.push_back(link);
        }
    }
    return kept;
}

} // namespace

GesturePlan PlanGesture(const ParsedLinks& original, const SiteTable& sites) {
    GesturePlan plan;
    const ParsedLinks parsed = WithoutOrphanedBareKeys(original, sites, plan.BareKeysDropped);
    plan.NotJira = parsed.NotJira;
    plan.TextTruncated = parsed.TextTruncated;
    plan.UrlCapHit = parsed.UrlCapHit;
    if (parsed.Links.empty()) {
        return plan;
    }
    const bool onActive = LinkOnActiveSite(parsed, sites);
    plan.Authority = ChooseSiteAuthority(parsed, sites);
    CollectKeysAndOthers(parsed, plan);
    plan.Jql = BuildKeyInJql(plan.Keys);
    bool ambiguous = false;
    plan.SiteIndex = FindSite(sites, plan.Authority, ambiguous);
    if (onActive) {
        plan.SiteIndex = sites.ActiveIndex; // the active row itself, even when its authority repeats in the table
    }
    if (plan.SiteIndex >= 0) {
        DecideKnownSite(sites, ambiguous, plan);
    } else {
        DecideUnknownSite(sites, ambiguous, plan);
    }
    return plan;
}

std::string BuildKeyInJql(const std::vector<std::string>& keys) {
    if (keys.empty()) {
        return std::string();
    }
    std::vector<std::string> sorted = keys;
    std::sort(sorted.begin(), sorted.end(), KeyLess);
    std::string jql = "key in (";
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        if (i != 0) {
            jql += ", ";
        }
        jql += '"';
        jql += tracker_jql::QuoteLiteral(sorted[i]);
        jql += '"';
    }
    jql += ')';
    return jql;
}

std::string BuildViewName(const std::vector<std::string>& keysFirstSeen, const std::string& prefix) {
    std::string name = prefix;
    if (keysFirstSeen.empty()) {
        return name;
    }
    name += keysFirstSeen[0];
    if (keysFirstSeen.size() >= 2) {
        name += ", ";
        name += keysFirstSeen[1];
    }
    if (keysFirstSeen.size() > 2) {
        name += " +";
        name += std::to_string(keysFirstSeen.size() - 2);
    }
    return name;
}

} // namespace jira_links
} // namespace smatchet
