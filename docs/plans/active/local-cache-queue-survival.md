# Plan — Queued writes survive a cache move or repair, exactly once

> **Slug**: `local-cache-queue-survival`
>
> **Status**: `active`

## Context

The local cache database holds the user's unsent writes (`pending_creates`, `pending_field_edits`, `pending_actions`
and their `_dead` twins). A location import and a corruption repair both move those rows between files. Issues #3067,
#3064, #3063, #3019, #3018, #3065, #3066, #3061, #3060 and #3010 describe stops in the middle that lose rows or send
them twice. After this lands: whatever step a migration or repair stops at, every queued write is in exactly one place
that is sent from, or in the failed list with the reason.

## Approach

Three small records make every step repeatable. No source database is written to by the import or deleted by anything.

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
| R1 | repair | abort before the debt is written | damaged file in place | repairs again | in the damaged file |
| R2 | repair | debt written, file not moved | damaged file in place, stale debt | drops the debt (no such file), repairs again | in the damaged file |
| R3 | repair | main moved, WAL not | `<db>-wal`, debt | moves the WAL first, then opens and settles | in the moved pair |
| R4 | repair | both moved, no fresh file | moved pair, debt | no import; opens fresh and settles | in the moved pair |
| R5 | repair | copy running (full disk, lock, abort) | rolled back, debt | settles again | in the moved pair |
| R6 | repair | rows committed, debt not struck | receipt, debt | sees the receipt, strikes the debt | in the fresh file |
| R8 | repair | another session has the file open, or rebuilt it already | unchanged | refused, or the rebuilt file is adopted | in the file that session uses |
| R9 | repair | source damaged while its `.queue-copied` record is open | debt names the record | the salvage puts the copied rows in the failed list | waiting for the user |
| R7 | repair | a page or row cannot be read | receipt, report | nothing | in the fresh file; the rest is reported, the damaged file is kept |
| S1 | source reopened | copy never made (no receipt) | intent | drops the intent | in the source |
| S2 | source reopened | target still holds the row, nobody uses it | both | brings it back in three commits: `queue_lent` in the target, the row and `queue_taken_back` here, the removal there | in the source |
| S2b | source reopened | target still holds the row and a session is using it | both | drops the source copy | in the target |
| S3 | source reopened | stopped after the first of the three commits | `queue_lent`, no taken-back flag | whichever file opens first: the target keeps the row, or the source takes it back | in one of them |
| S3b | source reopened | stopped after the second | `queue_lent`, taken-back flag | whichever file opens first removes the row from the target | in the source |
| S4 | source reopened | target sent or discarded the row | source copy | drops the source copy | done |
| S5 | source reopened | target gone, unreadable or itself copied on | source copy | moves it to the failed list, naming the target | waiting for the user |

## Interface contracts

- `LocalCacheManager::OpenOptions`: `KeepAlive` added, `SalvageFrom` removed (an ordinary open settles the debt).
- `LocalCacheManager::OwedLegacyCaches()` added.
- `LegacyCacheImportResult`: `OwedCandidates` and `BorrowLease` added.
- SQLite: no schema change; new `cache_meta` keys only.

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
- **Pillar 4**: no impact (no UI added).

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI**: N/A — no scenario runs the import or a repair; an ordinary open adds two missing-file checks.
2. **Pillar 2 static scanner**: no new sync I/O reachable from `ImGui::*`.
3. **Dispatcher drain**: N/A — not touched.
4. **Visible-cue bucket-E harness**: N/A — covered by the existing "opening the cache" state.
5. **Marker inventory**: N/A — no markers added.

## Risks / non-goals

- An older app version does not know the state files: it ignores them, as today.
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
- **Bucket E**: N/A — no UI change.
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
- An ordinary open costs about 0.06 ms more (median of 400 opens, 0.90-0.97 ms before, 0.95-1.04 ms after).
