#pragma once

// Which query a pane's first sync runs. The configuration the grid hands a pane is a copy of the focused view's, so its
// query and field list belong to another view, and for a pane on another tracker to another query language.

#include "Config/ConfigManager.h"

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
