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

std::string LinearKey(const TrackerConfig& cfg) {
    // The team UUID is stable across renames; the team key is the fallback when no id is configured.
    std::string team = LowerTrimmed(cfg.LinearTeamId);
    if (team.empty()) {
        team = LowerTrimmed(cfg.LinearTeamKey);
    }
    if (team.empty()) {
        return "Linear";
    }
    return "Linear@" + HostOr(cfg.LinearBaseUrl, kLinearDefaultApiHost) + "/" + team;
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
    add("Linear", LinearKey(cfg));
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
    return key == kind || ResolvePaneCacheKey(cfg, kind) == key;
}

bool ReadAnswersForCacheKey(const TrackerConfig& cfg, const std::string& key) {
    return CacheBackendKeyKind(key) == "Jira" || ConfigNamesCacheKeySite(cfg, key);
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
    const std::string apiKey = TrimCopyAsciiWhitespace(cfg.LinearApiKey);
    return apiKey.empty() ? std::string(kNoAccount) : hashing::Sha256Hex(apiKey).substr(0, kAccountHashHexChars);
}

std::string QueuedCreateAccountMark(const TrackerConfig& cfg, const std::string& key, const std::string& project) {
    return LinearCreateNamesTeamId(cfg, project) ? std::string() : QueuedAccountMark(cfg, key);
}

std::string QueuedSiteHoldReason(const TrackerConfig& cfg, const std::string& key) {
    // GitHubClient refuses these (ConfigNamesOtherGitHubServer), so a replay would only spend its attempts.
    if (CacheBackendKeyKind(key) == "GitHub" && key != "GitHub" && GitHubAddressIsUnclear(cfg)) {
        return "Waiting: the GitHub address in the settings holds a login, a space or another character that does not "
               "belong there. Correct it in Preferences to send this.";
    }
    if (CacheBackendKeyKind(key) == "Jira" || ConfigNamesCacheKeySite(cfg, key)) {
        return std::string();
    }
    return "Waiting: this was written for " + DescribeCacheBackendKey(key) + ", but the settings name another site.";
}

bool ConfigNamesOtherGitHubServer(const TrackerConfig& cfg, const std::string& key) {
    // "GitHub@<host>/<owner>/<repo>"; a bare "GitHub" names no server.
    const std::string::size_type repo = key.rfind('/');
    if (CacheBackendKeyKind(key) != "GitHub" || repo == std::string::npos || repo == 0) {
        return false;
    }
    const std::string::size_type owner = key.rfind('/', repo - 1);
    if (owner == std::string::npos) {
        return false;
    }
    if (GitHubAddressIsUnclear(cfg)) {
        return true;
    }
    TrackerConfig sameRepo = cfg;
    sameRepo.GitHubOwner = key.substr(owner + 1, repo - owner - 1);
    sameRepo.GitHubRepo = key.substr(repo + 1);
    return !ConfigNamesCacheKeySite(sameRepo, key);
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
        add(rekeys[i].second);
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

bool StartedKeyCoversKey(const std::string& startedKey, const std::string& nowKey) {
    // CacheBackendKeyKind returns a bare kind unchanged, so equality holds only for a key that names no site.
    return startedKey.empty() || startedKey == nowKey || startedKey == CacheBackendKeyKind(nowKey);
}

namespace {

// The host users see: a hosted tracker's API and its web app differ only in the first label
// ("api.linear.app" / "linear.app", "api.plane.so" / "app.plane.so").
std::string WebHost(const std::string& host) {
    const std::string label = host.substr(0, 4);
    return label == "api." || label == "app." || label == "www." ? host.substr(4) : host;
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

bool WaitsForWithheldToken(const TrackerConfig& cfg, const std::string& key) {
    const std::string kind = CacheBackendKeyKind(key);
    return (kind == "Jira" && cfg.ApiTokenWithheld && cfg.ApiToken.empty()) ||
           (kind == "Plane" && cfg.PlaneApiKeyWithheld && cfg.PlaneApiKey.empty());
}

} // namespace cache_keys
} // namespace smatchet
