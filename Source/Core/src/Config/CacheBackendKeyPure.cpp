#include "CacheBackendKeyPure.h"

#include "JiraBackendInstancesPure.h"
#include "Sha256.h"
#include "StringUtil.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace smatchet {
namespace cache_keys {
namespace {

// 48 bits of the account digest: enough to tell a user's accounts apart, short enough to read in a log.
constexpr std::size_t kAccountHashHexChars = 12;
// The hosts each client talks to when its base URL is left empty (or given as the web-app alias).
constexpr const char* kPlaneCloudApiHost = "api.plane.so";
constexpr const char* kPlaneCloudAppHost = "app.plane.so";
constexpr const char* kGitHubDefaultApiHost = "api.github.com";
constexpr const char* kLinearDefaultApiHost = "api.linear.app";
// Separates the kind from the site in a label; UTF-8 middle dot.
constexpr const char* kLabelSeparator = " \xC2\xB7 ";

std::string LowerTrimmed(const std::string& s) { return ToLowerAsciiCopy(TrimCopyAsciiWhitespace(s)); }

// The host[:port] of a link or base URL, or "" when it is not a plain one: a user part, an escape or a space could make
// it read as another host than the one a request goes to.
std::string PlainAuthority(const std::string& link) {
    std::string::size_type begin = link.find("://");
    begin = begin == std::string::npos || begin > link.find_first_of("/?#") ? 0 : begin + 3;
    const std::string authority = link.substr(begin, link.find_first_of("/\\?#", begin) - begin);
    const bool plain = std::none_of(authority.begin(), authority.end(),
                                    [](unsigned char c) { return c <= ' ' || c == '@' || c == '%' || c == 0x7f; });
    return plain ? authority : std::string();
}

// The GitHub address in the settings could be read as another host than the one a request goes to, such as
// "https://known-host:x@other-host". Preferences flag such an address but still save it.
bool GitHubAddressIsUnclear(const TrackerConfig& cfg) {
    const std::string url = TrimCopyAsciiWhitespace(cfg.GitHubBaseUrl); // empty: github.com
    return !url.empty() && (url.find('\\') != std::string::npos || PlainAuthority(url).empty());
}

std::string HostOr(const std::string& url, const char* fallback) {
    const std::string host = jira_backends::NormalizeJiraHost(url);
    return host.empty() ? std::string(fallback) : host;
}

std::string JiraKey(const std::string& domain, const std::string& email) {
    const std::string host = jira_backends::NormalizeJiraHost(domain);
    if (host.empty()) {
        return "Jira";
    }
    std::string key = "Jira@" + host;
    const std::string account = LowerTrimmed(email);
    if (!account.empty()) {
        key += '#';
        key += hashing::Sha256Hex(account).substr(0, kAccountHashHexChars);
    }
    return key;
}

std::string PlaneKey(const TrackerConfig& cfg) {
    std::string host = jira_backends::NormalizeJiraHost(cfg.PlaneUrl);
    if (host == kPlaneCloudAppHost) {
        host = kPlaneCloudApiHost; // PlaneClient sends app.plane.so traffic to the API host
    }
    const std::string workspace = LowerTrimmed(cfg.PlaneWorkspaceSlug);
    if (host.empty() || workspace.empty()) {
        return "Plane";
    }
    return "Plane@" + host + "/" + workspace;
}

std::string GitHubKey(const TrackerConfig& cfg) {
    const std::string owner = LowerTrimmed(cfg.GitHubOwner);
    const std::string repo = LowerTrimmed(cfg.GitHubRepo);
    if (owner.empty() || repo.empty()) {
        return "GitHub";
    }
    return "GitHub@" + HostOr(cfg.GitHubBaseUrl, kGitHubDefaultApiHost) + "/" + owner + "/" + repo;
}

// "Linear@<host>/<team>"; "Linear@<host>" without a team.
std::string LinearTeamSite(const TrackerConfig& cfg) {
    // The team UUID is stable across renames; the team key is the fallback when no id is configured.
    std::string team = LowerTrimmed(cfg.LinearTeamId);
    if (team.empty()) {
        team = LowerTrimmed(cfg.LinearTeamKey);
    }
    const std::string host = "Linear@" + LinearApiHost(cfg);
    return team.empty() ? host : host + "/" + team;
}

// The entry of the API key `cfg` holds. Without an API key (cleared, or it could not be read) the account used last,
// so that its rows stay in view. Null when that says nothing.
const linear_account::LinearAccount* CurrentLinearAccount(const TrackerConfig& cfg) {
    const std::string host = LinearApiHost(cfg);
    const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    return keyHash.empty() ? linear_account::LastIdentified(cfg.LinearAccounts, host)
                           : linear_account::Find(cfg.LinearAccounts, keyHash, host);
}

// What follows the '#' in the key of a known account. The dot tells the two hashes apart.
std::string AccountPart(const linear_account::LinearAccount& account) {
    return account.WorkspaceHash + "." + account.UserHash;
}

std::string LinearKey(const TrackerConfig& cfg) {
    const linear_account::LinearAccount* const account = CurrentLinearAccount(cfg);
    if (account != nullptr && account->IsIdentified()) {
        return LinearTeamSite(cfg) + "#" + AccountPart(*account);
    }
    const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    return account != nullptr || keyHash.empty() ? UnprovenLinearCacheKey(cfg)
                                                 : UnidentifiedLinearCacheKey(cfg, keyHash);
}

// The account a Jira site is used with: for the active site the live (resolved) email, else the instance's own, else
// the first instance's, which an extra site inherits when it has none.
std::string JiraAccountEmail(const TrackerConfig& cfg, const std::string& domain) {
    const JiraBackendInstance* inst = jira_backends::FindByHost(cfg, domain);
    // The live email belongs to the active site only: another configured site may have another account.
    const bool liveSite = inst == nullptr || jira_backends::NormalizeJiraHost(domain) ==
                                                 jira_backends::NormalizeJiraHost(LiveJiraDomain(cfg));
    if (liveSite && !TrimCopyAsciiWhitespace(cfg.Email).empty()) {
        return cfg.Email;
    }
    if (inst != nullptr && !inst->Email.empty()) {
        return inst->Email;
    }
    return cfg.JiraBackends.empty() ? std::string() : cfg.JiraBackends[0].Email;
}

} // namespace

std::string LinearApiHost(const TrackerConfig& cfg) { return HostOr(cfg.LinearBaseUrl, kLinearDefaultApiHost); }

std::string UnprovenLinearCacheKey(const TrackerConfig& cfg) {
    const bool hasTeam =
        !TrimCopyAsciiWhitespace(cfg.LinearTeamId).empty() || !TrimCopyAsciiWhitespace(cfg.LinearTeamKey).empty();
    return hasTeam ? LinearTeamSite(cfg) : std::string("Linear");
}

std::string CacheKeyForUnstampedRows(const TrackerConfig& cfg, const std::string& resolvedKey) {
    return CacheBackendKeyKind(resolvedKey) == "Linear" ? UnprovenLinearCacheKey(cfg) : resolvedKey;
}

std::string UnidentifiedLinearCacheKey(const TrackerConfig& cfg, const std::string& keyHash) {
    return LinearTeamSite(cfg) + "#k" + keyHash;
}

std::string LinearIssueUrlPrefix(const TrackerConfig& cfg) {
    const linear_account::LinearAccount* const account = CurrentLinearAccount(cfg);
    return account != nullptr && account->IsIdentified() ? linear_account::IssueUrlPrefix(*account) : std::string();
}

bool IsSameLinearTeam(const TrackerConfig& cfg, const std::string& key) {
    return key == UnprovenLinearCacheKey(cfg) || key.substr(0, key.find('#')) == LinearTeamSite(cfg);
}

bool IsSameLinearSiteIdentified(const TrackerConfig& cfg, const std::string& oldKey, const std::string& newKey) {
    const linear_account::LinearAccount* const now = CurrentLinearAccount(cfg);
    if (now == nullptr || !now->IsIdentified() || newKey != LinearTeamSite(cfg) + "#" + AccountPart(*now)) {
        return false;
    }
    const std::string host = LinearApiHost(cfg);
    if (oldKey == UnprovenLinearCacheKey(cfg)) {
        // The key names no API key. That nobody else is known proves nothing by itself: the older version's own key may
        // have been unreadable or gone.
        bool isTheirs = false;
        for (const linear_account::LinearAccount& account : cfg.LinearAccounts) {
            if (account.Host != host) {
                continue;
            }
            if (!linear_account::IsSameUser(*now, account)) {
                return false;
            }
            isTheirs = isTheirs || account.ReadOlderRows;
        }
        return isTheirs;
    }
    return std::any_of(cfg.LinearAccounts.begin(), cfg.LinearAccounts.end(),
                       [&](const linear_account::LinearAccount& account) {
                           return linear_account::IsSameUser(*now, account) &&
                                  oldKey == UnidentifiedLinearCacheKey(cfg, account.KeyHash);
                       });
}

ShownLinearRows LinearRowsToShow(const TrackerConfig& cfg) {
    ShownLinearRows shown;
    const std::string key = ResolvePaneCacheKey(cfg, "Linear");
    const std::string::size_type owner = key.find('#');
    if (owner == std::string::npos) {
        shown.OlderVersions = true;
        const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
        if (!keyHash.empty()) {
            shown.Owners.push_back("k" + keyHash);
        }
        return shown;
    }
    shown.Owners.push_back(key.substr(owner + 1));
    shown.OlderVersions = IsSameLinearSiteIdentified(cfg, UnprovenLinearCacheKey(cfg), key);
    shown.OlderUrlPrefix = LinearIssueUrlPrefix(cfg);
    shown.UserIsKnown = true;
    const linear_account::LinearAccount* const now = CurrentLinearAccount(cfg);
    for (const linear_account::LinearAccount& account : cfg.LinearAccounts) {
        if (now != nullptr && linear_account::IsSameUser(*now, account)) {
            shown.Owners.push_back("k" + account.KeyHash); // rows from before this key's account was known
        }
    }
    return shown;
}

bool ShowsRowsOf(const ShownLinearRows& shown, const std::string& key) {
    if (CacheBackendKeyKind(key) != "Linear") {
        return true;
    }
    const std::string::size_type owner = key.find('#');
    return owner == std::string::npos
               ? shown.OlderVersions
               : std::find(shown.Owners.begin(), shown.Owners.end(), key.substr(owner + 1)) != shown.Owners.end();
}

bool ListsRowOf(const ShownLinearRows& shown, const std::string& key, const std::string& browseUrl) {
    if (!ShowsRowsOf(shown, key)) {
        return false;
    }
    if (!shown.UserIsKnown || CacheBackendKeyKind(key) != "Linear" || key.find('#') != std::string::npos) {
        return true;
    }
    return !shown.OlderUrlPrefix.empty() &&
           browseUrl.compare(0, shown.OlderUrlPrefix.size(), shown.OlderUrlPrefix) == 0;
}

bool IsAnotherLinearUser(const ShownLinearRows& before, const ShownLinearRows& now) {
    return !before.Owners.empty() && std::find_first_of(before.Owners.begin(), before.Owners.end(), now.Owners.begin(),
                                                        now.Owners.end()) == before.Owners.end();
}

std::string LiveJiraDomain(const TrackerConfig& cfg) {
    if (!cfg.Domain.empty()) {
        return cfg.Domain;
    }
    if (!cfg.ActiveJiraDomain.empty()) {
        return cfg.ActiveJiraDomain;
    }
    return cfg.JiraBackends.empty() ? std::string() : cfg.JiraBackends[0].Domain;
}

std::string TrackerCacheBackendKey(const TrackerConfig& cfg) {
    const std::string kind = ConfigManager::NormalizeViewsBackendKey(cfg.TrackerType);
    if (kind == "Plane") {
        return PlaneKey(cfg);
    }
    if (kind == "GitHub") {
        return GitHubKey(cfg);
    }
    if (kind == "Linear") {
        return LinearKey(cfg);
    }
    if (kind != "Jira") {
        return kind;
    }
    return ActiveJiraSiteCacheKey(cfg);
}

std::string JiraSiteCacheKey(const TrackerConfig& cfg, const std::string& domain) {
    return JiraKey(domain, JiraAccountEmail(cfg, domain));
}

std::vector<std::pair<std::string, std::string>> LegacyCacheKeyRekeys(const TrackerConfig& cfg) {
    std::vector<std::pair<std::string, std::string>> out;
    const auto add = [&out](const std::string& from, const std::string& to) {
        if (to != from) {
            out.emplace_back(from, to);
        }
    };
    // Legacy "Jira" was the first site; "Jira:<host>" an extra one, keyed by its normalized host.
    const bool hydrated = !cfg.JiraBackends.empty();
    const std::string firstDomain = hydrated ? cfg.JiraBackends[0].Domain : cfg.Domain;
    const std::string firstEmail = hydrated ? cfg.JiraBackends[0].Email : cfg.Email;
    add("Jira", JiraKey(firstDomain, firstEmail));
    for (std::size_t i = 1; i < cfg.JiraBackends.size(); ++i) {
        const JiraBackendInstance& extra = cfg.JiraBackends[i];
        const std::string host = jira_backends::NormalizeJiraHost(extra.Domain);
        if (!host.empty()) {
            add("Jira:" + host, JiraKey(extra.Domain, extra.Email.empty() ? firstEmail : extra.Email));
        }
    }
    add("Plane", PlaneKey(cfg));
    add("GitHub", GitHubKey(cfg));
    add("Linear", UnprovenLinearCacheKey(cfg)); // the legacy rows name no workspace either
    return out;
}

std::string ResolvePaneCacheKey(const TrackerConfig& cfg, const std::string& paneKey) {
    if (paneKey.empty() || paneKey.find_first_of("@:") != std::string::npos) {
        return paneKey;
    }
    TrackerConfig paneCfg = cfg;
    paneCfg.TrackerType = paneKey;
    return TrackerCacheBackendKey(paneCfg);
}

bool ConfigNamesCacheKeySite(const TrackerConfig& cfg, const std::string& key) {
    const std::string kind = CacheBackendKeyKind(key);
    if (key == "Linear") {
        const linear_account::LinearAccount* const account = CurrentLinearAccount(cfg);
        return account == nullptr || !account->IsIdentified();
    }
    return key == kind || ResolvePaneCacheKey(cfg, kind) == key;
}

bool ReadAnswersForCacheKey(const TrackerConfig& cfg, const std::string& key) {
    return CacheBackendKeyKind(key) == "Jira" || ConfigNamesCacheKeySite(cfg, key);
}

namespace {

constexpr char kProjectFieldPrefix[] = "pv2."; // GitHubProjectsV2Pure.h: a field of the owner's project
const char* const kNoAccount = "none";         // the mark of a write made while no API key was set
const char* const kKnownAccountMark = "a1:";   // then "<workspace>:<user>"

struct MarkedAccount {
    std::string Workspace;
    std::string User;
    bool IsKnown() const { return !Workspace.empty() && !User.empty(); }
};

// Whose write `mark` names. A mark of an API key is looked up in the accounts that are known by now.
MarkedAccount AccountOfMark(const TrackerConfig& cfg, const std::string& mark) {
    MarkedAccount out;
    const std::string prefix = kKnownAccountMark;
    if (mark.compare(0, prefix.size(), prefix) == 0) {
        const std::string::size_type sep = mark.find(':', prefix.size());
        if (sep != std::string::npos) {
            out.Workspace = mark.substr(prefix.size(), sep - prefix.size());
            out.User = mark.substr(sep + 1);
        }
        return out;
    }
    const linear_account::LinearAccount* const account =
        mark.empty() ? nullptr : linear_account::Find(cfg.LinearAccounts, mark, LinearApiHost(cfg));
    if (account != nullptr) {
        out.Workspace = account->WorkspaceHash;
        out.User = account->UserHash;
    }
    return out;
}

// Whose rows are under a Linear cache key; nobody's while it names none or an API key nobody was asked about.
MarkedAccount AccountOfKey(const TrackerConfig& cfg, const std::string& key) {
    MarkedAccount out;
    const std::string::size_type hash = key.find('#');
    if (hash == std::string::npos) {
        return out;
    }
    const std::string part = key.substr(hash + 1);
    if (part.compare(0, 1, "k") == 0) { // hashes are hexadecimal, so none starts with a 'k'
        return AccountOfMark(cfg, part.substr(1));
    }
    const std::string::size_type dot = part.find('.');
    out.Workspace = part.substr(0, dot);
    out.User = dot == std::string::npos ? std::string() : part.substr(dot + 1);
    return out;
}

// Whether `cfg` names the site and team of a Linear cache key, whoever its account is.
bool NamesLinearSite(const TrackerConfig& cfg, const std::string& key) {
    return key == "Linear" || IsSameLinearTeam(cfg, key);
}

QueuedHold ClassifyLinearWrite(const TrackerConfig& cfg, const std::string& key, const std::string& mark) {
    if (!NamesLinearSite(cfg, key)) {
        return QueuedHold::OtherSite;
    }
    const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    if (keyHash.empty()) {
        return QueuedHold::NoApiKey;
    }
    // Once more is known about the API key, the pane's client refuses the settings until the next sync has moved the
    // pane and its rows to the account. A send before that would only cost an attempt.
    const bool clientSends = ConfigNamesCacheKeySite(cfg, key);
    if (clientSends && mark == keyHash && key == UnidentifiedLinearCacheKey(cfg, keyHash)) {
        return QueuedHold::None; // only this API key read and wrote under that cache key
    }
    const linear_account::LinearAccount* const now = CurrentLinearAccount(cfg);
    if (now == nullptr || !now->IsIdentified()) {
        return QueuedHold::NotIdentifiedYet;
    }
    const MarkedAccount reader = AccountOfKey(cfg, key);
    const std::string& workspace = reader.Workspace;
    if (!workspace.empty() && workspace != now->WorkspaceHash) {
        return QueuedHold::OtherWorkspace;
    }
    const MarkedAccount writer = AccountOfMark(cfg, mark);
    if (!writer.IsKnown() || (!workspace.empty() && writer.Workspace != workspace)) {
        return QueuedHold::UnknownAccount;
    }
    if (writer.Workspace != now->WorkspaceHash) {
        return QueuedHold::OtherWorkspace;
    }
    if (writer.User != now->UserHash) {
        return QueuedHold::OtherUser;
    }
    if (workspace.empty()) {
        return QueuedHold::UnknownAccount; // written by this account, but perhaps on a row of another workspace
    }
    if (reader.User != now->UserHash) {
        // Written on another user's row before the pane followed the new API key. No sync moves it, so the user is
        // asked.
        return QueuedHold::UnknownAccount;
    }
    return clientSends ? QueuedHold::None : QueuedHold::NotIdentifiedYet;
}

// True when a GitHub write queued under `key` goes where it was written for: see QueuedWriteHoldReason.
bool GitHubSendsToSite(const TrackerConfig& cfg, const std::string& key, const std::string& fieldId) {
    std::string site = "GitHub@" + HostOr(cfg.GitHubBaseUrl, kGitHubDefaultApiHost) + "/";
    if (fieldId.compare(0, sizeof(kProjectFieldPrefix) - 1, kProjectFieldPrefix) == 0) {
        site += LowerTrimmed(cfg.GitHubOwner) + "/";
    }
    return key.compare(0, site.size(), site) == 0;
}

} // namespace

std::string QueuedAccountMark(const TrackerConfig& cfg, const std::string& key) {
    if (CacheBackendKeyKind(key) != "Linear") {
        return std::string();
    }
    const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    if (keyHash.empty()) {
        return kNoAccount;
    }
    const linear_account::LinearAccount* const account = CurrentLinearAccount(cfg);
    return account != nullptr && account->IsIdentified()
               ? kKnownAccountMark + account->WorkspaceHash + ":" + account->UserHash
               : keyHash;
}

QueuedHold ClassifyQueuedWrite(const TrackerConfig& cfg, const std::string& key, const std::string& storedMark,
                               const std::string& fieldId) {
    if (CacheBackendKeyKind(key) == "Linear") {
        return ClassifyLinearWrite(cfg, key, storedMark);
    }
    return QueuedSiteHoldReason(cfg, key, fieldId).empty() ? QueuedHold::None : QueuedHold::OtherSite;
}

bool HoldsLiveWrite(const TrackerConfig& cfg, const std::string& key, const std::string& mark) {
    if (CacheBackendKeyKind(key) != "Linear") {
        return false; // the client keeps to its own site
    }
    const QueuedHold hold = ClassifyLinearWrite(cfg, key, mark);
    // Without an API key now and when it was written, the client answers that the key is missing.
    return hold == QueuedHold::NoApiKey ? mark != kNoAccount : hold != QueuedHold::None;
}

bool SameQueuedAccount(const TrackerConfig& cfg, const std::string& markA, const std::string& markB) {
    if (markA == markB) {
        return true;
    }
    const MarkedAccount a = AccountOfMark(cfg, markA);
    const MarkedAccount b = AccountOfMark(cfg, markB);
    return a.IsKnown() && a.Workspace == b.Workspace && a.User == b.User;
}

std::string QueuedSiteHoldReason(const TrackerConfig& cfg, const std::string& key, const std::string& fieldId) {
    const std::string kind = CacheBackendKeyKind(key);
    // GitHubClient refuses these (ConfigNamesOtherGitHubServer), so a replay would only spend its attempts.
    if (kind == "GitHub" && key != kind && GitHubAddressIsUnclear(cfg)) {
        return "Waiting: the GitHub address in the settings holds a login, a space or another character that does not "
               "belong there. Correct it in Preferences to send this.";
    }
    // A Linear key also names the account, which is not the site's half of the question.
    const bool sameSite = kind == "Linear" ? NamesLinearSite(cfg, key) : ConfigNamesCacheKeySite(cfg, key);
    if (kind == "Jira" || sameSite || (kind == "GitHub" && GitHubSendsToSite(cfg, key, fieldId))) {
        return std::string();
    }
    return "Waiting: this was written for " + DescribeCacheBackendKey(key) + ", but the settings name another site.";
}

bool ConfigNamesOtherGitHubServer(const TrackerConfig& cfg, const std::string& key) {
    // "GitHub@<host>/<owner>/<repo>"; any other key names no server.
    return CacheBackendKeyKind(key) == "GitHub" && std::count(key.begin(), key.end(), '/') >= 2 &&
           !QueuedSiteHoldReason(cfg, key).empty();
}

std::string QueuedWriteHoldReason(const TrackerConfig& cfg, const std::string& key, const std::string& storedMark,
                                  const std::string& fieldId) {
    switch (ClassifyQueuedWrite(cfg, key, storedMark, fieldId)) {
    case QueuedHold::None:
        return std::string();
    case QueuedHold::OtherSite:
        return QueuedSiteHoldReason(cfg, key, fieldId);
    case QueuedHold::NoApiKey:
        return "Waiting: no Linear API key is set.";
    case QueuedHold::NotIdentifiedYet:
        return "Waiting: Linear has not said yet which workspace and user the current API key belongs to.";
    case QueuedHold::OtherWorkspace:
        return "Waiting: this was written for another Linear workspace. Switch back to an API key of that workspace to "
               "send it, or discard it.";
    case QueuedHold::OtherUser:
        return "Waiting: this was written by another Linear user. Switch back to an API key of that user to send it, "
               "or discard it.";
    case QueuedHold::UnknownAccount:
        break;
    }
    return "Waiting: Smatchet does not know which Linear account this was written with, so it cannot be sent safely.";
}

std::vector<std::string> ConfiguredCacheBackendKeys(const TrackerConfig& cfg,
                                                    const std::vector<std::string>& paneKeys) {
    std::vector<std::string> keys;
    const auto add = [&keys](const std::string& key) {
        if (!key.empty() && std::find(keys.begin(), keys.end(), key) == keys.end()) {
            keys.push_back(key);
        }
    };
    add(TrackerCacheBackendKey(cfg));
    const std::vector<std::pair<std::string, std::string>> rekeys = LegacyCacheKeyRekeys(cfg);
    for (std::size_t i = 0; i < rekeys.size(); ++i) {
        // Rows of a Linear team from before its account was known are only used until it is.
        add(rekeys[i].first == "Linear" ? ResolvePaneCacheKey(cfg, "Linear") : rekeys[i].second);
        add(rekeys[i].first); // a row still under the legacy kind key belongs to a tracker that is configured
    }
    // Each Linear user keeps their saved rows while another one's API key is in the settings.
    for (const linear_account::LinearAccount& account : cfg.LinearAccounts) {
        if (account.IsIdentified() && account.Host == LinearApiHost(cfg)) {
            add(LinearTeamSite(cfg) + "#" + AccountPart(account));
        }
    }
    for (std::size_t i = 0; i < paneKeys.size(); ++i) {
        add(ResolvePaneCacheKey(cfg, paneKeys[i]));
    }
    return keys;
}

std::string CacheBackendKeyKind(const std::string& key) {
    const std::string::size_type sep = key.find_first_of("@:");
    return sep == std::string::npos ? key : key.substr(0, sep);
}

bool StartedKeyCoversKey(const std::string& startedKey, const std::string& nowKey) {
    // CacheBackendKeyKind returns a bare kind unchanged, so equality holds only for a key that names no site.
    return startedKey.empty() || startedKey == nowKey || startedKey == CacheBackendKeyKind(nowKey);
}

bool StartedKeyCoversKey(const TrackerConfig& cfg, const std::string& startedKey, const std::string& nowKey) {
    return StartedKeyCoversKey(startedKey, nowKey) || IsSameLinearSiteIdentified(cfg, startedKey, nowKey);
}

namespace {

// The host users see: a hosted tracker's API and its web app differ only in the first label
// ("api.linear.app" / "linear.app", "api.plane.so" / "app.plane.so").
std::string WebHost(const std::string& host) {
    const std::string label = host.substr(0, 4);
    return label == "api." || label == "app." || label == "www." ? host.substr(4) : host;
}

// The workspace a Plane issue link names, in lower case: the path segment before "/browse/KEY". Empty when none is.
std::string PlaneWorkspaceOfLink(const std::string& link) {
    const std::string url = ToLowerAsciiCopy(link.substr(0, link.find_first_of("?#")));
    const std::string::size_type scheme = url.find("://");
    const std::string::size_type path = url.find('/', scheme == std::string::npos ? 0 : scheme + 3);
    const std::string::size_type route = path == std::string::npos ? path : url.find("/browse/", path);
    if (route == std::string::npos || route == path) {
        return std::string();
    }
    const std::string::size_type begin = url.rfind('/', route - 1) + 1; // not before `path`
    return url.substr(begin, route - begin);
}

} // namespace

bool LinkIsOnAnotherSite(const std::string& link, const std::string& key) {
    const std::string::size_type at = key.find('@');
    if (at == std::string::npos) {
        return false;
    }
    const std::string site = key.substr(at + 1, key.find_first_of("/#", at + 1) - at - 1);
    if (site.empty()) {
        return false;
    }
    if (CacheBackendKeyKind(key) == "Plane") {
        // Every workspace of the server has the same host. Its key ends on the workspace.
        const std::string workspace = PlaneWorkspaceOfLink(link);
        const std::string::size_type slash = key.find('/', at);
        if (!workspace.empty() && slash != std::string::npos && workspace != key.substr(slash + 1)) {
            return true;
        }
    }
    const std::string linkHost = jira_backends::NormalizeJiraHost(PlainAuthority(link));
    if (linkHost == site) {
        return false;
    }
    return linkHost.empty() || CacheBackendKeyKind(key) == "Jira" || WebHost(linkHost) != WebHost(site);
}

std::string DescribeCacheBackendKey(const std::string& key) {
    const std::string::size_type sep = key.find_first_of("@:");
    if (sep == std::string::npos) {
        return key;
    }
    std::string site = key.substr(sep + 1);
    const std::string::size_type account = site.find('#');
    if (account != std::string::npos) {
        site.resize(account);
    }
    const std::string kind = key.substr(0, sep);
    return site.empty() ? kind : kind + kLabelSeparator + site;
}

bool IsHeldCacheKey(const std::string& rowKey, const std::vector<std::string>& liveKeys) {
    return rowKey.empty() || std::find(liveKeys.begin(), liveKeys.end(), rowKey) == liveKeys.end();
}

std::string ActiveJiraSiteCacheKey(const TrackerConfig& cfg) {
    const std::string domain = LiveJiraDomain(cfg);
    return JiraKey(domain, JiraAccountEmail(cfg, domain));
}

bool IsOffActiveJiraSite(const std::string& paneKey, const std::string& activeJiraKey) {
    return !paneKey.empty() && CacheBackendKeyKind(paneKey) == "Jira" && paneKey != activeJiraKey;
}

bool IsOffActiveSite(const TrackerConfig& cfg, const std::string& paneKey) {
    if (CacheBackendKeyKind(paneKey) == "Linear") {
        return paneKey != ResolvePaneCacheKey(cfg, "Linear");
    }
    return IsOffActiveJiraSite(paneKey, ActiveJiraSiteCacheKey(cfg));
}

bool WaitsForWithheldToken(const TrackerConfig& cfg, const std::string& key) {
    const std::string kind = CacheBackendKeyKind(key);
    return (kind == "Jira" && cfg.ApiTokenWithheld && cfg.ApiToken.empty()) ||
           (kind == "Plane" && cfg.PlaneApiKeyWithheld && cfg.PlaneApiKey.empty());
}

} // namespace cache_keys
} // namespace smatchet
