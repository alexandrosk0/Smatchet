#include "SmatchetProjectPicker_detail.h"

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "JiraBackendInstancesPure.h"
#include "TextMatchPure.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>

namespace SmatchetProjectPicker {
namespace detail {

namespace {

// Every word of `filter` occurs, through the fold, in `a` or `b` (words in any order).
bool EveryWordIn(const std::string& a, const std::string& b, const std::string& filter) {
    const smatchet::textmatch::Query query = smatchet::textmatch::MakeQuery(filter);
    for (const std::string& w : query.WordsUtf8) {
        if (smatchet::textmatch::FindFolded(a, w) == std::string::npos &&
            smatchet::textmatch::FindFolded(b, w) == std::string::npos) {
            return false;
        }
    }
    return true;
}

} // namespace

FieldCatalogCache::FieldCatalogIndexIdentity IdentityForCacheKey(const TrackerConfig& cfg,
                                                                 const std::string& cacheBackendKey) {
    if (cacheBackendKey.empty() || smatchet::cache_keys::TrackerCacheBackendKey(cfg) == cacheBackendKey) {
        return FieldCatalogCache::BuildFieldCatalogIndexIdentity(cfg);
    }
    TrackerConfig paneCfg = cfg;
    paneCfg.TrackerType = smatchet::cache_keys::CacheBackendKeyKind(cacheBackendKey);
    const std::size_t at = cacheBackendKey.find('@');
    const bool jiraSite = paneCfg.TrackerType == "Jira" && at != std::string::npos;
    if (jiraSite) {
        // "Jira@<host>#<account>": the site is the key's, which need not be the configured active one.
        const std::string host = cacheBackendKey.substr(at + 1, cacheBackendKey.find('#', at) - at - 1);
        const JiraBackendInstance* site = smatchet::jira_backends::FindByHost(cfg, host);
        paneCfg.Domain = site != nullptr ? site->Domain : host;
    }
    FieldCatalogCache::FieldCatalogIndexIdentity identity = FieldCatalogCache::BuildFieldCatalogIndexIdentity(paneCfg);
    // A bare kind names no instance (a pane that never synced): it stands for the configured one.
    if (!jiraSite && cacheBackendKey != paneCfg.TrackerType &&
        smatchet::cache_keys::TrackerCacheBackendKey(paneCfg) != cacheBackendKey) {
        identity.endpoint = cacheBackendKey; // another instance than the configured one: matches no saved catalog
    }
    return identity;
}

std::vector<ProjectRow> BuildProjectRows(const std::vector<RemoteProject>& projects,
                                         const std::vector<FieldCatalogCache::CachedProjectEntry>& saved,
                                         const std::string& backendKind, const std::string& endpoint) {
    std::vector<ProjectRow> rows;
    rows.reserve(projects.size());
    for (const auto& p : projects) {
        ProjectRow row;
        row.Key = AllProjectKey(p, backendKind);
        if (!AllProjectPasses(row.Key, p, std::string())) {
            continue;
        }
        row.Label = MakeRowLabel(p, backendKind);
        rows.push_back(std::move(row));
    }
    const std::size_t listed = rows.size();
    for (const auto& e : saved) { // at most the catalog cache's cap (16) small rows
        if (!RecentEntryPasses(e, backendKind, endpoint, std::string())) {
            continue;
        }
        const bool known = std::any_of(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(listed),
                                       [&e](const ProjectRow& row) { return row.Key == e.projectKey; });
        if (!known) {
            rows.push_back(ProjectRow{e.projectKey, e.projectKey});
        }
    }
    return rows;
}

const std::vector<ProjectRow>&
ProjectRowCache::Rows(const Revisioned<std::vector<RemoteProject>>& projects,
                      const Revisioned<std::vector<FieldCatalogCache::CachedProjectEntry>>& saved, bool showProjects,
                      const FieldCatalogCache::FieldCatalogIndexIdentity& tracker) {
    if (projectsRevision_ == projects.Revision() && savedRevision_ == saved.Revision() &&
        showProjects_ == showProjects && backend_ == tracker.backend && endpoint_ == tracker.endpoint) {
        return rows_;
    }
    static const std::vector<RemoteProject> kNoProjects;
    rows_ =
        BuildProjectRows(showProjects ? projects.Get() : kNoProjects, saved.Get(), tracker.backend, tracker.endpoint);
    projectsRevision_ = projects.Revision();
    savedRevision_ = saved.Revision();
    showProjects_ = showProjects;
    backend_ = tracker.backend;
    endpoint_ = tracker.endpoint;
    return rows_;
}

bool ContainsCi(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) {
        return true;
    }
    return smatchet::textmatch::FindFolded(haystack, smatchet::textmatch::FoldCopy(needle)) != std::string::npos;
}

std::string MakeRowLabel(const RemoteProject& p, const std::string& backendKind) {
    // Jira: "KEY — DisplayName". Plane: key is empty, display name only. Linear's draft scope is the
    // Team, which carries a real key (the TEAM-123 prefix) + a name, so it reads like a Jira project:
    // "KEY — Team name".
    if (backendKind == "Plane" || p.key.empty()) {
        return p.displayName.empty() ? p.id : p.displayName;
    }
    if (p.displayName.empty()) {
        return p.key;
    }
    return p.key + " \xE2\x80\x94 " + p.displayName;
}

bool RecentEntryPasses(const FieldCatalogCache::CachedProjectEntry& e, const std::string& backendKind,
                       const std::string& endpoint, const std::string& filter) {
    if (e.projectKey.empty()) {
        return false;
    }
    if (!backendKind.empty() && !e.backend.empty() && e.backend != backendKind) {
        return false;
    }
    if (!endpoint.empty() && !e.endpoint.empty() && e.endpoint != endpoint) {
        return false;
    }
    if (!filter.empty() && !EveryWordIn(e.projectKey, std::string(), filter)) {
        return false;
    }
    return true;
}

std::vector<std::string> RecentSeedKeys(std::vector<FieldCatalogCache::CachedProjectEntry> entries,
                                        const std::string& backendKind, const std::string& endpoint,
                                        const std::vector<std::string>& listedKeys, std::size_t maxKeys) {
    std::stable_sort(entries.begin(), entries.end(),
                     [](const FieldCatalogCache::CachedProjectEntry& a,
                        const FieldCatalogCache::CachedProjectEntry& b) { return a.lastUsedUnix > b.lastUsedUnix; });
    std::vector<std::string> keys;
    for (auto& e : entries) {
        if (keys.size() >= maxKeys) {
            break;
        }
        if (!RecentEntryPasses(e, backendKind, endpoint, std::string())) {
            continue;
        }
        if (std::find(listedKeys.begin(), listedKeys.end(), e.projectKey) == listedKeys.end()) {
            continue;
        }
        if (std::find(keys.begin(), keys.end(), e.projectKey) == keys.end()) {
            keys.push_back(std::move(e.projectKey));
        }
    }
    return keys;
}

std::string AllProjectKey(const RemoteProject& p, const std::string& backendKind) {
    return (backendKind == "Plane") ? p.id : p.key;
}

bool AllProjectPasses(const std::string& key, const RemoteProject& p, const std::string& filter) {
    if (key.empty()) {
        return false;
    }
    if (!filter.empty() && !EveryWordIn(key, p.displayName, filter)) {
        return false;
    }
    return true;
}

} // namespace detail
} // namespace SmatchetProjectPicker
