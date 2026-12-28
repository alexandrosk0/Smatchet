# 04-tracker-links-new-view — Spawned work

## Bugs

- **An ordinary Linear view can show rows of another workspace** — the cache key names the team, not the workspace, so after
  a change to a workspace with the same team key the old rows show until a sync; an edit made on one looks the issue up by
  its key in the new workspace. Read from the code, not reproduced; security review, round 1 (M4).

## Backlog

- **Threat map entry for pasted and dropped links** — `docs/security/attack-surface.md` has none; security review, round 1.
