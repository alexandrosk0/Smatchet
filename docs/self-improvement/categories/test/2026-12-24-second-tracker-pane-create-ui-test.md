# No UI test creates an issue on a GitHub or Linear pane

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-24
- **Observed on**: Issue #2882 (tracker parity, slice S1)
- **Status**: open

## What happened

Creating an issue on GitHub or Linear was refused for lack of an issue type, and no test showed it. S1 fixes the create and pins it with HTTP and pipeline tests. The plan (`docs/plans/active/tracker-parity.md` § Verification) also promised a UI test, which needs the Windows UI-test build and was not written with S1.

## What would close it

A bucket-E case on the second-tracker pane (`tests/ui/two_tracker_panes.h`): fill the new-issue row with a title and no issue type, submit, and check that the create reaches that pane's tracker and the row appears.
