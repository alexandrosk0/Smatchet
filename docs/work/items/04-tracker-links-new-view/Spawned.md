# 04-tracker-links-new-view — Spawned work

## Bugs

- **An ordinary Linear view can show rows of another workspace** — fixed by #3441: the cache key now names the workspace.
- **Two servers on one host share their saved rows** — the cache key leaves out a server's port and path, so after a change from
  `host:8443` to `host:9443` a view can show an issue of the first server with the same key, and an edit of it goes to the
  second. The fix is a new cache key and a move of the stored rows. Read from the code, not reproduced; security review of S1.

## Backlog

- **Field lists of a refused view** — a pane whose view of links belongs to another place still asks the configured server for its field
  lists, for Plane with the project of the view. Skip that request for a refused view. Security review of PR 2.
- **English texts of a view of links** — "returned none of the issues" and "could not be read" come from `PublishNamedIssues` in
  English, also in the French interface, as other warnings of the tracker clients do. The second leaves out issues that are gone.
- **Why an archived Linear issue left its view** — when its history cannot be read, the reason is "cause unknown", where it was "deleted or
  no longer visible". The row would have to carry `archivedAt`. Code review of PR 3.
- **Threat map entry for pasted and dropped links** — done in PR 2.
