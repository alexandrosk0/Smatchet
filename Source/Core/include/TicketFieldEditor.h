#pragma once

#include "ComponentOptionsPickPure.h"
#include "LocalCacheManager.h"
#include "SmatchetUiSession.h"
#include "StatusComboOptionsPure.h"
#include "TicketGridModel.h"
#include "TrackerFieldSchema.h"
#include "Types/TransitionsTypes.h"

#include <string>
#include <vector>

class AppController;
struct TrackerGridFieldAsyncState;

namespace smatchet {
namespace components {
/// The option list a components editor, cell or the bulk-edit picker uses for one Jira project (Pillar 6): the
/// project's own list, live or saved, kicking a background fetch while it is not live; else the catalog's list when
/// the catalog was fetched for that same project; else none. Never another project's list: the catalog of a
/// cross-project view would offer components that do not exist in this project. `holder` keeps the project list
/// alive; the catalog fallback points into `field.AllowedValueOptions`, so `field` must outlive the use of the
/// returned options too (never pass a temporary). The grid derives `projectKey` from the row's issue id, the bulk popup
/// from the clicked row's. `catalogProjectKey` is the project the catalog `field` came from was fetched for (""
/// = unscoped), captured with that catalog by the caller (the grid's per-pane / shared frame index, the popup's
/// request), never read live: the catalog's list stands in only when it names `projectKey`.
ComponentOptionsPick PickProjectComponents(AppController& app, const std::string& projectKey, const TrackerField& field,
                                           const std::string& catalogProjectKey, ProjectComponentsLookup& holder);
} // namespace components

namespace statuscombo {
/// The status options of one ticket (Pillar 6): `Applicable` is false when the tracker has no transitions (the
/// caller offers the catalog list as it always did).
struct TicketStatusOptions {
    bool Applicable = false;
    StatusComboPick Pick;
    smatchet::offline::DataFreshness Freshness = smatchet::offline::DataFreshness::Fresh;
};

/// The transitions query for `ticket`'s status field: its project, issue type and current status (id and name).
TransitionsQuery BuildStatusTransitionsQuery(const AppController& app, const CachedTicket& ticket,
                                             const TrackerField& field, const std::string& currentValue);

/// The options of the status combo for `query`'s issue, from `lookup` (what the cache answered for that query): the
/// live transition set, else the workflow remembered from earlier online use, else every status in `field`'s
/// catalog; the current status always shows. The single-ticket combo and the bulk-edit picker both use it, so a
/// status list is built one way.
TicketStatusOptions PickTicketStatusOptions(const TransitionsLookup& lookup, const TransitionsQuery& query,
                                            const TrackerField& field);

/// The row drawn first in a status list that is not the live transition set (Pillar 6 freshness cue), then a
/// separator. Nothing is drawn for a live, fresh list.
void DrawStatusOptionsCue(StatusOptionsSource from, smatchet::offline::DataFreshness freshness);
} // namespace statuscombo
} // namespace smatchet

/// A long-text Save keeps its text in the draft store until the write is through. This erases it once the edit is saved
/// or in the offline queue; a newer text typed since stays. Does nothing for an edit of another editor. UI thread.
void EraseSavedLongTextDraft(const PendingFieldEdit& edit);

/// The other outcome: a long-text Save that was not sent and not queued. Makes sure its text is in the draft store, so
/// the next open of the same field restores it (#3003). Does nothing for an edit of another editor, or when a newer
/// draft is kept. UI thread.
void KeepUnsavedLongTextEdit(const PendingFieldEdit& edit);

class TicketFieldEditor {
  public:
    /// `catalogProjectKey` is the project the catalog `field` came from was fetched for ("" = unscoped), resolved
    /// once per pane per frame by the caller: a components cell offers that catalog's options for its row only
    /// when the row belongs to that project. An empty key (unscoped) never lends them.
    /// `cacheBackendKey` is the drawn pane's AppController::PaneCacheBackendKey: the recent picks of a cell are
    /// that pane's tracker's, whichever pane holds the focus.
    // SMATCHET_DEVIATION(rule=duplication; reason=a member declaration and its out-of-line definition share the parameter list by necessity; owner=grid-ui; revisit=never)
    static void RenderFieldCell(AppController& app, const CachedTicket& ticket, const TicketGridColumn& column,
                                int columnIndex, const TrackerField* field, const std::string& currentValue,
                                float availWidth, bool tooltipsEnabled, bool allowEdits, SpreadsheetState& state,
                                std::vector<PendingFieldEdit>& pendingEdits,
                                TrackerGridFieldAsyncState& trackerGridAsync, const std::string& dateFormatOption,
                                int thresholdDays, bool singleClickToEdit, const std::string& catalogProjectKey,
                                const std::string& cacheBackendKey);

    /// Renders the floating modal used to edit ADF / long-text fields (Jira description/environment,
    /// Plane description, etc.). Must be called once per frame from a stable top-level location so the
    /// modal stays alive even if the originating cell scrolls out of view. Drains its own state when the
    /// user submits or cancels, appending any accepted edit to `pendingEdits`.
    static void RenderLongTextModal(std::vector<PendingFieldEdit>& pendingEdits);

  private:
    /// RenderFieldCell helper — dispatch the per-column RenderPlan to the matching editor (or a
    /// read-only plain-text fallback when edits are disabled). Returns true when the cell is fully
    /// handled and the caller should return; false to fall through to the time-tracking modal.
    // SMATCHET_DEVIATION(rule=duplication; reason=a member declaration and its out-of-line definition share the parameter list by necessity; owner=grid-ui; revisit=never)
    static bool DispatchEditorByPlan(AppController& app, const CachedTicket& ticket, const TicketGridColumn& column,
                                     const TrackerField* field, const std::string& currentValue, float availWidth,
                                     bool tooltipsEnabled, bool allowEdits, SpreadsheetState& state,
                                     std::vector<PendingFieldEdit>& pendingEdits, const std::string& dateFormatOption,
                                     int thresholdDays, bool singleClickToEdit, const std::string& catalogProjectKey,
                                     const std::string& cacheBackendKey);
};
