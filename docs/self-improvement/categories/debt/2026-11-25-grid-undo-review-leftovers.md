- 2026-11-25 · input-ux-w3-grid-spreadsheet · [debt] · P2 — Grid undo (Wave 3, S3) review leftovers: cross-pane Ctrl+Z, local-apply failures, offline test

Details:
The code-review of S3 (`SmatchetGridFieldEditPipeline.cpp`, `GridUndoPure.h`) left these Mediums and Lows, all recorded in
the plan's Deviations:

- **Test gaps:** no bucket-E case for the undo conflict drop (`FilterUndoConflicts`: a cell changed after it was saved is
  left alone and a warning toast shows); no offline undo case; nothing covers the real `RejectedValue` assignment in
  `ApplyCommitResultOnUiThread` (the bucket-E cases seed the feedback by hand).
- Low: two quick edits of one cell capture the same pre-edit value, so the first Ctrl+Z skips back two steps.

Fixed 2026-12-22: the bulk undo toasts say Undone / Redone, taking an entry is logged, an untouched rejected value is not
sent again by a click away, and Ctrl+Z does nothing while a popup is open. A saved edit whose local apply failed stays not
undoable on purpose (`GridUndoPure.h` says why).

Concrete next action:
The offline bucket-A case.

Status: open
Last-reviewed: 2026-12-22
