#pragma once

// Which rows a grid pane draws this frame.

#include "Config/CacheBackendKeyPure.h"
#include "GridPane.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace ui {

inline const std::shared_ptr<const std::vector<CachedTicket>>& NoPaneRows() {
    static const std::shared_ptr<const std::vector<CachedTicket>> kNone =
        std::make_shared<const std::vector<CachedTicket>>();
    return kNone;
}

/// Empties a pane that holds Linear rows of a user the settings no longer name: the rows, their order, the selection
/// and the active cell. The assistant, the script console and the details window read those also while the pane is not
/// drawn, when TakePaneRows does not run. UI thread, for every pane, before anything of the frame is drawn.
inline void ForgetRowsOfOtherLinearUsers(const cache_keys::ShownLinearRows& shown, GridPane& pane) {
    if (!pane.ticketsSnapshot || pane.ticketsSnapshot == NoPaneRows() ||
        cache_keys::ShowsRowsOf(shown, pane.snapshotCacheKey)) {
        return;
    }
    pane.ticketsSnapshot = NoPaneRows();
    pane.snapshotRevision = 0;
    pane.cachedSortedIndices.clear();
    pane.filteredIndices.clear();
    pane.cachedSortValid = false;
    pane.gridState.RectSel.ClearAll();
    pane.gridState.RectSel.KeepIssueIds.clear(); // or the rows would be selected again when they are back
    pane.gridState.RectSel.KeepRows.clear();
    pane.gridState.SetActiveCell(std::string(), std::string(), -1, -1, 0);
}

/// Gives `pane` the rows to draw: the focused pane those of the focused context, any other pane its own context's, or
/// until that has some, the copy the pane kept or the focused pane's rows. Never the rows of another site or account
/// than the pane's (a pane that was hidden for a while gets a new context, and its copy may be older), nor Linear rows
/// of a user the settings no longer name: such a pane is empty at once, and not only when its next sync starts.
/// `App` is AppController; a template so that this header does not include it. UI thread, once per pane and frame.
template <class App> void TakePaneRows(const App& app, const cache_keys::ShownLinearRows& shown, GridPane& pane) {
    const std::string paneKey = app.PaneCacheBackendKey(pane.id);
    if (pane.focused) {
        pane.ticketsSnapshot = app.GetActiveTicketsSnapshot();
        pane.snapshotRevision = app.GetActiveTicketsRevision();
        pane.snapshotCacheKey = paneKey;
    } else if (std::shared_ptr<const std::vector<CachedTicket>> live = app.GetPaneTicketsSnapshot(pane.id)) {
        pane.ticketsSnapshot = std::move(live);
        pane.snapshotRevision = app.GetPaneTicketsRevision(pane.id);
        pane.snapshotCacheKey = paneKey;
    } else if (!pane.ticketsSnapshot) {
        pane.ticketsSnapshot = app.GetActiveTicketsSnapshot();
        pane.snapshotRevision = app.GetActiveTicketsRevision();
        pane.snapshotCacheKey = app.FocusedCacheBackendKey();
    }
    if (!pane.ticketsSnapshot || pane.snapshotCacheKey != paneKey || !cache_keys::ShowsRowsOf(shown, paneKey)) {
        pane.ticketsSnapshot = NoPaneRows();
        pane.snapshotRevision = 0; // as for a pane nothing was published for
        pane.snapshotCacheKey = paneKey;
    }
}

} // namespace ui
} // namespace smatchet
