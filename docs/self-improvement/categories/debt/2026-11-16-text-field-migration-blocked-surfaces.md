- 2026-11-16 · input-ux-w2-text-field · [debt] · P2 — Text-field migration stopped at files other branches were editing

Details:
The shared text field (`Source/Core/include/Ui/SmatchetInput.h`, plan `docs/plans/input-ux-w2-text-field.md`)
shipped with Preferences (Tracker credential rows, templates, Annotate), the icon picker
and the toolbar editor migrated. These surfaces were left on raw `InputText` because their files were
held by another branch's plan-lock when it was written (no lock override was used):

- Suggestion popup for fields other than the view JQL editor (#10): `SmatchetViewsDashboardUi_widgets.cpp`.
- The tracker address and account buffers in `Source/Core/include/Ui/SmatchetUiSession.h` still go through
  `SmatchetInput::TextBuf` (fixed buffer, byte counter, select-all, trim), not `std::string`.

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
the grid inline edit (#36) stayed here then: Wave 3 (`docs/plans/shipped/input-ux-w3-grid-spreadsheet.md`) left it out.

2026-12-22 review: dictation no longer stands in the way: `SmatchetInput::Text` and `Multiline` take dictated text
(`DictationInsertionRouter::RegisterStringTarget`). So the composers still on a fixed buffer can move too: the
comment box, worklog description, AI composer, Quick Create and new-issue description. The comment box, the test
registry and both CMake test lists wait on the `att-w3-s7b-comments` plan-lock.

Dictated text goes in at the caret, or over the selection, in every `SmatchetInput` field, every routed `InputText`, the
long-text editor and the command palette search.

2026-12-25 review: the test moves are done (`tests/Core/SmatchetInputPure.test.cpp`, `tests/ui/text_field.test.cpp`,
`tests/ui/icon_picker.test.cpp`; the Preferences Email row stays in `tests/ui/tracker_first_run_setup.test.cpp`, whose
setup helpers it needs), so the notes above about them are history. The grid inline edit (#36) is done too: it edits a
`std::string` of any length, and its bullet is gone. No open PR edits the file of the suggestion popup (#10).

2026-12-26, after part C of `docs/plans/active/input-ux-leftover-30.md`: these are a growing `std::string` now: the
four lists of inherited fields, the Git commit repositories, the name of a view, the production keyword, the
Preferences search box and the command palette's arguments. The conflict resolver takes a long text whole (#112), so
its bullet is gone.

These use the shared field but keep a fixed buffer, and show a byte count near its end: the trackers' addresses and
account names, the assistant's addresses and `agents.md` paths, the changelist box in Annotate and the bulk export
path. Values that long are not expected there. A tracker field longer than its buffer does lose text: a Linear
workspace URL over 255 bytes in `config.json`, for example, is cut when Preferences opens, reads as unsaved, and Save
& Sync writes the cut one.

Also still on a fixed buffer: the tokens and API keys, the Quick Create summary (1,024 bytes), the assistant's model
names, the bulk import path and the other search boxes.

Also left: a rename can stay open without the caret when a key or a command brings another window of the same dock to
the front. Rename... on another row then focuses the window but not the field, because the field was already on screen
(`focusOnAppear`, `drawViewsEditorHeader`).

Findings #1, #2, #9 and #10 are Done in the audit with that scope. Of the composers in the 2026-12-22 review, the
comment box, the AI composer, and the Quick Create and new-issue descriptions are left.

Status: open
Last-reviewed: 2026-12-26
