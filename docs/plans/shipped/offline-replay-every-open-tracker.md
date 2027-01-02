# Plan — offline replay for every open tracker
<!-- plan-date: 2026-12-30 -->

> **Slug**: `offline-replay-every-open-tracker`
>
> **Status**: `shipped`

## Context

Issue #3303. When a tracker answers again, send the queued writes of every open tracker, each through its own client, at most once, without waiting for focus. "Open tracker" means a live pane context that has a client.

The line numbers are from PR #3529 with PR #3520 merged in; both land before this change. Everything was read, nothing was run. Inferred points are marked **[inferred]**. Paths are relative to `Source/Core/` unless they start with `docs/`, `tests/` or `scripts/`.

### What happens today

**The Issue is accurate.** Rows are not lost; they wait until a pane with the same key has focus.

1. `WireCoreServices` (`src/AppController_Init.cpp`, comment near :185; develop :201) builds one focus-following `GridContextDepsAdapter`. The monitor, `OfflineQueueService` and `PendingActionQueueService` all use it.
2. Each tick latches one backend, the focused pane's (`GridContextDepsAdapter::LatchReplayBackend`, `src/GridContextDepsAdapter.cpp:87`):
   - field edits: `src/Sync/OfflineQueueService.cpp:1159`
   - creates: `OfflineQueueService.cpp:2534`
   - comments, worklogs and uploads: `src/Sync/PendingActionQueueService.cpp:556`
3. `FilterRowsToReplayBackendKey` (`OfflineQueueService.cpp:130`) leaves rows of other keys queued and spends no attempt.

**The Issue does not mention:**

- **All three queues are affected**, not only field edits.
- **Reachability is mixed between trackers.**
  - The monitor probes only the focused backend, but every pane's sync writes the same global state (`GridContextDepsAdapter.cpp:421`).
  - A failed sync of any pane also pushes all replay timers (`src/Sync/TicketSyncService.cpp:401`, `:640`). So a dead, unfocused Jira pane already delays GitHub's rows.
- **A create uses the focused pane's catalog and required fields**, not its own tracker's (`OfflineQueueService.cpp:2563`, `:2439`). Known debt, closed by slice 1: "A create replay takes the field catalog and required fields from the pane focused at that moment" in `docs/self-improvement/categories/applied.md`. Fan-out without fixing this would make it common.

**Rows whose tracker has no live pane** stay queued, spend no attempt, and are marked "held" in the panel (`src/Ui/SmatchetOfflineQueueUi.cpp:1069`, `:2185`). This plan keeps that. Details:

- A non-default pane hidden for 30 s is retired and loses its client (`src/AppController_PaneContexts.cpp:68`, `:1280`).
- The default context is permanent, even with its tab closed.
- A new pane has a key but no client until its first sync.

### Options

| | A. One service pair per live key | B. One pair, explicit targets (**recommended**) | C. Services per pane |
|---|---|---|---|
| Two panes on one tracker | safe | safe: one target per key | **double send** unless ownership is added across panes |
| Pane closes mid-pass | services must outlive their passes | no change: services live as long as the app | services die with the pane |
| Panel, discard, draft holds, snapshots | split; many `AppController` delegators change | unchanged, still one | split per pane |
| Main cost | large refactor | state that assumed one pass at a time must become overlap-safe | largest and riskiest |

Also rejected: B with a single pass that visits the targets in turn. One hanging tracker would hold up the others until its timeouts end.

## Approach

Option B.

**1. Targets.** Each tick asks the adapter for one target per distinct cache key that has a client, focused pane first. The existing per-row site, account and hold checks run unchanged, and are asked again before each send.

**2. Schedule: new `smatchet::sync::ReplaySchedule`.** Three instances (creates, field edits, actions), mutex-guarded.

- The due time and "held at settings" are per **key**. In-flight is per **lane**.
- Lane = the key, except that all Linear keys share one lane. Only Linear rows change key while the app runs (`src/Sync/TrackerAccountService.cpp:81`, `:84`), and that re-keying does not skip a field edit being sent. One Linear lane means two passes never own the same row.
- `TryBegin` returns a move-only guard. Its destructor frees the lane on every exit: exception, refused launch, shutdown.

**3. Reachability: new `smatchet::sync::ReplayReachability`.** Mutex-guarded, per key: down or not, failure count, next check time, check in flight.

- `Ask(key)` answers `Send`, `CheckFirst` or `Wait`.
- For a down key whose check is due, **the pass probes first on its own worker**. If the probe fails, the pass ends with no attempt spent and the backoff grows (existing `DegradedProbeInterval`, 20/40/80/120 s). No second probe driver is needed.
- When any key goes from down to up, every other down key becomes due at once. That is the reported case: GitHub answers, so Jira is checked on the next frame and its rows go out.
- Writers: the monitor's probe result, each pane's own sync result, and replay results.
- The global state, status bar, banner and live-write routing stay as they are.

**4. Overlap-safe service state.** These are correct today only because passes never overlap:

| State | Danger with two passes | Change |
|---|---|---|
| `PendingCreateHolds::BeginPass()` clears `taken_` for all | a draft can take a row being sent, so **the issue is filed twice** | keep `taken` and `released` per lane |
| `sendingCreateId_`, `sendingFieldEditId_` (one id each) | discard is allowed on a row being sent | sets of ids; the edit set stays under `fieldEditSendMutex_` |
| `BeginFieldEditSend` (`:1692`) | does not compare the key, or whether the id is already being sent | refuse both |
| `unsavedCreateResults_` | data race | own mutex, with find, store and erase helpers |
| field-edit loop | no shutdown check (creates have one at `:2597`) | break on `IsShuttingDown()` |

**5. Lifetime.**

- A pass holds `shared_ptr`s to its client and cache, plus a pane id and generation. It never holds a pane pointer.
- If a pane is closed or re-pointed mid-pass, the old client finishes its row. The lane stays busy, so a new pane on that key cannot start a second pass.
- At quit, the existing order applies: cancel, then join the workers.

**6. After a pass.** Refresh with `ShowCreatedIssues(target, {})`, which is bound to the pane and checks its generation. Today's `BackendGeneration()` / `RefreshLocalData()` pair (`:1237-1241`) reads the focused pane.

## Interface contracts

**`include/IOfflineQueueDeps.h`** (production implementer: `GridContextDepsAdapter`; fake: `tests/support/FakeOfflineQueueDeps.h`):

```cpp
// LatchedReplayBackend gains (aliasing the backend, ADR-0012):
std::shared_ptr<ITrackerConnectivity> Connectivity;

virtual std::vector<LatchedReplayBackend> LatchReplayTargets() const = 0;   // replaces LatchReplayBackend()
enum class ReplayGate { Send, CheckFirst, Wait };
virtual ReplayGate AskReplayGate(const std::string& key) { return ReplayGate::Send; } // replaces IsTrackerKnownDown()
virtual bool CheckTargetAnswers(const LatchedReplayBackend& target) { return true; }  // worker only, blocking
virtual void RequestConnectivityProbe(const std::string& key) {}            // was: no parameter
virtual void NoteTrackerAnswered(const std::string& key);                   // default: the existing success notify
virtual RequiredFieldSet GetRequiredFieldSet(const std::string& key, /* the existing three */) = 0;
```

**`include/IConnectivityDeps.h`**: add defaulted `CacheBackendKey()` and `NoteTrackerState(key, state)`.

**`ITicketSyncDeps`**: no change. **Persisted formats, wire schemas, `ITrackerBackend`**: no change.

**Plumbing, checked hop by hop:**

- **Targets.** Tick → `deps_.LatchReplayTargets()` → adapter. Collect the contexts under `gridContextsMutex_`, release it, then call `LatchBackend()` on each. This is the pattern `TrackerForQueuedRow` already uses (~:110-155).
- **Outage push: the channel is missing today.** `TicketSyncService` → pane adapter (`GridContextDepsAdapter.cpp:435`) → `AppController` (`AppController_Connectivity.cpp:126`) → monitor (`:88`) → `deps_.PushReplayTimers`, which is focus-following. The pane is lost on the way. **Fix:** the pane adapter pushes its own `ctx()` key straight to both services. `PushReplayTimersForward` gains a `key` parameter in both.
- **Monitor result.** The monitor must read the focused key before and after it latches the backend, and note the result only if both reads match.
- **Own required fields.** `AppController::GetRequiredFieldSet` (`AppController_IssueCreateOffline.cpp:75`) works on the focused pane. Add a private overload that takes a given catalog and client. The public method and its UI callers stay.
- **Own catalog.** `TrackerForQueuedRow(key).Fields` already provides it.

**Chokepoint:** the change sites are `GridContextDepsAdapter` and the three ticks. UI and command callers do not change.

**#3529, `ReplayOfflineQueuesNow`** (`AppController_Connectivity.cpp:205`):

- It counts rows of every target as sendable, not only `latched.CacheKey`.
- It starts when at least one target has sendable rows, has its token and is not down.
- `token-withheld` and `tracker-offline` are returned only when they explain every sendable row.
- Unless `dryRun`, it also makes the checks of down keys due.
- Reason names and result fields stay. The text changes from "current tracker" to "every open tracker".
- `RetryOfflineQueuesNow` (`AppController_IssueCreateOffline.cpp:661`) also makes the checks due.

**#3520:** `KeepFieldFailures`, `SettleSentCreate` and the create claims work per row. Keep them.

## Files to modify

| File | Change |
|---|---|
| `include/Sync/ReplaySchedule.h`, `include/Sync/ReplayReachability.h`, `src/Sync/ReplayReachability.cpp` | new |
| `include/Sync/PendingCreateHold.h` | per-lane state |
| `include/IOfflineQueueDeps.h`, `include/IConnectivityDeps.h` | interface changes above |
| `include/Sync/OfflineQueueService.h`, `src/Sync/OfflineQueueService.cpp` | loop over targets, schedule, overlap-safe state |
| `include/Sync/PendingActionQueueService.h`, `src/Sync/PendingActionQueueService.cpp` | loop over targets, schedule; row claims unchanged |
| `include/GridContextDepsAdapter.h`, `src/GridContextDepsAdapter.cpp` | implement the above |
| `src/ConnectivityMonitorService.cpp` | note its result per key |
| `include/AppController.h`, `src/AppController_Init.cpp`, `_IssueCreateOffline.cpp`, `_Connectivity.cpp`, `_CatalogAndFieldEdit.cpp` | own the reachability object; private overload; replay-now |
| `include/Interfaces/IAppOfflineQueue.h`, `src/Commands/Builtin/BuiltinCommands_Offline.cpp` | text only |
| `tests/**`, `tests/CMakeLists.txt`, docs | see Verification and Documentation corrections |

The root build list may also need the new `.cpp` **[inferred: not checked]**. No new `AppController.h` includer.

## Existing utilities reused

`TrackerForQueuedRow`, `PanesOfCacheKey_`, `ShowSavedTicketsInPane_`, `DegradedProbeInterval`, `LaunchBackgroundTask`, `SourcedSnapshot`, `cache_keys::QueuedWriteHoldReason` / `DraftHoldReason` / `WaitsForWithheldToken`.

## Extraction sizing

N/A: nothing is extracted. `OfflineQueueService.cpp` is already over the 1,200-line warning, so new logic goes in the new files.

## UX Pillar callouts

1. **Performance**: a tick returns before latching anything when its queue is empty or nothing is due.
2. **Never freezes**: probes, sends and SQLite stay on workers.
3. **Never crashes**: no pane pointer crosses into a worker; lanes are freed by RAII.
4. **Accessibility**: no UI change.

Pillar 6 (offline-first) is the purpose of the fix.

## Perf-review-system gates

1. **PR-fast**: `side-by-side-2-grid` and `concurrent-sync` cover two live panes. No new scenario.
2. **Pillar 1**: no measurable change expected with an empty queue.
3. **Pillar 2**: no new UI-thread I/O.
4. **Baselines**: none to update.
5. **Perf markers**: none new.

## Risks / non-goals

| Risk | Handling |
|---|---|
| Double send from overlapping passes | lanes and per-lane holds; land slice 2 before fan-out |
| Wrong site or account | key and account checks unchanged; the send gate also compares the key |
| Wrong field shapes for an unfocused create | own catalog; the create waits, with no attempt spent, while that catalog is empty |
| A Jira probe asks the **active** site (`src/Tracker/JiraClient.cpp:32`), not the client's own | a down Jira key off the active site gets `Wait`. Panes are moved to the active site anyway (`ResyncPanesOffActiveSite`) |
| More parallel work | at most 3 passes per open key; quit waits for the slowest |
| A success from a focus-following caller credits the wrong key after a focus change | costs at most one failed attempt |
| Second build target | the Core changes must also compile for `SmatchetCore_DX12` |

**Non-goals:** replay for trackers with no open pane; per-tracker status bar or banner; any change to live-write routing.

## Implementation handoff

One owner, **Sync** (`src/Sync/AGENTS.md`). Slices 1-4 also touch `AppController*` and the adapter, which have no leaf `AGENTS.md`: the interface and its only production implementer must change in the same commit. Slices run in order, one commit each, in one PR.

| Slice | Content | Must hold |
|---|---|---|
| 0 | Characterization tests only | green on unmodified product code |
| 1 | Own catalog and required fields for creates; closes the debt entry | still one target |
| 2 | `ReplaySchedule`, per-lane holds, id sets, results mutex, shutdown break | still one target; no behaviour change except the shutdown break |
| 3 | `ReplayReachability`, keyed signals, outage-push fix | a dead unfocused tracker no longer delays the focused one |
| 4 | `LatchReplayTargets` fan-out, replay-now, retry-now | the Issue is fixed |
| 5 | Documentation | `test-docs.sh` passes |

**Decided; do not reopen:**
- one service pair
- one target per key
- one lane for all Linear keys
- the probe runs inside the pass
- the global connectivity state is untouched

**Symbols to sweep:** `LatchReplayBackend`, `IsTrackerKnownDown`, `RequestConnectivityProbe`, `GetRequiredFieldSet`, `PushReplayTimersForward`, `RestartReplayTimersNow`, `NextCreateReplayAtForTest`, `sendingCreateId_`, `sendingFieldEditId_`, `unsavedCreateResults_`, `BeginPass`, `TryTake`.

The largest test fallout is `tests/Core/OfflineQueueServiceRuntime.test.cpp`: 75 lines match the interface and timer names in that list. Keep single-target helpers in the fake so most cases stay unchanged.

The agent that ships a slice appends `## Implementation log`, `## Deviations from plan` and `## Verification (actual)` to this plan.

## Verification

**Test-first (slice 0, bucket A)**

- With GitHub focused and Jira open, only GitHub rows replay; Jira rows keep 0 attempts. Slice 4 inverts this.
- A failed sync of an unfocused pane pauses every replay. Slice 3 inverts this.
- A create reads the focused pane's catalog. Slice 1 inverts this.
- Rows with no live pane are left alone. This stays.

**New behaviour (bucket A)**

- Both keys replay, each through its own client only, for all three queues.
- Two panes on one key send once.
- One tracker hangs or is down: the other's rows still go, and the down one spends no attempt.
- One key answers again: the other down key is checked at once.
- Backoff and "held at settings" are per key.
- Two Linear keys never run together, including when a row is re-keyed mid-pass.
- With two passes running, a draft cannot take a row being sent, and discard is refused for both.
- Unit tests for `ReplaySchedule` and `ReplayReachability`, including release after an exception.

**Real controller (bucket A, `tests/Core/*.posix.test.cpp`)**

- The Issue's scenario from start to end.
- A pane is closed, retired or re-pointed mid-pass.
- "Retry now" during a pass.
- Quit mid-pass.
- Replay-now counts and reasons over two trackers.

**ThreadSanitizer (bucket A)**

- Real threads run two overlapping passes with draft holds, discards, snapshot publishing and focus changes.
- Add the new tests and `OfflineQueueTwoBackendReplay.test.cpp` to `SmatchetTsanTests` (`tests/CMakeLists.txt`); that file is not in it today.
- Use one fake client per key: `FakeTrackerClient` records creates without a lock.

**UI (bucket E)**: a two-pane case in `tests/ui/offline_first.test.cpp`, run by `scripts/dev/test-ui-offline-first.sh`.

**Build and docs**: `SmatchetStandalone SmatchetCore_DX12`; `bash scripts/dev/test-docs.sh`; `grill-with-docs` before finalising.

**Manual residue**: none planned.

## Documentation corrections

| Where | Wrong today | Correct to |
|---|---|---|
| `docs/plans/shipped/multi-grid-tabs.md:236` | says two-backend replay shipped | the test built one service per pane; the app has one pair. Add a Deviations row that points here |
| same, `:250` | the adapter binds to the default pane | it follows the focused pane |
| same, `:256` | implies the promised race pass was done | it covered pane eviction and cache seeding, not concurrent replay |
| `tests/Core/OfflineQueueTwoBackendReplay.test.cpp:5-29` | "each GridLiveContext owns its OWN OfflineQueueService"; the shared connection is "racy" | one service with several targets; `connMutex_` serializes the cache (`LocalCacheManager.h:612-621`) |
| `src/Sync/AGENTS.md:25`, `:30` and the queued-write bullet | one pane's key; one global down state | the new target, lane and reachability rules |
| `src/AppController_Init.cpp` (~:185), `include/AppController.h` (~:1779), `include/GridLiveContext.h:263`, `src/AppController_PaneContexts.cpp:1226` | comments describe the old ownership | the new behaviour |
| `include/Interfaces/IAppOfflineQueue.h:33`, `BuiltinCommands_Offline.cpp:213`, `docs/guides/cli.md:386` | "current tracker" | "every open tracker" |
| `docs/self-improvement/historical-review-findings.md` (F40) | open | close when this ships |

ADR-0018, ADR-0026 and ADR-0028 need no change.

## Open questions

| Question | Default |
|---|---|
| Should an unfocused create wait while its own catalog is empty? | Yes, with no attempt spent |
| Should the default context replay when its tab is closed? | Yes: it is live and has a client |
| Should trackers with no open pane replay too? | No: needs clients without panes. Follow-up: #3575 |
| Should the status bar show state per tracker? | Not here. Follow-up: #3576 |
| How does a probe result map to "down", for example on an auth failure? | Reuse the monitor's mapping; make it a shared function if it is file-local **[inferred]** |

## Out of scope (flagged, not designed)

Everything under Non-goals. If scope shrinks, search `CONTEXT*.md`, `docs/adr/`, `agents/*.md` and `docs/self-improvement/categories/` for each deferred symbol and clear stale references.

## Implementation log

- Slice 0: four characterization cases over the real controller, `tests/Core/AppControllerReplayTrackers.posix.test.cpp`.
- Slice 1: a create is checked and built with the field list and issue types of its own tracker.
- Slice 2: `ReplaySchedule` (due time per cache key, one running pass per lane), draft holds per lane, id sets and a guarded map of unsaved results in `OfflineQueueService`, and the field-edit loop stops at shutdown.
- Slice 3: `ReplayReachability` (what is known of each tracker), the gate and the check before a pass, and the monitor's result kept for the tracker it asked. A failed sync of one pane delays its own tracker's queue only.
- Slice 4: `LatchReplayTargets`, one pass per open tracker in all three queues; `offline.replay_now` counts over all of them.
- Slice 5: this file, `Sync/AGENTS.md`, `docs/guides/cli.md`, the correction in `multi-grid-tabs.md`, F40 in the historical findings.

## Deviations from plan

- Slice 1: the field list and the issue types travel in `LatchedReplayBackend` (`Fields`, `IssueTypes`), read together with the client. There is no keyed `GetRequiredFieldSet`: `AvailableFields()` and `GetRequiredFieldSet()` left `IOfflineQueueDeps`, and `IssueDraftHelpers::RequiredFieldsOf` works on the latched issue types. One latch cannot mix two trackers; separate reads by key could. A pane drops its catalog right before it gets another site's client (`GridContextDepsAdapter::SetBackend`), so the old site's rules never apply to the new one's rows. Before, the focused pane kept them until the next frame, and a pane that took over a closed pane's id could keep them for good.
- Slice 1: the issue types of a pane are a copy-on-write list now, like its fields, so a latch copies a pointer.
- Slice 2: the key parameter of `PushReplayTimersForward` came here, with the schedule it writes to, not in slice 3.
- Slice 3: `ReplayReachability` is header-only. The adapter names the monitor's calls `FocusedSiteKey()` and `NoteProbedTracker()`, because `CacheBackendKey()` exists on the other deps interfaces with other rules. After the monitor found its tracker down, a pass waits 15 seconds longer than the monitor's own next probe before it asks, so that one of the two asks, not both.
- Slice 4: a second pane on the same tracker lends its field catalog when the first pane's is empty. `offline.replay_now` counts the rows that go now; when none can go, it counts those that wait for the reason it gives. A created issue of an unfocused tracker is not read back while the focused tracker is offline; the pane's next sync fills it.
- After the `architect` review of the interfaces as built: `PushReplayTimers` takes the key of the tracker that was asked, so a probe that ends after the focus moved delays no other tracker's queue. The new members of both interfaces are pure, so an implementer cannot forget one. A live comment or worklog credits the tracker it was sent to. After a live field edit in an outage the monitor asks the focused tracker at once; a live create waits for the next scheduled check. The action pass stops at a quit too.
- Slices 3 to 5 are one commit: they were reviewed together, and slice 3 alone changes little that a user sees.

## Verification (actual)

- Slice 0: the four cases pass on unmodified product code (Linux, Clang).
- Slice 1: `SmatchetCommandsTests` and `SmatchetTests` on Linux, Clang.
- Slice 2: the same two programs, and the `ReplaySchedule` cases under ThreadSanitizer.
- Slices 3 to 5: the same two programs; `SmatchetTsanTests`, with two trackers sent at the same time by real threads; the `OfflineFirst` on-screen group, with a comment queued in an unfocused pane. `SmatchetCommandsTests` under ThreadSanitizer, file by file: no report. Two files crash inside the sanitizer on a host-name lookup thread of the C library and have no result there: `TrackerRequestContractSnapshot` and `McpPluginLifecycle`.
- Not built locally: `SmatchetCore_DX12`, MSVC and Unreal. CI builds them.

## Archive

Moved to `docs/plans/shipped/` in the PR that ships it.
