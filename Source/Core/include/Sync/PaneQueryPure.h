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

/// Identifies the settings a request to `cfg`'s tracker is sent with - site, account and credentials, not the query -
/// so that a refused request is repeated only once they changed. The other trackers' settings are no part of it: saving
/// any preference fills in their default addresses. A hash, so no second copy of a credential is kept.
inline std::size_t TrackerConnectionFingerprint(const TrackerConfig& cfg) {
    const std::string kind = ConfigManager::NormalizeViewsBackendKey(cfg.TrackerType);
    const std::hash<std::string> hashText;
    std::size_t hash = hashText(kind);
    const auto add = [&hash, &hashText](const std::string& part) {
        hash ^= hashText(part) + static_cast<std::size_t>(0x9e3779b9u) + (hash << 6) + (hash >> 2);
    };
    if (kind == "Plane") {
        add(cfg.PlaneUrl);
        add(cfg.PlaneWorkspaceSlug);
        add(cfg.PlaneApiKey);
    } else if (kind == "GitHub") {
        add(cfg.GitHubBaseUrl);
        add(cfg.GitHubOwner);
        add(cfg.GitHubRepo);
        add(cfg.GitHubPat);
        add(std::to_string(cfg.GitHubProjectNumber));
    } else if (kind == "Linear") {
        add(cfg.LinearBaseUrl);
        add(cfg.LinearTeamId);
        add(cfg.LinearTeamKey);
        add(cfg.LinearApiKey);
    } else {
        add(cfg.Domain);
        add(cfg.Email);
        add(cfg.ApiToken);
    }
    return hash;
}

/// True when `cfg` names what its tracker's client needs before it sends anything: the address and the secret. Less
/// than ConfigManager::BackendCredentialsPresent, which also asks for a repository or a team that a query may name
/// itself.
inline bool TrackerSignInSet(const TrackerConfig& cfg) {
    const std::string kind = ConfigManager::NormalizeViewsBackendKey(cfg.TrackerType);
    if (kind == "Plane") {
        return !cfg.PlaneUrl.empty() && !cfg.PlaneWorkspaceSlug.empty() && !cfg.PlaneApiKey.empty();
    }
    if (kind == "GitHub") {
        return !cfg.GitHubPat.empty();
    }
    if (kind == "Linear") {
        return !cfg.LinearApiKey.empty();
    }
    return !cfg.Domain.empty() && !cfg.ApiToken.empty();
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
