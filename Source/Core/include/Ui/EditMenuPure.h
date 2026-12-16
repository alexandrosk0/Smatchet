// EditMenuPure.h — which items of the Edit menu are on, as a pure function (input UX audit #159).
//
// The Edit menu acts on the focused grid pane and runs the same code as the grid's keys (undo / redo through
// `UndoNewestGridEntry` / `RedoNewestGridEntry`, Cut / Paste through `SpreadsheetState::BulkCommand`), so an item is on
// exactly when its key would do something. Header-only, no ImGui, no AppController.
#pragma once

namespace smatchet {
namespace ui {

struct EditMenuInputs {
    bool PaneDrawn = true;                 // the pane's window drew its body last frame (a hidden dock tab did not)
    bool GridHasCells = false;             // the focused pane shows at least one row and one column
    bool HasSelectionOrActiveCell = false; // a range, a row selection or an active cell exists in that pane
    bool ReadOnlyMode = false; // writes are off: the keys answer with a read-only toast, the menu greys the item
    bool HasUndoEntry = false; // the pane's undo stack is not empty
    bool HasRedoEntry = false; // the pane's redo stack is not empty
    bool HasSelection = false; // a range or a row selection (Copy needs one; Cut and Paste also take the active cell)
};

struct EditMenuState {
    bool Undo = false;
    bool Redo = false;
    bool Cut = false;
    bool Copy = false;
    bool Paste = false;
    bool SelectAll = false;
};

inline EditMenuState ComputeEditMenuState(const EditMenuInputs& in) {
    EditMenuState s;
    // Cut and Paste leave a request the pane's own draw consumes; a pane that is not drawn would keep it for later.
    const bool writable = in.PaneDrawn && in.GridHasCells && !in.ReadOnlyMode;
    s.Undo = !in.ReadOnlyMode && in.HasUndoEntry;
    s.Redo = !in.ReadOnlyMode && in.HasRedoEntry;
    s.Cut = writable && in.HasSelectionOrActiveCell;
    s.Paste = writable && in.HasSelectionOrActiveCell;
    s.Copy = in.GridHasCells && in.HasSelection;
    s.SelectAll = in.GridHasCells;
    return s;
}

} // namespace ui
} // namespace smatchet
