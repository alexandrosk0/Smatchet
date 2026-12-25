// SmatchetViewsDashboardUi_LinkView.cpp — the saved view a Jira link gesture opens (work item 02, design C5): a
// `key in (...)` query over the gesture's keys, added to the Jira views bucket without activating it, or the view
// that already has that query. A dashboard companion TU: the views dashboard owns view CRUD (Ui/AGENTS.md).

#include "SmatchetUI.h"
#include "SmatchetViewsDashboardUi_detail.h"

#include "ConfigManager.h"
#include "GridPane.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Views.h"

#include <string>
#include <unordered_map>

namespace {

const char* const kJiraBucket = "Jira";

} // namespace

std::string SmatchetUI::addOrReuseLinkView(UiDrawSession& d, const smatchet::jira_links::GesturePlan& plan,
                                           bool& outReused) {
    outReused = false;
    // The columns, widths and sort of the view the focused Jira pane shows, else of the Jira bucket's current view.
    const ViewDefinition* source = nullptr;
    if (const GridPane* focused = FindGridPaneById(d.gridPanes, d.focusedPaneId)) {
        if (focused->backendKey == kJiraBucket) {
            source = ViewState.FindInBucket(kJiraBucket, focused->viewId);
        }
    }
    if (source == nullptr) {
        if (ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType) == kJiraBucket) {
            source = ViewState.GetActiveView();
        } else {
            const std::unordered_map<std::string, ViewWorkspaceState>& buckets = ViewState.GetDiskBackends();
            const auto it = buckets.find(kJiraBucket);
            if (it != buckets.end()) {
                source = ViewState.FindInBucket(kJiraBucket, it->second.ActiveViewId);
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
    proto.Jql = plan.Jql;
    proto.Name = smatchet::jira_links::BuildViewName(
        plan.Keys, SmatchetLocalization::T("link_gesture.view_name_prefix", "Links: "));
    proto.Id.clear();
    bool created = false;
    const std::string id = ViewState.AddOrFindInBucket(kJiraBucket, proto, d.cfg, created);
    if (created) {
        SmatchetViewsDashboardUiDetail::KeepUnsavedQueryOutOfFile(d, ViewState);
    }
    outReused = !created;
    return id;
}
