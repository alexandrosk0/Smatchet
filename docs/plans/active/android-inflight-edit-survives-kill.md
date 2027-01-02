# Plan — Android: the edit being sent survives a kill and is not written twice
<!-- plan-date: 2026-12-31 -->

> **Slug**: `android-inflight-edit-survives-kill`
>
> **Status**: `active`

Planned by the architect agent on Opus from reading the code at b4f3a89a6; pixel and row numbers are calculated until the implementation log says measured.

## Context
After this lands, an edit whose request is on its way when Android kills the app is still in the offline queue. On the next start it is sent once if the tracker does not have it, and dropped without a question if the tracker already does. Closes the debt entry of 2026-12-30 on the edit being sent when Android kills the app.

### What the code does today
- `SaveUnsentGridFieldEditsBeforeSuspend` (`SmatchetGridFieldEditPipeline.cpp:1075-1154`) queues waiting edits. It leaves the in-flight one to its worker, and also any newer edit of the same cell (`:1097-1101,1109`).
- `CommitOrQueueBound` (`FieldEditPipelineService.cpp:741-796`) writes nothing before the send. It queues only after a transient or cancelled failure (`:784-788`).
- Replay re-reads the issue. Server equals base → send; otherwise it asks, unless the server already holds the same **plain** value (`OfflineQueueService.cpp:1446-1459`; ADR-0016). So an already-applied status, assignee, priority or sprint would come back as a false conflict with the user's own write.
- Only Android calls the suspend save in production (`android_main.cpp:794`).

## Approach
**Write the row at suspend, not before every send.** Always writing ahead would add a SQLite write to every desktop edit. Doing it at suspend is Android-only by construction and changes no desktop path.

1. **Safety rows.** At suspend the save worker also writes one queue row per in-flight edit, single or bulk, and one per newer edit waiting behind it. The in-memory edits stay as they are. Each row is **held** in memory, so replay and the queue views ignore it while this process lives. After a kill the hold is gone and the row is an ordinary queued edit.
2. **Mark what may have been sent.** The in-flight edit's row stores the value the tracker would show if the write landed (`FieldEditResult::UpdatedDisplayValues`, already computed at `FieldEditPipelineService.cpp:430-442`).
3. **Settle.** A small shared object per dispatch (mutex, finished flag, row ids) joins the save and the commit worker:
   - Worker finished first → the save writes no row.
   - Row written first → the worker removes it when the outcome is SavedOnline or QueuedOffline.
   - Outcome Failed → the row goes only when the UI applies the result, so a kill in between still leaves the edit to be replayed and reported.
   - Settling must be in the worker, because no frame runs while the app is in the background.
4. **Newer edit of the same cell.** Its row comes after the in-flight one (rows replay by id). Its base is the in-flight edit's sent value, display and rich; with the original base the replay would see the first edit as someone else's change. On the first pump after a resume the waiting safety rows are deleted, since memory is authoritative again.
5. **Replay gate.** For a row with a sent value, when the server moved from the base:
   - shown value equals the sent value → **AlreadyApplied**: delete the row, send nothing, audit it
   - rich text: the server's Markdown equals ours → AlreadyApplied
   - anything else → today's conflict

   When server equals base it sends, as today. Rows without a sent value behave exactly as now.

"Not written twice" holds wherever a base was captured. A row with no base still replays last-write-wins (ADR-0016 residue).

## Interface contracts
**SQLite, additive:** `pending_field_edits.sent_display_value TEXT` and the same column on `pending_field_edits_dead`. NULL = never sent; an empty string = a clear was sent. All of these must change together:

| Site | Change |
|---|---|
| `LocalCacheManager.cpp:40-64, 65-89` | CREATE plus `AddColumnIfMissing`, both tables |
| `LocalCacheManager_SchemaShape.cpp:34-36` | add to `kLaterColumns`, or older files are refused |
| `LocalCacheManager_QueueDiscards.cpp:42-43` | add to the shared column list, or Undo loses it |
| `LocalCacheManager_PendingQueues.cpp` | insert `:390`, load `:424`, archive `:522-583`, restore dead `:669`, resolve conflict `:499` (set NULL) |
| `tests/support/FakeSyncCache.h` | same behaviour |

`LocalCacheQueueCopy`, `LocalCacheManager_Salvage` and `LocalCacheOlderFile` also carry queue rows between files. I did not verify that they copy by discovered columns; a test below checks it.

**Structs:** `PendingFieldEditRecord` and `DeadPendingFieldEdit` (`CachedTicketTypes.h:86,128`) gain `bool HasSentDisplayValue` and `std::string SentDisplayValue`. `ISyncCache::AddPendingFieldEdit(const PendingFieldEditRecord&)` already takes the record, so its signature does not change.

**Hops for writing a safety row:**
1. `WriteSuspendSave` (`SmatchetGridFieldEditPipeline.cpp:966`)
2. new `AppController::KeepSentFieldEdit(const FieldEditCommitRequest&, bool sent, std::string& error)`, beside `QueueFieldEditRequestWithoutSending`; returns the row id
3. new `FieldEditPipelineService` method that shares the record building of `QueuePreparedEdit` (`:798-833`)
4. new `IFieldEditDeps::KeepFieldEditRow(const PendingFieldEditRecord&, std::string&)` and `SettleFieldEditRow(std::int64_t)`
5. `GridContextDepsAdapter` (`:645`)
6. new `OfflineQueueService` methods

**Missing channel:** `OfflineQueueService::QueueFieldEditOffline` (`:736-741`) takes nine loose parameters and cannot carry the new field. Do not widen it. The new method takes the record and applies the same read-only and `EnqueueBlock` checks.

**Hold:** new `sync::HeldFieldEditRows` (`Hold`, `Release`, `IsHeld`, thread-safe), owned by `OfflineQueueService`. Do not reuse `QueuedRowDiscards`: its rows belong to an Undo batch and move to the dead table. Insert and hold happen under `fieldEditSendMutex_`, the mutex `BeginFieldEditSend` takes (`:1694`), so a running replay pass cannot send the row. Check it in:
- the snapshot loader (`:305-308`)
- the replay loop (`:1228-1232`)
- `BeginFieldEditSend` (`:1697`)
- `MayHaveQueuedFieldEdit` (`:805-815`), or an undo would queue behind our own safety row

**Enum:** `FieldEditConflictOutcome` gains `AlreadyApplied`. `ReplayOneFieldEdit` treats it like a success without the send: delete, count as success, `NoteFieldEditSent`, audit.

**Clean quit after a suspend:** `StashUnsentGridFieldEditsForShutdown` (`:1191`) queues real rows, so the safety rows would be duplicates. `UnsentFieldEdits` gains their ids, and `QueueUnsentFieldEdits` (`FieldEditPipelineService.cpp:914`) deletes them **after** queueing.

No command, Lua, MCP or config change.

## Files to modify
1. Persistence: the table above, `CachedTicketTypes.h`
2. Sync: `Sync/HeldFieldEditRows.h` (new), `OfflineQueueService.{h,cpp}`
3. Pipeline: `FieldEditPipelineService.{h,cpp}`, `IFieldEditDeps.h`, `GridContextDepsAdapter.{h,cpp}`, `AppController.h` and the TU that holds `QueueFieldEditRequestWithoutSending`
4. Grid: `SmatchetGridFieldEditPipeline.cpp`, `SmatchetGridBulkCommit.cpp:87-113` (settle per row in the outcome callback), `SmatchetUiSession.h` near `:1370-1380`
5. Docs: `docs/adr/0016-…md` (dated amendment), `Sync/AGENTS.md`, `Persistence/AGENTS.md`; delete the debt entry
6. Tests and fakes as below, `tests/CMakeLists.txt`

## Existing utilities reused
- `ForEachInFlightEdit` (`:242`)
- `BuildGridCommitRequest` (`:839`)
- `OfflineFieldConflictPolicy::SameFieldValue`
- `TryPrepareOfflineFieldEdit` (`:606`)
- the `CommitStep` failure hooks (`SmatchetGridBulkCommit.h:31`)

## Test-first list
**Characterization, green on unmodified code**
- `OfflineQueueServiceRuntime`: "an option value the tracker already holds is still a conflict for an ordinary row"
- Existing guards: `:741` scalar conflict, `:837` unchanged replays, `:1822` plain value already held, and every `BulkFieldEdit/Suspend_*`

**Bucket A, new**
- `OfflineQueueServiceRuntime` (extend):
  - "a kept edit the tracker already has is dropped, with no request"; subcases status, assignee, priority, sprint, plain text, cleared field, rich text
  - "a kept edit that never arrived is sent once"
  - "a kept edit that someone else changed asks"
  - "a second edit of the same cell follows the first without a conflict"
  - "a held row is not sent, not shown and not counted"
  - "resolving a conflict forgets the sent value"
- `SyncCacheContract` (extend, real and fake): "a sent value survives load, archive, restore and discard-undo"; "blank is not the same as never sent"
- `LocalCacheQueueSurvival` / `LocalCacheManagerSalvage` (extend): "an older file without the column opens"; "the sent value moves with the queue"
- `FieldEditPipelineService` (extend): "a kept row holds the value the tracker would show"; "QueueUnsentFieldEdits removes the safety rows after queueing"
- New `HeldFieldEditRows.test.cpp`: hold, release, and a concurrent replay pass

**Bucket E, new, in `BulkFieldEdit`** (the kill is modelled as a second cache reading the same database with no holds)
- `Suspend_EditBeingSentIsKeptUntilItsResult`
- `Suspend_ResultBeforeTheSaveWritesNoRow`
- `Suspend_FailedSendKeepsTheRowUntilShown`
- `Suspend_NewerEditOfTheCellIsKeptBehindIt`
- `Suspend_ResumeSendsTheNewerEditOnce`
- `Suspend_BulkBatchKeepsOneRowPerIssue`
- `Suspend_TwiceWritesOneRow`

**Must change:** `Suspend_StartedEditIsNotQueuedAgain` (`bulk_field_edit.test.cpp:1948-1981`) asserts there is no row for the in-flight cell and that the save returns false. It becomes: raw rows exist but are held and not shown, no second request is made, and the save returns true.

## UX Pillar callouts
- **1:** nothing per frame beyond one empty-list check in the pump.
- **2:** SQLite stays on the save worker, inside the existing 1 s budget.
- **3:** a failed settle keeps the hold, so nothing is sent twice in this process; the next start goes through the gate.
- **4:** no impact.
- **6:** this closes an offline-write loss.

## Perf-review-system gates
1. PR-fast fires: `cell-edit-burst` (`Source/Core/src/SmatchetGrid*.cpp` is mapped).
2. Static scanner: N/A, the new SQLite work is worker-only.
3. Drain: not touched.
4. Cue: N/A.
5. Markers: none.

## Risks / non-goals
- **A wrong "already applied".** Two options can share a name (ADR-0016's reason for asking), so someone else's same-named value would drop our edit. Accepted for marked rows only: the tracker then shows exactly the text the user chose. Record it in the ADR amendment.
- **Two rows for a moment.** After a transient failure the worker queues its own row, then removes the safety row. A kill between the two leaves both; the unmarked one may ask a needless question. Never a loss.
- **Old value shown after the restart** until replay finishes, because the save does not apply the in-flight value to the cached ticket. The queue count shows it. Accepted.
- **Fields the queue cannot hold** (`FieldEditSupportsOfflineQueue`, `:296`) are still lost. Log it and keep returning false for them.
- **Budget.** A large bulk batch may not finish in 1 s. Write in-flight rows first, because they are the ones at risk.
- **Downgrade.** An older app ignores the column and asks instead of dropping. Safe.
- **Non-goals:** a crash or kill with no suspend callback, desktop write-ahead, comments and creates (they have their own claims).

## Implementation handoff
| # | Slice | Owner leaf | Notes |
|---|---|---|---|
| 1 | Characterization tests | Sync | Tests only. |
| 2 | Column, record fields, fakes | Persistence | Additive only. All sites in the table in one commit. |
| 3 | Hold set, `AlreadyApplied`, ADR amendment | Sync | Strict zone. The gate stays inside `EvaluateFieldEditConflict`. Depends on 2. |
| 4 | Service and deps methods, shutdown ids | `CONTEXT-MAP.md` § Code without a leaf | Depends on 3. |
| 5 | Suspend save, settle, resume, bulk | Ui (grid pipeline rules) | One slice across two TUs, because single and bulk dispatch share the settle object. Depends on 4. |
| 6 | Emulator check, delete the debt entry | none | Repeat the 2026-12-30 held-PUT kill, once with the PUT applied and once without. |

The implementer appends `## Implementation log`, `## Deviations from plan` and `## Verification (actual)`.

## Verification
- **Test-first:** as listed.
- **A:** the doctests, plus the sanitizer lane, because this adds a race between the save and the worker.
- **E:** `scripts/dev/test-ui-bulk-field-edit.sh`.
- **Emulator script:** slice 6; add a `tooling` backlog entry to automate it.
- **Build:** `SmatchetStandalone SmatchetCore_DX12`, plus the Android debug APK.
- **Docs:** `scripts/dev/test-docs.sh`. **Stress-test:** `grill-with-docs`, against ADR-0016 in particular.

## Open questions (defaults apply)
1. Compare multi-value fields (labels, several assignees) as a set? **Yes**, for the sent value and for the base; the server may reorder them. Single values use `SameFieldValue`.
2. Drop or send again when the tracker already has it? **Drop.** Ordinary rows keep today's "send anyway".
3. Tell the user? **No toast**, only the audit entry; the saved value is what they expect.
4. Extend this to desktop crashes later? **Not here.** The column and gate would support it.

## Implementation log
- **Storage:** `sent_display_value` in both field-edit tables, in `kLaterColumns`, in the discard column list and in the schema snapshot. Salvage and the queue copies need no change: they copy by discovered columns, which the extended queue-survival case checks for a repair, for a new location and for the way back.
- **Sync:** `sync::HeldFieldEditRows`; `KeepFieldEditRow`, `SettleFieldEditRow` and `IsFieldEditRowHeld` in `OfflineQueueService`; `FieldEditConflictOutcome::AlreadyApplied` in the one conflict gate.
- **Pipeline:** `FieldEditPipelineService::PrepareKeptEdit` builds the row with the code that `QueuePreparedEdit` uses.
- **Grid:** `KeptEditRows` joins the save and the worker of one dispatch. The save writes the edits on their way first and the newer edits behind them second. The pump drops the waiting rows on its first run after a resume.

**Upgrade and downgrade.** A database from an earlier version gets the column with NULL in every waiting row, and those rows replay as they did. An older app version that opens a database with the new column ignores it: it reads, sends and adds rows as before, and where this version would drop an edit that has arrived, the older one asks. Both directions have a test (`LocalCacheTicketsV2Migration`).

## Deviations from plan
- `DeadPendingFieldEdit` has no new members. No reader of the dead list needs the sent value; it moves between the two tables in SQL.
- `IFieldEditDeps` and `AppController` have no new methods. The grid reaches the rows through `KeptFieldEditStore`, a view of AppController's two services without state of its own, because `AppController` may not gain public methods (#3609).
- `UnsentFieldEdits` takes a `DropKeptRows` callback instead of a list of ids, and it runs only when every edit was queued. If one was not, its safety row stays and is found on the next start.
- `Persistence/AGENTS.md` is unchanged: it has no list of columns to extend.
- **After the reviews:** a hold is named by a ticket, not by the row's id. A row that cannot be deleted when its edit settles stays held and is tried again with the next settled edit and the next load of the view. When the worker's own request ends in the queue, the kept row takes the place of the row it wrote: replay goes by id, and the newer row would have let the older value overtake a newer edit of the cell. Lists are compared in any order against the base too, up to 64 KiB. A row moved to another account forgets its sent value.
- If the first of two edits of a cell fails and only the row of the newer one is left at a kill, its base is a value the tracker never had, so the replay asks. No edit is lost.

- **After the second reviews** (none Critical or High): an earlier save's copy of an edit is removed only after the new save has written that edit; the check before a send also compares the row's site and account, so a row moved to another account during the reread is not dropped; a field that the tracker's answer leaves out never counts as cleared; two older log lines no longer print a message that can quote what the user typed.
- **Left as it is:** when no thread can be made to delete a settled row, the row is an ordinary queued edit at the next start. It is found to have arrived, or sent again, also when the tracker had refused it and the user saw that. No edit is lost.

## Verification (actual)

- **Device (x86_64 emulator, fake Jira, 2026-12-31).** A summary was edited in the grid and its request held open. Home was pressed and the process ended with `kill -9`; the queue row was read from the app's database after the kill.
  - **The tracker had taken the edit, the app never saw the answer:** one row was stored with the sent text. After the restart no second write was sent, the row was gone and the list showed the new text.
  - **The request never arrived:** one row was stored. After the restart exactly one write was sent and accepted, the row was gone and the list showed the new text.
- **Doctests:** the related cases (queue, replay, hold rows, schema and upgrade) 622 of 623. The one failure, `the union over every pane is kept`, depends on the order of the cases: it fails the same way without this change when it runs outside its full suite.
- **UI tests:** the `BulkFieldEdit` group 79 of 79, among them the suspend cases.
- **Upgrade and downgrade:** covered by the doctests named in § Verification.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
*The `git mv` is the step that reliably gets dropped (empirically ~62% of post-ship plans drifted stale-in-place). Bind it to the impl-log write: in the SAME PR that populates the three sections above —*
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
   > **Keep the literal `<slug>` placeholder in this committed step — do NOT
   > expand it to this plan's real filename.** Writing the actual basename here
   > manufactures a `docs/plans/shipped/<name>.md` path that points at a file
   > still living in `active/` (the move hasn't happened yet), which
   > `test-plan-ref-integrity.sh` reports as a dangling self-reference. The gate
   > carves out the *placeholder* form on the Archive `git mv` line; the
   > expanded form defeats that carve-out. Run the literal command with your
   > slug substituted at the shell — never bake the expansion into the file.
3. *regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.*

*No ref-sweep — references use the tier-less form `docs/plans/<slug>.md` (the gates resolve it against any tier; PR #890), so the move can't break them. Write new plan references tier-less.*

*(Delete this `## Archive` block as part of step 2 — once moved to `shipped/`, the file is reference material and the checklist has served its purpose.)*
