#pragma once

// A query applied to a view and not saved yet (the grid's Save / Discard strip) while the views store is written.
// UI thread only.

#include <string>

class AppController;
class Views;
struct UiDrawSession;

namespace SmatchetViewsDashboardUiDetail {

/// Puts the saved query back over an applied, unsaved one and ends the unsaved state. An unsaved query lives in the
/// store's own ViewDefinition, and every store write saves that whole: call this before anything that leaves the view
/// (another view activated, created or deleted, another tracker), or the write saves a query the user never saved.
/// Every other pane that shows the dropped query's rows asks for the saved query again, because it can stay on screen.
/// The focused pane (`d.focusedPaneId`) is the caller's to sync. Call this before the store moves to another tracker.
/// True when there was one. Implemented in SmatchetViewsDashboardUi_actions.cpp.
bool DropUnsavedQuery(AppController& app, UiDrawSession& d, Views& views);

/// The first half of DropUnsavedQuery, for a write that gives the same view another query right away: puts the saved
/// query back in the store and hands out the dropped one. The caller syncs after its write (SyncOtherPanesOffQuery).
bool RestoreSavedQuery(UiDrawSession& d, Views& views, std::string& dropped);

/// Every pane but the focused one that shows `viewId` of the store's tracker with the rows of `dropped` syncs with the
/// query the view has now.
void SyncOtherPanesOffQuery(AppController& app, const UiDrawSession& d, const Views& views, const std::string& viewId,
                            const std::string& dropped);

/// For a store write that stays on the view: the saved query is in the store while this lives, the unsaved one after.
class SavedQueryDuringWrite {
  public:
    SavedQueryDuringWrite(const UiDrawSession& d, Views& views);
    ~SavedQueryDuringWrite();
    SavedQueryDuringWrite(const SavedQueryDuringWrite&) = delete;
    SavedQueryDuringWrite& operator=(const SavedQueryDuringWrite&) = delete;

  private:
    Views& views_;
    std::string viewId_; ///< empty when there is no unsaved query
    std::string unsaved_;
};

} // namespace SmatchetViewsDashboardUiDetail
