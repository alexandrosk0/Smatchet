#pragma once

// Which query a pane's first sync runs. The configuration the grid hands a pane is a copy of the focused view's, so its
// query and field list belong to another view, and for a pane on another tracker to another query language.

#include "Config/ConfigManager.h"

#include <cstddef>
#include <functional>
#include <string>

namespace smatchet {
namespace sync {

/// The configuration for syncing a pane on `paneBackendKey` (empty: the focused tracker), from the focused pane's
/// `focusedCfg`. For another tracker the focused query is dropped: it must neither run there nor become the query of a
/// default view made for that tracker.
inline TrackerConfig PaneSyncConfig(const TrackerConfig& focusedCfg, const std::string& paneBackendKey) {
    TrackerConfig cfg = focusedCfg;
    if (!paneBackendKey.empty()) {
        cfg.TrackerType = paneBackendKey;
        if (paneBackendKey != ConfigManager::NormalizeViewsBackendKey(focusedCfg.TrackerType)) {
            cfg.JqlQuery.clear();
        }
    }
    return cfg;
}

/// Identifies the tracker settings a request is sent with - tracker, site, account and credentials, not the query - so
/// that a refused request is repeated only once they changed. A hash, so no second copy of a credential is kept.
inline std::size_t TrackerConnectionFingerprint(const TrackerConfig& cfg) {
    const std::hash<std::string> hashText;
    std::size_t hash = std::hash<int>()(cfg.GitHubProjectNumber);
    const std::string* const parts[] = {
        &cfg.TrackerType,        &cfg.Domain,       &cfg.Email,         &cfg.ApiToken,      &cfg.PlaneUrl,
        &cfg.PlaneWorkspaceSlug, &cfg.PlaneApiKey,  &cfg.GitHubPat,     &cfg.GitHubBaseUrl, &cfg.GitHubOwner,
        &cfg.GitHubRepo,         &cfg.LinearApiKey, &cfg.LinearBaseUrl, &cfg.LinearTeamId,  &cfg.LinearTeamKey};
    for (const std::string* part : parts) {
        hash ^= hashText(*part) + static_cast<std::size_t>(0x9e3779b9u) + (hash << 6) + (hash >> 2);
    }
    return hash;
}

/// Points `cfg` and `views` at the view the pane shows and returns its id (empty: none adopted, `cfg` keeps its query).
/// `viewId` is the pane's saved view. When its tracker has no such view any more (deleted while another pane showed it)
/// the pane gets that tracker's active view, else its first one, instead of the focused view's query. With
/// `cfgIsPanesOwn` (the focused pane) a query already in `cfg` is the pane's own and stays: a view made a moment ago is
/// not on disk yet.
inline std::string AdoptPaneViewQuery(ViewsStore& views, const std::string& viewId, bool cfgIsPanesOwn,
                                      TrackerConfig& cfg) {
    const ViewDefinition* view = nullptr;
    for (const ViewDefinition& v : views.Views) {
        if (!viewId.empty() && v.Id == viewId) {
            view = &v;
            break;
        }
    }
    if (view == nullptr) {
        const bool cfgQueryUsable = !cfg.JqlQuery.empty() && (viewId.empty() || cfgIsPanesOwn);
        if (cfgQueryUsable) {
            return std::string();
        }
        view = ConfigManager::FindActiveViewOrFirst(views.Views, views.ActiveViewId);
    }
    if (view == nullptr) {
        return std::string();
    }
    cfg.JqlQuery = view->Jql;
    cfg.SelectedFields = view->Fields;
    views.ActiveViewId = view->Id;
    return view->Id;
}

} // namespace sync
} // namespace smatchet
