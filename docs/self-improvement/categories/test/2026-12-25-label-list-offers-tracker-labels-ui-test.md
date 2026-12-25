# No UI test checks that the label list offers the tracker's own labels

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-25
- **Observed on**: Issue #3299 (tracker parity, slice S7)
- **Status**: open

## What happened

The label editor of a grid cell and the bulk edit window offered only labels that some loaded row uses. S7 adds the labels the field list carries (GitHub and Linear). Tests pin the field list; nothing opens the editor, because a UI test needs the Windows UI-test build.

## What would close it

A bucket-E case on a fixture whose field list has a label no row uses: it is offered in the cell's list and in the bulk edit window, and ticking it queues the full label set.
