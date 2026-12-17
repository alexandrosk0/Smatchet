- 2026-11-25 · input-ux-w3-grid-spreadsheet · [debt] · P2 — Grid undo (Wave 3, S3) review leftovers: cross-pane Ctrl+Z, local-apply failures, offline test

Details:
The code-review of S3 (`SmatchetGridFieldEditPipeline.cpp`, `GridUndoPure.h`) left these Mediums and Lows, all recorded in
the plan's Deviations:

- *(Fixed by plan `grid-undo-claims-ctrl-z`: a focused grid claims Ctrl+Z, so a toast from another pane or surface is never undone by it.)*
- **A saved edit whose local apply failed is not undoable** (`SettleUndoChange(false)`), against "landed = saved online or
  queued offline" in `GridUndoPure.h`. Mark it landed, or list it as a deliberate exclusion.
- **Test gaps:** no bucket-E case for the undo conflict drop (`FilterUndoConflicts`: a cell changed after it was saved is left alone and a warning toast shows); no offline undo case (bucket A with `GlobalFakeNetwork()`, or the bucket-E offline lane) and nothing
  covering the real `RejectedValue` assignment in `ApplyCommitResultOnUiThread`; the bucket-E case seeds the feedback by
  hand.
- Lows: no `LOG_DEBUG` on the undo branches; a bulk undo job's "Saving N rows" / nothing-to-send toasts still say "Bulk edit: X";
  a reseeded editor that loses focus with no keystroke sends the rejected value again (`TicketFieldEditor.cpp`, the
  deactivated path); two quick edits of one cell capture the same pre-edit value, so the first Ctrl+Z skips back two steps.
- **Ctrl+Z with a menu or popup open still runs the newest toast** (`ResolveUndoShortcut`): the grid is not eligible then, so
  it claims nothing, and a popup that is not modal passes the toast's check. Older than the claim, and narrow.

Concrete next action:
The offline bucket-A case (the pane-scoped Ctrl+Z is done).

Status: open
Last-reviewed: 2026-11-28
