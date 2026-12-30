// SmatchetViewsDashboardUi_LinkView.cpp — the saved view a link gesture opens (work item 02, design C5): a
// `key in (...)` query over the gesture's keys, added to its tracker's views bucket without activating it, or the view
// that already has that query. A dashboard companion TU: the views dashboard owns view CRUD (Ui/AGENTS.md).

#include "SmatchetUI.h"

#include "ConfigManager.h"
#include "GridPane.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Ui/LinkGestureSession.h"
#include "Ui/SmatchetUnsavedQuery.h"
#include "Views.h"

#include <string>
#include <unordered_map>

std::string SmatchetUI::addOrReuseLinkView(UiDrawSession& d, const smatchet::linkgesture::OpenedView& view,
                                           bool& outReused) {
    outReused = false;
    // The columns, widths and sort of the view the focused pane shows when it is of this tracker, else of the
    // tracker's current view.
    const ViewDefinition* source = nullptr;
    if (const GridPane* focused = FindGridPaneById(d.gridPanes, d.focusedPaneId)) {
        if (focused->backendKey == view.BackendKey) {
            source = ViewState.FindInBucket(view.BackendKey, focused->viewId);
        }
    }
    if (source == nullptr) {
        if (ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType) == view.BackendKey) {
            source = ViewState.GetActiveView();
        } else {
            const std::unordered_map<std::string, ViewWorkspaceState>& buckets = ViewState.GetDiskBackends();
            const auto it = buckets.find(view.BackendKey);
            if (it != buckets.end()) {
                source = ViewState.FindInBucket(view.BackendKey, it->second.ActiveViewId);
            }
        }
    }
    ViewDefinition proto;
    if (source != nullptr) {
        proto.Columns = source->Columns;
        proto.SortSpecs = source->SortSpecs;
        proto.StoryGroupSort = source->StoryGroupSort;
    }
    // A view that hides parents would drop an epic pasted together with one of its stories.
    proto.HideParents = false;
    proto.Jql = view.Query;
    proto.Name = smatchet::jira_links::BuildViewName(
        view.Keys, SmatchetLocalization::T("link_gesture.view_name_prefix", "Links: "));
    proto.Id.clear();
    bool created = false;
    const SmatchetViewsDashboardUiDetail::SavedQueryDuringWrite savedQuery(d, ViewState);
    const std::string id = ViewState.AddOrFindInBucket(view.BackendKey, proto, d.cfg, created);
    outReused = !created;
    return id;
}
