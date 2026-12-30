# Plan — Queued writes survive a cache move or repair, exactly once

> **Slug**: `local-cache-queue-survival`
>
> **Status**: `active`

## Context

The local cache database holds the user's unsent writes (`pending_creates`, `pending_field_edits`, `pending_actions`
and their `_dead` twins). A location import and a corruption repair both move those rows between files. Issues #3067,
#3064, #3063, #3019, #3018, #3065, #3066, #3061, #3060, #3010, #3454 and #3460 describe stops in the middle that lose rows or send
them twice. After this lands: whatever step a migration or repair stops at, every queued write is in exactly one place
that is sent from, or in the failed list with the reason.

## Approach

Three small records make every step repeatable. The import itself never writes to a source database, and nothing deletes
one. After the target is published, its open moves the copied rows in the source to that file's failed list (§ Going
back to an older version).

- `<db>.queue-owed`: the files whose queues `<db>` still has to take over. Written **before** the step that would strand
  them, struck off only after the rows are committed.
- `queue_carried:<token>` in `cache_meta`: the receipt, committed in the same transaction as the rows.
- `<source>.queue-copied`: which rows of a source went to which target, written before the copy is published and marked
  done after it.

Three locks: `<db>.queue-owed.lock` (who settles), `<target>.borrowed` (an older file is in use as the live cache) and
`SoleUse`: SQLite's own exclusive lock on the file rows are copied or moved from. A WAL connection of any app version
holds a shared lock while it is open, so a running session is never copied from or moved aside.

### Stop states

"Stop" is a kill, a power loss, a quit or an error. Each row is a test case.

| # | Operation | Stopped after | On disk | Next open | A queued write is |
|---|---|---|---|---|---|
| I1 | import | nothing readable was copied yet | source only | imports again | in the source |
| I2 | import | temporary copy made | source, `.import-*` | sweeps the copy, imports again | in the source |
| I3 | import | owed list and `.queue-copied` intent written | source, intent, no target | rewrites both | in the source; the intent has no receipt, so it counts as never copied |
| I4 | import | target published | target with receipt, intent not done | opens the target | in the target; the source is asked only if it is opened itself (S rows) |
| I5 | import | stale `<target>-wal` found | moved to `.stale-*` | target opens without replaying it | in the target |
| I6 | import | source locked, damaged or no access, another one readable | target, owed list | takes the queue over when readable | in the source until its receipt is committed |
| I7 | import | nothing readable, one only locked | borrow lease held | another process defers | in the borrowed file |
| I8 | import | nothing readable, none locked | empty target, owed list | as I6 | in the source |
| I9 | import | owed list cannot be written | no target | deferred: asks again | in the source |
| I10 | import | the older cache's own repair was cut short (its R3-R5) | moved pair and debt beside the source | imports what the source holds; Preferences > General says that the source could not be checked for unsent changes, for as long as that is so. The repair is not finished from here, because that would write to a file that may be anybody's: an open of the source as the live cache does it, and then its changes can be taken over | in the moved pair |
| I11 | later start | as I10, and the source holds changes that can be counted | as I10 | offers those; after that as I10 | in the source and the moved pair |
| I12 | import | the source was itself owed the queue of a still older cache | target, and that debt beside the source | a log line with their number: the list came with the file, so it is neither followed nor shown; a cache at a planned place is looked at anyway | in the still older cache |
| R1 | repair | abort before the debt is written | damaged file in place | repairs again | in the damaged file |
| R2 | repair | debt written, file not moved | damaged file in place, stale debt | drops the debt (no such file), repairs again | in the damaged file |
| R3 | repair | main moved, WAL not | `<db>-wal`, debt | takes the lock on the new, still empty file, moves the WAL before anything is read, and settles | in the moved pair |
| R4 | repair | both moved, no fresh file | moved pair, debt | no import; opens fresh and settles | in the moved pair |
| R5 | repair | copy running (full disk, lock, abort) | rolled back, debt | settles again | in the moved pair |
| R6 | repair | rows committed, debt not struck | receipt, debt | sees the receipt, strikes the debt | in the fresh file |
| R8 | repair | another session has the file open, or rebuilt it already | unchanged | refused, or the rebuilt file is adopted | in the file that session uses |
| R9 | repair | source damaged while its `.queue-copied` record is open | debt names the record | the salvage puts the copied rows in the failed list | waiting for the user |
| R10 | repair | main moved; another process opens the path before the WAL is moved | moved pair, debt, a new file | that process puts the old WAL beside the moved file before it reads anything; the repair then leaves the path's new WAL alone | in the moved pair, and in the new file what was queued there |
| R11 | open | the file was opened, no lock is held yet, and another process moves it aside | moved pair, debt, a new file | the open takes its shared lock before SQLite looks for a WAL, sees that the path names another file, and opens that one | in the file both processes use |
| R7 | repair | a page or row cannot be read | receipt, report | nothing | in the fresh file; the rest is reported, the damaged file is kept |
| S1 | source reopened | copy never made (no receipt) | intent | drops the intent | in the source |
| S2 | source reopened | target still holds the row, nobody uses it | both | brings it back in three commits: `queue_lent` in the target, the row and `queue_taken_back` here, the removal there | in the source |
| S2b | source reopened | target still holds the row and a session is using it | both | drops the source copy | in the target |
| S3 | source reopened | stopped after the first of the three commits | `queue_lent`, no taken-back flag | whichever file opens first: the target keeps the row, or the source takes it back | in one of them |
| S3b | source reopened | stopped after the second | `queue_lent`, taken-back flag | whichever file opens first removes the row from the target | in the source |
| S3c | source reopened | a write error after the first of the three commits, not a stop | `queue_lent` | the same open removes `queue_lent`, and the copy here goes to the failed list; if that fails as well, the open fails and the next one settles it (S3) | in the target |
| S4 | source reopened | target sent or discarded the row | source copy | drops the source copy | done |
| H1 | hand-over | target published, source not told | target with receipt and `queue_source` | tells the source before anything is sent | in the target; an older build started before that open can still send it (see below) |
| H2 | hand-over | rows an older build dealt with moved to the target's failed list, source not changed | `queue_source` | finds the same rows again, changes the source | in the target, or waiting for the user there |
| H3 | hand-over | source changed, `queue_source` not removed | marker `queue_handed_over` in the source | removes the note | in the target |
| H4 | hand-over | source is open in another process | unchanged | refused while the target still holds such a row: the session is memory-only and says which file | in the target |
| H5 | hand-over | source cannot be changed (read-only, planted schema) | `queue_source` | asks again; the user is told not to go back | in the target, and in the source |
| T0 | take-over on request | one of several files fails | nothing | the others stay taken; that one is named to the user and offered again | in the source |
| T1 | take-over on request | older file copied, rows not committed | nothing | the offer is made again | in the source |
| T2 | take-over on request | rows committed, source not told | receipt, `queue_source` | as H1 | in the target |
| S5 | source reopened | target gone, unreadable or itself copied on | source copy | moves it to the failed list, naming the target | waiting for the user |

### Going back to an older version (#3454, #3460)

Published builds up to 0.7.0 open `Smatchet_LocalCache.sqlite` in the folder they are started from, and know none of the
records above. They send every row of the live queue tables, and never a row of a `_dead` table unless the user restores
it. Both tables exist in 0.6.7, 0.6.9 and 0.7.0.

**Decision 1: the older file is changed.** At the first open of the new database, and at every later one until it has
worked, the copied rows in the older file move to its own failed list, with a text that names the new database, in one
`synchronous=FULL` transaction. An older build then lists them as failed, sends nothing, and keeps working on the file.
The rows are not deleted, so they exist twice until the user clears the list: if the new database is lost, nothing else
is. This ends the earlier rule that the older file is never written; the import still reads it only.

The order (H1-H3): the older file is opened exclusively and changed without a commit, the new database commits what
follows from it (decision 2), and then the older file commits. A file that cannot be changed therefore costs no row in
the new database. Which rows were taken is noted in both places: in `<older file>.queue-copied`, and in the new
database's `queue_source:<token>`, because the first cannot be written in a read-only folder. The missing record is
written as soon as that folder can be written.

**Decision 2: a doubt goes to the user.** An older build can run between the publish and the hand-over (H1). A copied row
it no longer lists with the same id and time may have been sent, so it moves to the failed list of the new database, not
out again. The time tells a file that an older build made anew ("Recreate local database"), where the ids begin again.
One case cannot be seen: an older build that was killed after it sent a create and before it removed the row still lists
it, exactly as it would have sent it again itself. A changed payload is no sign either way (0.7.0 rewrites payloads in a
one-time step), so it is not compared.

**Decision 3: what an older build queued later is offered, never taken.** Each open counts the live rows of the older
files that no copy record covers. The count and the path are in the startup notice and in Preferences > General, with a
button that takes the rows over. Taking them without asking was rejected, because the user may still be working in the
older version. The request copies the file first, then keeps every other process out of it until both databases have
committed; a file that is in use, damaged or not a cache is left as it is, and the user is told which one and why. No
owed entry is written, because a stop leaves the rows in the older file and the offer comes again. The rows of earlier
copies are left out of the second one, whose record starts after them (`after_id`, `continues`), so going back later
returns the rows of both. In a file that was made anew the record starts at the first id again.

A session that has to borrow the older file marks the one-time key changes as done in it. An older build may queue rows
after that, so an import and a take-over both clear those marks and the steps run again. The mark of the project sweep
(`legacy_project_swept_v1`) stays: every published version runs it on its own rows, and a second run would put this
app's valid creates without a project in the failed list. A borrowed file never tells
another one: its notes are not this app's word until it has been imported.

Only the planned older places are looked at: the folder the app is started from, the asset folder and the shared
user-data folder. An older build that was started from yet another folder has its own file there, which nobody finds. An
ordinary start now opens those files (read-only, at most 0.5 s each).

Other options rejected: deleting the rows in the older file (a lost new database would lose them); renaming the older
file (an older build would start empty, with no word about the changes).

## Interface contracts

- `LocalCacheManager::OpenOptions`: `KeepAlive` added, `SalvageFrom` removed (an ordinary open settles the debt).
- `LocalCacheManager::OwedLegacyCaches()` added.
- `LegacyCacheImportResult`: `OwedCandidates` and `BorrowLease` added.
- `LocalCacheManager::OlderCachesNotTold()`, `FindOlderQueues()`, `TakeOverOlderQueues()` and
  `OpenOptions::HandedOverNote` added; `IAppSync::StartTakeOverOlderQueues()` added (non-pure).
- `LocalCacheStatus::OlderQueues` and `OlderCachesNotTold` added.
- `.queue-copied`: `after_id` and `continues` added; a reader without them treats them as 0 and false.
- SQLite: no schema change; new `cache_meta` keys only.
- `lcm_detail::OpenDatabaseFile` is the only way the cache file is opened for use: shared lock first, then the check that
  the path still names the file, then SQLite. `IAppSync::IsTakingOverOlderQueues()` added (non-pure).

## Files to modify

1. `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp` and its header: the import.
2. `Source/Core/src/Persistence/LocalCacheQueueLedger.cpp` (new) and header: the state files and locks.
3. `Source/Core/src/Persistence/LocalCacheQueueCopy.cpp` (new) and header: receipts, and a reopened source.
4. `Source/Core/src/Persistence/LocalCacheManager_QueueCarryOver.cpp` (new): the debt around a repair.
5. `Source/Core/src/Persistence/LocalCacheManager_Salvage.cpp`: the copy itself, in one transaction.
6. `Source/Core/src/AppController_LocalCacheDb.cpp`, `Source/Core/src/AppController_LocalCacheRebuild.cpp`: callers.
7. `Source/Core/src/Persistence/AGENTS.md`, `tests/CMakeLists.txt`, `tests/Core/`.

## Existing utilities reused

- `fileio::WriteFileAtomically`: durable, owner-only state files.
- `json_safe::ParseBounded`: the state files and receipts are untrusted input.
- `smatchet::ScopeExit`: temporary files and the attached database.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted.

## UX Pillar callouts

- **Pillar 1**: no per-frame work.
- **Pillar 2**: everything runs on the worker that opens the cache; an owed older cache is waited for at most 250 ms.
- **Pillar 3**: no failure here stops the start unless going on would send or lose a row.
- **Pillar 4**: one text and one standard button in Preferences > General, reachable by keyboard.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI**: N/A — no scenario runs the import or a repair; an ordinary open adds two missing-file checks
   and opens each older cache that exists read-only, for at most 0.5 s.
2. **Pillar 2 static scanner**: no new sync I/O reachable from `ImGui::*`.
3. **Dispatcher drain**: N/A — not touched.
4. **Visible-cue bucket-E harness**: N/A — covered by the existing "opening the cache" state.
5. **Marker inventory**: N/A — no markers added.

## Risks / non-goals

- An older app version does not know the state files: it ignores them. It does see the rows moved to its failed list.
- A build before 0.6.7 may not have a failed list; its file is then reported as one that cannot be changed.
- An older build that starts between the publish and the hand-over, in the same moment, can send a row once; the new
  database then holds it in the failed list, not in the queue.
- A cache whose folder never allowed WAL holds no lock while idle: a session on it cannot be noticed.
- A record that names a file on another network share is not followed; its rows go to the failed list.
- A folder without file locks gives a warning; receipts still stop a second copy.
- Non-goal: merging tickets of several older caches. Only queues are taken over.

## Implementation handoff

N/A — single slice.

## Verification

- **Test-first**: the stop-state table, one doctest per row, on real SQLite files with injected failures. The code was
  drafted before this table and its tests were written; each new test is therefore also run against the code before the
  change, to show that it fails there.
- **Bucket A**: `tests/Core/LocalCacheLocationMigration.test.cpp`, `tests/Core/LocalCacheQueueSurvival.test.cpp`,
  `tests/Core/LocalCacheManagerOpenOptions.test.cpp`.
- `tests/Core/LocalCacheRollback.test.cpp` plays 0.7.0 on its own tables; the release gate runs the published builds.
- **Bucket E**: the texts and the button draw from the status the app-level test checks; the click calls the same
  function as that test.
- **Build gate**: Linux presets; the Windows and DX12 builds run in CI.
- **Doc validation**: `scripts/dev/test-docs.sh`.
- **Plan stress-test**: done by the independent reviews of the diff (see Deviations).

## Open questions

None.

## Out of scope (flagged, not designed)

- Replay itself (`OfflineQueueService.cpp`) keeps its rules for `sending` and `ambiguous`.

## Implementation log

- The queue carry-over (import, repair, going back to an older file), with the state files, receipts and locks above.
- The same branch carries the related cache fixes: the corruption latch, a retry that keeps the session cache, a recreate
  that waits only for users of the cache, drafts and staged attachments shared by several databases.
- The hand-over to the older file and the offer to take over later changes (#3454, #3460).
- Follow-up: R10 and R11; queue rows an older version adds to a file after the move to site keys are moved at the next
  start; the offer to take changes over shows that it is at work, and a UI test draws it.
- Together with #3441: queue rows of a key without a site are moved only by `RekeyQueues`. For Linear without a team the
  bare "Linear" is also a current key. When a team is set later, what was queued under it stays there if a start without
  a team came in between, and the next start moves it to that team's key without an account if not. The queue window
  lists it as held in both cases; it is never sent without the user's confirmation.

## Deviations from plan

- The first version took rows back in two commits and copied from files another session could have open. Two reviews
  found stops where a row was lost or sent twice; hence the `queue_lent` marker, `SoleUse` and the fingerprint.
- An older file that another session has open is used for the session and no longer imported.
- A copy record covers the failed rows by the live id they had. At first it covered only the ids still queued, so a row
  that had failed before the copy stayed in both failed lists.
- Not done: checking the owner of a file on Windows.

## Verification (actual)

- The nine first tests of the table fail on the code before the change; all cases pass after it.
- Linux: the unit suite and the app-level cache suites pass. Windows: the cache, draft and staging tests were built with
  MinGW and run under Wine; one older test about a planted folder junction fails there with and without this change.
- R10, R11 and the later legacy rows: their tests fail on the code before the follow-up. R11 cannot happen on Windows,
  where an open file cannot be renamed.
- An ordinary open costs about 0.06 ms more (median of 400 opens, 0.90-0.97 ms before, 0.95-1.04 ms after).
