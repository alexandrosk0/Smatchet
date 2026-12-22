# Tab-keys wave: two behaviours lack an automated test

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-14
- **Observed on**: the `tab-keys-wave` change (INPUT_UX_AUDIT #143-#146), found by its pre-commit code review.
- **Status**: open

## What happened

The wave ships with a pure-logic test for every gate and a bucket-E run (`GridPanes/TabKeys`) through the real key dispatch. Two behaviours are covered only indirectly:

1. **`pane.focus` and `pane.reopen` argument handling through the registry.** Not covered: the "exactly one of id, index or last" `ValidationError`, `NotFound` for an index past the last pane, refusing a reopen while a pane request is armed, and dropping a stale descriptor to try the next one. `RunOnUiThreadAsCommandResult` needs a live poster, so the handlers have no bucket-A harness; bucket E calls `pane.reopen` once, on the success path.
2. **`Ctrl+Tab` during a real in-grid cell edit.** `DurationInlineEdit/TextCell_CtrlTab` runs off-grid with `pane.next` turned off, so it pins only the editor's own key read. From reading the code, not from a run: with one tab the edit stays open, and with two or more the pane switch takes focus and commits the edit without moving the cell.

## Concrete next action

- Bucket E, in `grid_spreadsheet_keys.test.cpp`: start a cell edit, type, press Ctrl+Tab with one pane (the edit and the active column are unchanged), then with two panes (committed, column unchanged).
- Bucket E: dispatch `pane.focus` with no args, two args and an index past the last pane, and `pane.reopen` twice in one drain; assert the error kinds and that only one pane is added.
- Or add a poster stub that runs the closure inline, so these handlers get a bucket-A suite.
