# The New Issue row's description composer has no bucket-E case

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-11
- **Status**: open

## What happened

Slice S3 of `docs/plans/active/input-ux-w3-description-templates.md` put the composer bar (Template picker, Ctrl+P preview) on two hosts: Quick Create and the grid's New Issue row. `tests/ui/description_composer.test.cpp` covers Quick Create only. The row has its own key handling in `HandleDraftRowKeys` (`SmatchetNewIssueDraftUi.cpp`): Esc discards the draft and Ctrl+Enter submits it, and S3 made both work while the preview has the focus. The opus review of S3 found the preview-focus check first covered the whole grid window, so Esc in the grid filter or in the Template combo would have discarded the draft. It was fixed by scoping the check to the preview child, but only Quick Create's side is exercised by a test. The row needs a description column in the view and a draft row open, which the Quick Create test does not set up.

## Concrete next action

Add a bucket-E case beside the Quick Create ones (reuse the draft-row fixtures in `tests/ui/data_dependent_windows_smoke.test.cpp`: `RenderNewIssueDraftRow`, `RowDraftScope`). Open a draft row with a description column. Pick a template and check `FieldValues["description"]`. Turn the preview on with Ctrl+P and press Esc with the Template combo open: the combo closes and the draft stays. Then press Esc with the preview focused: the discard flow starts. Finally, Ctrl+P typed in the grid filter must not toggle the preview.
