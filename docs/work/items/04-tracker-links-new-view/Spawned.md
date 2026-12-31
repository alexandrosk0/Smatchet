# 04-tracker-links-new-view — Spawned work

## Bugs

- **An ordinary Linear view can show rows of another workspace** — fixed by #3441: the cache key now names the workspace.
- **Two servers on one host share their saved rows** — the cache key leaves out a server's port and path, so after a change from
  `host:8443` to `host:9443` a view can show an issue of the first server with the same key, and an edit of it goes to the
  second. The fix is a new cache key and a move of the stored rows. Read from the code, not reproduced; security review of S1.
- **Plane: a status or label picked for an issue of the view's second project is refused** — the lists of a view of links are those of
  the first key's project, and `ResolveNamesInPlace` (`PlaneIssueMutation.cpp`) refuses an id from another project. Nothing wrong is
  written. A fix: turn the picked id into its name and look that up in the issue's own project. Read from the code; review after
  implementation.
- **A link to a GitHub server at `<name>.ghe.com` is dropped without a word** — `GitHubWebHost` (`TrackerWebAddressPure.cpp`) does not map
  the API address `api.<name>.ghe.com` to its web address, so "open in browser" is wrong there too. Read from the code; review after
  implementation.

## Backlog

- **Field lists of a refused view** — a pane whose view of links belongs to another place still asks the configured server for its field
  lists, for Plane with the project of the view. Skip that request for a refused view. Security review of PR 2.
- **English texts of a view of links** — "returned none of the issues" and "could not be read" come from `PublishNamedIssues` in
  English, also in the French interface, as other warnings of the tracker clients do. The second leaves out issues that are gone.
- **Why an archived Linear issue left its view** — when its history cannot be read, the reason is "cause unknown", where it was "deleted or
  no longer visible". The row would have to carry `archivedAt`. Code review of PR 3.
- **A pane is matched to its requested view by the view's id alone** — `ViewIsForRequestedPane` (`SmatchetGridPaneWindows_detail.cpp`)
  does not compare the tracker. It came with #3536, not with this item. Also test it with GitHub and Linear links, as
  `ViewPickedWhilePaneIsRequested_PaneKeepsTheLinks` does for Jira. Code review of PR 2.
- **One comment still says "Jira link gesture"** — `SeedNewPaneOwnedTicketIds` in `AppController.h`. Code review of PR 3.
- **Offline, a pasted GitHub link opens an empty pane when Preferences spell the repository in another case than GitHub** — saved rows
  are looked up by exact id. The first online answer puts it right. Accepted in the design; review after implementation.
- **Two UI cases** — a paste with a GitHub pane focused (A4), and a view reopened after its place changed (A13). The rules are covered
  by unit and scripted-server tests. Review after implementation.
- **The live checks (A12)** — the steps are in
  `docs/self-improvement/categories/test/2026-12-30-tracker-links-live-qa-not-run.md`.
- **Threat map entry for pasted and dropped links** — done in PR 2.
