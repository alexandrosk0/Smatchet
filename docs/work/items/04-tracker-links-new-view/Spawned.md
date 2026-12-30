# 04-tracker-links-new-view — Spawned work

## Bugs

- **An ordinary Linear view can show rows of another workspace** — fixed by #3441: the cache key now names the workspace.
- **Two servers on one host share their saved rows** — the cache key leaves out a server's port and path, so after a change from
  `host:8443` to `host:9443` a view can show an issue of the first server with the same key, and an edit of it goes to the
  second. The fix is a new cache key and a move of the stored rows. Read from the code, not reproduced; security review of S1.

## Backlog

- **Threat map entry for pasted and dropped links** — done in PR 2.
