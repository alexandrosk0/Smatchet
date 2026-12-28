# The upgrade matrix queues creates only: no field edit, no Linear row, no hooks check on the way back

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-27
- **Status**: open
- **Last-reviewed**: 2026-12-27

## What happened

Release gate R3 ([plan](../../../plans/shipped/release-gate-r3-upgrade-matrix.md)) has the old build queue two offline creates and checks that the new build keeps and replays them. `develop` then gained `queued_account` on `pending_field_edits` and `pending_field_edits_dead` (#3409), added to an existing cache file with `AddColumnIfMissing`. The matrix reads every `pending_*` table, so it does not break; but the data set leaves those two tables empty, so that column migration is never run on a row an older build wrote.

Three related gaps, all found while answering reviews of the R3 pull request:

1. **No queued field edit.** `ticket.set_field` exists in 0.6.9 and 0.7.0. The data set needs one edit queued with the tracker out of reach; the Jira stand-in (`scripts/publish/lib/recording_jira.py`) needs the field catalog and the edit request; the checks need "the edit is kept" and "the edit is sent once, with the value the old build queued".
2. **No Linear row.** A row an older build queued for Linear has an empty account mark, and the new build holds it unless the settings name a team id (`QueuedWriteHoldReason`). That hold is intended, but the matrix has only a Jira stand-in, so nothing checks that the row is held and not lost.
3. **The downgrade row did not look at the Lua hooks script.** Done in the R3 pull request: the row edits the candidate's script, holds a published release after 0.6.9 and the candidate's second install to it, and prints a note for an installer up to 0.6.9. Still open: those checks have run against the stub only until a built candidate goes through the installer lane.

Also open from the same reviews: `--min-releases` in `release.yml` is 2 and a fork with one published release cannot pass it; `SIGNING.md` does not say that the floor and its pin in `release-workflow-lint.py` change together.

## Proposed change

Add the field edit first (it covers a migration that already shipped to `develop`). Prove it on the Windows lane before it gates a release: an old build's behaviour offline is only known from a real run. Then the `SIGNING.md` paragraph; the Linear stand-in is its own piece of work.
