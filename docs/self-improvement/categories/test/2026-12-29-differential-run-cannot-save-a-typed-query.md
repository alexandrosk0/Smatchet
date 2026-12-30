# No release gate compares what view.save_active and view.save_as_new do when they save

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

`view.save_active` and `view.save_as_new` save a query that was typed into the grid's search box and is not saved yet. The only code that puts a view into that state is the search box itself (`SmatchetUI::applyQueryToActiveView` in `Source/Core/src/Ui/SmatchetGridSearchUi.cpp`); no command does. The differential run of release gate R5 (`scripts/publish/differential-run.py`) drives a build through commands only, so it cannot give these two their precondition.

The script therefore sends both and holds them to the refusal they document ("The active view has no unsaved query change."). Every report prints them as `REFUSAL ONLY`. What a successful save writes to the views file, sends to the tracker or answers is compared by no release gate: a regression there passes R5.

## Proposed change

One of two, and the first is a product decision:

1. A command that sets the active view's query as the search box does (the unsaved state included). The script then types a query, saves it both ways and compares the views file. Needs the owner's yes, because it adds to the command surface.
2. A bucket-E step (the UI test engine types into the search box, then Ctrl+S and Ctrl+Shift+S) that pins the saved view. It covers the candidate only, not the comparison with the previous release.

Until then the `REFUSAL ONLY` lines of the report are the record of the gap.
