- 2026-12-25 · orchestrator · [debt] · P3 — no test presses Ctrl+Enter in the Report a Bug dialog
  Details: `DrawActions` (`Source/Core/src/Ui/SmatchetBugReportUi.cpp`) submits when `ReadDialogKeys` reports Ctrl+Enter.
  `tests/ui/window_escape_keys.test.cpp` covers that dialog's Esc, and `DialogReadKeys` is covered through other
  dialogs, but nothing checks that Ctrl+Enter files this report once, or that it does nothing with an empty description
  or while a report is being sent. A test must not file a real report.
  Concrete next action: give the submit path a test seam that records the request instead of sending it, then add a
  bucket-E case for the three situations.
  Status: open
  Last-reviewed: 2026-12-25
