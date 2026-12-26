# Leaving a view drops a query that was run but not saved

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-25
- **Status**: open

## What happened

A query run from the grid's search box, a filter chip or the Views editor is an unsaved edit of the view. It used to be written into the view by the next save of any view. Now `DropUnsavedQuery` (`SmatchetViewsDashboardUi_actions.cpp`) puts the saved query back before the app leaves the view, so the saved one is safe. The unsaved one is gone, and nothing asks about it or offers it back. Switching the view, focusing a pane of another view or tracker, and deleting the view all do this. So do the commands that change the view (`view.activate`, `view.next`, `view.previous`, `view.create`, and `view.update` with a query), also when they come from the command line or an MCP client.

The rule also rests on every such path calling `DropUnsavedQuery` or holding a `SavedQueryDuringWrite`. `Views::Save` writes whatever query the live view holds, so a new path that forgets it writes the unsaved query again.

## Concrete next action

Keep the unsaved query beside the store instead of inside its `ViewDefinition`, so `Views::Save` cannot write it, and remember it per view. A view the user returns to then shows its unsaved query and the Save / Discard strip again, and no question is needed.
