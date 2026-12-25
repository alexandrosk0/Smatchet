- 2026-11-16 · input-ux-w2-text-field · [debt] · P2 — Text-field migration stopped at files other branches were editing

Details:
The shared text field (`Source/Core/include/Ui/SmatchetInput.h`, plan `docs/plans/input-ux-w2-text-field.md`)
shipped with Preferences (Tracker credential rows, templates, Annotate), the icon picker
and the toolbar editor migrated. These surfaces were left on raw `InputText` because their files were
held by another branch's plan-lock when it was written (no lock override was used):

- Grid inline text edit, 512 B buffer, commit refused when the stored value is longer (#36):
  `Source/Core/include/SpreadsheetState.h` (`EditBuffer`) and `Source/Core/src/TicketFieldEditor.cpp`.
- Suggestion popup for fields other than the view JQL editor (#10): `SmatchetViewsDashboardUi_widgets.cpp`.
- Every buffer that lives in `Source/Core/include/Ui/SmatchetUiSession.h` still goes through
  `SmatchetInput::TextBuf` (fixed buffer, byte counter, select-all, trim), not `std::string`: the
  Preferences search box (64 B, #2) and the tracker credential buffers.
- Offline conflict resolver: `conflictResolveBuf` (64 KiB / 8 KiB, #112) is in `SmatchetUiSession.h`.

Concrete next action:
When those files are free, migrate each surface above to `SmatchetInput::Text` and delete the matching bullet here.

2026-11-20 review: the plan-locks are gone, and the view rename (#5) landed
(`SmatchetViewsDashboardUi.cpp`, input UX Wave 2 lock-deferrals PR). Of what is left, these wait on open PRs:
`tests/CMakeLists.txt`, `SmatchetUiSession.h` and `TicketFieldEditor.cpp` (all three edited by #2452). Since #2440
merged, `tests/ui/CMakeLists.txt`, `tests/ui/ui_tests_registry.cpp` and `SmatchetLocalization.cpp` are free,
so the bucket-E moves and the icon-name message (#125) can go. So can the labels editor (#4), the picker filter
focus (#3) and the suggestion popup (#10): no open PR touches their files.

2026-11-24 review: the labels editor (#4) and the picker filter focus (#3) were already done by the shared dropdown
(#2432: `FilterDropdown.cpp` `FinishEvent` clears the filter after an Add and keeps the caret in a tick-box list;
`tests/ui/filter_dropdown.test.cpp` covers it), and the icon-name message (#125) shipped
(`docs/plans/shipped/input-ux-w2-surface-leftovers.md`); their bullets are gone. `SmatchetUiSession.h` is held by
the `bulk-status-allowed-transitions` plan-lock and `tests/CMakeLists.txt`, `tests/ui/CMakeLists.txt` and
`tests/ui/ui_tests_registry.cpp` by `input-ux-w3-grid-s2`, so the test moves and the session buffers still wait;
the grid inline edit (#36) stays here: Wave 3 (`docs/plans/shipped/input-ux-w3-grid-spreadsheet.md`) left it out.

2026-12-22 review: dictation no longer stands in the way: `SmatchetInput::Text` and `Multiline` take dictated text
(`DictationInsertionRouter::RegisterStringTarget`). So the composers still on a fixed buffer can move too: the
comment box, worklog description, AI composer, Quick Create and new-issue description. The comment box, the test
registry and both CMake test lists wait on the `att-w3-s7b-comments` plan-lock.

Dictated text goes in at the caret, or over the selection, only in fields on a fixed buffer. A `std::string` field
gets it at the end (`SmatchetLocalizedImGui::TakeDictatedText`), and so do the long-text editor and the command palette
search, which register their buffer without a caret (`TicketFieldEditor_Modal.cpp`, `CommandPaletteUi.cpp`). Give the
string fields the caret before the composers move, or the composers lose it. The palette also registers without an item
id, so while the AI panel is a hidden dock tab the router falls back to the AI input and the palette gets nothing;
registering it with its id fixes that.

2026-12-25 review: the test moves are done (`tests/Core/SmatchetInputPure.test.cpp`, `tests/ui/text_field.test.cpp`,
`tests/ui/icon_picker.test.cpp`; the Preferences Email row stays in `tests/ui/tracker_first_run_setup.test.cpp`, whose
setup helpers it needs), so the notes above about them are history. #2824 and #2835, which edited the surfaces, are
merged. Start with the grid inline edit once #3338 (`SpreadsheetState.h`, `TicketFieldEditor.cpp`) is merged. No open
PR edits the file of the suggestion popup (#10).

2026-12-25 review, session buffers: the view name is a `std::string` now (`viewNameText`; a name over 127 bytes was cut by a
rename, also by Esc), and the rename latch is on `UiDrawSession`. The four lists of fields a new issue inherits (cut at
511 bytes by Save & Sync), the commit repos and the production group keyword are `std::string` too. What stays on a
fixed buffer in Preferences holds short values: the search box, addresses, account names and keys (512 B). The Views
editor's query buffer still cuts at 511 bytes: Issue #3281.

Status: open
Last-reviewed: 2026-12-25
