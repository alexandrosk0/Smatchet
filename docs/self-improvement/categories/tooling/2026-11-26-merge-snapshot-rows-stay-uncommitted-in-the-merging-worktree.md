# A merge-snapshot row stays uncommitted in whichever worktree armed the merge

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-26
- **Observed on**: PR #2423, #2431, #2436, #2447, #2485, #2488, #2492, #2497, #2498: each had a complete row in a worktree's working copy and none on `develop` (2026-11-26). Related, archived in `applied-2026-06.md`: `merge-snapshot-ledger-uncommitted-on-shared-tree-loss-risk`. Later the same day: #2382 and #2519, in the [backfill entry](../../postmortems.md#2026-11-26--pr-2367-2373-2377-2383-2388-2393-2399-2519--override-cr-out-of-band-on-all-eight-with-cr-dispositioncr-auto-review-disabled). On 2026-11-28 `develop` lacked rows for 34 merges: six sat uncommitted in two worktrees (#2480, #2516, #2528, #2530, #2531, #2541), and seven came from a session poller that calls `gh pr merge` and writes no row. Later that day `develop` also lacked rows for #2547, #2552, #2554, #2555, #2556, #2557, #2559, #2562, #2564 and #2565. On 2026-11-29 it lacked rows for #2561, #2563, #2566, #2567, #2568, #2570, #2571, #2572, #2573 and #2574; the rows for #2563 and #2567 sat uncommitted in one worktree. On 2026-12-05 `develop` lacked rows for 33 merges between #2569 and #2626; the rows for #2575, #2589 and #2609 sat uncommitted in worktrees, and #2618 was merged by a session poller that writes no row.
- **Status**: open

## What happened

`develop` had no snapshot row for 21 PRs merged between 2026-11-13 and 2026-11-26. For nine of them the merge actor had written the row (`mergeActor: orchestrator-automerge`, with `crState`), but only into the `docs/self-improvement/merge-snapshots.jsonl` working copy of the worktree it ran from: `awaiting-instructions-4d76da`, `review-other-sessions-5e4cdd`, `views-grid-ui-issues-7f7751`, `quizzical-franklin-25dc39` and `sharp-maxwell-2d04ea`. Nobody committed them. Removing or resetting any of those worktrees would have dropped the rows, and a backfill would then record `redChecks` from the live rollup instead of the decision instant.

## Why

The writer appends to a file in the caller's tree and stops there. Getting the row to `develop` is a separate manual step that the session which armed the merge often never takes, and the `merge-snapshot holes` nudge reads `develop` only, for a 6 h window.

## Proposed fix

Make the harvest find stranded rows: a `git-janitor` step (and the SessionStart nudge) that reads `git diff HEAD -- docs/self-improvement/merge-snapshots.jsonl` in every `git worktree list` entry and reports rows whose `pr` + `mergeCommit` are absent from `origin/develop`, so the next ledger PR copies them instead of backfilling. The worktree removal paths should refuse, or save the rows first, when such a row exists. Pin it with a bats case over a fixture repo with one linked worktree holding an uncommitted row.

**Enumerator + replay**: the loop above, over this host's worktrees on 2026-11-26, yields the nine PRs listed, plus a row for #2382 (merged 2026-11-03), which is also absent from `develop`.
