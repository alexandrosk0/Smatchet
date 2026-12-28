# The "Take over unsent changes" row: no drawn test, no busy cue

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-28
- **Status**: open
- **Last-reviewed**: 2026-12-28

## What happened

The review of the fix for #3454 and #3460 left three small points:

1. **No test draws the row.** `DrawOlderQueueRow` (`Source/Core/src/Ui/SmatchetPreferencesUi_General.cpp`) offers the changes an older version queued. `AppControllerStartupCacheOpen.posix.test.cpp` covers the status and the function the click calls, but a change that stops the row from being drawn would pass every test, and the user would not be told of the changes.
2. **The button stays enabled while a take-over runs.** A second click only gives the toast "The local cache is busy" (`takingOverOlderQueues_` refuses it, tested), and nothing on the row says that the first one is at work.
3. **A misplaced comment.** In `LocalCacheLocationMigration.h` the comment of `CopyLegacyCacheForQueues` sits above the comment of `IsReadOnlyFolder`.

## Proposed change

A UI-engine (bucket-E) test that opens Preferences > General with an older file holding two queued changes, sees the row, clicks it and sees the row go. With it, disable the button and show a short text (English and French) while the take-over runs, and move the comment.
