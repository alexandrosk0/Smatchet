# The label picker reads the settings on every frame

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-28
- **Status**: open

## What happened

While the bulk label picker is open, `RefreshLabelSuggestions` (`SmatchetBulkFieldEditPopup.cpp`) asks `AppController::LatchPendingActionTargetForPane` on every frame. In a Linear pane that copies the whole configuration and hashes the API key. Right after a save of the settings the copy is gone, and the file is read on the UI thread. Found by reading; no stall was measured.

## Concrete next action

Let `TicketsSnapshotForTarget` take the pane's tracker from `AppController::LatchPaneBackend`, which reads no settings, and latch the full write target only when the edit is sent. A lint rule for the two latches and `ConfigManager::Load` inside `Draw*` functions would catch the next one.
