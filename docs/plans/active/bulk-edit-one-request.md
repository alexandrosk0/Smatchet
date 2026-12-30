# Plan — Bulk edit: one request for many rows

> **Slug**: `bulk-edit-one-request` (matches this file's basename without `.md`).
>
> **Status**: `active` — replaces phase 3 of `docs/plans/bulk-edit-rows.md`; S1 to S3 merged (#3416); S4 built (second PR), never run against a live Jira Cloud site; S5 measured, not shipped.
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

Setting one field on many issues sends one save after the other, and each save opens its own connection. On Linear a row takes two requests. The user was shown three ways to speed this up and chose "One bulk request" on 2026-12-26: send one request for many rows where the tracker can take it, and reuse the connection between requests. Saving several rows in parallel (decision D7 of the first plan) is dropped.

After this lands, one field set to the same value on many issues is one write request per batch on Jira Cloud and Linear, and every row still ends with its own true result. GitHub, Plane, Jira Server / Data Center and everything offline stay row by row.

## Approach

The edit service decides whether a group of rows goes out as one batch, so the grid and the `ticket.set_field_bulk` command share one path. Each tracker client says how many rows it takes for a field and returns one result per row: applied, rejected, not applied, or unknown. When the tracker's answer is missing, the client reads the rows again before it answers; a row that stays unsettled is shown as not confirmed. It is never reported as saved, and never sent again blindly.

Connection reuse is the last PR. It starts after the branch `claude/backlog-k-trackers` has landed, because that branch rewrites the same HTTP file, and it ships only if the measured gain is worth it (§ 8).

## Interface contracts

### 1. Tracker seam

```cpp
// Tracker/TrackerBulkEditTypes.h
enum class TrackerBulkRowState : std::uint8_t {
    Applied,    // the tracker confirmed this row
    Rejected,   // the tracker refused this row; Error says why
    NotApplied, // provably nothing was written; Error says why
    Unknown };  // it may have been written, or may still be; the client has already tried a re-read
struct TrackerBulkRowResult { std::string IssueId; TrackerBulkRowState State = TrackerBulkRowState::Unknown; TrackerError Error; };
struct TrackerBulkLimits { std::size_t MinRows = 0; std::size_t MaxRows = 0; }; // MaxRows 0: not available

// ITrackerIssueMutations, after AddIssueToSprint
/// Memory only, safe on the UI thread.
virtual TrackerBulkLimits BulkFieldEditLimits(const TrackerField&, const std::vector<std::string>& values) const { return TrackerBulkLimits(); }
/// Worker only. Exactly one result per input id. The default returns NotApplied for every row.
virtual std::vector<TrackerBulkRowResult> BulkUpdateField(const TrackerField& field, const std::vector<std::string>& values,
    const nlohmann::json& payload, const std::vector<std::string>& issueIds, const std::function<bool()>& shouldStop);
```

**The client owns the re-read** (§ 6). It uses the base URL, account and credentials latched for the write, so an account switch in between cannot make it read another workspace. The state it returns is final: the service maps `Unknown` to Unconfirmed and never re-reads. `ITrackerIssueMutations.h` needs `<functional>`.

Rejected:
- `bool SupportsBulkFieldEdit()`: it cannot express per-field support or row limits.
- `Result<vector, TrackerError>`: one error for the whole batch cannot express partial or unknown results.

### 2. Where the path is chosen: `FieldEditPipelineService`

```cpp
/// 0 = send row by row. Memory only.
std::size_t BulkChunkSize(const PendingActionTarget&, const TrackerField&, const std::vector<std::string>& values) const;
/// Rows share target, field and values. Calls onRow exactly once per index, on the calling worker.
void CommitBatchOrQueue(const std::vector<FieldEditCommitRequest>& rows, const std::function<bool()>& shouldStop,
                        const std::function<void(std::size_t, FieldEditCommitOutcome&&)>& onRow);
```

`FieldEditCommitOutcome` gains `bool Unconfirmed = false`, used with `Kind = Failed`. Existing switches on `Kind` (`CommitOnWorker`, `SubmitFieldEdit_`, `QueueOneUnsent`, `RunAudited`) stay valid and can never read it as saved.

`CommitBatchOrQueue` accepts any number of rows and splits them into chunks itself, because a command may pass 500 ids while the limits are 50 and 200. Before each chunk and before each single row it reads connectivity again, and once `shouldStop` is true it queues the rest without sending.

**Exceptions.** A throw before the request went out gives the row the result a single save gives today. A throw after it gives Unconfirmed. The service keeps a "reported" flag per index and fills every gap before it returns.

Rejected: choosing the path in the grid pump and again in `RunBulkRows` (two implementations); a fourth `FieldEditCommitKind` (every switch would need a new case).

### 3. Plumbing, hop by hop

**Grid:** `PumpGridFieldEdits(app, d, readOnlyMode)` → `BuildGridCommitRequest(app, edit)` per row → worker → **new** `AppController::CommitFieldEditBatchOrQueue(rows, onRow)`, which passes `IsShuttingDown()` as `shouldStop` → service → `PostCompletionToMainThread` → `ApplyCommitResultOnUiThread` → `FoldBulkRowResult`.

**These channels do not exist today and must be widened:**
1. `UiDrawSession` holds one `inFlightEdit`. Replace it with one vector `inFlightEdits` that holds every row being saved, so no reader can miss the extra rows. `HasUnlandedEdit`, the shutdown stash, `SmatchetUI_Layout.cpp:456` and the UI tests that read `g_ui.inFlightEdit` move over.
2. `UnsentFieldEdits::InFlight` is one request; it becomes a vector too. `QueueUnsentFieldEdits` queues it only when `InFlightStarted` is still false, before `Waiting`. `AppController.cpp:254-266` counts all of them.
3. `ApplyCommitResultOnUiThread` always clears `hasInFlightEdit`. For a batch, **one separate final completion** clears it, posted on every path, exceptions included. Each row's completion catches its own exceptions, because a throwing completion makes the dispatcher drop the rest of that drain.
4. `BuildGridCommitRequest` scans the pane's tickets per edit. Build one id index per batch, or 200 rows cost 200 scans in one frame.
5. `PendingFieldEdit` and `FieldEditCommitRequest` hold a full `TrackerField` by value, option list included. The rows of a batch share one field object, or the starting frame copies the options hundreds of times. Backlog J's `SharedTrackerField` does this for `PendingFieldEdit`; use it if J is on develop by then.

**Command:** `RunBulkRows` → **new** defaulted `IAppTicketMutations::SubmitFieldEditBatch(target, field, values, ids, onRow)` → `AppController` override using `BuildFieldEditRequest_` → service. The default loops over `SubmitFieldEditOrQueue`, with today's connectivity and `IsShuttingDown()` checks before each row, so the three test implementers compile unchanged. `PendingActionSubmitResult` gains `Unconfirmed`. The local apply posted to the UI must run per row, as `SubmitFieldEdit_` does.

**New visible state:** `BulkRowState::Unconfirmed` and `BulkSummary::Unconfirmed`; the command returns row state `"unconfirmed"`. `BulkSummaryToastType` returns Warning when any row is unconfirmed. A toast holds one row action, so that action selects the failed and the unconfirmed rows together. The command result and the guide say that `ticket.revert_bulk` does not cover unconfirmed rows. No persisted format changes.

### 4. What goes in bulk

| In bulk | Row by row |
|---|---|
| Replace, with the same final values and an identical built payload on every row | Add/Remove, or any different value per row |
| Jira Cloud: labels (REPLACE), priority, assignee, single/multi select, components, versions | Jira number, date and text fields (dates need another format, and the gain is small); Jira status (transition id differs per workflow), both estimates, sprint, rich text, cascading, clearing a value, any type not listed |
| Linear: every field `BuildIssueUpdateInput` accepts except description, including status and assignee | description; any batch Linear refuses |
| | undo, redo, revert, `ticket.revert_bulk` (they carry their own conflict base and must queue behind a pending edit) |

**Assignee is included.** The re-read protects trackers where a write replaces several people. Only GitHub and Plane return true from `ReplacesAllAssignees()`, and neither has a bulk path. The service still refuses a batch when it is true, so a later tracker cannot skip the check. Rejected: leaving assignee out, since it is the case the user first asked for.

**Ids.** Jira's bulk request needs integer option and component ids, and version and priority ids as text, but the payload builder can fall back to a name or to unchecked text when the catalog lacks the entry. If any value has no numeric id, `BulkFieldEditLimits` returns `MaxRows = 0`.

**Row counts**
- Linear 2 to 50. 50 rows need 2 requests instead of 100.
- Jira 10 to 200. Below about 10, one read + one POST + at least one poll does not clearly beat single saves; measure and adjust. The API allows 1,000 including subtasks; 200 leaves room for subtasks and limits how many rows one lost reply leaves unknown.

Rejected for Add/Remove: Jira's label ADD/REMOVE actions. They differ from the replace semantics that undo and Revert record. Possible later step.

### 5. Checks before a row joins

Per batch, read fresh each time: read-only mode and connectivity through `RouteWrite`. Offline queues every row one by one, with no request.

Per row:
1. It has an issue id and no `QueueBehindPending`.
2. No queued edit exists for the same cell. The queue is read once per batch, because `HasQueuedFieldEdit` loads the whole table on every call. Otherwise the row leaves the batch and behaves as today.
3. `TryBuildFieldEditPayloadForNetwork` succeeds (permission from loaded editmeta) and its payload equals the batch's.

No editmeta is fetched per row, since that would bring back one request per row. In place of the retry after HTTP 400:
- A row Jira rejects is Failed with Jira's reason, and its editmeta cache is invalidated.
- A 400 for the whole request sends the rows one by one, where the retry exists.

Rows that leave the batch run after it, through `CommitOrQueueBound`. After the first retryable failure in that loop, the remaining rows are queued without more requests. Each row gets one `field_edit_diff` audit pair from the service, never two; the client writes none.

### 6. Failure handling

| Event | Row result | User sees |
|---|---|---|
| Jira: row in `processedAccessibleIssues` | Applied → saved | normal summary |
| Jira: row in `failedAccessibleIssues` | Rejected → failed, not resent | "Jira did not change this issue: <reason>" |
| Jira: task ended, row in neither list | client re-reads; not changed → Rejected | "Jira could not open or edit this issue" |
| Jira: task FAILED or CANCELLED | processed rows saved, others re-read, then Rejected | per row |
| Jira 403 (not throttled) or 404 on the POST | NotApplied → row by row | nothing; logged once |
| 400 on the POST | NotApplied → row by row | per-row messages |
| 401 | one row is tried; if refused, all fail with that message | existing sign-in message |
| Before the write went out: throttled, no connection, cancelled | NotApplied → all queued | "queued" |
| Before the write went out: sign-in refused | one row is tried, as for 401 | existing sign-in message |
| Before the write went out: any other error | NotApplied → row by row | per-row messages |
| 429 on the POST | NotApplied → all queued | "queued" |
| Linear: issue id returned in `issues { id }` | Applied → saved | normal summary |
| Linear: success, but an issue is missing from the reply | Unknown → re-read | see below |
| Linear refuses the batch | NotApplied → row by row, so only the bad row fails | "Linear refused the batch. Sending the rows one by one." |
| Timeout, 5xx or unreadable reply after the POST | Unknown → re-read | see below |
| Poll limit reached, offline midway, or quit | Unknown → re-read if possible | see below |

**403/404 memory:** in memory, per site and account, until restart or account change. Not saved, because an admin can grant the permission at any time.

**Route by the error's kind, not by `RequestNotSent` alone.** `ResolveIssueUuid` sets that flag for every failure, a revoked key included, so routing on it would report "queued" for rows that can never be sent.

**The POST is never resent** unless it provably did not leave this machine, or was answered with 429. `TrackerPostLogged` already retries only the first case.

**Unknown rows.** The client re-reads only that field after 2, 5 and 10 s. On Jira it reads the issues directly (`issue/bulkfetch`), never through JQL search, whose index can lag. It compares raw ids, and compares labels and multi-value fields as sets.
- Value equals ours: Applied.
- Value differs and the Jira task has ended: Rejected.
- Otherwise: Unknown, shown as **Unconfirmed**. The row is not saved, not queued and not resent. It gets a Warning toast ("N rows not confirmed. Jira may still apply them; check them after the next sync."), a cell badge, and the Notification Center action. The next sync shows the truth. Its undo entry is dropped.

**A Jira task that is still running can overwrite a later edit.** Without a guard, this happens: 200 rows are set to Alice, the poll stops at its limit, the user sets row 150 to Bob and sees "saved", and then Jira reaches row 150 and writes Alice.
- `JiraClient` therefore remembers each unfinished task in memory: site, task id, field id and issue ids or keys.
- `JiraClient::UpdateIssueFields` is the one entry that every later write to the cell passes: grid, command, undo, revert and queue replay. For a remembered cell it asks for the task's status first. If the task has ended, it forgets the task and sends the edit. If the task still runs, or its status cannot be read, it returns a retryable "not sent" error, so the edit goes to the offline queue and is sent later, in order.
- The queued edit can raise a conflict question when it is replayed, since the cell then shows the batch's value. That question is true.
- A new batch over a remembered cell is refused the same way: `NotApplied`, queued.
- A restart loses this memory. Accepted: the task would have to outlive the poll limit and the restart.

**Why a set-to-value edit is not safe to replay here:** the first write may have landed and someone may have changed the value since, so a blind resend would overwrite them. Queueing has the ADR-0016 conflict check, but a write that did land differs from the captured base, so each such row raises a false conflict question. The unmerged branch `claude/offline-same-value` removes that question only for plain text, number, date and date-time fields, not for people, options, labels, status or estimates, which are the fields sent in bulk.

**Trade-off to state:** a single-row Linear save with a lost reply is queued today. In a batch it becomes Unconfirmed when the re-read also fails, so the user must check it. On quit such rows are queued instead (§ 7).

### 7. Progress, cancel, shutdown

- Everything runs on the existing commit worker. Badges show on all rows of the batch, plus one toast "Saving N rows".
- Poll after 0.5 s, 1 s, then every 2 s. Stop after 60 s without progress, or 3 min in total.
- **Cost:** later grid edits wait behind the batch, up to that limit. Order is preserved.
- Sleep in slices of at most 100 ms, checking `shouldStop` and the mutation cancel token. `shouldStop` must read `IsShuttingDown()`, because the token is raised only later, in `~AppController`.
- On quit, unsent rows go to the offline queue. Check `shouldStop` directly before the POST and return NotApplied with kind `Cancelled`. Do not pass it into `TrackerPostLogged` as the cancel callback: that function returns only the response, so a cancel before sending would look like a lost reply.
- **Sent but unsettled rows are queued too when the app quits**, as a single save with a lost reply is today. Nobody would see a badge or toast then, and completions are discarded after `BeginShutdown`. The conflict check protects a value changed since. The price is a possible false conflict question after the restart, which is better than an edit lost silently.
- No Cancel button: none exists for bulk jobs today, and cancelling would not undo processed rows. The existing debt entry stays open.

### 8. Connection reuse (A)

**The gain is modest, and the risk sits in writes.** B removes most requests. A saves the connect and TLS setup on the rest.

**Recommended:** keep a fresh `cpr::Session` per request and attach a leased `CURLSH` that shares connections, DNS and TLS sessions only.
- Lease key: scheme + host + port + account + CA path. One request holds a lease at a time; the session is destroyed before the lease returns.
- Headers, cookies, body and callbacks die with the session, so nothing carries over between requests, accounts or hosts. Redirects stay off.
- Idle limit about 30 s. Drop the pool after a connectivity change and in `~AppController` after the join.
- **POST always uses a fresh connection.** By my knowledge libcurl may resend a request itself, POST included, when a reused connection closes before any reply byte. That happens below our `RequestNotSent` rule.
- Only GET, and K's read-only `TrackerPostQueryLogged`, reuse by default.

Rejected: a pool of `cpr::Session` (cookies and callbacks persist); one global `CURLSH` with locks (libcurl documents connection sharing between concurrent threads as unsupported).

Measure with a debug log of `CURLINFO_NUM_CONNECTS` and `CURLINFO_APPCONNECT_TIME`, plus 20 live reads before and after. **If the median saving per read is under 50 ms, do not ship it.**

### 9. Jira request shapes

Read on 2026-12-26 from Atlassian's OpenAPI document (`swagger-v3.v3.json`), not tried against a live site.

- `POST /rest/api/3/bulk/issues/fields`: `selectedIssueIdsOrKeys[]`, `selectedActions[]` (field ids), `editedFieldsInput`, `sendBulkNotification`. Answers 201 `{taskId}`, 400, 401.
- `editedFieldsInput` groups used here. `fieldId` is part of every item except `priority`:
  - `labelsFields[]`: `{fieldId, bulkEditMultiSelectFieldOption: "REPLACE", labels: [{name}]}`
  - `priority`: `{priorityId}` (one object, not a list)
  - `singleSelectClearableUserPickerFields[]`: `{fieldId, user: {accountId}}`
  - `multipleSelectClearableUserPickerFields[]`: `{fieldId, users: [{accountId}]}`
  - `singleSelectFields[]`: `{fieldId, option: {optionId}}`; `multipleSelectFields[]`: `{fieldId, options: [{optionId}]}`. `optionId` is an integer.
  - `multiselectComponents`: `{fieldId, bulkEditMultiSelectFieldOption: "REPLACE", components: [{componentId}]}` (one object; `componentId` is an integer)
  - `multipleVersionPickerFields[]`: `{fieldId, bulkEditMultiSelectFieldOption: "REPLACE", versions: [{versionId}]}`; `singleVersionPickerFields[]`: `{fieldId, version: {versionId}}`. `versionId` and `priorityId` are text.
  - Not used: `clearableNumberFields`, `singleLineTextFields`, `datePickerFields` (`d/mmm/yy` or `dd-mm-yyyy`, not the ISO order a single save uses).
- `GET /rest/api/3/bulk/queue/{taskId}`: `status` is `ENQUEUED`, `RUNNING`, `COMPLETE`, `FAILED`, `CANCEL_REQUESTED`, `CANCELLED` or `DEAD`; `progressPercent`, `processedAccessibleIssues[]`, `failedAccessibleIssues{id: reasons[]}`, `invalidOrInaccessibleIssueCount`, `totalIssueCount`. `DEAD` is handled like `FAILED`; an unknown status counts as still running until the poll limit.
- `POST /rest/api/3/issue/bulkfetch` exists: `issueIdsOrKeys[]`, `fields[]`; 100 issues per call by default. It serves the key-to-id read and the re-read, in calls of 100.

## Files to modify

New files where possible, because several unmerged branches change the existing ones (§ Risks).

| Component | Files | Change |
|---|---|---|
| Tracker contract | new `Source/Core/include/Tracker/TrackerBulkEditTypes.h`; `include/ITrackerIssueMutations.h` | new file; two defaulted virtuals after `AddIssueToSprint` |
| Linear | new `src/Tracker/LinearIssueBatchMutation.cpp`, new `LinearBatchPure.{h,cpp}`; `LinearClient.h` | new files, two overrides |
| Jira | new `src/Tracker/JiraBulkEdit.cpp`, new `JiraBulkEditPure.{h,cpp}`; `JiraClient.h` | new files, two overrides, memory for "bulk not available" and for unfinished tasks; `JiraIssueMutation.cpp` (`UpdateIssueFields` asks about an unfinished task first) |
| Edit service (**the chokepoint**) | new `src/FieldEditBulkCommit.cpp`, new `FieldEditBulkPure.{h,cpp}`; `FieldEditPipelineService.{h,cpp}` | two public methods, `Unconfirmed` flag, `UnsentFieldEdits::InFlight` as a vector |
| App facade | `AppController.h`, `AppController_CatalogAndFieldEdit.cpp`, `AppController.cpp` (`StashUnsentFieldEdits`) | two forwards, shutdown widening |
| Grid | new `src/SmatchetGridBulkCommit.cpp` + internal header; `SmatchetGridFieldEditPipeline.cpp`, `SmatchetUiSession.h`, `BulkFieldEditPure.{h,cpp}`, `SmatchetUI_Layout.cpp:456`, `SmatchetLocalization.cpp` | batch dispatch, new row state, strings |
| Command | `include/Interfaces/IAppTicketMutations.h`, `PendingActionTypes.h`, `Commands/Builtin/BuiltinCommands_TicketMutations.cpp` | defaulted virtual, `Unconfirmed` flag, grouping in `RunBulkRows` |
| HTTP (separate PR, after K) | new `TrackerConnectionPool.{h,cpp}`; `TrackerHttpUtils.cpp`, `TrackerHttpClient.*` | behaviour only |
| Docs | Tracker and Ui leaf `AGENTS.md`, `docs/guides/{bulk-edit,cli,mcp,lua}.md` | "one edit, or one bulk batch, in flight"; the "unconfirmed" state |

## Existing utilities reused

- `RouteWrite`
- `TryBuildFieldEditPayloadForNetwork`
- `QueuePreparedEdit`
- `RunAudited`
- `TrackerError::ProvablyNotApplied`
- `ExtractJiraErrorMessage`
- `HasMutationPayload`
- `SelectGridRowsByIssueIds`
- `SetRowState`
- `Summarize`

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — the plan extracts nothing. `SmatchetGridFieldEditPipeline.cpp` is over 1,300 lines, so the batch code goes into a new file.

## UX Pillar callouts

- **Pillar 1 (perf, 144 Hz / 6.94 ms steady-state)**: up to 200 results can land together. Each posts its own completion, so the dispatcher's time budget spreads them over frames.
- **Pillar 2 (UI-thread never blocks > 100 ms without visible cue)**: every request, poll and re-read runs on the commit worker. All rows of the batch show the saving badge, and one toast names the row count.
- **Pillar 3 (never crash)**: an exception in the batch still completes every remaining row, or the grid's save gate would stay closed.
- **Pillar 4 (accessibility — keyboard nav / font scaling / WCAG AA)**: the not-confirmed state has text in the badge and the toast, not colour alone.
- **Pillar 6 (offline-first)**: unchanged. Offline rows go through the queue one by one, and no batch request is made.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. PR-fast: no mapped scenario found; run `perf.grid_edit_pump` before and after.
2. Pillar 2 scanner: fires for the poll and re-read loops.
3. Dispatcher drain: not changed, but loaded with up to 200 completions.
4. Visible cue: badge on every row of the batch.
5. Markers: none added.

## Risks / non-goals

- **Pillars.** 1: 200 results landing at once, so one completion per row, to let the dispatcher's time budget spread them. 2: all I/O on workers, poll loop marked `/* PILLAR2_WORKER_ONLY */`. 3: a throw in the batch must still complete every remaining row, or the grid gate stays closed. 4: badge and toast text, not colour alone. 6: offline is unchanged.
- **Merge conflicts**

| Branch | Overlap | Handling |
|---|---|---|
| K | rewrites `LinearIssueMutation.cpp` and `TrackerHttpUtils.cpp`, but **lacks develop's `SendWithAnswerLimit`** | bulk code in new files; A starts only from the merged result. K's `MutationWasRefused` / `ClassifyLinearFailure` are the right classifiers: reuse them once merged |
| J | `PendingFieldEdit::Field` becomes `SharedTrackerField`; cell keys renamed; reads `inFlightEdit` in `PrepareJobCore` | small mechanical merge; `PrepareJobCore` must also see `inFlightBatch` |
| M | rewrites the command file; `RunBulkRows` re-plans each row before sending | re-plan the chunk's rows, then group; keep this edit small |
| F, B, G | small | none |

- **Backend leakage:** task ids, numeric ids and UUIDs stay inside the clients.
- **Two build targets:** the new files compile into `SmatchetCore_DX12` too. No feature flag.
- **Custom Jira Cloud domains** fail `IsAtlassianCloudAuthority` and stay row by row. Safe, only slower.
- **Unconfirmed, check before or during the slice:** whether Jira can list an issue as processed although the field was left unchanged, for example because it is not on the issue's edit screen; whether a refused Linear batch wrote nothing; whether Linear's lookup filter finds archived issues; what the POST returns without the "Bulk change" permission (the spec lists only 201, 400 and 401 for the POST, 403 only for the GET); job duration and concurrency limit; Linear's tolerance for a 50-clause filter; libcurl 8.24.0's share and resend behaviour (pinned version checked, its source not).
- **Non-goals:** parallel saves, bulk Add/Remove, bulk status changes on Jira, a Cancel button for bulk jobs.

## Implementation handoff

Sizes are rough line estimates (product + tests). Three PRs: S0 to S3 (the shared path and Linear), then S4 (Jira Cloud), then S5 (connection reuse). S4 is separate because it was to have a live Jira Cloud run before it merges (dropped by the owner on 2026-12-29, § Deviations), and Linear should not wait for that.

**S0 characterization tests** (0 + 150). Pin: one edit in flight, shutdown stash, `RunBulkRows` row order and states, one audit pair per row.

**S1a seam and Linear** (Tracker; 350 + 350)
- Write set: `TrackerBulkEditTypes.h`, `ITrackerIssueMutations.h`, `LinearClient.h`, the new Linear files, Tracker `AGENTS.md`, tests.
- One lookup for all keys (`ParseLinearIssueKey`, `or:[{team.key, number}]`), then `issueBatchUpdate(ids, input)` with `ToIssueUpdateInput(payload)`.
- An unresolved key is NotApplied and goes row by row, since a single save resolves through `issue(id:)` and may still find an archived or moved issue. A failed lookup is NotApplied for all rows, with the error's own kind.
- The mutation asks for `issues { id }`. Only returned ids are Applied.

**S1b service** (edit service; 300 + 350)
- Write set: `FieldEditPipelineService.{h,cpp}`, `FieldEditBulkCommit.cpp`, `FieldEditBulkPure.{h,cpp}`, tests.
- Invariants: `onRow` once per index, exceptions included; `Unconfirmed` queued only on quit; rows that fall back reuse their open audit pair.

**S2 grid** (Ui; 300 + 250)
- Write set: the grid files in § Files to modify, the `AppController` forward, `UnsentFieldEdits` handling, Ui `AGENTS.md`. The facade and shutdown edits stay in this slice because the grid is their only caller.
- Take only the **contiguous** front run with the same `BulkJobId`, target and values, not undo/redo, up to `BulkChunkSize`. Contiguous keeps the order of edits.
- Keys: `grid.bulk.saving_rows`, `grid.bulk.unconfirmed`, `grid.bulk.unconfirmed_hint`, `grid.bulk.select_unconfirmed`, `grid.bulk.batch_refused`.

**S3 command** (Commands; 120 + 150)
- Write set: `IAppTicketMutations.h`, `PendingActionTypes.h`, `BuiltinCommands_TicketMutations.cpp`, the `AppController` override, guides.
- Group contiguous rows without `Skip` or `HasBase` and with equal values.

**S4 Jira Cloud** (Tracker; 650 + 600)
- Write set: the new Jira files, `JiraClient.h`, `docs/guides/bulk-edit.md`, tests.
- Use `AuthedSiteConfig(ConfigManager::Load(), ...)` and `json_safe::ParseBounded`. The core is a free function taking base URL and headers, so loopback tests need no seam in the client.
- An unsupported field type gives `MaxRows = 0`. A key the id read does not return leaves the batch and goes row by row.
- The unfinished-task memory and its check in `UpdateIssueFields` are part of this slice, not a follow-up.

**S5 connection reuse** (Tracker HTTP; 300 + 250). Only after K is on develop with `SendWithAnswerLimit` kept. Write set: `TrackerConnectionPool.*`, `TrackerHttpUtils.cpp`, `TrackerHttpClient.*`, tests.

Add new test files to `tests/CMakeLists.txt`. The implementer fills in § Implementation log, § Deviations from plan and § Verification (actual) of this plan.

## Verification

- **Test-first (keep this bullet)**: S0 above; these tests land before any product commit.
- **A, Linear HTTP** (`tests/Core/LinearIssueBatchHttp.test.cpp`): 50 rows give 2 requests; refusal, 429, lost reply with and without a matching re-read, unresolved key goes row by row, a revoked key during the lookup is not queued, a reply with fewer issues than sent, account switch between the write and the re-read.
- **A, Jira HTTP** (`tests/Core/JiraBulkEditHttp.test.cpp`): every Jira row of § 6; ids mapped to keys; POST sent once on timeout; 403 remembered for the session and forgotten on account change; poll bound; `shouldStop` ends the wait within 200 ms; DC never calls the endpoint; **poll limit reached, then an edit and an undo of the same cell: held back while the task runs, sent once it has ended**; labels in another order count as equal; a value without a numeric id is not sent in bulk; the re-read never uses JQL.
- **A, service** (`tests/Core/FieldEditBulkCommit.test.cpp`): one result and one audit pair per row; mixed eligible and ineligible rows; offline queues all with zero requests; read-only refuses all; unconfirmed queued only on quit; a throw before and after the write completes all rows with the right state; 500 rows are split into chunks; quit and connection loss during the row-by-row fallback queue the rest.
- **A, shutdown** (extend `AppControllerBulkEditShutdown.posix.test.cpp`): batch not started → queued; batch started → not queued twice; quit directly before the POST → every row queued; quit after it → unsettled rows queued once.
- **A, command** (extend `BuiltinFacetCommands.test.cpp`): grouping, `"unconfirmed"`, revert stays per row.
- **A, S5:** client ports counted on the loopback server; two accounts never share a connection; cookies do not carry over; a server that closes an idle connection receives a POST exactly once.
- **E** (extend `tests/ui/bulk_field_edit.test.cpp`): badges on all rows, gate released once, gate released when a row's completion throws, an all-unconfirmed job shows a Warning, the select action, a later single edit lands after the batch.
- **Perf:** p99 at most 10.0 ms while 200 rows land, and for the frame that starts a 200-row batch on a field with thousands of options.
- **Build:** `SmatchetStandalone` and `SmatchetCore_DX12`.
- **E, live only** (follow-up: a credential-gated smoke test, before or with S4/S5): the unconfirmed API points above, timing for the row minimum, who gets notified, connection gain. The condition "one real Jira Cloud run before S4 merges" was dropped by the owner on 2026-12-29 (§ Deviations); fakes cannot prove the request shape.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: the canonical `scripts/dev/test-docs.sh` suite green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: done 2026-12-26 as an independent review against the code; the outcome is in § Deviations.
- **Manual residue**: one live Jira Cloud run, no longer a condition for the merge. It needs the user's own site and sign-in. The follow-up is a credential-gated smoke test ([backlog entry](../../self-improvement/categories/tooling/2026-12-26-jira-cloud-bulk-edit-live-smoke-test.md)).

## Open questions

- **Q1 (settled 2026-12-26 in autonomous mode, the user can change it):** does Jira notify watchers about a bulk edit? Yes (`sendBulkNotification: true`), because single saves notify today.
- **Q2 (user, before S5):** may PUT, PATCH and DELETE reuse connections too? Recommended: yes, because our code already repeats them after a lost reply. Without it, a row-by-row save gains nothing from S5.
- **Q3 (probe, S4):** the unconfirmed points in § Risks.

## Out of scope (flagged, not designed)

- Bulk Add/Remove of labels through Jira's own ADD / REMOVE actions: possible later; undo and Revert record replaced values today.
- Queueing not-confirmed rows while the app runs, instead of leaving them to the user: needs a same-value check for people, options, labels and status first. The fix for #3363 does not cover those.

## Implementation log
*(populated post-ship per `AGENTS.md` § Plan revision after implementation — bullet per shipped commit: `<sha> · <one-line summary>`)*

- `cbb833770` · S1 to S3 (first PR): shared batch path and Linear; grid and progress; `ticket.set_field_bulk`; tests, guides and the smoke-test follow-up.
- `e3962033a` · merge of #3403: the Linear batch moved onto its request code, and a ticket without access no longer stops the other rows.
- `fb7768f0d` · merge of develop up to #3409.
- `1dc52a570` · every queued write stays with the account it was made on; a waiting row reads its estimates again; a refused row drops its cached edit rules.
- `4c69db240` · #3416 merged: S1 to S3 with the four commits above.
- S4 (second PR): Jira Cloud. One id read, one bulk edit, its background task and the read-back; the memory for unfinished tasks and its check in `UpdateIssueFields`.
- S5 (connection reuse): built and measured, not shipped. It saved about 20 to 35 ms per request on Jira and Linear, under the 50 ms limit set above.
- Open: a live Jira Cloud run. It no longer blocks the merge (§ Deviations).

## Deviations from plan
*(populated post-ship — what changed, removed, or deferred relative to the original plan, with one-line rationale per item)*

- **Before coding, 2026-12-26: stress test.** An independent review of the first draft against the code reported 15 findings. Changed because of it: later writes to a cell wait for an unfinished Jira task; the client owns the re-read; errors are routed by kind; unsettled rows are queued on quit; the service splits large batches; one separate completion releases the grid's save gate; Jira number, date and text fields stay row by row; one in-flight vector instead of two members; more tests.
- **Not adopted:** a plan of its own for connection reuse (S5), because the user chose both parts together; and the reported dead link to this file, because tier-less plan links are the project's convention and the link check resolves them.

**S1 to S3 (shared path, Linear, grid, command):**

- The rows of a batch share one field and value (`FieldEditBatchRequest`), so the payload is built once and not compared per row.
- The routing helper (`FieldEditBulkPure.h`) is header-only. `WaitUnlessStopped` is a shared helper that takes its delays as arguments, so tests do not wait.
- After any retryable bulk error the rest of the batch is queued, not tried row by row against a tracker that just failed.
- The session keeps `inFlightEdit` for a single edit and adds `inFlightBatch`, instead of one vector for both. The existing UI tests and diagnostics read `inFlightEdit`.
- The grid's batch code is a new file (`SmatchetGridBulkCommit.cpp`), because the pipeline file is over the 1,200-line guideline.
- Fewer texts than S2 lists: a count, a line label and the cell message for "not confirmed". A batch that Linear refuses as a whole goes row by row and leaves a log line, not a toast.
- `IAppTicketMutations::SubmitFieldEditBatch` has a default that writes row by row, so other implementers need no change.
- A refused row drops the ticket's cached edit rules in this PR already, not in S4.

**After the code review of S1 to S3:**

- A Linear answer with errors counts as "not applied" only when nothing in it shows that the mutation ran. After an error below the mutation, or one that does not blame the input, the rows are unknown, and they are read back instead of sent again. When the answer says `success: true` beside an error, the issues it lists are saved and only the others are read back.
- After a refused sign-in one row is tried by itself. Only when that row is refused for the same reason are the other rows failed without a request, across every chunk of the batch.
- A row that was sent and could then not be saved offline stays "not confirmed".
- Undo no longer waits for the last row of a batch: rows whose result is applied count as landed.
- Applying up to 50 results does not need a publish of its own: the main-thread queue stops after 4 ms per frame and carries the rest over (`MainThreadDispatcher::DrainBudget`). Reasoned from the code, not measured.
- `FailCommitsAtForTest` (private to the grid's commit files) makes the worker's start, the sending or the applying fail on request. No input reaches those three paths, and each must still settle every row and open the gate.
- A row that is sent by itself takes its ticket's estimates and issue type again right before it goes out (`FieldEditBatchRequest::Refresh`). A long job on a tracker without a bulk request would otherwise send an estimate as it was when the job began. The conflict base stays the one read when the rows of one value started. In add and remove mode the values are older than that: this gap is on develop too and stays open as Issue #3104.
- The tests of S1 to S3 land in the same commit as the code, not before it: the code they pin already had tests (`tests/Core/FieldEditPipelineService.test.cpp:729` and `:949`, `tests/Commands/BuiltinFacetCommands.test.cpp:1540`, `tests/ui/bulk_field_edit.test.cpp:660`).
- The merge of #3393 changed what `CaptureTicketSnapshots` needs: the bulk path sets the row's target before it, so a field that a Jira row does not hold gives no base.
- The merge of #3403 brought one place for Linear requests (`LinearGraphQl`). The single save's rules for a mutation's answer moved there as `PostLinearMutation`, and both paths use them. The bulk path's own rule came along: an error whose path goes below the mutation means that the write ran. So a create whose new issue could not be read back is no longer reported as refused.
- `BulkUpdateField` goes through `LinearClient::SiteAuth`, so a batch is not sent once the settings name another team. That check knows host and team, not the account; the next point covers the account.
- An edit keeps the Linear account it was made with (`PendingActionTarget::QueuedAccount`, read when the target is latched, #2922). The grid sends a large selection as several batches, so a mark taken per batch would let the later ones go to another workspace with the same issue keys. When the settings name another account, single saves and batches are queued under the first one, or fail with the reason when the field cannot be queued. The check for a single save, its message and the undo rule came with #3409: an undo stays with the account of the edit it takes back, so it waits with it. `ticket.revert_bulk` refuses a job of another account. A comment or another queued action follows the same rule: it waits for its account.
- **Known limit:** the mark is read when the user acts, not when the row was loaded. After a new Linear API key is saved, a pane keeps its rows until its next sync, because the site's cache key does not name the account. An edit of such a row goes to the new account, as it did before this plan. Fixing that needs a cache key per account ([#3421](https://github.com/alexandrosk0/Smatchet/issues/3421)).
- Since #3401 a Jira estimate edit reads the other estimate first, unless the row holds it. A waiting row of a command's bulk edit takes that fact again together with its estimates (`FieldEditPipelineService::RefreshSnapshots`); otherwise a view that stopped loading the other estimate would let a blank replace it.
- Since #3403 Linear's `FORBIDDEN` counts as a sign-in error. It can be about one ticket, so only HTTP 401 or a missing key stops the other rows (`IsSignInRefusal`); after any other such error each row is tried by itself.

**S4 (Jira Cloud):**

- Version ids are text in Jira's request, not integers as the first draft of this plan said. Priority ids are text too.
- The memory for unfinished tasks is one per process, not one per client, because every pane has its own `JiraClient`. An entry is dropped after 30 minutes, so a status that can no longer be read does not hold a cell back until the restart. It is found by site, not by account: a task also overwrites what another account saved since.
- A bulk edit is in that memory from the moment it is sent, not only after we stop waiting for it: another writer (grid, replay, MCP, Lua) could otherwise save a newer value that Jira then replaces.
- An edit that waits for such a task uses `TrackerError::WaitsForSetup`, so the queue keeps it and spends no attempt. It does not count as an unreachable tracker, so the other rows of the job are still sent.
- Custom people fields stay row by row; only `assignee` is sent in bulk. Estimates stay out, so the grid batch needs no `Refresh`.
- An answer to the write that is lost before it names its task leaves no task to ask about. Its rows are read back, and a later edit of any of its cells is held back for three minutes, because Jira may still write them. That includes a cell that already shows the new value: it may have held that value before.
- The limit of 3 minutes is split: 2 min 15 s for following the task and 45 s for reading back. Both also end a request or a retry that is under way, so a server that asks for long waits cannot stretch them.
- Of two bulk edits that start at the same moment on the same cells, the later one waits: each is remembered before it looks for earlier ones.
- "Still running" is used again for 2 seconds, since every waiting row of the offline queue asks on every pass. When Jira cannot be reached, an edit that would have to ask says so instead of waiting, so the job stops trying its other rows.
- 2026-12-29: the owner decided to merge S4 without the live Jira Cloud run that § Verification asks for. The request shape, the permission and the task states are therefore still unproven against a real site. If Jira refuses the bulk request, each row is saved by itself as before.
- A live run is done by hand in the app, because the live check tool (`tests/live/tracker_live_writes.cpp`) builds on Linux only. The log line `JiraClient::BulkUpdateField: field=… issues=… confirmed=… task=…` proves that one request was used. Adding the bulk edit to that tool stays an open entry.
- The files are named `JiraIssueBulkMutation.{h,cpp}` and `JiraBulkTaskMemory.{h,cpp}`, and the HTTP tests `tests/Core/JiraIssueBulkHttp.test.cpp`.
- An import row that updates an existing issue goes through the create queue. When its update is held back for a running bulk edit, the row waits there too and spends no attempt (`IssueCreateResult::ErrorWaits`); otherwise five passes would move it to the failed list, from where a restore creates a new issue.
- An edit that is held back for a running bulk edit leaves no audit entry, because nothing was sent and the queue asks again on every pass. This is the rule that #3409 brought for every client.

## Verification (actual)
*(populated post-ship — what was actually tested + result, passed / failed / not-run)*

**S1 to S3, 2026-12-26 and 27, on Windows, with develop up to #3409 merged in (`1dc52a570`):**

- Unit tests: 6,353 of 6,353 passed and 1 was skipped. Lua tests: 91 of 91.
- UI tests: `BulkFieldEdit` 50 of 50, `GridSpreadsheet` 46 of 46.
- Lint, docs suite, duplication and function size against develop: clean.
- Code review of the whole branch: no finding above Low.
- Builds: the unit rig and the app with the UI tests. `SmatchetPackageUnrealLibs_DX12` was last built before #3403 was merged in; CI builds it.
- Not run: a live Linear workspace ([open entry](../../self-improvement/categories/tooling/2026-12-23-tracker-parity-live-write-checks.md)), the frame-time checks (200 landing rows, and the frame that starts such a batch), and the POSIX and sanitizer lanes, which only CI has.
- The shutdown tests (`AppControllerBulkEditShutdown.posix.test.cpp`) build in CI on Linux only. On Windows they were linked by hand against the Unreal core library before #3403: all 10 passed, and the refresh case fails on the code before the fix.

**Accepted from the last review (all Low):**

- The account check and the send load the settings separately. A key saved in the few milliseconds between them would send that one batch with the new key. A single save on develop has the same gap. S4 must not copy it for Jira Cloud.
- On Linear the bulk popup hashes the key again on every frame it draws. That is work in memory, not measured.
- Lua's edit functions return only `"queued"`; they do not say that the edit waits for its API key.

**S4, 2026-12-27, on Windows, on develop with #3416 merged in (`4c69db240`):**

- Unit tests: 6,470 of 6,470 passed and 1 was skipped. Lua tests: 93 of 93.
- UI tests: `BulkFieldEdit` 50 of 50, `GridSpreadsheet` 46 of 46.
- The test for a stop right before the write fails when that check is taken out of the code.
- Lint, docs suite, duplication and function size against develop: clean. `ninja-iter-unreal-msvc` builds.
- Not run: a live Jira Cloud site (skipped by the owner on 2026-12-29), the frame-time checks, and the POSIX and sanitizer lanes, which only CI has.
- Not tested: a write that never left the computer, for example because the site's name could not be resolved.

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
