#ifndef SMATCHET_GRID_LIST_EDIT_H
#define SMATCHET_GRID_LIST_EDIT_H

// The open tick-box dropdown of a grid cell (multi-select, components, labels) over SpreadsheetState::ListEdit: ticks
// collect while it is open and leave as one edit once it is gone, however it went (Enter, Esc, a click elsewhere, the
// cell scrolled away, the pane hidden). ImGui-free: the caller passes the ImGui frame number. UI thread.

#include <string>
#include <vector>

struct PendingFieldEdit;
struct SpreadsheetState;

namespace smatchet {
namespace gridlist {

/// Call each frame the dropdown of `key` (ticket.id + "::" + field.Id) draws. Returns the values to show ticked: what
/// was ticked since it opened, else `current`, which may still change while the options load. An edit another cell
/// left unfinished goes to `out`.
std::vector<std::string> OpenValues(SpreadsheetState& state, const std::string& key,
                                    const std::vector<std::string>& current, int frame,
                                    std::vector<PendingFieldEdit>& out);

/// A tick in the dropdown that is drawing: `edit` holds the whole new set of values. The first one also fixes what the
/// edit goes to and is compared with (its pane, its original value); a later one only replaces the values.
void Collect(SpreadsheetState& state, PendingFieldEdit edit);

/// Call once per frame after the grid drew: when the dropdown did not draw this frame, its edit goes to `out`, unless
/// the ticks ended where they started.
void FinishClosed(SpreadsheetState& state, int frame, std::vector<PendingFieldEdit>& out);

/// The same without waiting for the dropdown to go: its pane is being closed, or the app is.
void FinishNow(SpreadsheetState& state, std::vector<PendingFieldEdit>& out);

} // namespace gridlist
} // namespace smatchet

#endif // SMATCHET_GRID_LIST_EDIT_H
