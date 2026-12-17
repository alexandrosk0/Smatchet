- 2026-12-16 · templates-s4 · [debt] · P3 — Two debounced user searches: the query box and the composer's people popup

Details:
`SmatchetAutocompleteUi.cpp` and `SmatchetComposerAssist.cpp` each debounce a user search, drop stale results and merge them
with the saved people. The composer's search is bound to the pane it latched (`SearchUsersForBackendTyped`); the query box's is
not.

Concrete next action:
Move the query box onto `SearchUsersForBackendTyped` and the due / merge rules in `Ui/ComposerMentionPure.h`, then delete its copy.

Status: open
Last-reviewed: 2026-12-16
