# The upgrade matrix has no Linear row

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-27
- **Status**: open
- **Last-reviewed**: 2026-12-31 (all five items done; the Linear row has run with Linux builds, not yet with real installers on the Windows lane)

## What happened

Release gate R3 ([plan](../../../plans/shipped/release-gate-r3-upgrade-matrix.md)) has the old build queue two offline creates and checks that the new build keeps and replays them. `develop` then gained `queued_account` on `pending_field_edits` and `pending_field_edits_dead` (#3409), added to an existing cache file with `AddColumnIfMissing`. The matrix reads every `pending_*` table, so it does not break; but the data set leaves those two tables empty, so that column migration was never run on a row an older build wrote (it is since item 1 was done).

Four related gaps, all found while answering reviews of the R3 pull request:

1. **No queued field edit.** Done 2026-12-31. Each upgrade, downgrade and rollback row now queues one edit of a summary with the tracker out of reach, and checks that it is kept and that it is sent once, with the value that was queued. In 0.6.9 and 0.7.0 only the grid queues an edit, so the matrix uses `debug.grid.edit-burst` with `count=1` there; a current build queues it with `ticket.set_field`, and its `edit-burst` reaches no queue. Those two old builds queue the edit only when the tracker has served its field list in that session, so the Jira stand-in serves one and the matrix waits for the request before it takes the tracker down. Tried with Linux builds of 0.6.9, 0.7.0 and `develop`, and on Windows from 0.6.9 to 0.7.0 with the published installers (the pull-request lane, 2026-12-31).
2. **No Linear row.** Done 2026-12-31: one row per release (`linear_row`) on the Linear stand-in of the differential run. The old build queues two creates offline; the candidate must list them unchanged, answer `offline.replay_now` with `held-rows`, send nothing with the tracker in reach, and still hold both in its cache database after that session. The creates of a release after 0.7.0 name their account and must be sent once and in order. No field edit is queued: tried with real builds, 0.6.9 and 0.7.0 look the issue up before they write, fail with the tracker out of reach, and queue none for Linear. As found: a row an older build queued for Linear has an empty account mark, and the new build holds it (`QueuedWriteHoldReason`). That hold is intended, but the matrix has only a Jira stand-in, so nothing checks that the row is held and not lost.
3. **The downgrade row did not look at the Lua hooks script.** Done in the R3 pull request: the row edits the candidate's script, holds a published release after 0.6.9 and the candidate's second install to it, and prints a note for an installer up to 0.6.9. Still open: those checks have run against the stub only until a built candidate goes through the installer lane.
4. **No row for old build, then candidate, then the old build again.** Done with the fix of #3454 and #3460: two rows per release, run against the stub only until a built candidate goes through the installer lane. As found: the candidate copies an old build's cache file and never changes the original, so after the candidate delivered the queued creates the old file still lists them, and an old build installed again may send them a second time (Issue #3454, suspected from the source, not run). The row: the old build queues creates offline, the candidate upgrades and delivers them, the old build is installed again and started with the tracker in reach; the stand-in must receive no create twice. On the pull-request lane the stand-in candidate shares the cache file with 0.6.9, so this needs a built candidate.
5. **Three checks of an update taken back were not in the matrix** (found at the merge of release gate R8 with #3487, 2026-12-29). Done 2026-12-31 in `rollback_delivered_row`, for every release: the old build delivers a create queued after the rollback exactly once, it leaves the candidate's cache as it was, and the candidate installed once more sends nothing again. Each has a stub fault and a bats case.

## Proposed change

None left. Archive this entry once the Windows installer lane has run the Linear rows.
