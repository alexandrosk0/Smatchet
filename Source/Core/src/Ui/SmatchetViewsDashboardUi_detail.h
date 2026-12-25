#pragma once

#include "Views.h"
#include "Tracker/TrackerBackendKind.h"
#include "TrackerFieldSchema.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

struct Keybinding;

class AppController;
struct UiDrawSession;
struct JqlEditorState;

namespace SmatchetViewsDashboardUiDetail {

/// True for the six core tracker field ids that the Fields tab pins into its
/// "Basic fields" group (everything else is a system or custom field). Pure —
/// no ImGui / no session state — so it is bucket-A testable in isolation.
inline bool IsBasicFieldId(const std::string& id) {
    return id == "summary" || id == "assignee" || id == "priority" || id == "status" || id == "created" ||
           id == "updated";
}

/// Friendly label for a column-order key. "id" renders as "ID"; a "field:<id>"
/// key resolves against the catalog to "<Name> (<id>)", falling back to the bare
/// id when the field is absent; any other key passes through unchanged. Pure.
inline std::string PrettyColumnLabel(const std::string& key, const std::vector<TrackerField>& fields) {
    if (key == "id") {
        return "ID";
    }
    if (key.rfind("field:", 0) == 0) {
        const std::string fieldId = key.substr(6);
        auto it = std::find_if(fields.begin(), fields.end(), [&](const TrackerField& f) { return f.Id == fieldId; });
        if (it != fields.end()) {
            return it->Name + " (" + it->Id + ")";
        }
        return fieldId;
    }
    return key;
}

/// Stable ordering for two fields: by display Name, then by Id; a null pointer
/// sorts last. Matches the comparator the Fields tab uses to order its system /
/// custom groups. Pure.
inline bool FieldSortLess(const TrackerField* lhs, const TrackerField* rhs) {
    if (!lhs || !rhs) {
        return lhs != nullptr;
    }
    if (lhs->Name != rhs->Name) {
        return lhs->Name < rhs->Name;
    }
    return lhs->Id < rhs->Id;
}

/// Result of partitioning the available-field catalog for the Fields tab.
/// `visible` keeps catalog order (search-filtered); the three group vectors are
/// sorted via FieldSortLess for system / custom, while basic keeps catalog order.
struct CategorizedFields {
    std::vector<const TrackerField*> visible;
    std::vector<const TrackerField*> system;
    std::vector<const TrackerField*> custom;
    std::vector<const TrackerField*> basic;
};

bool ContainsCaseInsensitive(const std::string& text, const std::string& needle);

/// Partition `fields` into visible / system / custom / basic groups against the
/// case-insensitive `searchNeedle` (matched on Id or Name). System and custom
/// groups are sorted by FieldSortLess; visible + basic keep catalog order. Pure
/// (no ImGui / no session state) — bucket-A testable.
inline CategorizedFields CategorizeAvailableFields(const std::vector<TrackerField>& fields,
                                                   const std::string& searchNeedle) {
    CategorizedFields out;
    for (const auto& field : fields) {
        if (!ContainsCaseInsensitive(field.Id, searchNeedle) && !ContainsCaseInsensitive(field.Name, searchNeedle)) {
            continue;
        }
        out.visible.push_back(&field);
        if (field.IsCustom) {
            out.custom.push_back(&field);
        } else if (IsBasicFieldId(field.Id)) {
            out.basic.push_back(&field);
        } else {
            out.system.push_back(&field);
        }
    }
    std::sort(out.system.begin(), out.system.end(), FieldSortLess);
    std::sort(out.custom.begin(), out.custom.end(), FieldSortLess);
    return out;
}

inline std::string JoinCsvLocal(const std::vector<std::string>& values) {
    std::string out;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i != 0)
            out += ", ";
        out += values[i];
    }
    return out;
}

inline std::vector<std::string> ParseCsv(const std::string& csv) {
    std::vector<std::string> result;
    std::string current;
    for (char ch : csv) {
        if (ch == ',') {
            size_t start = 0;
            size_t end = current.size();
            while (start < end && (current[start] == ' ' || current[start] == '\t'))
                ++start;
            while (end > start && (current[end - 1] == ' ' || current[end - 1] == '\t'))
                --end;
            if (end > start) {
                result.push_back(current.substr(start, end - start));
            }
            current.clear();
        } else {
            current.push_back(ch);
        }
    }

    size_t start = 0;
    size_t end = current.size();
    while (start < end && (current[start] == ' ' || current[start] == '\t'))
        ++start;
    while (end > start && (current[end - 1] == ' ' || current[end - 1] == '\t'))
        --end;
    if (end > start) {
        result.push_back(current.substr(start, end - start));
    }
    return result;
}

/// Truncating copy into a fixed char buffer. Returns true when the source fit;
/// false when it was clipped at N-1 bytes (mid-token loss). Callers that copy a
/// CSV selection MUST treat a false return as data loss — the selected-field set
/// is the source of truth (#views-field-uncheck), the buffer is display-only.
template <size_t N> inline bool CopyStringToBuffer(char (&dst)[N], const std::string& str) {
    static_assert(N > 0, "CopyStringToBuffer requires a non-empty char array");
    std::memset(dst, 0, N);
    const size_t cap = N - 1;
    const size_t n = (std::min)(str.size(), cap);
    if (n > 0)
        std::memcpy(dst, str.data(), n);
    return str.size() <= cap;
}

inline bool ContainsCaseInsensitive(const std::string& text, const std::string& needle) {
    if (needle.empty())
        return true;
    auto toLower = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
    std::string loweredText(text.size(), '\0');
    std::string loweredNeedle(needle.size(), '\0');
    std::transform(text.begin(), text.end(), loweredText.begin(), toLower);
    std::transform(needle.begin(), needle.end(), loweredNeedle.begin(), toLower);
    return loweredText.find(loweredNeedle) != std::string::npos;
}

inline std::vector<std::string> ToSortedVector(const std::unordered_set<std::string>& values) {
    std::vector<std::string> result(values.begin(), values.end());
    std::sort(result.begin(), result.end());
    return result;
}

/// Serialize a selected-field id set to the canonical sorted CSV form. Pure;
/// the inverse of DeserializeSelectedFields. Round-trips losslessly regardless
/// of count, so a large selection survives set -> CSV -> set with no drop
/// (#views-field-uncheck — the fixed 1024-byte buffer truncation that this fix
/// removes from the authority path). Bucket-A testable.
inline std::string SerializeSelectedFields(const std::unordered_set<std::string>& selectedFieldSet) {
    return JoinCsvLocal(ToSortedVector(selectedFieldSet));
}

/// Parse a CSV field list back into an id set. Pure; inverse of
/// SerializeSelectedFields. Bucket-A testable.
inline std::unordered_set<std::string> DeserializeSelectedFields(const std::string& csv) {
    std::unordered_set<std::string> out;
    for (const auto& id : ParseCsv(csv)) {
        out.insert(id);
    }
    return out;
}

/// Consume-once apply of a deferred view-create latch onto the views store
/// (UiDrawSession::viewsPendingCreate — see the latch docs there; Pillar 3 crash
/// fix). Creates + activates the payload view and resets the latch. Returns the
/// new active view, or null when the latch was not set. Pure with respect to
/// ImGui / session state — bucket-A testable (tests/Core/ViewsPendingCreate.test.cpp).
inline const ViewDefinition* ApplyPendingViewCreateCore(Views& viewState, bool& requested, ViewDefinition& payload) {
    if (!requested) {
        return nullptr;
    }
    requested = false;
    viewState.Create(payload);
    payload = ViewDefinition();
    return viewState.GetActiveView();
}

/// View-delete Undo (docs/plans/input-ux-w2-view-delete-undo.md): the ids of the panes that show `viewId`,
/// taken before the delete. `Panes` is any container of items with string `id` and `viewId` members
/// (GridPane in the app). Pure — bucket-A testable (tests/Core/ViewsPendingCreate.test.cpp).
template <typename Panes> std::vector<std::string> PaneIdsShowingView(const Panes& panes, const std::string& viewId) {
    std::vector<std::string> ids;
    if (viewId.empty()) {
        return ids;
    }
    for (const auto& pane : panes) {
        if (pane.viewId == viewId) {
            ids.push_back(pane.id);
        }
    }
    return ids;
}

/// View-delete Undo: whether the restored view becomes the active one. The active view is the focused pane's
/// view, so it does when the pane focused now is one that showed the deleted view (`paneIds`), even if focus
/// moved there during the Undo window. It also does when the deleted view was the active one (`wasActive`) and
/// focus is still on the pane focused at the delete (`focusedAtDelete`): in mobile mode the focused pane's
/// `viewId` only follows the active view while the grid draws, so `paneIds` can miss it. It does not when focus
/// moved to a pane that showed another view. With no focused pane in `panes`, `wasActive` decides. Pure.
template <typename Panes>
bool RestoredViewTakesFocus(const Panes& panes, const std::string& focusedPaneId, const std::string& focusedAtDelete,
                            const std::vector<std::string>& paneIds, bool wasActive) {
    bool focusedExists = false;
    for (const auto& pane : panes) {
        if (!focusedPaneId.empty() && pane.id == focusedPaneId) {
            focusedExists = true;
            break;
        }
    }
    if (!focusedExists) {
        return wasActive;
    }
    if (std::find(paneIds.begin(), paneIds.end(), focusedPaneId) != paneIds.end()) {
        return true;
    }
    return wasActive && focusedPaneId == focusedAtDelete;
}

/// What a view-delete Undo needs to put grid panes back: the panes that showed the view, its tracker bucket,
/// the deleted id, the view the panes fell back to, and the restored view's id (new when the old one was taken).
struct PaneRestoreTarget {
    std::vector<std::string> PaneIds;
    std::string BackendKey;
    std::string DeletedId;
    std::string FallbackId;
    std::string RestoredId;
};

/// View-delete Undo: bind the panes in `PaneIds` back to the restored view. In the frame after the delete each
/// fell back to the view active then (SmatchetUI::resolvePaneView), so they no longer name it. Only panes of
/// `BackendKey` that still show the deleted id or that fallback are touched (a pane the user switched to
/// another view since stays there), and never the focused pane, which follows the active view. Returns true
/// when a pane changed (the caller arms the panes save). `Panes` items need string `id`, `backendKey`, `viewId`.
template <typename Panes>
bool RebindPanesToRestoredView(Panes& panes, const std::string& focusedPaneId, const PaneRestoreTarget& target) {
    bool changed = false;
    for (auto& pane : panes) {
        if (pane.id == focusedPaneId || pane.backendKey != target.BackendKey || pane.viewId == target.RestoredId) {
            continue;
        }
        if (pane.viewId != target.DeletedId && pane.viewId != target.FallbackId) {
            continue;
        }
        if (std::find(target.PaneIds.begin(), target.PaneIds.end(), pane.id) != target.PaneIds.end()) {
            pane.viewId = target.RestoredId;
            changed = true;
        }
    }
    return changed;
}

/// DR13b — resolve a view's display name by id from the store, for the delete-confirm prompt +
/// toast (the target may not be the active view). Returns `fallback` when the id is absent. Pure —
/// bucket-A testable.
inline std::string FindViewName(const ViewsStore& store, const std::string& id, const std::string& fallback) {
    for (const auto& view : store.Views) {
        if (view.Id == id) {
            return view.Name;
        }
    }
    return fallback;
}

void SyncWithCurrentView(AppController& app, UiDrawSession& d, const ViewsStore& store, bool pushHistory);

/// True when the pre-edit snapshot was taken of `view`, a view of the loaded tracker. Ids repeat across trackers.
bool QuerySnapshotIsOf(const UiDrawSession& d, const ViewDefinition* view);
/// Ends an unsaved query edit: the edited view gets its confirmed query back, in whichever tracker's bucket it is, and
/// the strip goes. Called before another view or tracker takes over. True when a query was put back; the rows of the
/// pane it was applied in then still answer the dropped one.
bool DropUnsavedQuery(UiDrawSession& d, Views& views);
/// Writes the views file with the saved query of a view whose shown one is not saved. False, and nothing is written,
/// when the pre-edit snapshot is not of the active view.
bool SaveViewsKeepingConfirmedQuery(UiDrawSession& d, Views& views);
/// After a Views mutation that leaves an unsaved query on screen (it wrote the whole store, that query included):
/// writes the file again with the saved one. Nothing to do when no query is unsaved.
void KeepUnsavedQueryOutOfFile(UiDrawSession& d, Views& views);
/// Makes view `id` the active one, ending an unsaved query first (with a notice). Every switch goes through here:
/// Views::Activate alone saves every view as it stands, an unsaved query included. False when there is no such view.
bool SwitchToView(UiDrawSession& d, Views& views, const std::string& id);
/// The notice that a view shows its saved query again.
void NotifyUnsavedQueryDropped();
/// Every pane that shows `view` of the loaded tracker applies its sort rules on its next draw.
void FlagSortSpecsOfView(UiDrawSession& d, const ViewDefinition& view);

/// Loads the Views editor's draft and its text buffers from a saved view, dropping any edit in progress.
void LoadBuffersFromView(UiDrawSession& d, const ViewDefinition& view);

/// Brings the draft in line with the active view before anything reads it (a view switch reloads it, else it is
/// rebased), keeping what the user edited.
void SyncViewsEditorDraft(UiDrawSession& d, const ViewDefinition& active);

/// Snapshot the active view's full ViewDefinition into UiDrawSession on the first transition
/// into dirty state. GRID-side only now (column-view-save-simplification): layout
/// (widths/order/sort/hide-parents/story-group) autosaves and never snapshots; the sole
/// remaining caller is applyQueryToPaneView (the unsaved-QUERY strip's Discard button
/// reverts to this). The Views editor has no snapshot at all — its Discard just reloads the
/// draft from the store. Cheap to call every frame — bails fast if already snapshotted.
void SnapshotActiveViewIfNeeded(UiDrawSession& d, const ViewDefinition& view);

/// Embedded JQL editor for the Filter tab — input + clear + autocomplete
/// popup. The surrounding tab provides its own label and "open in browser"
/// chrome. The popup is drawn as part of this call. `drawProjectPill` appends
/// the project-scope pill beneath the bar (dashboard only — a transient-search caller
/// passes false; the pill is hard-bound to the dashboard's viewJqlEditor).
/// `hint`: optional InputTextWithHint placeholder (a search surface states what it
/// searches); null keeps the plain InputText used by the dashboard editor.
void DrawJqlQueryEditorEmbedded(AppController& app, UiDrawSession& d, JqlEditorState& st, bool drawProjectPill = true,
                                const char* hint = nullptr);

/// Horizontal splitter (vertical divider line). *widthLeft is the left-pane width
/// in pixels, updated on drag. Returns true on the frame a drag that moved it ends: the caller saves the width.
bool DrawHorizontalSplitter(const char* id, float* widthLeft, float minLeft, float maxLeft);

/// Renders a drag handle glyph (vertical dots) sized to a row of frame-height,
/// changes the cursor on hover, and treats subsequent same-row item as a drag
/// source for the payload type "VIEWS_REORDER_ROW" carrying the row index.
void DrawDragHandle(const char* id, int rowIndex, const char* payloadType);

/// The words after "Column order": how to move a row, with the keys now bound to ui.list.move_up / move_down. Only the
/// drag is named when one of them has no key.
std::string ColumnOrderHint(const std::vector<Keybinding>& bindings);

/// Begins a drag-and-drop target on the previously drawn item that accepts the
/// "VIEWS_REORDER_ROW" payload and reorders entries in `order` accordingly.
/// Also takes ui.list.move_up / ui.list.move_down for the focused row when keyboardFocusRow ==
/// rowIndex, swapping with neighbour and updating *keyboardFocusRow.
/// Returns true if the order was mutated this frame (caller can mark dirty).
bool HandleRowReorder(int rowIndex, std::vector<std::string>& order, int* keyboardFocusRow, const char* payloadType);

/// Auto-scroll the current scrollable window when a drag-drop payload is in flight and
/// the mouse hovers near the top or bottom edge. Call once per frame inside the
/// BeginChild block of any list that accepts drag-reorder.
void TickDragDropAutoScroll();

} // namespace SmatchetViewsDashboardUiDetail

// Shared per-frame state for the drawViewsDashboardWindow section helpers (function-size
// decomposition). SmatchetUI::buildViewsCtx makes it once per frame, action closures included, so the
// tab bodies stay layout-only; it is passed by reference into each section helper.
struct ViewsDashboardDrawCtx {
    AppController& app;
    UiDrawSession& d;
    const ViewsStore& store;
    const ViewDefinition* activeView;
    // Sidebar layout, computed once in the orchestrator and consumed by drawViewsSidebar.
    float sidebarWidth;
    std::function<void()> applyAndSync;
    std::function<void()> discardChanges;
    std::function<void()> createNewView;
    std::function<void(const std::string&)> requestActivate;
    std::function<void(const std::string&)> activateView;
};
