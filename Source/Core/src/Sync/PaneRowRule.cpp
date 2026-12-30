#include "Sync/PaneRowRule.h"

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GitHubClientHelpers.h"
#include "StringUtil.h"
#include "Tracker/NamedIssueView.h"
#include "TrackerWebAddressPure.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <vector>

namespace smatchet {
namespace sync {

std::string ConfiguredPlace(const TrackerConfig& cfg) {
    const std::string tracker = ToLowerAsciiCopy(cfg.TrackerType);
    if (tracker == "github") {
        const std::string api =
            github::ResolveGitHubRequestAuth(cfg.GitHubBaseUrl, std::string(), std::string()).BaseUrl;
        return web_address::GitHubPlaceId(api, cfg.GitHubOwner, cfg.GitHubRepo);
    }
    if (tracker == "linear") {
        // The workspace Linear named for the API key, not the address typed in the settings.
        return web_address::LinearPlaceId(cache_keys::LinearIssueUrlPrefix(cfg), cfg.LinearTeamKey);
    }
    if (tracker == "plane") {
        return web_address::PlanePlaceId(cfg.PlaneUrl, cfg.PlaneWorkspaceSlug);
    }
    return std::string();
}

PaneRowRule::PaneRowRule(const TrackerConfig& cfg)
    : tracker_(ToLowerAsciiCopy(cfg.TrackerType)), query_(cfg.JqlQuery),
      view_(named_view::ReadNamedView(cfg.TrackerType, cfg.JqlQuery)) {
    if (Restricts()) {
        place_ = ConfiguredPlace(cfg);
        cacheKey_ = cache_keys::TrackerCacheBackendKey(cfg);
        readable_ = named_view::CheckNamedView(view_, place_).IsOk();
    }
}

bool PaneRowRule::Admits(const std::string& id, const std::string& cacheKey) const {
    return !Restricts() || (readable_ && cacheKey == cacheKey_ && named_view::HasKey(view_.Keys, id) &&
                            !named_view::HasKey(absent_, id));
}

std::vector<std::string> PaneRowRule::IdsToRead(const std::string& cacheKey) const {
    std::vector<std::string> ids;
    if (readable_) {
        std::copy_if(view_.Keys.begin(), view_.Keys.end(), std::back_inserter(ids),
                     [this, &cacheKey](const std::string& id) { return Admits(id, cacheKey); });
    }
    return ids;
}

bool PaneRowRule::Filter(std::vector<CachedTicket>& rows, const std::string& cacheKey) const {
    if (!Restricts()) {
        return false;
    }
    const std::size_t before = rows.size();
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [this, &cacheKey](const CachedTicket& row) { return !Admits(row.id, cacheKey); }),
               rows.end());
    return rows.size() != before;
}

bool PaneRowRule::SameView(const PaneRowRule& other) const {
    return tracker_ == other.tracker_ && query_ == other.query_ && place_ == other.place_ &&
           cacheKey_ == other.cacheKey_;
}

} // namespace sync
} // namespace smatchet
