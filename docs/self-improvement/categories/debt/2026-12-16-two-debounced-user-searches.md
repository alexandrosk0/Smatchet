- 2026-12-16 · templates-s4 · [debt] · P3 — Two debounced user searches: the query box and the composer's people popup

Details:
`SmatchetAutocompleteUi.cpp` and `SmatchetComposerAssist.cpp` each debounce a user search, drop stale results and merge them
with the saved people. Both are bound to the pane they started from (`SearchUsersForBackendTyped`, the query box since
2026-12-22); the debounce and merge rules are still written twice.

Concrete next action:
Move the query box onto the due / merge rules in `Ui/ComposerMentionPure.h`, then delete its copy.

Status: open
Last-reviewed: 2026-12-22
