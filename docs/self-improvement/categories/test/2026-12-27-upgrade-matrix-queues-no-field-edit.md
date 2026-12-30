# The upgrade matrix queues creates only: no field edit, no Linear row

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-27
- **Status**: open
- **Last-reviewed**: 2026-12-28 (what is left needs a built Windows candidate to try it on)

## What happened

Release gate R3 ([plan](../../../plans/shipped/release-gate-r3-upgrade-matrix.md)) has the old build queue two offline creates and checks that the new build keeps and replays them. `develop` then gained `queued_account` on `pending_field_edits` and `pending_field_edits_dead` (#3409), added to an existing cache file with `AddColumnIfMissing`. The matrix reads every `pending_*` table, so it does not break; but the data set leaves those two tables empty, so that column migration is never run on a row an older build wrote.

Four related gaps, all found while answering reviews of the R3 pull request:

1. **No queued field edit.** `ticket.set_field` exists in 0.6.9 and 0.7.0, but there it sends the edit straight to the tracker (`app.SubmitFieldEdit`, `Commands/Builtin/BuiltinCommands_TicketMutations.cpp:60` at both tags) and fails when the tracker is out of reach. In those builds only the grid queues an edit (`SmatchetGridFieldEditPipeline.cpp:50`), so `ticket.set_field` cannot put one in an old build's queue. `debug.grid.edit-burst` (`BuiltinCommands_Perf.cpp`, registered at both tags) goes through the grid path and may queue one with `count=1` once the Jira stand-in serves a field catalog and edit metadata; read in the source, not tried. The data set needs one edit queued with the tracker out of reach; the Jira stand-in (`scripts/publish/lib/recording_jira.py`) needs the field catalog and the edit request; the checks need "the edit is kept" and "the edit is sent once, with the value the old build queued".
2. **No Linear row.** A row an older build queued for Linear has an empty account mark, and the new build holds it unless the settings name a team id (`QueuedWriteHoldReason`). That hold is intended, but the matrix has only a Jira stand-in, so nothing checks that the row is held and not lost.
3. **The downgrade row did not look at the Lua hooks script.** Done in the R3 pull request: the row edits the candidate's script, holds a published release after 0.6.9 and the candidate's second install to it, and prints a note for an installer up to 0.6.9. Still open: those checks have run against the stub only until a built candidate goes through the installer lane.
4. **No row for old build, then candidate, then the old build again.** Done with the fix of #3454 and #3460: two rows per release, run against the stub only until a built candidate goes through the installer lane. As found: the candidate copies an old build's cache file and never changes the original, so after the candidate delivered the queued creates the old file still lists them, and an old build installed again may send them a second time (Issue #3454, suspected from the source, not run). The row: the old build queues creates offline, the candidate upgrades and delivers them, the old build is installed again and started with the tracker in reach; the stand-in must receive no create twice. On the pull-request lane the stand-in candidate shares the cache file with 0.6.9, so this needs a built candidate.
5. **Three checks of an update taken back are not in the matrix** (found at the merge of release gate R8 with #3487, 2026-12-29). The two "back to ..." rows do not check that the old build itself delivers a create queued after the rollback, exactly once; that the candidate installed once more sends nothing again after it delivered the queue; or, for releases other than the newest, that the old build leaves the candidate's cache file alone in that sequence. R8's own row checked them and was dropped so the matrix has one set of rows; it passed once with real installers (v0.6.9 and v0.7.0, on f0694e6d3). Adding them to `rollback_delivered_row` needs a stub fault and a bats case for each.

## Proposed change

The field edit first: give the stand-in the field catalog and edit metadata, try `debug.grid.edit-burst` on an old build, and prove it on the Windows lane before it gates a release. The Linear stand-in is its own piece of work.
