#include "Sync/TrackerLinkPlaces.h"

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GitHubClientHelpers.h"
#include "HttpsAuthorityPure.h"
#include "JiraLinkGesturePure.h"
#include "StringUtil.h"
#include "Sync/PaneQueryPure.h"
#include "Sync/PaneRowRule.h"
#include "TrackerLinkGesturePure.h"
#include "TrackerWebAddressPure.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace sync {

namespace {

using tracker_links::Place;
using tracker_links::PlaceGap;
using tracker_links::Tracker;

/// "host[:port]" of the web pages at `webBase`, for the server typed as `configured`. Empty when that one has http, and
/// for an address of another form.
std::string WebAuthority(const std::string& webBase, const std::string& configured) {
    const std::string typed = TrimCopyAsciiWhitespace(configured);
    const std::string base = web_address::PlaceBase(webBase);
    const bool https = web_address::SchemeLength(typed.data(), typed.size()) == web_address::kHttpsLen;
    return https || typed.empty() ? base.substr(0, base.find('/')) : std::string();
}

Place GitHubPlace(const TrackerConfig& cfg) {
    Place place;
    place.Kind = Tracker::GitHub;
    place.ApiAddress = github::ResolveGitHubRequestAuth(cfg.GitHubBaseUrl, std::string(), std::string()).BaseUrl;
    place.Authority = WebAuthority(web_address::GitHubWebHost(place.ApiAddress), cfg.GitHubBaseUrl);
    place.KeyPrefix = cfg.GitHubOwner + "/" + cfg.GitHubRepo + "#";
    if (!github::IsGitHubNameSegment(cfg.GitHubOwner) || !github::IsGitHubNameSegment(cfg.GitHubRepo)) {
        place.Gap = PlaceGap::Repository;
    }
    return place;
}

Place LinearPlace(const TrackerConfig& cfg) {
    Place place;
    place.Kind = Tracker::Linear;
    place.ApiAddress = cfg.LinearBaseUrl;
    place.Authority = "linear.app"; // whatever the API address is
    if (cache_keys::LinearIssueUrlPrefix(cfg).empty()) {
        place.Gap = PlaceGap::LinearWorkspace;
    } else if (cfg.LinearTeamKey.empty()) {
        place.Gap = PlaceGap::LinearTeamKey;
    }
    return place;
}

Place PlanePlace(const TrackerConfig& cfg) {
    Place place;
    place.Kind = Tracker::Plane;
    place.ApiAddress = cfg.PlaneUrl;
    place.Authority = WebAuthority(web_address::NormalizePlaneWebBase(cfg.PlaneUrl), cfg.PlaneUrl);
    return place;
}

} // namespace

std::vector<Place> BuildPlaces(const TrackerConfig& cfg, const jira_links::SiteTable& jiraSites) {
    std::vector<Place> places;
    TrackerConfig of = cfg;
    for (const Tracker kind : {Tracker::GitHub, Tracker::Linear, Tracker::Plane}) {
        of.TrackerType = tracker_links::TrackerName(kind);
        if (!TrackerSignInSet(of)) {
            continue;
        }
        Place place =
            kind == Tracker::GitHub ? GitHubPlace(of) : (kind == Tracker::Linear ? LinearPlace(of) : PlanePlace(of));
        if (place.Gap == PlaceGap::None && !place.Authority.empty()) {
            place.Id = ConfiguredPlace(of);
        }
        place.HostIsAlsoJira = !place.Authority.empty() && std::any_of(jiraSites.Sites.begin(), jiraSites.Sites.end(),
                                                                       [&place](const jira_links::SiteRow& row) {
                                                                           return row.Authority == place.Authority;
                                                                       });
        places.push_back(std::move(place));
    }
    return places;
}

} // namespace sync
} // namespace smatchet
