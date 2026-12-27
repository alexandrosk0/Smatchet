#include "CacheBackendKeyPure.h"

#include "JiraBackendInstancesPure.h"
#include "Sha256.h"
#include "StringUtil.h"
#include "UuidPure.h"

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

std::string LinearKey(const TrackerConfig& cfg) {
    const linear_account::LinearAccount* const account = CurrentLinearAccount(cfg);
    if (account != nullptr && account->IsIdentified()) {
        return LinearTeamSite(cfg) + "#" + account->WorkspaceHash;
    }
    const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    return account != nullptr || keyHash.empty() ? UnprovenLinearCacheKey(cfg)
                                                 : UnidentifiedLinearCacheKey(cfg, keyHash);
}

// The account a Jira site is used with: the live (resolved) email, else the instance's own, else the
// first instance's, which an extra site inherits when it has none.
std::string JiraAccountEmail(const TrackerConfig& cfg, const std::string& domain) {
    if (!TrimCopyAsciiWhitespace(cfg.Email).empty()) {
        return cfg.Email;
    }
    const JiraBackendInstance* inst = jira_backends::FindByHost(cfg, domain);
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
    if (now == nullptr || !now->IsIdentified() || newKey != LinearTeamSite(cfg) + "#" + now->WorkspaceHash) {
        return false;
    }
    const std::string host = LinearApiHost(cfg);
    const auto sameWorkspace = [&](const linear_account::LinearAccount& account) {
        return account.WorkspaceHash == now->WorkspaceHash;
    };
    if (oldKey == UnprovenLinearCacheKey(cfg)) {
        // The key names no API key, so every one that is known on this host must be of this workspace.
        return std::all_of(cfg.LinearAccounts.begin(), cfg.LinearAccounts.end(),
                           [&](const linear_account::LinearAccount& account) {
                               return account.Host != host || sameWorkspace(account);
                           });
    }
    return std::any_of(cfg.LinearAccounts.begin(), cfg.LinearAccounts.end(),
                       [&](const linear_account::LinearAccount& account) {
                           return account.Host == host && sameWorkspace(account) &&
                                  oldKey == UnidentifiedLinearCacheKey(cfg, account.KeyHash);
                       });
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

namespace {

const char* const kNoAccount = "none"; // the mark of a write made while no API key was set
const char* const kUnknownAccountHold =
    "Waiting: this was saved without a record of its Linear account, so it cannot be sent safely. Discard it and write "
    "it again.";

// True when LinearClient sends a create for `project` with a team id instead of looking a team key up.
bool LinearCreateNamesTeamId(const TrackerConfig& cfg, const std::string& project) {
    if (IsUuid(project)) {
        return true;
    }
    return !TrimCopyAsciiWhitespace(cfg.LinearTeamId).empty() &&
           (project.empty() || EqualsIgnoreCaseAscii(project, cfg.LinearTeamKey));
}

} // namespace

std::string QueuedAccountMark(const TrackerConfig& cfg, const std::string& key) {
    if (CacheBackendKeyKind(key) != "Linear") {
        return std::string();
    }
    const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    return keyHash.empty() ? std::string(kNoAccount) : keyHash;
}

std::string QueuedCreateAccountMark(const TrackerConfig& cfg, const std::string& key, const std::string& project) {
    return LinearCreateNamesTeamId(cfg, project) ? std::string() : QueuedAccountMark(cfg, key);
}

std::string QueuedSiteHoldReason(const TrackerConfig& cfg, const std::string& key) {
    if (CacheBackendKeyKind(key) == "Jira" || ConfigNamesCacheKeySite(cfg, key)) {
        return std::string();
    }
    return "Waiting: this was written for " + DescribeCacheBackendKey(key) + ", but the settings name another site.";
}

std::string QueuedWriteHoldReason(const TrackerConfig& cfg, const std::string& key, const std::string& storedMark) {
    const std::string site = QueuedSiteHoldReason(cfg, key);
    if (!site.empty() || QueuedAccountMark(cfg, key) == storedMark) {
        return site;
    }
    if (storedMark.empty()) {
        return TrimCopyAsciiWhitespace(cfg.LinearTeamId).empty() ? std::string(kUnknownAccountHold) : std::string();
    }
    if (storedMark == kNoAccount) {
        return kUnknownAccountHold; // no key to switch back to
    }
    return "Waiting: this was written with another Linear API key, which may belong to another workspace. Switch back "
           "to that key to send it, or discard it and write it again. The full text of a comment is in the "
           "comments window of its issue.";
}

std::string QueuedCreateHoldReason(const TrackerConfig& cfg, const std::string& key, const std::string& storedMark,
                                   const std::string& project) {
    if (!storedMark.empty()) {
        return QueuedWriteHoldReason(cfg, key, storedMark);
    }
    const std::string site = QueuedSiteHoldReason(cfg, key);
    return !site.empty() || QueuedCreateAccountMark(cfg, key, project).empty() ? site : kUnknownAccountHold;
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
        // Rows of a Linear team from before its workspace was known are only used until it is.
        add(rekeys[i].first == "Linear" ? ResolvePaneCacheKey(cfg, "Linear") : rekeys[i].second);
        add(rekeys[i].first); // a row still under the legacy kind key belongs to a tracker that is configured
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
