- 2026-11-27 · input-ux-w3-grid-spreadsheet · [debt] · P2 — Grid paste / fill down / Ctrl+Enter (Wave 3, S4) review leftovers: test gaps, block anchor, N single edits for a one-row block

Details:
The code-review of S4 (`SmatchetActiveProjectGridPaste.cpp`, `SmatchetGridBulkRequest.cpp`, `Ui/GridPastePure`) left
these, all recorded in the plan's Deviations (`docs/plans/shipped/input-ux-w3-grid-spreadsheet.md`). Its High (a
function over the line cap) and two Mediums (no cap on the cells of one paste; a number column took any text) were fixed
in the S4 PR.

- **Test gaps (Medium).** Nothing covers: the cell menu's Paste on a cell outside the range (`RunPaste` re-anchors on
  the clicked cell); read-only switched on while the confirm is open; the undo entry and toast of a single-cell paste; a
  components column whose rows span two projects; the confirm count of a multi-column paste; a full Ctrl+C then Ctrl+V
  of a date range through `LastGridCopy`; Ctrl+Enter from a whole-row selection; any offline case
  (`GlobalFakeNetwork()`).
- **A one-row block across N columns is N single edits**: N toasts and N undo entries. They share one group, so one
  Ctrl+Z takes the whole paste back.
- **Date detection differs between paste and copy** on purpose: a date-family field whose type is not a date is skipped
  by a paste.

Fixed 2026-12-22: the range's top-left anchor, the final blank line of another app's text, exponent numbers, the
Ctrl+Enter fallback for a hidden cell, the cap on fill down and Ctrl+Enter, one undo-recording rule for single and bulk
edits, and the parked write of a closed pane.

Concrete next action:
The bucket-E cases for the menu Paste outside the range, the date round trip and the multi-column confirm count.

Status: open
Last-reviewed: 2026-12-22
