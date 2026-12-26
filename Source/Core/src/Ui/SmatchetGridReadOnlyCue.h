#pragma once

#include <string>

struct ActiveProjectDrawCtx;
struct TicketGridColumn;

/// Call right after the item (or group) of a value cell; `allowed` is whether it takes edits, and then nothing shows.
/// Under the mouse a locked cell shows the not-allowed cursor and, after the usual delay, the reason, below any tooltip
/// the cell itself shows.
void DrawReadOnlyCellCue(const ActiveProjectDrawCtx& ctx, const TicketGridColumn& column, bool allowed);

/// The tooltip of a column header: how to sort, and for a locked column why its cells cannot be edited.
void DrawGridHeaderTooltip(const TicketGridColumn& column);

/// The lock at the right end of a locked column's header, left of the sort arrow. `headerMin` / `headerMax`: the
/// header's item rect. Draws nothing for other columns.
void DrawGridHeaderLock(const TicketGridColumn& column, float headerMinX, float headerMinY, float headerMaxX,
                        float headerMaxY);

#if defined(SMATCHET_BUILD_UI_TESTS)
/// The reason the cell tooltip showed on this frame or the one before; empty when none did.
std::string ReadOnlyReasonDrawnForTest();
#endif
