# The plan-lock checks ignore a lock whose date cannot be read

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-26
- **Observed on**: the review of layer PR #72
- **Status**: open

## What happened

`_lock-json.py lock-rows` prints one line per locked path: branch, time, slug, path, separated by tabs. When a claim has no readable `started` or `updated`, the time is empty. `_ltc_cover` in `lock-table-cache.sh` reads the line with `IFS=<tab> read`, and `read` folds two tabs in a row into one. The slug then lands in the time, the path lands in the slug, and the empty path makes the loop skip the line. An empty branch shifts the line the same way.

So such a lock covers nothing: not the edit guard, not the pre-push hook and not the `Plan-lock gate`. Reproduced with one row for `src/a.cpp`: `ltc_covering_slug` finds the lock when the time is set and finds nothing when it is empty.

The claim scripts always write a valid time, so this needs a claim written by hand or damaged. The merge-time note about a green gate older than a lock already names such a lock (it puts `?` in place of the empty time), but re-running the gate does not make it block.

## Concrete next action

Print a placeholder for an empty branch or time in `lock-rows`, and add bats cases to the lock-table suite for a row without a time (it must cover its path, at any cutoff) and one without a branch (it stays unattributable, as the comment above `_ltc_cover` says). Check the other readers of the rows (`plan-lock-gate.sh`, `merge-gates.sh`) for the empty time.
