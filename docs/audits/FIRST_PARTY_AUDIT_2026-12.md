# First-party code audit, 2026-12

**Date:** 2026-12-30 · **Checkout:** `a6ca5ae` on `develop` · **Plan:** [`first-party-quality-campaign`](../plans/first-party-quality-campaign.md)

**Scope:** all first-party code: 1,314 C++ files (301,423 lines) under `Source/`, plus the tests (about 322k lines), the scripts (about 57k lines) and the CI workflows. Vendored `ThirdParty/` code is out of scope except where a first-party patch touches it.

**Method:** nine read-only auditors, one per zone, each with the same brief (twelve leads, a fixed findings format, an honest coverage ledger), plus one survey of prior audits, plans and decisions. Every finding cites lines that were opened. **Nothing was built, run or measured.** A finding is a claim from reading the code; items marked UNVERIFIED or VERIFY-ON-TARGET need a run on the named platform before they are treated as confirmed.

**This file is the evidence register for the plan.** The plan groups the findings into waves and names the fix and the preventing gate for each group. Finding IDs (`APP-01`, `COR-07`, …) are stable; refer to them from PRs and Issues.

## Totals

| Zone | What it covers | Findings | Critical | High | Medium | Low | Lines read by eye (auditor's estimate) |
|---|---|---|---|---|---|---|---|
| APP | `AppController*` and the threading spine | 29 | 0 | 2 | 18 | 9 | about 80% |
| COR | `Source/Core` root services | 25 | 1 | 3 | 15 | 6 | about 75% |
| TRK | `Tracker/` | 21 | 0 | 2 | 13 | 6 | about 45% |
| DAT | `Sync/`, `Persistence/`, `Config/` | 30 | 1 | 6 | 13 | 10 | about 55 to 60% |
| CMD | `Commands/`, Lua boundary, plugins, diagnostics | 30 | 1 | 4 | 19 | 6 | about 60% |
| UIA | `Ui/`, first half | 30 | 0 | 14 | 11 | 5 | about 85% |
| UIB | `Ui/`, second half, and `include/Ui` | 27 | 0 | 5 | 14 | 8 | about 45% |
| PLT | hosts (standalone, Android, Unreal) and the build | 29 | 0 | 7 | 17 | 5 | about 85% |
| TST | tests, test seams, scripts, CI | 27 | 0 | 5 | 18 | 4 | about 35% |
| **Total** | | **248** | **3** | **48** | **138** | **59** | the rest of each zone was pattern-searched |

The three critical entries are two distinct defects: `CMD-01` (a use-after-free reachable from a Lua cell callback, open Issue #3034) and the Windows ANSI/UTF-8 path defect, which `COR-01` and `DAT-06` both report. Several other defects were found independently by more than one auditor; the plan counts each once.

## Withheld items

Eight entries are replaced by a one-line stub (`S-1` to `S-8`). They are security-sensitive and go through the private route in [`SECURITY.md`](../../SECURITY.md). Their text is published here when the fix ships.

## Corrections to earlier statements

A first-pass review in the same session, made from pattern counts, was wrong or imprecise on these points; the zone reports below are the corrected record.

- C++14 and the cpr 1.9.2 pin are decided project constraints, not defects.
- `smatchet_patch_or_die` has 20 call sites, not 29.
- No `LOG_*` call has a wrong argument count; a scripted sweep of all 2,137 calls found four real type mismatches (`%d` fed a `long`).
- The Plane `recursive_mutex` is never taken recursively or held across I/O; it is a drop-in `std::mutex`, not an unresolved lock hierarchy.
- `atoi` and `stoll` in `Tracker/` run on validated input; the `sscanf` date parser is the real problem there.
- The deliberate null write in the debug command is not reachable from MCP or Lua.
- Narrowing what UI panels see of `AppController`, and moving the two field-edit sites to `Result`, were already rejected by the owner and are not proposed.

## Zone APP — AppController and the threading spine

_Zone report header: APP audit (AppController and its threading spine; HEAD a6ca5ae)_

Paths are relative to `Source/Core/` unless they start with `Source/` or `tests/`. "ACE" = `src/AppController_CatalogAndFieldEdit.cpp`, "PC" = `src/AppController_PaneContexts.cpp`.
### Coverage
- deep-read: `src/AppController.cpp`, `AppControllerImpl.h`, `_Init`, `_PaneContexts`, `_LocalCacheRebuild`, `_LocalCacheDb`, `_TicketPrefetch`, `_HostIntegration`, `_LuaBindings`, `_LuaBindings_Tickets`, `_LuaBindings_Ai`, `_CatalogAndFieldEdit`, `_PaneCatalog`, `_PaneOwnedPersist`, `_IssueCreateOffline`, `_Connectivity`, `_McpActivity`, `_FieldIconPath`, `_OlderQueues`, `_Attachments`, `_LeftViewHistory`, `_AiContext`; `GridLiveContext.{h,cpp}`, `GridContextDepsAdapter.cpp`, `GridContextFieldCatalogOps.cpp`; `PluginHost.{h,cpp}`, `UiThreadAffinity.{h,cpp}`, `CancelToken.h`, `StringSinkList.h`, `SerialTaskQueue.h`, `StoreLoadLatch.h`, `MainThreadDispatcher.h`, `LaunchClaim.h`, `ScopeExit.h`, `BackgroundTaskFirewall.h`, `IAppThreading.h`; `ConnectivityMonitorService.cpp`, `FieldEditPipelineService.cpp`, `FieldEditBulkCommit.cpp`, `SmatchetChatPersistWorker.cpp`; `Interfaces/IAppSync.h`
- partly read: `include/AppController.h` (about 60% plus a grep of every mutex, atomic and "UI thread" line), `ConfigSaveWorker.cpp` (all but ~100 lines), `_LuaBindings_Ui`, `_LuaBindings_Draw` (~300 of 1345), `_LuaBindingsCore` (~120 of 372), `_LuaScriptFiles`, `_LuaStubs`
- grep-only: the other 15 `Interfaces/*.h`, `Types/*.h`, `_LuaBindings_UiApi.cpp`, `GridContextDepsAdapter.h`
- read outside the zone for context: `Ui/GridPaneRows.h`, `Ui/SmatchetActiveProjectGridTable.cpp:1205-1345`, `Config/ConfigManager_Load.cpp:1455-1590`, host frame loops, the fan-in and decomposition plans
- nothing was built or run: every finding is from reading, none was reproduced at run time
### Findings
#### APP-01 The UI-thread task drain has no exception firewall; one throwing task discards the rest of the batch  [sev: HIGH] [class: safety]
- Evidence: `include/MainThreadDispatcher.h:85,95` — "tasks.swap(queue_)" then "tasks[i].Fn();" with no try. Hosts drain at `Source/Standalone/StandaloneAppBootstrap.cpp:659`, `android_main.cpp:641`, `src/Ui/SmatchetUI.cpp:721`; a frame-loop exception ends the app (`Source/Standalone/main.cpp:1148`).
- Why it is wrong: a throw destroys the whole tail, completions included, uncounted and unlogged, although the header promises that every lost task is counted. Concrete thrower: `applyChangeProbeOnMainThread_` calls `LaunchBackgroundTask` unguarded (PC:1124) and the `std::thread` ctor throws `std::system_error`. Workers have `BackgroundTaskFirewall`; the UI side has nothing.
- Best fix: run each drained task through `RunBackgroundTaskFirewalled` (rename to `RunTaskFirewalled`), log, count failures, continue with the next task.
- Already covered by: nothing (no drain-throws case in `tests/Core/MainThreadDispatcher*.test.cpp`)
- Effort: S · Risk of the fix: low · Test: `tests/Core/MainThreadDispatcherDrain.test.cpp` (task 2 of 3 throws; task 3 runs; counter is 1)
- Preventing gate (future): that test

#### APP-02 Lua worker reads the atomically swapped `Backend` slot non-atomically, twice  [sev: HIGH] [class: concurrency]
- Evidence: `src/AppController_IssueCreateOffline.cpp:65-66` — "focusedContext().Backend ? &focusedContext().Backend->Connectivity() : nullptr". Called from `LuaCreateIssueBind` (`src/AppController_LuaBindings_Tickets.cpp:354`), whose own comment (:372) says "this bind runs on the Lua automation / MCP worker thread". Writers: `std::atomic_exchange(&Backend, …)` at `src/GridLiveContext.cpp:45` and PC:1362.
- Why it is wrong: a plain `shared_ptr` read against a concurrent `atomic_exchange` is a data race. The two `focusedContext()` calls can also resolve to different panes, or see the slot emptied by pane retirement between the test and the dereference (null deref). `create_issue` in a script during a tracker switch or a tab change reaches it. `GetRequiredFieldSet` ten lines below does it correctly.
- Best fix: now, `const std::shared_ptr<ITrackerBackend> backend = std::atomic_load(&focusedContext().Backend);`. Then make the mistake uncompilable: `template <class T> class AtomicSharedPtr { load/store/exchange }` in `include/`, used for `GridLiveContext::Backend` and `AppController::Cache`. This also removes the remaining plain reads (`src/AppController_Init.cpp:481-497`, `_LocalCacheDb.cpp:596, 688, 869, 909`, harmless today because the UI thread is the only writer).
- Already covered by: ADR 0012 states the rule in prose; nothing enforces it
- Effort: S (fix) + M (wrapper) · Risk of the fix: low · Test: TSan target, `SetBackend` loop on one thread and `BuildDraftFromLastTicket` on another
- Preventing gate (future): the wrapper type; until then a lint rule for `\.Backend\b` / `\bCache\b` not inside `atomic_*(`

#### APP-03 `lua.<name>` commands: never created for startup hooks, and when created they report success without running  [sev: MEDIUM] [class: correctness]
- Evidence: `src/AppController_Init.cpp:182-183` runs `InitPlugins` before `InitCommands`; `InitPlugins` runs `RunLuaSetupScript("SmatchetHooks.lua")` (:644), `InitCommands` creates the registry (:711). `src/AppController_LuaBindings_Ui.cpp:433` — "if (app_.commandRegistry_) {" with no else and no log. No later mirroring exists (grep `"lua\."` and `GetLuaGlobalActionNames`: one registration site).
  Second defect: the handler (:447-449) calls `ExecuteLuaGlobalAction(cbName)` with the callback name and returns `Success`, but that function looks up the display name (`src/AppController_LuaBindings_Draw.cpp:1327-1335`, `pair.first == name`; pairs are stored `{name, callbackFuncName}`, `_Ui.cpp:425`) and returns silently when nothing matches.
- Why it is wrong: hooks register at startup, so the null check skips the normal case; CLI, MCP and palette do not list the action (the Tools tab does). After a script reload the command appears, but with the guide's own example (`docs/guides/lua.md:338`, label "Bulk set priority (example)", callback `bulk_set_priority`) it answers ok and does nothing.
- Best fix: create `commandRegistry_` in the constructor (APP-09) so registration always lands; let the handler call `ExecuteLuaGlobalAction(name)`, which resolves the current callback at call time and so also honours the documented "replaces the callback"; make `ExecuteLuaGlobalAction` return whether it queued a job and fail the command otherwise.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test: Lua bucket: hooks file registers an action whose label differs from its callback; `Commands().HasExact("lua.<label>")` after `Initialize`, and dispatch queues a job
- Preventing gate (future): that test

#### APP-04 A published worker is "done" before its captures die, and is joined under the pool mutex, usually from the UI thread  [sev: MEDIUM] [class: concurrency]
- Evidence: `src/AppController.cpp:575-595` — "done->store(true, …)" inside the lambda that still owns `task`; :565 calls `reapFinishedBackgroundWorkersLocked_()` with `backgroundWorkersMutex_` held; :611 "w.thread.join(); // done flag set → returns immediately".
- Why it is wrong: the join waits for the destructors of the task's captures. Some hold the last reference to a `LocalCacheManager` (`cacheOwner`, `_IssueCreateOffline.cpp:236`), so the UI thread can wait for a SQLite close and WAL checkpoint, while every other launcher waits on the mutex. A capture destructor that launches a task would deadlock (none found today; nothing forbids it).
- Best fix: `task = nullptr;` before `done->store(...)`; move finished workers into a local vector under the lock and join after unlocking.
- Already covered by: the comment at :571 covers only the skipped-task order; nothing covers the reap
- Effort: S · Risk of the fix: low (keep the "destroyed on the worker" order, #2700) · Test: a task whose capture destructor blocks on a latch; a second `LaunchBackgroundTask` must return
- Preventing gate (future): that test

#### APP-05 One OS thread per task, without a bound  [sev: MEDIUM] [class: perf]
- Evidence: `src/AppController.cpp:575` constructs a `std::thread` per launch; 24 launch sites in the zone (grep `LaunchBackgroundTask(`), including per-pane ones on the change-monitor path (PC:1066, 1124, 1151) and per-save ones through `SerialTaskQueue`.
- Why it is wrong: a restored layout with N panes starts several threads per pane at once; each pays stack, TLS and SQLite-connection contention. There is no priority, so an attachment sweep that sleeps (APP-17) and a row refresh compete equally. Under thread exhaustion each launch throws (APP-06).
- Best fix: `BackgroundTaskPool` behind `IAppThreading`: about 4 CPU/disk workers plus a separate bounded lane for blocking HTTP, so a 60 s request cannot starve disk work. Keep the thread-per-task semantics observable today (drop when shutting down, captures destroyed on the worker).
- Already covered by: nothing found in `docs/plans`
- Effort: M · Risk of the fix: med (tasks that wait on other tasks would deadlock a bounded pool: audit `future::get` inside tasks first) · Test: pool unit test, plus `AppControllerShutdown.posix.test.cpp`
- Preventing gate (future): forbid `std::thread(` and `std::async(` outside the pool and named workers (lint)

#### APP-06 `LaunchBackgroundTask` can throw and drops silently; callers disagree on both  [sev: MEDIUM] [class: consistency]
- Evidence: guarded: PC:761-766, `_LocalCacheRebuild.cpp:743-748`, `_LocalCacheDb.cpp:953-958`, `_TicketPrefetch.cpp:149-152`, `_PaneCatalog.cpp:220-291`. Unguarded: PC:519, 1066, 1124, 1151; `_IssueCreateOffline.cpp:236, 631`; ACE:1023. Silent drop: `src/AppController.cpp:547-550` returns void when shutting down.
- Why it is wrong: at the unguarded sites a failed thread creation escapes into the frame loop (APP-01) after latches were set (APP-07). Because the return is `void`, each caller re-invents "did it run?" with a `LaunchClaim`, a guard object or nothing.
- Best fix: `[[nodiscard]]`-style `LaunchResult TryLaunch(std::function<void()>) noexcept` returning Started / Refused / Failed (C++14: enum plus a lint for ignored results), and one `LaunchWithRelease(task, onNotRun)` built on `LaunchClaim`.
- Already covered by: `LaunchClaim.h` (partly adopted)
- Effort: M · Risk of the fix: low · Test: `LaunchClaim.test.cpp` plus one case per converted site
- Preventing gate (future): function-level `warn_unused_result` / `_Check_return_` macro

#### APP-07 The pane's sync-kick latch has no release on the failure paths  [sev: MEDIUM] [class: correctness]
- Evidence: PC:501 sets "initialSyncKicked = true"; the worker (PC:519) calls `ConfigManager::LoadViewsOrBootstrap` outside any try (:522) and reports back with the droppable `PostToMainThread` (:574).
- Why it is wrong: if the launch fails, the worker throws, or the dispatcher evicts the post under load, nothing clears the latch: the pane shows cached rows and never syncs until the user acts. That `LoadViewsOrBootstrap` can throw is UNVERIFIED; the droppable post alone is enough. `_PaneCatalog.cpp` solves the same problem correctly (release on every path, `PostCompletionToMainThread`).
- Best fix: hold the latch in a `LaunchClaim` whose release re-arms `initialSyncKicked` with a retry time; use `PostCompletionToMainThread`.
- Already covered by: debt `2026-12-23-droppable-posts-still-release-busy-state` (same family, this site not named in what I read)
- Effort: S · Risk of the fix: low · Test: `AppControllerPaneScope.posix.test.cpp`: dropped post, then the pane kicks again
- Preventing gate (future): lint: a `PostToMainThread` lambda that clears or applies latched state must be a completion post

#### APP-08 Rows and their revision are published and read as two separate values  [sev: MEDIUM] [class: concurrency]
- Evidence: reader `include/Ui/GridPaneRows.h:49-61` takes `GetActiveTicketsSnapshot()` then `GetActiveTicketsRevision()`. Writers disagree: ACE:583-584 bumps "in the lock: the apply drain's id map trusts the pair", but ACE:686-688, `_LocalCacheRebuild.cpp:734-736` and :810-812 bump after unlocking.
- Why it is wrong: a worker publish between the two reads pairs old rows with the new revision. The grid caches its sort/filter projection on revision and size (`src/Ui/SmatchetActiveProjectGridTable.cpp:1213-1258`), so a same-size edit then keeps the old sort position and filter result until the next bump. No crash: size and range are checked.
- Best fix: one immutable `struct PublishedRoster { std::shared_ptr<const Rows> rows; std::uint64_t revision; std::string cacheKey; }` published with a single `atomic_store`; delete the separate revision accessors.
- Already covered by: `tests/Core/GridPaneRows.test.cpp` tests the helper, not the interleaving
- Effort: M · Risk of the fix: low · Test: TSan loop asserting `rows` and `revision` always match
- Preventing gate (future): the type (no second accessor to call)

#### APP-09 `const_cast` lazy construction in `Commands() const` / `Scenarios() const`  [sev: MEDIUM] [class: concurrency]
- Evidence: `src/AppController.cpp:732-737, 740-744, 755-759` — "const_cast<AppController*>(this)->commandRegistry_ = std::make_unique<…>()". `src/AppController_Init.cpp:711-719` resets the registry to null when registration throws.
- Why it is wrong: a const accessor that writes an unguarded `unique_ptr`. After a failed `InitCommands`, MCP worker threads (`Source/Plugins/Mcp/McpPlugin.cpp:824, 895, 1276`) and the Lua worker (`_LuaBindings.cpp:179`) race to create it: double construction and use after free on the error path that is meant to be "degraded". The catch also throws away every command registered before the failing one. Finally, anything registered through the lazy path before `Initialize` is lost when `InitCommands` replaces the object.
- Best fix: construct both in the constructor, never reset them; `InitCommands` only fills them; delete all four lazy branches and both `const_cast`s.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test: `RegisterBuiltinCommands` failing half-way keeps the earlier commands; also fixes APP-03
- Preventing gate (future): clang-tidy `cppcoreguidelines-pro-type-const-cast`

#### APP-10 A throwing task strands the rest of a `SerialTaskQueue`; the shutdown flush runs them uncontained inside the destructor  [sev: MEDIUM] [class: safety]
- Evidence: `include/SerialTaskQueue.h` `Drain()` calls "task();" bare; the header says "one that throws ends its drain, and the rest run on the next post" (pinned by `tests/Core/SerialTaskQueue.test.cpp:56`). `Flush()` runs stranded tasks on the caller. Callers: `~AppController` (`src/AppController.cpp:510, 523`) through `_LocalCacheDb.cpp:712-799`, which contains no try.
- Why it is wrong: these queues carry ticket saves and roster writes. A SQLite "disk full" on one save leaves the following saves waiting for an unrelated later post. At quit the same throw happens inside an implicitly `noexcept` destructor and is `std::terminate`, losing all remaining saves; the neighbouring `QueueUnsentFieldEditsOnWorker` was written to avoid exactly that ("a throw out of ~AppController would terminate").
- Best fix: contain each task in `Drain()` with the firewall helper, report through an `onError` callback, continue with the next task. Update the test that pins the old behaviour.
- Already covered by: documented as a contract, so a deliberate choice to revisit
- Effort: S · Risk of the fix: low · Test: `SerialTaskQueue.test.cpp`: second task runs after a throw; `Flush` never throws
- Preventing gate (future): clang-tidy `bugprone-exception-escape` on destructors

#### APP-11 A 118-line destructor is the shutdown protocol, and its steps are not isolated  [sev: MEDIUM] [class: safety]
- Evidence: `src/AppController.cpp:415-533`: about 14 ordered steps (merge-watch, undo/drafts, AI, chat, config, dispatcher, cache worker, pane syncs, automation worker, UI futures, flush, probe, pool, tail flush), only some guarded internally.
- Why it is wrong: the order is right (I checked each join against what the later steps use) but lives only in comments. A throw in step k terminates the process before steps k+1..n save user work. Total time is unbounded: the automation join (:496) and pool join wait for in-flight HTTP. New services must be inserted by hand in the right place.
- Best fix: `ShutdownSequencer`: a table of `{name, budget, fn}` run in order, each firewalled and timed, called from an explicit `Shutdown()`; the destructor only calls it if the host did not.
- Already covered by: `AppControllerShutdown.posix.test.cpp`, `AppControllerBulkEditShutdown.posix.test.cpp` (behaviour, not isolation)
- Effort: M · Risk of the fix: med · Test: inject a throwing step, assert that later steps ran
- Preventing gate (future): `bugprone-exception-escape`

#### APP-12 Two persistence workers set `running = true` before the thread exists  [sev: MEDIUM] [class: correctness]
- Evidence: `src/ConfigSaveWorker.cpp:476, 482` — "s.running = true;" … "s.thread = std::thread(WorkerLoop);"; `src/SmatchetChatPersistWorker.cpp:166, 170` the same.
- Why it is wrong: if the constructor throws, `running` stays true with no worker. Every later enqueue is accepted into a queue nobody drains, and config's synchronous fallback (chosen when `running` is false) never engages: settings are lost silently for the session.
- Best fix: construct the thread first, set `running` after success (the worker's first action is taking the lock, so constructing under it is safe). Better: one `CoalescingWorker` class for config_save, chat_persist and drafts, instead of separate hand-written start/stop state machines.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test: injectable thread factory that throws; `Enqueue` then writes synchronously
- Preventing gate (future): the lint of APP-05 plus the shared class

#### APP-13 The chat history worker drops accepted writes  [sev: MEDIUM] [class: correctness]
- Evidence: `src/SmatchetChatPersistWorker.cpp:27` "kStopDrainBudget{250}", :207-210 "drain budget exhausted with %zu ops pending; dropping" then `queue.clear()`; :140-147 an op that throws is logged and dropped; :255-257 on saturation drops the oldest op. The row id returns through a droppable post (:92).
- Why it is wrong: a slow disk at quit loses the last chat messages. `ClearAll` ("delete my chat history") is an op like any other and can be dropped, so text the user deleted is back on the next start. `config_save` in the same directory was fixed for this exact defect (#2529, "Stop() never drops a queued snapshot").
- Best fix: adopt the config_save stop contract (drain fully, warn when slow); never drop `ClearAll` (it can instead discard the appends queued before it); retry a throwing op a bounded number of times; `PostCompletionToMainThread` for the row id.
- Already covered by: `tests/Core/SmatchetChatPersistWorker.test.cpp` (no throw or quit-loss case)
- Effort: S · Risk of the fix: low · Test: same file: slow cache, `Stop`, every op applied; `ClearAll` survives saturation
- Preventing gate (future): none beyond the tests

#### APP-14 Display text is used as data  [sev: MEDIUM] [class: maintainability]
- Evidence: `src/FieldEditPipelineService.cpp:515` "ErrorTextContainsHttpStatus(outResult.Error, 400)" although `TrackerError` carries the status (`include/TrackerError.h:47`, set by its HTTP factory functions); `src/Tracker/JiraIssueMutation.cpp:475-477` preserves wording for its sake. `src/ConnectivityMonitorService.cpp:311-315, 386` strips banner prefixes in two dash variants and tests `tw.find("Showing cached issues") == 0u`, text written at `src/Sync/TicketSyncService.cpp:396, 641, 655`.
- Why it is wrong: rewording or translating a message silently disables the stale-edit-meta retry or shows the banner twice. The compiler cannot see the coupling.
- Best fix: branch on `updateErr.HttpStatus == 400`; replace the warning string by `struct SyncWarning { enum class Reason; std::string detail; }` and format only in the UI.
- Already covered by: nothing found
- Effort: S + M · Risk of the fix: low · Test: `FakeFieldEditDeps` case with a 400 whose text has no number
- Preventing gate (future): lint: `find("` on `*Error*` / `*Warning*` strings outside `Ui/`

#### APP-15 Tracker kind is compared as a string in shared code  [sev: MEDIUM] [class: maintainability]
- Evidence: ACE:339, 391, 1599, 1649, 1691; `_Init.cpp:614, 650, 663`; `_IssueCreateOffline.cpp:447`; `_LocalCacheDb.cpp:390`; `src/FieldEditPipelineService.cpp:168, 346` (12 sites, grep `== "(Jira|Plane|Linear|GitHub)"` and `!=`).
- Why it is wrong: a new backend compiles and silently takes the "else" branch of each test. Tests are phrased as "not Plane" or "not Jira", so GitHub and Linear receive behaviour written for Jira by default.
- Best fix: `enum class TrackerKind` parsed once at the config boundary, plus capability questions on `ITrackerBackend` (`HasIssueTypeEditMeta()`, `NeedsProjectScope()`), as `RequiresIssueType()` already does.
- Already covered by: nothing found
- Effort: M · Risk of the fix: low · Test: table test over all kinds
- Preventing gate (future): lint for the four literals outside `Tracker/` and config parsing; `-Wswitch-enum` on the enum

#### APP-16 The roster is stored twice and deep-copied for every publish, under its mutex  [sev: MEDIUM] [class: perf]
- Evidence: `make_shared<const std::vector<CachedTicket>>(ctx.ActiveTickets)` at ACE:583, 590, 686, 784; PC:266, 303, 719; `include/GridLiveContext.h:230`; `src/Sync/TicketSyncService.cpp:145, 809, 870, 1214`. Quadratic merge under the same lock: PC:233-247 (`remove_if` per removal, `find_if` per fetched row).
- Why it is wrong: one cell edit in a large view copies every row and every string twice (ACE:686 on the UI thread, then the saved-row apply). A probe that returns 500 rows for a 5,000-row pane makes 2.5 million string comparisons on the UI thread. The cost grows with the view and is spent against a 6.94 ms frame. Not measured.
- Best fix: single source of truth `std::vector<std::shared_ptr<const CachedTicket>>`: a patch copies pointers and replaces one row; merge through an id-to-index map built once. Combine with APP-08.
- Already covered by: `GetActiveTicketsSnapshot` avoids copies for readers only
- Effort: L · Risk of the fix: med (many readers index by value) · Test: `AppControllerPaneRoster.posix.test.cpp` plus a perf scenario with 5,000 rows
- Preventing gate (future): perf budget for "edit one cell in a large pane"

#### APP-17 Polling where a signal exists  [sev: LOW] [class: perf]
- Evidence: `_LocalCacheDb.cpp:1002-1006` (a pool thread polls for up to 10 s at 50 ms for the draft store), `_LocalCacheRebuild.cpp:386-388` (`use_count() > 1` at 20 ms, though a `LocalCacheCloseSignal` exists two lines above), `src/ConfigSaveWorker.cpp:527` and `src/SmatchetChatPersistWorker.cpp:202` (5 ms in `Stop`, both have a condvar), `_LocalCacheDb.cpp:259`.
- Why it is wrong: added latency on quit and rebuild, a thread held for nothing, and `use_count()` is only approximate under concurrency.
- Best fix: wait on the close signal or a "drained" condition variable; start the attachment sweep from the draft store's loaded callback.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test: existing cache-recreate and worker tests
- Preventing gate (future): lint `sleep_for` in non-test Core with an allowlist

#### APP-18 One process-wide mutex is held across a blocking network fetch  [sev: MEDIUM] [class: concurrency]
- Evidence: `src/AppController.cpp:145` `std::mutex g_TrackerIssueFetchMutex;`, :793-797 held around `backend->Reader().FetchIssues(...)`; one caller, `src/Commands/Builtin/BuiltinCommands_Sync.cpp:340`.
- Why it is wrong: a second CLI/MCP/Lua fetch waits for the first one's complete HTTP run, with no cancel and no message, even for another pane or tracker. The mutex protects no named data, so nobody can say when it may go.
- Best fix: state what it serialises. If it is the client's per-instance state, move it into the client; otherwise use `try_lock` and answer "a fetch is already running".
- Already covered by: nothing
- Effort: S · Risk of the fix: low once the reason is known · Test: two concurrent `sync.fetch` calls on fake backends
- Preventing gate (future): none

#### APP-19 Raw pointers returned from a temporary `shared_ptr`  [sev: MEDIUM] [class: safety]
- Evidence: `src/GridContextDepsAdapter.cpp:49` — "return std::atomic_load(&app_.Cache).get();", also :152-155, :309-312; `include/AppController.h:1206, 1209` (`GetTrackerBackend`, `GetTrackerBackendMutable`).
- Why it is wrong: safe today only through two side rules: swapped backends go to `retiredBackends_`, and the cache recreate waits for holders. The recreate counts `use_count()`, and a raw pointer is invisible to it, so a user of `Cache()` during a recreate has a dangling pointer. The `CacheShared()` twin exists for that reason.
- Best fix: delete `ISyncCache* Cache()` and the raw backend getters, migrate callers to the `*Shared()` form or a `BackendLease`. Afterwards the backend graveyard (APP-20) is unnecessary.
- Already covered by: ADR 0012 (backends only)
- Effort: M · Risk of the fix: low · Test: compile-time removal
- Preventing gate (future): lint `atomic_load\(.*\)\.get\(\)` in a return statement

#### APP-20 Retired panes and backends are kept until exit  [sev: LOW] [class: perf]
- Evidence: `include/AppController.h:1701` — "this holds at most a handful of small backend objects per session"; PC:1364 also retires a backend for every hidden pane that expires, and PC:1400 adds the pane to `retiredContexts_`.
- Why it is wrong: the comment's assumption (only tracker switches retire) is no longer true: each pane opened and hidden adds a context plus a client with its connection pool and caches. A long session with many tabs grows without a bound.
- Best fix: with APP-19 done, drop `retiredBackends_`; for contexts hand workers a `shared_ptr<GridLiveContext>` (or `weak_ptr` plus generation) and let the last one free it.
- Already covered by: ADR 0012 and the husk-hygiene comment (PC:1376)
- Effort: M · Risk of the fix: med · Test: open and expire 100 panes, assert the live count
- Preventing gate (future): that test

#### APP-21 Two UI-thread identities, and one of them is unregistered during startup  [sev: LOW] [class: consistency]
- Evidence: `src/AppController_Init.cpp:333` sets `uiThreadId_`, then registers `UiThreadAffinity` separately; `src/AppController.cpp:692-696`; contradictory doc comments at `include/AppController.h:369-371` and :3074-3081. `src/UiThreadAffinity.cpp:23-26` writes a plain `std::thread::id` and comments "written exactly once" without enforcing it.
- Why it is wrong: `uiThreadId_` publication is sound (written before any worker of this object starts, checked). The duplicate is the hazard: a host that re-registers after creating workers changes one identity under readers, and before registration one answers "not UI" for everybody.
- Best fix: delete `uiThreadId_`; `IsOnUiThread()` forwards to `UiThreadAffinity`; `SetUiThread` asserts on a second call from another thread.
- Already covered by: ADR-0019 (runtime assert)
- Effort: S · Risk of the fix: low · Test: `UiThreadAffinity` unit test for double registration
- Preventing gate (future): none

#### APP-22 `ConfigManager::Load()` is an ambient global read, many times per operation  [sev: MEDIUM] [class: maintainability]
- Evidence: 41 calls in the zone (8 in ACE, 7 in `FieldEditPipelineService.cpp`, 6 in `_IssueCreateOffline.cpp`, 5 in `_LocalCacheDb.cpp`). `src/Config/ConfigManager_Load.cpp:1482-1493`: a hit returns the whole `TrackerConfig` by value under a global mutex; a miss reads the disk and the secret store.
- Why it is wrong: one commit reads the settings up to seven times and can see different ones between steps (site changed in the middle of an edit). The first `Load()` after any settings change does disk and secret-store work on whichever thread asks, including the UI thread, which the retention code says must be "a worker only". Each hit copies every string and vector of the config.
- Best fix: `std::shared_ptr<const TrackerConfig> ConfigManager::Current()` (immutable snapshot, refreshed by the save worker), and pass one snapshot per operation as a parameter.
- Already covered by: the load cache (cost of the miss only)
- Effort: M · Risk of the fix: low · Test: fake config changing between steps of `FieldEditPipelineService`
- Preventing gate (future): ratchet on the count of `ConfigManager::Load()` outside `Config/`

#### APP-23 Service delegators assume `Initialize` ran; siblings do not  [sev: LOW] [class: consistency]
- Evidence: `src/AppController.cpp:672-689` dereferences `attachmentAppUpdate_` unguarded; the same for `editMeta_`, `transitions_`, `fieldEdit_` delegators in ACE; `ClearLastTrackerTicketSyncWarning` (:775) checks `if (connectivity_)`.
- Why it is wrong: calling before `Initialize` (tests, embedded host, a plugin's `OnEarlyInit`) crashes for some services and is a no-op for others. Null checks in the ones that have them also hide wiring mistakes.
- Best fix: construct services in the constructor as references or `gsl::not_null`-like members; two-phase initialisation then disappears together with every null check.
- Already covered by: nothing
- Effort: M · Risk of the fix: med (construction order) · Test: construct, call each facet method, destroy, without `Initialize`
- Preventing gate (future): that test

#### APP-24 Test seams compiled into the product class  [sev: LOW] [class: test]
- Evidence: 46 distinct `*ForTest*` names in `include/AppController.h`; hooks run inside product paths (PC:565 `paneSeedReadForTest_`, `_PaneOwnedPersist.cpp:101` `paneOwnedRestoreLaunchCounterForTest_`); environment variables install fixture trackers with no compile guard (`_Init.cpp:432, 454, 530`, `SMATCHET_TEST_*_BACKEND_FIXTURE`; deliberate, for credential-free debugging).
- Why it is wrong: every test need widens a header that 79 TUs include, and an environment variable can replace the tracker of a released build.
- Best fix: seams move with the state to the extracted services, where the `*Deps` fakes replace them; compile the fixture switches out unless `SMATCHET_BUILD_UI_TESTS`, which already exists.
- Already covered by: nothing
- Effort: M · Risk of the fix: low · Test: a release-build string check for `SMATCHET_TEST_`
- Preventing gate (future): ratchet-down count of `ForTest` in `AppController.h`

#### APP-25 The class was split into files, not into classes  [sev: MEDIUM] [class: maintainability]
- Evidence: `include/AppController.h` is 3,096 lines with 17 base interfaces (:199-215), 42 mutex/condvar/atomic members with `AppControllerImpl.h`, 14 access-specifier switches, and 15,235 lines in `AppController*.cpp`. State sits in both `AppController` and `Impl` with no rule for which. 14 companion TUs carry the same `SMATCHET_DEVIATION(rule=app-controller-fan-in; …)`. Include blocks were copied as "superset": `_McpActivity.cpp` has 62 includes for one log deque.
- Why it is wrong: any method can take any of the locks, so lock order can only be checked by reading 18,000 lines (I did; it holds, see Good). The header grew from 1,410 (June plan) to 2,181 (November plan) to 3,096 while the fan-in ratchet stayed green: the gate measures includers, not size.
- Best fix: see Decomposition proposal; run include-what-you-use on the companions first.
- Already covered by: `app-controller-fan-in` (includers only), `tu-line-ceiling` (warning only), debt P2 "AppController is a god-object"
- Effort: L · Risk of the fix: med · Test: the existing `AppController*.posix.test.cpp` suites, plus one per extracted service
- Preventing gate (future): ratchet-down on `AppController.h` line count, data-member count and mutex count

#### APP-26 Facet interfaces answer "unsupported" instead of failing to compile  [sev: LOW] [class: maintainability]
- Evidence: `include/Interfaces/IAppSync.h:82, 86, 94` `return VoidResult::Err("unsupported")`; same pattern in `IAppTicketMutations.h:91-213` (10 non-pure virtuals) "so facet fakes need no stub". Doc comment of `GetLocalCacheStatus` is attached to `StartReopenLocalCache` (`IAppSync.h:78-82`).
- Why it is wrong: production behaviour is bent to save lines in fakes; a second implementer that forgets an override fails at run time. `IAppTicketMutations` (219 lines) and `IAppSync` (122) are wide enough that every client sees methods it does not use.
- Best fix: pure virtual in the interface; one `NullAppSync` / `NullAppTicketMutations` base in `tests/support/` for the fakes.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test: compiles
- Preventing gate (future): lint: no `Err("unsupported")` in `Interfaces/`

#### APP-27 Plugins stop in registration order  [sev: LOW] [class: consistency]
- Evidence: `src/PluginHost.cpp:64-76` iterates from 0 in `OnStop`, the same order as start.
- Why it is wrong: a plugin that uses an earlier one is stopped after its dependency. No current plugin does (UNVERIFIED beyond the host itself); reverse order is the convention that makes it safe.
- Best fix: iterate in reverse.
- Already covered by: nothing · Effort: S · Risk of the fix: low · Test: PluginHost order test
- Preventing gate (future): that test

#### APP-28 Comments record history instead of the contract  [sev: LOW] [class: maintainability]
- Evidence: `include/AppController.h:217-224, 2509-2545, 2657-2668, 2713-2716, 2840-2846`; `_IssueCreateOffline.cpp:50-52` "moved to OfflineQueueService.cpp … in Phase 1C"; ACE:66; `src/AppController.cpp:667-671`; PC:1458 names a function that no longer exists (`RetireHiddenPaneContexts`).
- Why it is wrong: plan phases and issue numbers crowd out the thread and lock rule of each member, which is what a reader needs. `git log` keeps the history.
- Best fix: delete "moved to / formerly" blocks; give each data member one line: owner thread or guarding mutex.
- Already covered by: `comment-noise` lint (does not catch these) · Effort: S · Risk of the fix: low · Test: none
- Preventing gate (future): Clang `-Wthread-safety` annotations (`GUARDED_BY`) on the extracted services: checked documentation

#### APP-29 Small correctness and hygiene items  [sev: LOW] [class: consistency]
- Evidence: `_Init.cpp:118` `GetCurrentDirectoryA` (ANSI: wrong for non-ASCII paths, diagnostic only); `_Init.cpp:616` "avoids parsing smatchet_config.json immediately after Lua init on MinGW release" (an undiagnosed crash worked around by order); `src/FieldEditPipelineService.cpp` logs up to 1,200 characters of the edit payload at ERROR (user content in log files); `_LocalCacheDb.cpp:1085` `strtoll` without an end-pointer check (a corrupt value reads as 0, so the sweep simply runs); PC:1270-1296 allocates and locks every pane each frame to check the pane cap; `std::async` at ACE:1510 and `ConnectivityMonitorService.cpp:220` bypasses the pool, so shutdown needs a second join mechanism.
- Best fix: wide API through the existing path helper; investigate or delete the MinGW note; log field id, status and length only; run the cap check on pane open/close; move both futures to the pool of APP-05.
- Already covered by: nothing · Effort: S each · Risk of the fix: low · Test: n/a
- Preventing gate (future): lint for `[A-Z]\w+A\(` Win32 calls

### Checked and refuted (do not re-raise)
- Pane getters reading `gridContexts_` without the lock (`GetPaneTicketsSnapshot`, `GetPaneResolvedView`, …): all callers are in `Ui/`; workers use `FindPaneContext_` / `PanesOfCacheKey_` under the lock.
- `uiThreadId_` race: written before any worker of the object exists. `lastTicketSyncWarningTransient_`, `takingOverOlderQueues_`, `inDrawLuaWindows_`, `fieldIconAssetPathCache_`: UI thread only at every caller found.
- `aiAssistant_.reset()` against workers: the accessors are called only from UI code and UI-thread Lua (`_AiContext.cpp`, `Ui/`).
- Automation worker started (:646) before the registry exists (:711): its job queue is empty then; becomes moot with APP-09.
### Systemic themes
- Rules live in comments (ADR 0012 atomic access, lock order, completion posts, publish pairs) and most defects are one site that missed the comment. Put each rule in a type.
- Four different background mechanisms (pool, `SerialTaskQueue`, two bespoke workers, `std::async`) with four stop contracts; defects fixed in one (#2529) survive in the next.
- Exceptions: workers are firewalled, the UI drain, serial queues and destructor steps are not.
- "Launched" latches released on some paths only; `LaunchClaim` is the right tool and is applied to about half the sites.
- Gates measure proxies (includer count, TU length as a warning) while the header doubled.
- Two-phase initialisation is behind the null checks, lazy `const_cast`s and the missing Lua commands (APP-03, 09, 23).
- Strings carry meaning (tracker kind, HTTP status, banner reason).
- Copies: the roster per edit, the config per read.
### Things that are good and must be preserved
- `GridLiveContext::LatchBackend` / `InstallBackend`: client, site key and generation as one value, with capture-then-check on every apply (#1081).
- A consistent lock order across the zone (`gridContextsMutex_` outermost, `backendKeyMutex_` and `rowRuleMutex_` leaf) and no user callback run under a lock (`StringSinkList` copies before it calls).
- Quit queues unsent and never-started edits for replay, each contained separately; the automation wait is bounded with a named warning; no `detach` anywhere.
- The cache recreate protocol: withdraw, wait for holders, carry over the offline queues.
- `LaunchClaim`, `PostCompletionToMainThread` and `_PaneCatalog.cpp` as the model for a latched fetch.
- Pure decision headers (`*Pure.h`) and the service + `I*Deps` + fake pattern.
### Decomposition proposal
Constraints kept: the owner rejected narrowing what UI panels see (`docs/plans/deferred/ui-panels-iapp-facets-reopen.md`, 2026-11-28) and phase 6 calls the includer set terminal. So this moves **state and locks out of the class** and leaves the public calls as thin delegators; includer count is not the goal. Pattern: the five shipped extractions (`XService` + `IXDeps` + `FakeXDeps`, the mutex moves with its data). One step = one PR, behaviour unchanged; fix the listed finding first, in its own PR.

Step 0 (enabling, S): APP-02 fix, APP-09 (registries built in the ctor), APP-21; include cleanup of the companions; add ratchets on `AppController.h` lines, data members and mutexes.

| # | Extract | State that moves | From | Depends on | Size / risk |
|---|---|---|---|---|---|
| 1 | `McpActivityLog` | deque, mutex, 2 atomics | `_McpActivity` (182 lines) | nothing | S / low; proves the ratchets |
| 2 | `BackgroundTaskPool : IAppThreading` | `backgroundWorkers_`, mutex, shutdown flags | `AppController.cpp` | dispatcher | M / med; carries APP-01, 04, 05, 06 |
| 3 | `PaneOwnedIdsService` | `paneOwned*` and its lock pair | `_PaneOwnedPersist` (429) | cache getter, pane-id lister, pool | S / low |
| 4 | `UserRosterService` | `usersRosterIo_`, `pendingRoster*` | ACE, `_PaneCatalog` | pool, catalog ref | S / low |
| 5 | `TicketPrefetchService` | `bulkImportPrefetch*` | `_TicketPrefetch` (501) | backend latch, cache, pool | M / low |
| 6 | `LocalCacheLifecycleService` | `Cache` as `AtomicSharedPtr`, recreate gate/abort/worker, status, retention, older queues | `_LocalCacheDb`, `_LocalCacheRebuild`, `_OlderQueues` (~2,100) | pool; a "panes: cancel and resync" port | L / med; first use of APP-19 |
| 7 | `RosterStore` (one per context) | `ActiveTickets`, published pair, `ticketSaves_`, refresh gate | `GridLiveContext`, ACE, `_LocalCacheRebuild` | 6 | L / med; carries APP-08, 16 |
| 8 | `PaneContextRegistry` | `gridContexts_`, adapters, retired lists, focus pointer, eviction, kick latch | PC (1,664) | 6, 7 | L / high; carries APP-07, 20; ends `friend class GridContextDepsAdapter` |
| 9 | `FieldCatalogService` | `startupCatalog*`, `catalogSnapshotIo_`, `paneCatalogFetchSeq_` | `_PaneCatalog`, first two thirds of ACE | 8 | L / med; its helpers already take `GridContextFieldCatalog&` |
| 10 | `LuaRuntime` | Impl's Lua block, automation worker, windows, field cache | `_LuaBindings*`, `_LuaScriptFiles` | 8, registries | L / med; carries APP-03 |
| 11 | `ShutdownSequencer` | the order now in `~AppController` | `AppController.cpp` | all | M / med; carries APP-10, 11 |

- Order rationale: 1-5 are leaves with one lock each. 6 must precede 7 and 8, because both read the cache slot. 8 is the only high-risk step and becomes tractable once roster and cache have left. 10 can run in parallel with 6-9.
- End state: `AppController` owns the services, builds them in dependency order in its constructor, and forwards facet calls. Target: under 900 header lines, no mutex of its own except the pool's and registry's, `Impl` deleted.
- Per-frame getters stay non-virtual on the concrete class (Pillar 1) and forward to `RosterStore` / `PaneContextRegistry` inline.
- Not worth doing: more companion `.cpp` splits, more facets, or a UI read-model without the rebuild-time measurement that the deferred plan asks for.
- Stop rule: stop after step 7 if the header is under 1,500 lines and no step from 8 onward has a finding or feature that needs it.
- Every step: TSan target runs the new service's tests; the existing `AppController*.posix.test.cpp` suites must pass unchanged.

## Zone COR — Core root services

_Zone report header: COR (Source/Core root) audit_

### Findings
#### COR-01 Windows: user-data paths are in the ANSI code page, but every hardened writer treats them as UTF-8 — config never saves for a non-ASCII profile name  [sev: CRITICAL] [class: correctness]
- Evidence (source of the bytes): `Source/Core/src/Config/ConfigManager_PathUtils.cpp:628` — `::GetEnvironmentVariableA("LOCALAPPDATA", ...)`; `Source/Standalone/main.cpp:337`, `Source/Standalone/StandaloneAppBootstrap.cpp:128` — `GetModuleFileNameA(NULL, buf, MAX_PATH)`; `Source/Standalone/StandaloneBoot_detail.cpp:132` `getenv("SMATCHET_USER_DATA")`. `ConfigManager::SetUserDataDirectory` (`ConfigManager_PathUtils.cpp:506-510`) only normalises slashes.
- Evidence (consumers assume UTF-8): `ConfigManager::AtomicWriteTextFile` -> `fileio::WriteFileAtomically` -> `Source/Core/src/FileIo.cpp:170` `Utf8ToWide(path)`, with flags `0` (`FileIo.cpp:44-53`), so `J\xF6rg` becomes `J<U+FFFD>rg`; same for `FileExists` / `EnsureDirectoryExists` (`ConfigManager_PathUtils.cpp:133,209`), `ScopedFileLock` (`FileIo.cpp:495`), and `fs::u8path(userDataDir_)` in `AttachmentStagingStore.cpp:523`. Readers use the *other* encoding: `std::ifstream file(path)` at `ConfigManager_PathUtils.cpp:572,842,1186`.
- No app manifest / `.rc` exists anywhere in the repo (0 hits for `activeCodePage`), so the process code page is the system ANSI one.
- Why it is wrong: user `C:\Users\Jörg` on a CP-1252 machine: `CreateFileW` gets a path with U+FFFD -> ERROR_PATH_NOT_FOUND; settings, credentials, views, drafts, staged attachments are never persisted, `FileExists` says "missing" so storage preference is ignored. `PathToUtf8` was added for exactly this (#3020 comment, `AppController_Init.cpp:299`) but is applied at 5 call sites, all cache-DB only.
- Best fix (C++14-legal): fix once at the boundary, not per consumer. (1) `smatchet::fileio::ExecutablePathUtf8()` / `EnvUtf8(const char*)` on W APIs (one home for the 5 copies of the exe-path idiom, see COR-02); (2) `SetUserDataDirectory` / `SetRuntimeAssetDirectory` / `GetPlatformSharedUserDataDirectory` run `PathToUtf8`, invariant "every std::string path in Core is UTF-8"; (3) `fileio::OpenIfstream/OpenOfstream(utf8)` (ghc `fs::ifstream(u8path)`, as `AgentsMdLoader.cpp:99` does) replaces the narrow `std::[io]fstream(path)` sites; (4) embed a manifest with `activeCodePage=UTF-8` + `longPathAware` in the standalone exe as belt and braces (cannot help the Unreal host, so 1-3 are still required). `Utf8ToWide` should use `MB_ERR_INVALID_CHARS` and return empty, which is what its callers' "not valid UTF-8" messages already claim.
- Already covered by: nothing (only the DB path was fixed)
- Effort: M · Risk of the fix: med (existing ANSI-named state still resolves to the same directory, so no migration) · Test: Windows ctest that sets the user-data dir to a CP_ACP-encoded non-ASCII temp dir and round-trips Save/Load
- Preventing gate (future): lint `win32-ansi-api`: ban `\b(CreateProcess|CreateFile|GetModuleFileName|GetEnvironmentVariable|GetCurrentDirectory|GetFileAttributes|DeleteFile|...)A\(`, narrow `std::[io]fstream x(<std::string>)` and `std::getenv` for path variables outside FileIo/EnvUtil; a CI lane that runs the config ctest under a non-ASCII profile dir

#### COR-02 Mixed narrow/wide file APIs: UTF-8 paths handed to ANSI `std::fstream` / `*A` calls  [sev: HIGH] [class: correctness]
- Evidence: `Source/Core/src/LuaScriptLibraryService.cpp:35,196` read `Automation.lua` with `std::ifstream(path)` while `:243` writes the same path through `AtomicWriteTextFile` (UTF-8 -> wide), so on a non-ASCII path either the read or the write fails, never both succeed. Narrow stream opens in first-party code: 27 `std::ifstream/ofstream name(path…)` sites (`Persistence/BackendAuditTrail.cpp:197,214,411`, `Tracker/FieldCatalogCache.cpp:523`, `Ui/SmatchetAttachmentPreviewUi.cpp:319`, `Ui/SmatchetBulkTicketsUi.cpp:64,80`, `Diagnostics/BugReportService.cpp:87`, ...). `SmatchetBulkTicketsUi.cpp:64` opens a path produced by the native picker, which returns UTF-8.
- `Source/Core/src/ChildProcessSpawn.cpp:147,193` — `CreateFileA(logPath)`, `CreateProcessA(exePath, cmdLine, …, CREATE_UNICODE_ENVIRONMENT, wide env)` beside `SubprocessCapture.cpp:536` `CreateProcessW`; `Ui/SmatchetPreferencesUi_General.cpp:65,111` is a third, independent CreateProcessA spawner. Exe path helper is copied 5x (`CliCommandRunner.cpp:317`, `SmatchetPreferencesUi_General.cpp:65`, `StandaloneAppBootstrap.cpp:128`, `main.cpp:337`, plus W version `SubprocessCapture.cpp:153`); `CliCommandRunner.cpp:313` carries a DEVIATION whose revisit condition is "when that leaf lands". MAX_PATH variants silently truncate (`GetModuleFileNameA` returns MAX_PATH, non-zero, on truncation: `main.cpp:337`).
- `Source/Core/include/EnvUtil.h:20` `_dupenv_s` returns ANSI text; nothing in the name or doc says so.
- Best fix: as COR-01; `DetachedSpawnRequest` documents UTF-8, Windows body uses `CreateFileW/CreateProcessW` with `fileio::Utf8ToWide`; `env::ReadVar` uses `_wdupenv_s` and returns UTF-8.
- Already covered by: nothing · Effort: M · Risk: med · Test: `ChildProcessSpawn`/Lua library ctests with a non-ASCII temp dir
- Preventing gate: same lint as COR-01

#### COR-03 `ThreeWayMerge` drops an insertion at the top of the text or next to the other side's edit, and returns text with neither the edit nor conflict markers  [sev: MEDIUM] [class: correctness]
- Evidence: `Source/Core/src/TextMerge.cpp:195-202` — "Discard hunks whose base range was already consumed": `while (mHunks[mi].baseEnd <= cursor) { isClean = false; ++mi; }`. A pure insertion has `baseStart == baseEnd`; at the document start `cursor == 0`, so `0 <= 0` discards it before it is ever looked at; the same happens to an insertion directly after a hunk the other side just applied (`cursor == baseEnd`).
- Traced (hand port of the loop): base `A,B`, mine `X,A,B`, theirs `A,B,Y` -> `{IsClean=false, "A\nB\nY"}`: `X` is gone and no `<<<<<<<` marker is present. Header contract (`Source/Core/include/TextMerge.h:12-14`) says the unclean text "contains standard conflict markers". Two non-overlapping edits are refused.
- Why it is wrong: the only product caller, `OfflineQueueService.cpp:1527`, ignores `Text` when unclean, so today the visible effect is an offline description edit that **suspends for manual resolution every time either side prepends a line** (very common: "Update:" at the top). Any future caller that shows `Text` silently loses a side; `HasConflictMarkers(Text)` would say "resolved". Existing test `tests/Core/TextMerge.test.cpp:59` pins only `CHECK_FALSE(IsClean)`, never the text.
- Also here: `SplitLines`/`JoinLines` (`:18-35`) drop the final newline of a clean merge; `ComputeLcs` (`:47`) allocates `m+1` vectors of `int` and compares whole strings instead of hashed/numbered lines.
- Best fix: treat `[s,e)` with `s==e` as a point: discard only when `baseEnd < cursor || (baseEnd == cursor && baseStart < cursor)`; when both sides touch the same point emit a real marker block; never `++` a hunk without writing it (marker block or applied). Use one flat `std::vector<int>` dp over interned line numbers.
- Already covered by: DR1 fixed the "reported clean" half only · Effort: S · Risk: low · Test: extend `tests/Core/TextMerge.test.cpp` + a property test: every line of `mine` and `theirs` not in `base` appears in `Text`
- Preventing gate: that property test (small random line alphabets), run in Bucket A

#### COR-04 No `LOG_*` call is format-checked; four real mismatches found by a sweep of all 2,137 calls  [sev: MEDIUM] [class: safety]
- Evidence: `Source/Core/include/Logger.h:45` — `void Logf(LogLevel level, const char* fmt, ...);` no `format(printf,3,4)`, macros at `:124-128` wrap the literal as `(fmt)`. Same for `SmatchetLocalization::Format(const char* key, const char* englishFallbackFmt, ...)` (`SmatchetLocalization.h:50`, 202 calls) and the `SmatchetLocalizedImGui` `Text*` forwarders.
- Real mismatches (`%d` fed `cpr::Response::status_code`, a `long`; the other ~30 call sites correctly use `%ld`): `Source/Core/src/Tracker/JiraIssueSearch.cpp:50`, `:271`, `:333`, `Source/Core/src/Tracker/TrackerFieldCatalog.cpp:559`. UB on LP64 (Linux/macOS/Android); prints correctly by luck on today's ABIs.
- Negative result worth recording: no `std::string` passed to `%s`, no missing/extra arguments, no `size_t` to `%d`. Signedness only: `%X` fed `int` at `BuiltinCommands_Debug.cpp:426,456`, `SmatchetUI_Layout.cpp:590`.
- Best fix: `SMATCHET_PRINTF_LIKE(fmtIdx, argIdx)` macro (Clang/GCC `__attribute__((format(printf,…)))`, MSVC `_Printf_format_string_` + `/w14473 /w14474 /w14475 /w14476 /w14477`) in a tiny `CompilerAttributes.h`; apply to `Logf`, `Format`, the ImGui wrappers. Drop the parentheses around `(fmt)` in the macros (Clang `-Wformat-security` heuristics and `-Wformat-nonliteral` want the literal). Add `-Werror=format`. `##__VA_ARGS__` is a GNU extension: fine on all three compilers, but record it.
- Already covered by: nothing · Effort: S · Risk: low · Test: compile-time only
- Preventing gate: `-Werror=format` / `/we4477 /we4473`

#### COR-05 On-disk log timestamps are monotonic seconds printed with 6 significant digits  [sev: MEDIUM] [class: correctness]
- Evidence: `Source/Core/src/Logger.cpp:91` — `steady_clock::now().time_since_epoch()`; `:334` — `out << "t=" << e.timestampSeconds` on a default `std::ofstream` (no `std::setprecision`/`std::fixed` anywhere in the file).
- Why it is wrong: `steady_clock` starts at boot on Windows/Linux. After 27.8 h uptime (1e5 s) lines within the same second are indistinguishable; after 11.6 days they read `t=1.23457e+06`, 10 s steps. No line in the file carries a wall-clock time, so a bug report cannot be correlated with a tracker/server log. Everyone who sleeps rather than reboots a laptop is in this state.
- Best fix: store `system_clock` ms beside the steady value; write ISO-8601 UTC with ms through one helper (`CompactDateFormatPure`/`gmtime_s|gmtime_r`), format into a reused `std::string` and write the batch with one `out.write`.
- Already covered by: nothing · Effort: S · Risk: low (grep log-parsing scripts for `t=`) · Test: Logger file-sink ctest asserting the line shape
- Preventing gate: that test

#### COR-06 Logger file sink: documented retry does not exist, five batches are lost after one transient write error, unbounded file, static-destruction order  [sev: MEDIUM] [class: safety]
- Evidence: header `Logger.h:64` "Disk I/O errors are retried with bounded backoff"; code `Logger.cpp:321-360`: `batch` is swapped out, written once, never re-queued. `out.good()==false` leaves badbit set and nothing calls `out.clear()`, so the next 4 batches are no-op writes that only bump `consecutiveErrors` until `kFileSinkMaxConsecutiveErrors` (5) reopens the stream.
- `:353` `sleep_for(1000ms)` in the worker while `FlushFileSink()` (`:238`) holds the lifecycle mutex and waits without a deadline; callers include the crash path `Diagnostics/CrashSink.cpp:237` and shutdown `AppController.cpp:532`. If the worker thread is the one that crashed or the disk hangs, the crash handler never returns.
- `:303` opened `ios::app`, no rotation or size cap: one long Trace session with HTTP bodies fills the disk; per-pid files `Smatchet-<pid>.log` (`Source/Standalone/main.cpp:299`) are never swept.
- `:303` `path.c_str()` narrow open (COR-02).
- `Logger& Instance()` (`:22`) is a function static with a joining destructor: any thread or static destructor that logs after it is UB, and in the Unreal plugin DLL the join runs under the loader lock (deadlock) unless the sink was stopped first. `DraftStore.cpp:104` already works around it in prose ("the logger ... may already be gone").
- Best fix: keep the batch on failure and re-queue (bounded by `kFileSinkQueueMax`), reopen on the first failure, `wait_for` with a deadline in `FlushFileSink(timeout) -> bool`, size-based rotation (one `.1`), explicit `Logger::Shutdown()` on every host path, and make the instance intentionally leaked (`static Logger& l = *new Logger; // custom-deleter: process lifetime`).
- Already covered by: nothing · Effort: M · Risk: low · Test: sink ctest writing to a path whose directory appears later; `/dev/full` on Linux
- Preventing gate: none (tests)

#### COR-07 Subprocess capture: exception and EINTR/ECHILD holes, FD_SETSIZE overflow, grandchildren survive a kill  [sev: HIGH] [class: safety]
- `Source/Core/src/SubprocessCapture.cpp:749-755` `FD_SET(pipeOutFd, &readSet)` + `select`: undefined (stack write out of bounds) when a descriptor is >= `FD_SETSIZE` (1024); `ChildProcessSpawn.cpp` in the same tree plans for up to 2^20 descriptors. Same loop: once the child closes stdout+stderr but keeps running, `select` returns immediately on EOF forever -> 100 % CPU until exit. `waitpid(...) == -1` (`:741`, only `waitRes == child` is tested, ECHILD when the host installed `SIGCHLD=SIG_IGN`, e.g. an embedding process) is not handled: loops to the timeout and reports 124 for a child that succeeded.
- No RAII around the live child: `opts.onStdoutLine` (user callback, `DispatchLines` `:72`, called at `:412,436,715`) or a `bad_alloc` in `AppendCapped` unwinds past `CloseHandle(pi.hThread/hProcess)` (`:586-587`, the only close; the pipes do have an owner) or, on POSIX, past raw `int pipe[2]` and an unreaped pid (`:800-864`). Leaks handles, leaves a zombie/orphan p4. `ChildProcessSpawn.cpp:122,240` already has `UniqueHandle` and `UniqueFd`, hidden in its anonymous namespace; this file closes by hand.
- Kill reaches only the direct child: `TerminateProcess` (`:461,469`) / `kill(child, SIGKILL)` (`:769,782`). Since batch files are launched through `cmd.exe` (`PrepareBatchLaunch` `:186`), cancelling a `p4.cmd` wrapper kills cmd.exe and leaves the real p4 running. No JobObject exists in the tree (0 hits).
- POSIX child keeps the parent's stdin (`PosixChildExec` `:621-623` redirects only fds 1 and 2) while Windows gives NUL (`:495`): `git`/`p4` can stop on a password prompt until the 10-minute fallback.
- `:803-825` `std::strerror` on worker threads.
- Best fix: extract `ProcessHandles.h` (UniqueHandle/UniqueFd) used by both files; a `ChildProcess` RAII that kills+reaps in its destructor; `poll()` with fds removed on EOF; `setpgid(0,0)` + `kill(-pid)`; Windows job object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`; `/dev/null` on fd 0; `std::system_category().message(errno)`.
- Already covered by: nothing for these (audit #26 covers only COR-08) · Effort: M · Risk: med (every p4/git call goes through here) · Test: `SubprocessCapture` ctests: throwing line callback leaves no child; child that closes stdout then sleeps uses < 5 % CPU; grandchild dies on cancel
- Preventing gate: lint `raw-win32-handle` / `raw-fd` (a `HANDLE`/`int fd` member or local without the RAII wrapper)

#### COR-08 fork()ed child allocates (vector, string, setenv) before exec in a multithreaded process  [sev: MEDIUM] [class: concurrency]
- Evidence: `SubprocessCapture.cpp:621-692`; comment `:598-606` accepts it: "the next allocation here can deadlock ... Accepted as latent risk". `ChildProcessSpawn.cpp:326-341,376-385` in the same tree already does it right (argv/envp built in the parent, async-signal-safe child).
- Best fix: reuse that path: move `BuildChildEnv` + `CStringPointers` to a shared internal header, add the scrub filter there, resolve PATH in the parent (`ExecutableSearchPure.h` exists), `execve`. Removes the accepted risk and ~70 lines, including the 3 platform branches for `clearenv`.
- Already covered by: `docs/audits/CPP_CODE_AUDIT.md` #26 (accepted, still alive) · Effort: S-M · Risk: med · Test: existing `SubprocessCapture` env tests
- Preventing gate: none

#### COR-09 `ScopedFileLock` blocks without limit although its contract says it never does  [sev: HIGH] [class: correctness]
- Evidence: `Source/Core/include/FileIo.h:107` — "is logged and the object proceeds UNLOCKED rather than throwing or blocking forever"; `Source/Core/src/FileIo.cpp:506` `LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, ...)` (no `LOCKFILE_FAIL_IMMEDIATELY`), `:521` `::flock(fd_, LOCK_EX)` (no `LOCK_NB`, EINTR counts as "failed" and proceeds unlocked).
- Why it is wrong: a second Smatchet stuck in a debugger, a suspended process or a network share with a dead lock owner freezes config load/save here for good. Callers: `Config/ConfigManager_PathUtils.cpp:943,1108,1170,1185`, `Config/ConfigManager_Views.cpp:402`, `BackendAuditTrail.cpp:196,213`; the PathUtils ones run at boot, before the first frame.
- Best fix: `ScopedFileLock(path, timeout = 2s)`: try-lock + short sleep loop (the pattern `DraftStore.cpp:314-329` already uses with `FileLease`), `bool Owns() const`, and make every writer decide on `!Owns()`. Better: fold `ScopedFileLock` into `persistence::FileLease` (two lock classes for one job).
- Already covered by: nothing · Effort: S · Risk: med (writers that today wait will now report) · Test: two `ScopedFileLock`s in one process (flock is per open file description) with a 100 ms timeout
- Preventing gate: lint: `LockFileEx`/`flock` without the non-blocking flag

#### COR-10 AI worker thread has no exception firewall outside the HTTP call  [sev: MEDIUM] [class: safety]
- Evidence: `Source/Core/src/AiAssistantController.cpp:253-283` `WorkerLoop` calls `RunRequest(req, cancel)` bare; the only `catch`es are around the audit-trail read (`:397`) and `SendStreaming` (`:563-577`). `RefreshProviderForTurn`, `BuildChatPayload` (two file reads, a stat, string composition up to MiBs), and the callback posts in `MakeOnError` run unguarded on the thread entry.
- Why it is wrong: any `bad_alloc`, `filesystem_error` or `system_error` there is `std::terminate`: contradicts pillar "never crash" and the project's own `RunBackgroundTaskFirewalled` ("a single throw in any background task takes the whole app down"). Raw `std::thread` entry points bypass that firewall by construction.
- Best fix: wrap the loop body with `RunBackgroundTaskFirewalled`, on failure send the turn's `onError` (so the Send button is released).
- Already covered by: nothing · Effort: S · Risk: low · Test: fake client factory (`AiClientFactory` override) + an AgentsMd loader seam that throws
- Preventing gate: lint `thread-entry-without-firewall`: `std::thread(` construction outside an allow-list helper `StartWorkerThread(name, fn)` which also sets the OS thread name

#### COR-11 `Optional`/`Result`: throwing moves, dangling accessors, silently droppable errors  [sev: MEDIUM] [class: safety]
- Evidence `Source/Core/include/SmatchetResult.h`: `:33` `Optional(Optional&& other)` and `:141` `Result(Result&& other)` are not `noexcept`, so (a) `std::vector<Result<T>>`/`std::vector<Optional<T>>` **copy** on growth, (b) `:162` `static_assert(is_nothrow_move_constructible<T> ...)` makes copy-assignment of a nested `Result<Optional<X>>` a compile error.
- `:64`, `:233` `const T& value() const&` also binds to an rvalue: `const auto& x = Load().value();` dangles silently (no `&&` overload returning by value, no `= delete`). `:73`, `:258` `value_or` copies the whole payload even on an rvalue.
- A moved-from `Optional` becomes empty, a moved-from `Result` still says `has_value()`; the two sibling types disagree.
- No warn-unused: `ExecuteWrite();` returning `VoidResult` can be dropped with no diagnostic, which is the whole point of a Result type.
- Names `Optional`, `Result`, `Unit`, `VoidResult`, `swap` sit in the **global** namespace of a header that is compiled inside Unreal's TU set.
- Best fix: noexcept(moves) conditional on T/E; `T value() &&`, `const T&& value() const&& = delete`; `SMATCHET_NODISCARD` (`__attribute__((warn_unused_result))` on GCC functions, `[[clang::warn_unused_result]]` on the class for Clang, `_Check_return_` for MSVC, `[[nodiscard]]` when `__cplusplus>=201703L`); anonymous-union storage instead of `reinterpret_cast` of aligned bytes; move into `smatchet::` with a one-release `using`.
- Already covered by: nothing · Effort: M (nodiscard will light up call sites) · Risk: low · Test: `static_assert`s in `tests/Core/SmatchetResult.test.cpp`
- Preventing gate: clang CI job with the class attribute = error

#### COR-12 `std::regex` still runs on uncapped Perforce output  [sev: LOW] [class: safety]
- Evidence: `Source/Core/src/P4AnnotateParse.cpp:51` explains "std::regex matches by recursion, one level per character" and caps annotate lines at 4096, but `:133-137` (`(.*?)'?\s*$` on every `p4 changes` line), `:110-112` (`regex_search` over the whole stdout) and `Source/Core/src/P4Annotate.cpp:535-542` (two `regex_search` over the whole describe output, up to `P4CaptureMaxMiB`) have no cap. Plus up to four regex matches per annotate line (`:76-99`) for a 50k-line file.
- Why it is wrong: one very long matching line overflows a worker stack on libstdc++/MSVC: process death from server data (needs a trigger/broker that emits such a line: normal `p4 changes` cuts descriptions at 31 characters, hence LOW). Same class was already fixed in the callstack parser (#2311) and half-fixed here. `P4AnnotateParse` compiles into the Unreal host, whose worker stacks are smaller.
- Best fix: four hand scanners over `{number, token, token, rest}` (the grammar is trivially regular); delete `<regex>` from Core. Pin with the same regex-equivalence test style as `CallstackParserScan.test.cpp`.
- Already covered by: #2311 (other parser only) · Effort: S · Risk: low · Test: 1 MiB single-line describe/changes fixtures
- Preventing gate: lint `no-std-regex` in Source/ (allow-list empty)

#### COR-13 Localization: 3,619 lines of data compiled as code, and a global mutex + heap strings per translated label  [sev: MEDIUM] [class: perf]
- Evidence: `Source/Core/src/SmatchetLocalization.cpp:27-3304` is `kEntries[]` (~1,800 rows, English + French columns). `TranslationEntry` hard-codes the two languages as struct members and `:3387` tests `CurrentLanguageRef() == "fr-FR"` by string compare per lookup, so a third language is a code change.
- Hot path: `T()` locks `LocalizationMutex()` and does `overrides.find(entry.Key)` / `EntriesByKey().find(key)` on `unordered_map<std::string,…>` with a `const char*` key: up to 4 temporary `std::string`s + hashes per call. Every `SmatchetLocalizedImGui` wrapper goes through `BuildLabelFromSource` (`:3430`) which allocates `original`, `visible`, `suffix` first, then looks up by **English text**, also when the language is en-US with no overrides (the common case: the result is always the input). ~890 `T()` + 202 `Format()` sites, many per grid row, inside a 6.94 ms frame.
- `StoreTempString` (`:3360`): 512-slot thread-local ring; a `const char*` kept across 512 translated strings (long lists of `Label` pointers such as `FilterDropdownOption::Label`, `DialogScope PrimaryLabel`) silently changes text. Nothing but the size protects it.
- English-keyed lookup is first-wins (`:3344`) while key lookup is last-wins (`:3330` `map[k]=`): duplicated keys resolve differently, and two different contexts of "Open" cannot be translated differently.
- Best fix: `Locales/en-US.json` + `fr-FR.json` as the source, a build step generating one sorted constexpr key table and per-language `const char*` arrays; active table swapped as an immutable `shared_ptr` snapshot/generation; FNV-1a over `const char*` into an open-addressing table (no `std::string`); `if (!g_translationActive) return label;` as the first line of `BuildLabelFromSource`. Overrides resolved once at load into the active table (then no ring copies: strings live until the next generation + 1).
- Already covered by: audit #25 (dangling only) · Effort: M-L · Risk: med · Test: existing localization tests + a benchmark row (`T()` < 50 ns, 0 allocations)
- Preventing gate: allocation-count assertion in the perf harness; duplicate-key check in the generator

#### COR-14 Inline code containing a backtick does not survive Markdown <-> ADF/HTML, and the user is not warned  [sev: MEDIUM] [class: correctness]
- Evidence: `Source/Core/src/AdfToMarkdown.cpp:305` — ``o.Markup() << "`" << text << "`";`` with no longer delimiter when `text` holds a backtick (`HtmlInlineOpenMd` `:1205` same). Fenced blocks do handle it (`FencedCodeMarkdown`). Plain text `*x*`, `_x_`, `[a](b)`, leading `#`/`-`/`1.` inside an ADF text node are only entity-escaped, so literal asterisks turn into emphasis on the next save; code blocks inside a blockquote are emitted without the `> ` prefix.
- Why it is wrong: opening and saving a description in the editor rewrites remote text the user did not touch; `MarkdownLostFormatting` does not list these, so the acknowledgement gate stays silent.
- Best fix: one `AppendMarkdownText(out, text, atLineStart)` escaping CommonMark-active punctuation and one `InlineCodeSpan(text)` choosing `max run + 1` backticks with padding; a property test ADF -> MD -> ADF == normalized ADF over generated trees.
- Already covered by: #3131 (fences only) · Effort: M · Risk: med (visible extra backslashes: escape only where a re-parse differs) · Test: that property test
- Preventing gate: same test in Bucket A + fuzz target

#### COR-15 SSE/NDJSON parsers: overflow is swallowed, frame search is still quadratic for LF streams  [sev: MEDIUM] [class: correctness]
- Evidence: `Source/Core/src/AiSseParser.cpp:40-44` / `AiNdjsonParser.cpp:34-38`: past the cap `overflowed_ = true` and `Feed` becomes a no-op; there is no accessor (`AiSseParser.h:46` private), so the client keeps receiving and discarding until its timeout, then reports "the connection closed" (OpenAI/Ollama `eof`): the user is told the wrong cause and pays for the discarded tokens.
- `:12` `buf.find("\r\n\r\n", from)` scans to the end of the buffer for every frame, even in LF-only streams (all real providers), so a coalesced chunk with k frames costs O(k·n); the header comment claims #1596 fixed that. Each `Feed` also restarts at 0.
- Best fix: single forward line scanner with a saved offset; `bool Overflowed() const`; the cpr write callback returns `false` on overflow and the client raises `AiStreamError{"reply frame too large"}`.
- Already covered by: #1596 (partly) · Effort: S · Risk: low · Test: `AiSseParser` tests: 1-byte feeds, 10k-frame chunk linear time, overflow surfaces an error
- Preventing gate: none

#### COR-16 Five UTF-8<->UTF-16 implementations in each direction, five handle wrappers, six trims  [sev: MEDIUM] [class: maintainability]
- `Utf8ToWide`: `FileIo.cpp:44`, `SubprocessCapturePure.cpp:25/42`, `Win32PickFiles.cpp:22`, `Ui/SmatchetAttachmentPreviewUi.cpp:153`, forwarder `Config/ConfigManager_PathUtils.cpp:63`. `WideToUtf8`: `SubprocessCapture.cpp:122`, `Win32PickFiles.cpp:36`, `AttachmentAppUpdateService.cpp:216` (`...ForSubject`), `Ui/P4vLaunch.cpp:101` (`...ForLog`), `Standalone/Dx12Bootstrap.cpp:85`. The names prove that each author knew a shared one was missing. They differ on error policy (empty string vs replacement).
- Win32/POSIX owners: `UniqueHandle`/`UniqueFd` (ChildProcessSpawn), `ScopedFileHandle` (AttachmentAppUpdateService:191), `SourceFile`/`PartFile` (AttachmentStagingStore), raw pairs in SubprocessCapture and `RemoveEntryDirFlat` (a `bad_alloc` between `CreateFileW` and `CloseHandle(hold)` leaks a handle that also blocks renames).
- Trims: `CallstackParser::Trim`, `TrimAscii` (`SmatchetLocalization.cpp:3348`), `TrimCopy`, `TrimCopyAsciiWhitespace`, `TrimCopyIsspace` (`StringUtil.h`), local ones; two use `erase(begin())` in a loop = O(n²).
- Best fix: `Source/Core/include/Platform/{Win32Text.h,UniqueHandle.h,UniqueFd.h}`; `StringUtil` keeps one trim on `smatchet::ascii`. Remove the matching `SMATCHET_DEVIATION(rule=duplication…)` notes.
- Already covered by: duplication lint, but it is token-based and per-deviation silenced · Effort: M · Risk: low · Test: one round-trip test incl. unpaired surrogates
- Preventing gate: lint: `WideCharToMultiByte|MultiByteToWideChar` allowed in exactly one file

#### COR-17 Sort comparators parse and allocate on every comparison, on the UI thread  [sev: MEDIUM] [class: perf]
- Evidence: `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp:364-384` `std::stable_sort` calls `CompareIssueKeyNatural` (twice for the common "not less" case) and `CompareFieldValuesForSort`. `Source/Core/include/StringUtil.h:246-275`: each call splits both keys into `std::pair<std::string, long long>` plus a `tail` copy (up to 6 string constructions). `TicketGridDurationSortPure.cpp:44-104`: `stoll` in `try`, `s.substr(pos)` per unit, twice per comparison. Number columns `strtod` both sides each time; dates are compared as text.
- Why it is wrong: 5,000 rows ~ 60k comparisons -> several 100k allocations in one frame (budget 6.94 ms). The comment beside it ("resolve field meta once ... avoids catalogIndex.Find()") optimized the cheap part.
- Best fix: decorate-sort-undecorate: compute one `SortKeyValue{int cls; double/int64 num; const std::string* text;}` per row per sort column in a flat vector, then compare PODs. Keep `CompareFieldValuesForSort` as the test oracle.
- Already covered by: nothing for the allocation · Effort: S-M · Risk: low · Test: property test new order == old order; perf scenario row "sort 5k by key/duration"
- Preventing gate: perf-harness allocation count for the sort scope

#### COR-18 Duration sort misorders decimals; three duration parsers with three grammars; datelike-by-substring  [sev: MEDIUM] [class: correctness]
- Evidence: `TicketGridDurationSortPure.cpp:101-108` — "Non-unit char (e.g. the '.' in \"2.5h\")": adds the digits before it as seconds, continues, so `2.5h` = 2 s + 5 h = 18,002 s and sorts after `4h`. `Tracker/TrackerFieldValueParser_Duration.cpp:61-79` parses the same text to 0 (`break` at '.'), and `Tracker/TrackerFieldValueParseExplain.h:128 ParseDurationInput` is the third, correct-with-decimals grammar. All three hard-code 8 h days and 5-day weeks, which Jira lets an admin change (`timeTrackingConfiguration`).
- Same file family: `TicketGridSortPure.cpp:185-206` classifies a field as date-like when its id/name merely contains `date`/`time`: "Candi**date**", "Sen**time**nt", "Up**date** notes", "Run**time**". Consumers: `TicketGridModel.cpp:138,215`, `Ui/SmatchetGridUiSupport.cpp:653,723`, `TicketFieldEditor.cpp:251`. Date columns compare raw ISO text (`:92`), wrong across a DST/offset change (`+0200` vs `+0100`).
- Best fix: one `ParseWorkDuration(text, WorkCalendar{hoursPerDay, daysPerWeek}, BareUnit) -> Optional<int64>` used by editor, worklog and sort; date-likeness from the field schema only, with the word heuristic removed or restricted to whole words when `field == nullptr`; dates compared as parsed instants.
- Already covered by: audit #3, #19 (hang/overflow only) · Effort: M · Risk: low · Test: table test shared by the three callers
- Preventing gate: duplication cannot see it; add to subsystem AGENTS.md "one parser per grammar"

#### COR-19 `UiPerfMonitor` measures by taking a global mutex and doing a linear string search per scope exit  [sev: LOW] [class: perf]
- Evidence: `Source/Core/src/UiPerfMonitor.cpp:62-83` `Record`: `lock_guard` + `find_if(... s.name == name)` over all scopes (~60 distinct names) every call. `CompactDateFormat.cpp:208` opens such a scope **per date cell**, around what is usually a hash hit; the monitor costs more than the measured work. `BeginFrame` (`:21-57`) allocates every row string and does two `unordered_map<std::string>` lookups per scope per frame, always on.
- Best fix: static per-call-site slot: the macro declares `static const UiPerfScopeId id = UiPerfMonitor::Register(name);` and records into `scopes_[id]` (UI thread) with no search; EMA/lifetime fields live in `ScopeRecord`; string rows are built only when the panel or snapshot asks. Remove the per-cell scope.
- Already covered by: nothing · Effort: S · Risk: low · Test: existing perf ring tests
- Preventing gate: none

#### COR-20 Include root is a flat 227-file junk drawer with no naming, guard or namespace convention  [sev: MEDIUM] [class: consistency]
- Counts (this tree, `Source/Core/include/*.h`): 227 headers, 27,539 lines. **171 `#pragma once` vs 56 `#ifndef` guards.** 80 headers contain no `namespace` at all: `CachedTicket`, `UiPerfRow`, `GridRectSelection`, `Logger`, `LogLevel`, `Optional`, `Result`, `CappedBodyAccumulator`, `AiMessage`, `Views`, `IPlugin` ... are global types in a static library linked into Unreal, where `Result`/`Optional`-like global names and one-definition clashes are a real risk.
- Heavy includes leaking through headers: `nlohmann/json.hpp` in 8 (including interfaces `FieldEditPipelineService.h`, `ITrackerIssueMutations.h`, `ILuaBindingHost.h`), `cpr/cpr.h` in 4 (`AiChatHttp`, `AiProbeRequest`, `CappedHttpRequest`, `GitHubRestHeaders`), `sol.hpp` in 1 (`ILuaBindingHost.h`), `ghc/filesystem.hpp` in 1, `<functional>` in 30. `TicketGridModel.h:3` includes `ConfigManager.h` (fan-in 204) and is itself included by `GridPane.h`: every pane consumer rebuilds on a config edit. Measured fan-in: Logger 274, ConfigManager 204, StringUtil 184, SmatchetLocalization 123, AppController 78.
- `StringUtil.h` (372 lines, global namespace) mixes trimming, UTF-8 truncation, CSV/TSV/spreadsheet-formula guards, base64, issue-key ordering and grid-column-key migration; any edit recompiles 184 TUs. `AiAssistantController.h:121-150` and others put pure functions inline in class headers.
- Header-only mutable state: `AppActivity.h:40` (`HubState`), `LocalCommandLineSession.h:22` (`atomic<bool>`), `VsyncControl.h:20`, `StringSinkList.h:118` (thread_local), `SmatchetDragCheckbox.h:62` (`PaintGesture` shared by every TU), `TouchCellEditGesture.h:42`. Function statics in inline functions are one instance per **module**: a plugin DLL gets its own copy.
- Best fix: (1) mechanical: one guard style (`#pragma once`) by script; (2) move headers beside their .cpp into the existing subsystem folders (`Ai/`, `P4/`, `Attachments/`, `Platform/`, `Text/`, `Grid/`), leaving no file in the root; (3) `namespace smatchet` for every type, with `using` shims for one release; (4) `json_fwd.hpp` in interface headers; (5) split `StringUtil.h` into `Text/Trim.h`, `Text/Csv.h`, `Text/Base64.h`, `Tracker/IssueKeyOrder.h`, `Grid/ColumnKey.h`; (6) state behind a function defined in a .cpp.
- Already covered by: fan-in ratchet and include-cycle gates (they hold the line, nothing pays down) · Effort: L (mechanical, by folder) · Risk: low-med (merge conflicts) · Test: build of both variants
- Preventing gates: `header-guard-style`, `header-in-include-root` ratchet (227 -> 0), `global-namespace-type` ratchet (80 -> 0), `heavy-include-in-header` allow-list

#### COR-21 Modal editors are file-scope mutable globals with 35-field state structs and stacked booleans  [sev: MEDIUM] [class: maintainability]
- Evidence: `Source/Core/src/TicketFieldEditor_Modal.cpp:58-160` `ActiveLongTextEditorState` has ~40 members, 20 of them `bool` (`Active`, `JustOpened`, `ReopenForDiscardConfirm`, `LoadingMarkdown`, `DraftRestored`, `DraftBaseChanged`, `SeedRawMode`, `DraftTruncated`, `SeedTruncated`, `RoundTripValid`, `RoundTripWaiting` ...), instance `s_ActiveLongTextState` (`:161`) + `static TextEditor` (`:603`), `s_LongTextEditorInitialized`, `s_LongTextEditorIsCallstackLd`, `s_discardDialog` (`:879`), `s_Latched` (`:1054`). `TicketFieldEditor_Worklog.cpp:165,359,364` repeats the pattern, with `char` buffers filled by `strncpy` (`:181,255,265`, can cut a UTF-8 sequence).
- Why it is wrong: 2^20 representable states, about 6 legal; the comments ("#1713 lesson: a counter reset with the state makes the guard inert") document the bugs that produced. Generation counters are kept outside the struct by hand in two files. Nothing owns the state, so teardown order against `PendingActionTarget`'s backend handle is manual ("least of all the target's strong handle").
- Best fix: `enum class Phase {Closed, Loading, Editing, ConfirmDiscard, Submitting}` + per-phase data; a `ModalSession<T>` helper owning generation, latched target and draft scope, shared by long-text, worklog, comments; instance owned by `UiDrawSession`, not by the TU.
- Already covered by: size gates only · Effort: M per modal · Risk: med · Test: existing UI tests + phase-transition unit test
- Preventing gate: ratchet on non-const file-scope statics in `Source/Core/src` (`mutable-file-static`)

#### COR-22 Header-documented history: 326 issue numbers, 40 audit IDs, 55 "verbatim" move notes in 79k lines  [sev: LOW] [class: maintainability]
- Evidence (zone counts): 15,081 comment lines of 79,425; `#NNNN` 326 lines; `CPP_CODE_AUDIT` 40; "verbatim" 55; "used to" 24; "review MEDIUM/HIGH/delta-review" 14. Examples: `SmatchetGridFieldEditPipeline.cpp` "called once per visible PANE per frame — review MEDIUM-1 split"; `SmatchetMergeWatchNotifyServer.cpp:103-121` 15 lines of incident narrative around one `join`; `MergeWatchNotifyPure.cpp:15` "Byte-identical lift of ..."; `TicketFieldEditor_Modal.cpp:257` "Extracted verbatim from RenderLongTextModal" now sits above an unrelated draft block.
- Why it is wrong: a comment should state the invariant; git holds the story. Stale ones actively lie: `FileIo.h:107` (COR-09), `Logger.h:64` (COR-06), `SmatchetResult.h` "Never throws" on `value_or`, `AiChatTimestamp.h:47` "Uses std::localtime" while the .cpp uses `localtime_r/_s`, `AnthropicClient.cpp` "We ignore: ... error" two screens above the code that handles `error`.
- Best fix: a rewrite rule "present tense, invariant + reason, at most one issue link"; sweep file by file when touched.
- Already covered by: nothing · Effort: M (opportunistic) · Risk: none
- Preventing gate: comment lint on added lines: `verbatim|used to|previously|moved from|review (MEDIUM|HIGH)|byte-identical`

#### COR-23 Test seams are compiled into the shipping binary as process-wide mutable switches  [sev: LOW] [class: safety]
- Evidence: `FileIo.cpp:87` `g_dataSyncFaultForTest` (can make every durable write report a sync fault), `AiClientFactory.cpp:16` `TestOverrideFn s_testOverride` (plain pointer, read on the AI worker, written by tests: also unsynchronized), `SmatchetGridBulkCommit.cpp:25` `g_failingStep`, `Win32FileDropTarget.cpp:97` `g_elevationCheckOverride`, `P4Annotate.cpp:46` `P4RunOverride`, `SystemOpener` `OutstandingForTest`, `RecentSelections.cpp` `BeginSharedTestScope` machinery with a second store. Others in the same tree correctly use `#if defined(SMATCHET_BUILD_UI_TESTS)`; both styles coexist, ~20 `*ForTest(s)` symbols with two spellings.
- Best fix: constructor/param injection where an object exists (P4 runner, client factory); for the rest one macro `SMATCHET_TEST_SEAMS` off in release, one suffix `ForTests`.
- Already covered by: nothing · Effort: S-M · Risk: low
- Preventing gate: release-binary symbol check: `nm`/`dumpbin` finds no `ForTest`

#### COR-24 Small confirmed defects  [sev: LOW] [class: correctness]
- `CallstackParser.cpp:44` `Trim` erases from the front one byte at a time and runs at `:576` on the raw line **before** the `kMaxLineLength` check at `:581`: a pasted 1 MB whitespace line is O(n²) (UI-thread caller `AnnotateAnalysisUi_Window.cpp:309`). Trim by index; check length first.
- `StringUtil.h:228` `TruncateForLog`, `P4Annotate.cpp` snippet/`Description.resize(2000)`, `MergeWatchNotifyPure.cpp:49` `out.resize(kMaxMessageBytes)`, the `%.*s` 200-byte cuts in `AnthropicClient.cpp`/`OllamaClient.cpp`: byte cuts through UTF-8 although `Utf8PrefixLength`/`TruncateUtf8WithEllipsis` sit in the same header. A cut toast or log line later refuses JSON serialization.
- `StringUtil.h:40,69,86,235` functions named `*Ascii` use locale-dependent `std::tolower` while `AsciiCharClass.h` exists; the Unreal host may call `setlocale`.
- `P4Annotate.cpp:429,431` logs an e-mail address and login in clear at debug level although `EmailMaskForLog.h` exists.
- `ScopeExit.h` stores a `std::function`: it may allocate, so a guard can throw **before** it guards. Make it a template on the callable (C++14: `MakeScopeExit(fn)`).
- `CompactDateFormat.cpp:7-8` defines `_DEFAULT_SOURCE` after three includes have already pulled `<features.h>`: no effect; delete. `:123,247` caches are cleared wholesale at 8,192 entries: a grid with more distinct dates thrashes every frame.
- `KeyedLookupCache.h` `Get()` returns the whole `Entry` (payload included) by value under the lock, and `TryBeginFetchIf` sets `InFlight = true` before `out.Key = key`, which can throw and latch the key forever; assign the ticket first. Offer `Peek(key, fn)`.
- `AttachmentAppUpdateService.cpp` user messages "Missing Jira credentials/domain." for every backend, hard-coded English beside localized siblings (`:132,560`); `SmatchetGridFieldEditPipeline.cpp:422,452,555` "Queued", "Saved", "Could not start saving this edit..." likewise.
- `AttachmentAppUpdateService.cpp:82,106` and the MCP plugin hold two copies of the credential-host allow-list "treating userinfo differently" by its own deviation note: security policy must have one definition (`UrlAuthorityPure.h` is the place; a plugin may depend on a Core pure header).
- `catch (...)` markers: 37 in zone, about half carry `catch-all-ok:`; `TicketGridDurationSortPure.cpp:80`, `LaunchClaim.h:58`, `RetiredPlugins.h:88` do not (the last two log). Either the gate or the convention is wrong.
- `AiAssistantController.cpp:386` in-band sentinel `"__SMATCHET_DEFERRED__"` compared against a user-visible context body; use a `bool Deferred` on `AiContextBlock`.
- Effort: S each · Risk: low · Test: one regression case each
- Preventing gate: lint `utf8-byte-cut` (`resize(k…)`/`substr(0, k…)` on `std::string` outside helpers) as WARN

#### COR-25 The three AI clients repeat the same 80-line streaming skeleton and disagree on end-of-stream  [sev: LOW] [class: maintainability]
- Evidence: `AnthropicClient.cpp:155-235`, `OllamaClient.cpp:112-195`, `OpenAiClient.cpp` each declare the same `sawReply/sawFinal/cancelObserved/sawStreamError/streamErrorMessage` locals, the same `PostChat` lambda, flush, `ReportRequestFailure`, and the same trailing `sawStreamError` block (comments duplicated word for word). A missing terminator is an error for Anthropic but a final `"eof"` delta plus a notice for Ollama/OpenAI. The clones are silenced with `SMATCHET_DEVIATION(rule=duplication … revisit=never)`.
- Best fix: `StreamSession` in `AiChatHttp` owning those flags; a provider supplies `BuildHeaders`, `BuildBody`, and `TranslateEvent(ev) -> StreamStep{Delta|Final|Error|Ignore}`. One end-of-stream policy.
- Already covered by: silenced by deviation · Effort: M · Risk: low (wire tests exist) · Test: existing per-provider stream tests
- Preventing gate: forbid `revisit=never` on `rule=duplication` for > 20 lines


### Coverage
- Deep-read (whole file or all logic): Logger, SmatchetResult, EnvUtil, SecureRandom, ChildProcessSpawn, SubprocessCapture, FileIo, AiSseParser, AiNdjsonParser, OpenAiClient, AnthropicClient, OllamaClient, AiErrorRedact, AiAssistantController, AdfToMarkdown, MarkdownConvert, CallstackParser, P4AnnotateParse, P4Annotate, TextMerge, StringUtil, SmatchetLocalization (logic; table sampled), DraftStore (60-520), AttachmentAppUpdateService, AttachmentUncachedStore, SystemOpener, SmatchetMergeWatchNotifyServer, MergeWatchNotifyPure, Win32FileDropTarget, UiPerfMonitor, CompactDateFormat, TicketGridSortPure, TicketGridDurationSortPure, TicketGridFilterPure, SmatchetTicketChangeNotifications, KeyedLookupCache, ScopeExit, LaunchClaim, BackgroundTaskFirewall, Sha256, CappedHttpRequest and the other small headers named above.
- Partly read: AttachmentStagingStore (120-520, 860-1055), SmatchetGridFieldEditPipeline (380-760), TicketFieldEditor_Modal (60-420), TicketFieldEditor_Worklog (140-400), LeftViewHistoryService, TicketGridModel, RecentSelections, Views, FilterDropdown, DictationInsertionRouter_Whisper, MarkdownToAdf, AgentsMdLoader, AiEndpointSanitize, LuaScriptLibraryService, SpreadsheetState.h, Win32ClipboardAttachments.
- Grep sweeps over the whole zone: narrow/ANSI APIs, `LOG_*` format arguments (all of Source/), file-scope and function-static state, `catch (...)`, thread creation, sleep, regex, C time/number functions, test seams, header guards, namespaces, heavy includes, fan-in.
- Not opened: TicketFieldEditor.cpp, TicketFieldEditor_Duration/_InlineText, TicketFieldEditorLongTextPure, ClipboardImagePure, PendingActionPolicyPure, MarkdownToHtml, AiContextBuilder, AiPrefsValidator/TestConnection, LuaAutomationHost, KnownJiraProjects, TextMatchPure.h, TouchGesturePure.h, FilterDropdownPure.h, DraftStorePure.h, ViewColumnsPure.h and most small `*Pure.h` headers. No build, test or tool run: no finding here was executed, COR-03 was traced with a hand port of the loop.
- Existing audits checked for overlap: `docs/audits/CPP_CODE_AUDIT.md` (items cited above).

### Systemic themes (<= 10 bullets)
1. **Text encoding is not a type.** UTF-8, ANSI and "path" are all `std::string`; every Win32 boundary re-decides (COR-01, 02, 16, 24). A `Utf8Path` value type plus one conversion file ends the class.
2. **No platform layer.** Handles, fds, locks, processes and trims are re-implemented per file, with the best version locked in somebody's anonymous namespace (COR-07, 08, 09, 16).
3. **Error channels can be ignored**: droppable `Result`, silent parser overflow, sink write failures (COR-06, 11, 15).
4. **Contracts live in prose and drift**: at least six header promises contradict the code (COR-03, 06, 09, 11, 22).
5. **The compiler is under-used**: no format attribute, no nodiscard; both catch at compile time what audits catch by hand.
6. **Per-call string work in per-frame paths**: localization, perf scopes, sort comparators, whole-entry cache copies (COR-13, 17, 19).
7. **Several parsers per grammar** (duration ×3, host allow-list ×2), silenced by `SMATCHET_DEVIATION(rule=duplication, revisit=never)` instead of merged.
8. **UI state as file statics with boolean soup** (COR-21); each fixed bug added one more flag.
9. **Gates stop growth, none pays down**: 227 root headers, 80 global-namespace headers, two guard styles, 78 includers of AppController.h. Use ratchets with a falling target.
10. **Property tests are missing exactly where text is transformed both ways** (merge, ADF<->MD, duration).

### Things that are good and must be preserved (<= 6 bullets)
- `WriteFileAtomically`: exclusive temp, no-follow, fsync policy, fail-closed publish; `DraftStore`'s lease + three-way map merge.
- Process launch hardening: inherit-only handle list, executable resolution without cwd, batch-argument refusal, `ChildProcessSpawn`'s prebuilt `execve` child.
- Outside data is bounded everywhere it was read: `ParseBounded`, capped bodies, size caps before clipboard/OLE locks, regex-free callstack scanner with equivalence tests.
- Secrets: AI errors redacted before log/UI, no redirects with keys, log redaction at ingestion, OS CSPRNG, installer verified and launched under one held handle.
- Small, well-named single-purpose primitives (`KeyedLookupCache`, `LaunchClaim`, `BackgroundTaskFirewall`, `WorkerStopFlag`) with stated lifetime rules.
- The `*Pure` seams: decision logic split from ImGui/network and unit-tested; localization's format-specifier guard on override files.

## Zone TRK — Tracker backends

_Zone report header: TRK (Tracker subsystem) audit_

Zone: `Source/Core/src/Tracker/`, `Source/Core/include/Tracker/`, `Source/Core/include/ITracker*.h`, `TrackerError.h` = 49,800 lines at HEAD a6ca5ae9. Read-only: no build, no test run. Paths below are relative to `Source/Core/` unless they start with `tests/` or `docs/`; `T/` = `src/Tracker/`.

### Coverage
- deep-read: `T/TrackerHttp{Client,Utils,Pure}.cpp`, `TrackerError.h`, `CappedHttpRequest.h`, `T/TrackerDateTimePure.cpp`, `T/TrackerFieldValueParser_{Changelog,Duration}.cpp`, `T/Plane{Client,IssueSearch,IssueMutation,FieldCatalog}.cpp`, `T/GitHubClient.cpp`, `T/GitHubIssueSearch.cpp`, `T/Jira{IssueMutation,Client,UserAndMeta}.cpp`, `T/JiraIssueSearch.cpp` (to 790), `T/TrackerFieldCatalog.cpp`, `T/FieldCatalogCache.cpp` (save/load/forget paths), `T/IssueCreatePipeline.cpp`, `T/IssueTableSerializer.cpp`, all `ITracker*.h`.
- skimmed: `T/Linear{GraphQl,IssueSearch,Client,People}.cpp`, `T/JiraIssueBulkMutation.cpp`, `T/TrackerFieldPayloadPure.cpp`, `T/TrackerFieldValueParseExplain.cpp`, `T/JiraIssueMappingPure.cpp`, `T/TrackerGridFieldDisplay.cpp`, `T/IssueDraft.cpp`, `T/GitHubClientHelpers.cpp`, `T/JiraActivityFeed.cpp`, `T/GitHubProjectsV2Pure.cpp`, `T/GitHubMutationPure.cpp`.
- grep-only: `T/QueryFacetClausesPure.cpp`, `T/GitHubQueryFromJql.cpp`, `T/JqlProjectScope.cpp`, `T/TrackerDateTimeFieldEditor.cpp`, `T/Linear*Pure.cpp`, `T/Plane*Pure.cpp`, `T/GitHubIssueHierarchy.cpp`, `T/GitHubProjectsV2.cpp`, activity feeds other than Jira, fixture backends.

### Findings

#### TRK-01 Bulk import of an exported table silently writes back stale time estimates  [sev: HIGH] [class: correctness]
- Evidence (whole chain read):
  - Export puts every cached field in the file by default: `src/Ui/SmatchetBulkTicketsUi.cpp:747` `SerializeTickets(tickets, {}, fmt)`; `T/IssueTableSerializer.cpp:412-421` (empty `fieldIds` = all `fieldValues` keys). The format is documented there as "for round-tripping".
  - The estimates are "suppressed" ids (`T/IssueDraft.cpp:63-65`), so the change preview skips them (`IsDiffSkippedFieldId` in `ComputeFieldChanges`, `T/IssueDraft.cpp:405`) and `PruneUnchangedFields` (`T/IssueDraft.cpp:425-430`) does `++it; continue;`, i.e. it KEEPS them although they did not change.
  - `JiraClient::BuildUpdatePayload` then sends them anyway: `T/JiraIssueMutation.cpp:1148-1167` "Map timetracking estimates if present in FieldValues" -> `outPayload["timetracking"]`.
- Why it is wrong: export a view, change a summary in a spreadsheet, import. For every changed row the PUT also carries `originalEstimate` and `remainingEstimate` as they were at export time. Work logged in between has moved the remaining estimate; it is reset to the old number. The import preview never lists the change. A row whose only edit is an estimate is the opposite failure: shown as "no changes" (`SmatchetBulkTicketsUi.cpp:113`).
- A second hole in the same block: with only `timeestimate` present it sends `remainingEstimate` alone, which the project's own header forbids: `include/Tracker/TrackerFieldPayloadPure.h:180-186` "A remaining-only `timetracking` update can also set the original estimate to the same value (JRACLOUD-94324)". The grid edit, its bulk form and the offline replay all guard this; the draft path does not.
- Best fix: treat both estimate ids as diffable on the UPDATE path (one predicate `IssueDraftHelpers::IsEstimateFieldId`, used by `IsDiffSkippedFieldId`), so the preview shows them and prune drops unchanged ones; build the block with `BuildTimetrackingEstimateEdit` and re-read the other estimate as `FieldEditPipelineService` does (`ReadOtherEstimate`). Smallest safe step: never send `timetracking` from `BuildUpdatePayload` unless the value differs from the cached row.
- Already covered by: nothing (no test in `JiraIssueMutationHttp` / `IssueCreatePipelineIntegration` / `TrackerRequestContractSnapshot` mentions an estimate; no backlog entry found).
- Effort: S-M · Risk: low · Test: export -> change summary -> import -> the PUT body has no `timetracking`; edited estimate appears in `ComputeFieldChanges`; remaining-only sends the current original.
- Preventing gate: a round-trip property test: `ParseDrafts(SerializeTickets(t))` against the same `t` must give an empty update payload for every client.

#### TRK-02 A GitHub board number accepts "nan", "inf" and hex; NaN and infinity are sent as null and clear the field  [sev: HIGH] [class: correctness]
- Evidence: `T/GitHubProjectsV2Pure.cpp:446-452` `std::strtod(raw.c_str(), &end)`, then `value["number"] = parsed;`. The sibling knows the trap: `T/TrackerFieldPayloadPure.cpp:263-276` "stod also reads "nan", "inf" and hex. JSON has no such numbers: they are written as null, which clears the field."
- Why: typing `inf` (or a spreadsheet's `NaN`) into a Number column passes validation; nlohmann serialises it as `null`. `0x10` becomes 16. `strtod` is also locale-dependent.
- Best fix: one `ParseFiniteDecimal(const std::string&, double&)` in a small Pure header, used by both sites.
- Already covered by: nothing (no nan/inf case in `tests/Core/GitHubProjectsV2*`).
- Effort: S · Risk: low · Test: nan / inf / 0x10 / 1e999 / "1,5" are refused.
- Preventing gate: lint ban on `strtod|stod|atof` outside that helper (strict zone).

#### TRK-03 An invalid UTF-8 byte in a draft throws out of the create path, on a log line that is evaluated even when it is not logged  [sev: MEDIUM] [class: safety]
- Evidence: `T/IssueCreatePipeline.cpp:513` `LOG_DEBUG("... with payload: %s", fields.dump().c_str());`. `LOG_DEBUG` has no level check before its arguments (`include/Logger.h:125`), and a strict `dump()` throws `type_error.316` on bad UTF-8. The same strict `.dump()` builds every request body: 47 sites in `T/`, against 6 uses of `error_handler_t::replace`. Elsewhere the code says why this matters: `src/FieldEditPipelineService.cpp:107` "Typed text can hold invalid UTF-8; a strict dump would throw on it"; `T/IssueTableSerializer.cpp` says the same for the export.
- Why: Lua `create_issue` passes raw strings (`src/AppController_LuaBindings_Tickets.cpp:395`) and nothing in the zone validates them. The throw destroys the worker's promise; `src/AppController_IssueCreateOffline.cpp` documents a broken promise as a create that "may have reached the tracker", so the user is told to look for an issue that was never sent. Importing a Windows-1252 CSV should do the same (UNVERIFIED: the file reader was not traced).
- Also: with DEBUG on, the whole issue text goes to the log, past the opt-in body switch (`GetLogTrackerHttpBodies`). Same leak at `T/JiraIssueMutation.cpp:367` `LOG_DEBUG("... update payload:\n%s", body.dump(2)...)`, which again serialises regardless of level.
- Best fix: `tracker_json::DumpForWire(const nlohmann::json&)` returning `Result<std::string, TrackerError>` (InvalidRequest + `RequestNotSent`) or using `replace`, used by every body; delete the two payload logs or put them behind `ShouldLog` and the body switch.
- Already covered by: nothing · Effort: S-M · Risk: low · Test: a draft with `\xE9` in the summary returns a typed error or a replaced character, not an exception.
- Preventing gate: `strict-json-dump` in the strict zone: a bare `.dump()` needs `// dump-ok:`; and "no `.dump(` inside a `LOG_*` argument".

#### TRK-04 `FetchIssuesForKeys` (Jira) answers Ok(empty) when its fallback request failed  [sev: MEDIUM] [class: correctness]
- Evidence: `T/JiraIssueSearch.cpp:646-670`: when the search did not list a single key, the issue is read directly; only `status_code == 200 && !AppendIssueFromBody` is handled. Any other status (0, 429, 401, 503) falls through to `return FetchResult::Ok(...)` with no log. The comment two lines above states the contract: "Alone it is an error: an empty answer would say that the issue is gone."
- Why: Jira's search index lags, so this fallback is what finds a fresh issue. When it fails on a network blip the caller gets "no such issue" instead of `Transport`: Left View says "The tracker returned no issue for this key" (`src/LeftViewHistoryService.cpp:619`). The offline-queue re-read treats empty as retryable (`src/Sync/OfflineQueueService.cpp:1352-1370`), so no data is lost there; that is luck, not contract.
- Best fix: for one key, return `ClassifyRejectedTrackerResponse` for any status but 200/404; log it for several keys.
- Already covered by: nothing · Effort: S · Risk: low · Test: search = empty list, issue GET = 503 -> `Err(ServerError)`.
- Preventing gate: extend `tracker-error-kind-collapsed` to a response whose non-200 branch neither returns nor logs.

#### TRK-05 The shutdown cancel token reaches only some writes, and the interface comment says that is fine  [sev: MEDIUM] [class: concurrency]
- Evidence: `include/ITrackerIssueMutations.h:22-32` default no-op, "backends without a cancellable mutation path (Linear/GitHub/fixtures) need no change". Writes that take no cancel callback: `T/GitHubClient.cpp:842,1052,1069,1174,1417`, `T/GitHubProjectsV2.cpp:216`, `T/GitHubIssueHierarchy.cpp:467`, `T/LinearGraphQl.cpp:134`, `T/JiraIssueMutation.cpp:517,584,632,648,978`, `T/JiraUserAndMeta.cpp:264`, `T/JiraIssueBulkMutation.cpp:278`, `T/PlaneIssueMutation.cpp:880`.
- Reads in the same state: the comment pages `T/JiraIssueSearch.cpp:48` (one or more requests per issue, inside a sync), Plane states `T/PlaneIssueSearch.cpp:184`, project lookup and project list on the Plane sync path, `FetchFieldCatalog` (no cancel parameter in the interface), and the change monitor (`T/GitHubIssueSearch.cpp:887` `/*shouldCancel=*/nullptr`).
- Why: the automation worker is joined without a limit at exit (`include/AppController.h:1704-1709` relies on this token). Limits are 30 s per request, 3 attempts and up to 30 s of honoured `Retry-After` between them (`include/Config/TunableLimits.h:62-68`), so one GitHub PATCH can hold the exit for about 150 s.
- Best fix: a `TrackerCallContext { client name, cancel predicate, retry policy, timeouts }` passed to every `Tracker*Logged` instead of defaulted callbacks; each client builds it once from `mutationCancel_`. Make `SetMutationCancelToken` pure virtual so a backend must decide (contract change: needs an approved plan entry).
- Already covered by: partly `debt/2026-12-25-label-list-pages-ignore-shutdown.md` (labels only) · Effort: M · Risk: low
- Test: a server that hangs, token raised -> each public write returns within 1 s, table-driven over all four clients.
- Preventing gate: a `Tracker{Post,Put,Patch,Delete}Logged` call without a context argument does not compile (remove the default).

#### TRK-06 Four ISO-8601 parsers with four grammars; the shared one has undefined behaviour and lives in the GitHub namespace  [sev: MEDIUM] [class: safety]
- Evidence: `T/GitHubClientHelpers.cpp:280-352` `std::sscanf(..., "%d-%d-%dT%d:%d:%d%n", ...)` on server text: a number outside `int` is UB for `%d`; month, day and hour are never range-checked, so `timegm` turns `2026-13-45T99:00:00Z` into another valid date; text after the offset is accepted (`+05:30xyz`); `t == -1` rejects the legal 1969-12-31T23:59:59Z.
- It is a shared utility in `smatchet::github`: called from `T/JiraActivityFeed.cpp:64,69,80`, `T/PlaneListQuery.cpp:14` and the Jira / Plane comment mappers. That is backend leakage between sibling clients.
- The others: `T/JiraIssueMappingPure.cpp:585-660` (digit-exact, a missing zone means UTC, offset <= 23 h), `include/Sync/RemoteVersionPure.h:~117` (zone required, day <= 31 without the month), `T/CompactDateFormatPure.cpp:86` (no month or day range). One server value therefore sorts, versions and displays under three acceptance rules.
- Copies underneath: `DaysFromCivil` ×4 (`T/TrackerDateTimePure.cpp:140`, `T/CommentBlobFormatPure.cpp:126`, `T/JiraIssueMappingPure.cpp:567`, `include/Sync/RemoteVersionPure.h:25`); `timegm`/`_mkgmtime` shims ×4; and `TodayLocalDate` (`T/TrackerDateTimePure.cpp:121`) and `TodayLocalYmd` (`:219`) are the same function twice in one file.
- Best fix: `include/Iso8601Pure.h` (no platform calls): `ParseIsoInstant(text, MissingZone::{Reject,Utc}, IsoInstant&)`, `DaysFromCivil`, `CivilFromDays`, `DaysInMonth`, `FormatIsoZulu`. Start from the Jira one, which is the strict one. Then delete the rest.
- Already covered by: nothing (duplication markers only) · Effort: M · Risk: med (acceptance changes; keep each caller's `MissingZone`)
- Test: one table (leap days, month 13, day 31 in April, 24:00, -1 s, 14 h / 23 h offsets, trailing junk, 20-digit year) run against every former entry point; add a libFuzzer target.
- Preventing gate: ban `sscanf`, `timegm`, `_mkgmtime` outside that header.

#### TRK-07 Two duration parsers disagree, and the lenient one can write a wrong estimate  [sev: MEDIUM] [class: correctness]
- Evidence: `T/TrackerFieldValueParser_Duration.cpp:17-98` returns 0 for text it cannot read and a partial total for a readable prefix; `T/JiraIssueMutation.cpp:416-418` `long long sec = ParseWorkDurationToSeconds(s); fieldsAudited[fieldId] = sec;` puts that number in the PUT with no error path.
- Why: "abc" becomes an estimate of 0. The grid and drafts use the `timetracking` object and do not get here; a caller that passes a raw `timeestimate` key to `UpdateIssueFields` does. Which live caller does so is UNVERIFIED, so this is latent. The active plan says "the edit path fails safe": that is not true for this site.
- Best fix: do `docs/plans/active/duration-parser-unification.md` (tri-state result), add this call site to its scope, and refuse `Unparseable` with InvalidRequest. `T/TrackerFieldValueParseExplain.cpp` already holds a third parser with explicit errors: fold it in as well.
- Already covered by: that plan, minus this site and the third parser · Effort: S on top of the plan · Risk: low · Test: `UpdateIssueFields({"timeestimate":"abc"})` sends nothing.
- Preventing gate: none needed once the lossy signature is gone.

#### TRK-08 Plane list pagination is hand-written six times and the copies end differently; a cap often passes for the end  [sev: MEDIUM] [class: maintainability]
- Evidence: `T/PlaneFieldCatalog.cpp:56-118` (`AppendPagedResults`, reads `next_page_results`/`next_cursor` itself), `:211-245` (members: the only one that detects a repeated cursor), `T/PlaneClient.cpp:~100-185`, `T/PlaneIssueSearch.cpp` (`RunPlanePageLoop`, `ListProjectsFor`), `T/PlaneIssueMutation.cpp:~805-855` (comments).
- Truncation reported as success, no warning: `AppendPagedResults` falls out of its loop; GitHub comments `T/GitHubClient.cpp:790-820` then `Ok(all)`; Jira comments `T/JiraIssueSearch.cpp:42-95` `return true` after 20 pages although the comment inside says "a partial-Ok would silently truncate the thread". The Jira component merge even clears the flag: `T/TrackerFieldCatalog.cpp:75-103` runs out of `kMaxPages`, then `ClearIncomplete("components", fields)`, while its twin `FetchProjectComponents` (`:606-616`) reports the same cap as an error.
- Best fix: `PagedWalk<Cursor>` in `include/Tracker/PagedWalkPure.h`: takes fetch-page and take-page callbacks plus limits; owns page cap, byte cap, deadline, cancel and repeated-cursor detection; returns `{Complete | CapReached | Cancelled, TrackerError}`. The caller must look at the state. Linear's `ReadPages` (`T/LinearIssueSearch.cpp:315-345`) is the closest model.
- Already covered by: deviation markers only (64 `duplication` markers in this zone) · Effort: L (one client per PR) · Risk: med
- Test: for each walk: a repeated cursor, cap hit, short page, cancel between pages. · Preventing gate: `kMaxPages`-style loops outside the helper are flagged in `T/`.

#### TRK-09 Each response body is copied twice; each Plane page is deep-copied twice as JSON  [sev: MEDIUM] [class: perf]
- Evidence: `T/TrackerHttpClient.cpp:59-61` takes `const cpr::Response&` and does `out.Response = response;`, then `:81` `std::string detail = response.text;` also on success, where it is thrown away. Answers may be 64 MiB.
- JSON: `T/PlaneIssueSearch.cpp:308` `auto results = (...) ? j["results"] : j;` copies a whole page only to ask `is_array()`; the page loop copies it again at `:472`. Same expression at `T/PlaneIssueSearch.cpp:195`, `T/PlaneFieldCatalog.cpp:96,360`, `T/PlaneClient.cpp:140`; `value("histories", array())` / `value("items", array())` at `T/JiraActivityFeed.cpp:171,193`; `T/JiraUserAndMeta.cpp:195,394,450`. The right form is in the same files (`T/PlaneFieldCatalog.cpp:233` `const nlohmann::json& list = ...`, `T/PlaneIssueSearch.cpp:1143` `const auto& arr`).
- Best fix: `ClassifyTrackerResponse(cpr::Response&&)`, detail built only on the failure branch; `const nlohmann::json& PlaneResults(const nlohmann::json& body)` as the one accessor.
- Already covered by: nothing · Effort: S · Risk: low · Test: existing HTTP suites; an allocation count if one is wanted.
- Preventing gate: clang-tidy `performance-unnecessary-copy-initialization` on this zone; a grep for `auto \w+ = .*\? j\[`.

#### TRK-10 Plane's lists: a recursive mutex that is never taken twice, copied vectors, and linear scans under the lock for each drawn cell  [sev: MEDIUM] [class: concurrency]
- Evidence: `include/Tracker/PlaneClient.h:212` `std::recursive_mutex planeCacheMutex_`; 26 `lock_guard` sites in 5 files. I read all of them: none nests, none spans a request. It guards the state / cycle / user / label / project lists, the active project id, `projectRefs_` and `keyToId_`.
- `PlaneClient::ResolveDisplayValue` (`T/PlaneIssueMutation.cpp:519-600`) runs on the UI thread for drawn cells (`src/TicketFieldEditor_Modal.cpp:1067`), holds the mutex, and scans users / labels / options linearly for each part of a multi-value. The catalog worker takes the same lock to swap the lists.
- Check then act: `T/PlaneIssueSearch.cpp:556-583` reads `planeProjectId_` as `previousId` under the lock, releases it for the request, then clears `keyToId_` only if the new id differs from that old read. Two overlapping syncs can keep keys of the other project (latent; the value it overwrites is not looked at).
- Best fix: `struct PlaneLists` with id -> name maps, published as `std::shared_ptr<const PlaneLists>` (swap under a small `std::mutex`, or `std::atomic_load/store`, which C++14 has and ADR-0012 already uses). Readers take the pointer and hold no lock while they look up. `keyToId_`/`projectRefs_` keep their own `std::mutex`. Step one, `recursive_mutex` -> `mutex`, is a drop-in.
- Already covered by: nothing active · Effort: M · Risk: low-med · Test: TSan case: display lookups against a catalog refresh; label with 2,000 entries under the frame budget.
- Preventing gate: ban `std::recursive_mutex` in new code.

#### TRK-11 Plane's "single attempt" contract is not what the code does  [sev: MEDIUM] [class: consistency]
- Evidence: `T/PlaneIssueMutation.cpp:319-326` "this stays a SINGLE HTTP attempt — do NOT wrap in TrackerHttpRequestWithRetry ... would stack two retry loops and block the replay worker", followed by `write.Post ? TrackerPostLogged : TrackerPatchLogged`. `T/TrackerHttpUtils.cpp:375-393` runs `TrackerPatchLogged` through `TrackerHttpRequestWithRetry` with `TrackerHttpDefaultMaxAttempts()` (3). `:629-634` repeats the claim for the create, which goes through the POST retry (only resent when provably unsent).
- Why: the recorded decision is void. Every Plane field edit in the replay queue can spend three attempts and two `Retry-After` waits inside one pass.
- Best fix: decide, then encode it: an explicit `RetryPolicy::{None, UnsentOnly, Idempotent}` argument. The same argument removes the hidden switch at `T/TrackerHttpUtils.cpp:296-298`, where a query POST changes its retry rule because a cancel callback is present.
- Already covered by: nothing · Effort: S · Risk: low · Test: a fake server that answers 503 counts the PATCHes.
- Preventing gate: policy is a required argument, so the call site states it.

#### TRK-12 Status-only error classification beside the response-aware one  [sev: MEDIUM] [class: consistency]
- Evidence: `ClassifyRejectedHttpStatus(status, detail)` sees neither headers nor the curl error, so it cannot set `RequestNotSent` or recognise a throttled 403. 14 sites use it: `T/JiraIssueMutation.cpp:199,274,337,372,987`, `T/JiraIssueSearch.cpp:624,752,1049`, `T/JiraUserAndMeta.cpp:176,311,363`, `T/TrackerFieldCatalog.cpp:373,661`, `T/GitHubIssueSearch.cpp:956`. Five more hand-write the "2xx is not Ok" guard around `TrackerErrorFromHttpStatus`: `T/JiraIssueSearch.cpp:436-439`, `T/JiraUserAndMeta.cpp:235-238,273-276,433-435`, `T/TrackerFieldCatalog.cpp:566-570`. Comment, worklog and create in the same Jira files, and all of Plane, use `ClassifyRejectedTrackerResponse`.
- Why: a Jira field PUT, transition or sprint add that never left the machine reports `ProvablyNotApplied() == false`; the comment next to it reports true. Callers that branch on it get different answers for the same outage.
- Best fix: replace all 19, then move the status-only overload into the HTTP layer's Pure header as a detail.
- Already covered by: `tracker-error-kind-collapsed` does not see it · Effort: S · Risk: low · Test: connect refused -> `RequestNotSent` for each Jira write.
- Preventing gate: `tracker-classify-status-only` (grep, strict zone, absolute 0).

#### TRK-13 JiraClient::BuildUpdatePayload is a copy of BuildCreatePayload, and shadows a type with a deep copy  [sev: MEDIUM] [class: maintainability]
- Evidence: `T/JiraIssueMutation.cpp:1031-1093` and `:1106-1168` are the same ~62 lines (field loop plus `timetracking`). Both contain `const TrackerField TrackerField = *field;` (`:1058`, `:1133`): the variable hides the type and copies the field with all its options (a user field holds the site's roster) for every draft value; `const std::string raw = kv.second;` copies again; the catalog is scanned per field.
- Why: TRK-01 lives in this copy: a block that is right for a create was cloned into an update.
- Best fix: one file-local `AppendDraftFields(draft, catalog, nlohmann::json& out)` with a `const TrackerField&`; the estimate step per caller. Also fold the four "cancel predicate from `mutationCancel_`" lambdas (`:395,778,857,902`) into one method, as Plane's `CancelCheck()`.
- Already covered by: nothing (the clone is inside one file; the duplication count is cross-file) · Effort: S · Risk: low · Test: existing Jira contract snapshots.
- Preventing gate: run the duplication scan within a file too; `-Wshadow` on this zone.

#### TRK-14 The field catalog cache is one JSON file that is parsed whole for every question  [sev: MEDIUM] [class: perf]
- Evidence: `T/FieldCatalogCache.cpp`: every entry point does `lock_guard(FieldCatalogCacheFileMutex())` then `LoadAndMigrateRootLocked()` (6 sites: `:737,955,977,1097,1119,1151`), including `FieldCatalogSnapshotSavedUnix` (`:1097`), which wants one integer. A save is parse + `root.dump()` + a second bounded parse of it (`LoaderAccepts`, `:596-606`) per eviction round, then another `dump()` in `PersistRootLocked` (`:619`). `T/GitHubClient.cpp:~113` loads the whole snapshot to answer "is there a board field?".
- Why: a Jira site's file holds the user roster and up to N projects, so it is many MB; all callers queue behind one lock. The restore and error paths moved to workers, but `ForgetProject` still runs in a loop on the UI thread at exit (`src/Ui/SmatchetUI_Layout.cpp:483-485`, "the few small file writes are fine": each is a full parse and rewrite).
- Best fix: one file per snapshot plus a small index (or a table in the existing SQLite cache); keep `FitToLoaderLimits`'s text and hand it to the writer.
- Already covered by: nothing · Effort: M-L · Risk: med (schema 4 migration) · Test: existing cache suite; a timing case at 20 projects × 5,000 users.
- Preventing gate: a perf budget row for catalog load / save.

#### TRK-15 Reader contract: nullable out-pointers and an error stored twice  [sev: MEDIUM] [class: maintainability]
- Evidence: `include/ITrackerIssueReader.h` `FetchIssues(bool*, const TrackerConfig*, const ViewsStore*, std::string*, std::string*, TrackerError*)`; `TrackerIssueFetchSummary` keeps `FetchError` (text) beside `Error` (typed), which every producer must set together. The unsure case is `classified.IsOk() ? TrackerErrorUnknown(err) : classified`, 10 sites: `ITrackerIssueReader.h:186,210`, `T/PlaneIssueSearch.cpp:945,978`, `T/PlaneFieldCatalog.cpp:459`, `T/PlaneActivityFeed.cpp:155`, `T/JiraIssueMutation.cpp:484,931`, `T/TrackerFieldCatalog.cpp:421`, `T/GitHubIssueSearch.cpp:889`. That is the flattened-string error the zone's own AGENTS.md bans. The backends carry the same shape down: `FetchIssuesViaRestApi` takes 14 parameters.
- The interface also has three `FetchChildrenOfKeys*` and two `FetchIssuesForKeys*` virtuals that differ by one argument.
- Best fix: `Result<IssueFetch, TrackerError>` with `IssueFetch { Rows, Complete, Warning }`; one `FetchOptions { cancel, keysOnly }`; drop the text twin (`Detail` has it). Needs an approved plan entry (contract change).
- Already covered by: `tracker-result-migration` shipped the other roles; this method was left · Effort: L · Risk: med · Test: compile-time plus existing reader suites.
- Preventing gate: `outError`-style parameters in `ITracker*.h` = 0.

#### TRK-16 Error convention: the count  [sev: LOW] [class: consistency]
- Evidence (script over the zone): headers declare 127 functions returning `Result<..., TrackerError>` and 56 returning `TrackerError`; 13 header functions still use `bool` + `std::string& out...Err...` (`JiraClient.h` ×6: `FetchUsers`, `FetchFieldCatalog`, `AddIssueToSprint`, `ResolveAttachmentUploadCap`, `UpdateIssueFieldsVia{Transition,Put}`; `FieldCatalogCache.h` ×3; `TrackerFieldPayload.h`, `IssueDraft.h`, `TrackerHttpUtils.h`, `IssueCreatePipeline.h`), and 30 definitions in `.cpp`/private headers. `ITracker*.h`: 0 of these.
- Ignored results: 2 real ones, `T/GitHubNamedIssues.cpp:54` `(void)AddProjectV2Values(...)` (justified in a comment) and `T/TrackerFieldCatalog.cpp:190` `(void)MergeProjectComponentsFromEndpoint(...)`. `SmatchetResult` is not `[[nodiscard]]`-enforced here (C++14: use a macro over `warn_unused_result` / `_Check_return_`).
- Missing credentials map to two kinds: `Auth` at most sites, `InvalidRequest` at `T/GitHubClient.cpp:1476`, `T/GitHubIssueSearch.cpp:758`, `T/Plane{NamedIssues.cpp:30,FieldCatalog.cpp:437}`, `T/JiraClient.cpp:133`, `T/JiraUserAndMeta.cpp:294`, `T/TrackerFieldCatalog.cpp:474,537,641`. `IsTrackerRefusal` (`include/Sync/RefusalIsolatingFetchPure.h:44`) reads `InvalidRequest` as "the tracker refused this issue".
- Best fix: `TrackerErrorMissingCredentials(tracker)` factory; migrate the six `JiraClient.h` leftovers with TRK-12.
- Already covered by: build-quality plan #21 remainder (generic) · Effort: M · Risk: low · Test: a table over the four clients with an empty key: the kind is `Auth` for every call. · Preventing gate: ratchet on `bool ... outError` in the zone.

#### TRK-17 The no-retry probe overload is used for ordinary reads  [sev: LOW] [class: consistency]
- Evidence: `T/TrackerHttpUtils.cpp:221-229` "Single attempt — NO retry. This custom-timeout overload backs periodic reachability probes". `T/GitHubClient.cpp:795` reads comment pages with it, passing the normal timeouts; `T/GitHubIssueSearch.cpp:937-940` picks it when there is no cancel callback, so the offline-conflict re-read of a GitHub issue does not retry while the sync's does.
- Best fix: rename it `TrackerProbeGet` and drop the timeout pair from the general overload set; the two readers use `TrackerGetLogged`.
- Already covered by: nothing · Effort: S · Risk: low · Test: 503 then 200 succeeds for comments. · Preventing gate: overload removed.

#### TRK-18 Reachability: a rate limit means three different things  [sev: LOW] [class: consistency]
- Evidence: shared `ClassifyReachabilityProbe` (`T/TrackerHttpClient.cpp:130-138`) maps RateLimited to `ReachableAuthOrConfigError`; GitHub's own ladder (`T/GitHubClient.cpp:357-378`) maps 429 to `ServiceUnavailable` but a throttled 403 to `ReachableAuthOrConfigError`; Linear's (`T/LinearClient.cpp:~235-262`) maps 429 to `ReachableAuthOrConfigError`.
- Why: a throttled Jira, Plane or Linear user sees the "check your credentials" banner.
- Best fix: classify with `ClassifyRejectedTrackerResponse` once, map kind -> probe kind once, let backends add only their diagnostic text.
- Already covered by: nothing · Effort: S · Risk: low · Test: status × backend table. · Preventing gate: none.

#### TRK-19 Plane writes and comment reads are logged twice  [sev: LOW] [class: maintainability]
- Evidence: `T/PlaneIssueMutation.cpp:327,634,831,881` call `LogTrackerHttpResult` on a response that `Tracker*Logged` already logged. · Fix: delete the four lines; make the function internal to `TrackerHttpUtils.cpp`.
- Already covered by: nothing · Effort: S · Risk: low · Test: none needed. · Preventing gate: not declared in a header.

#### TRK-20 Unreachable truncation in the body log  [sev: LOW] [class: maintainability]
- Evidence: `T/TrackerHttpUtils.cpp:55-63`: `RedactHttpBodyForLog` already cuts at 240 characters (`include/AiErrorRedact.h:24`), so `body.size() > kMaxTrackerHttpBodyLogBytes` (65,536) can never hold and the opt-in "log bodies" switch shows 240 bytes. · Fix: a redactor that takes a limit; cut first, then redact.
- Already covered by: nothing · Effort: S · Risk: low (keep redaction) · Test: a 1 MiB body logs 64 KiB with the marker and no token. · Preventing gate: none.

#### TRK-21 Small items  [sev: LOW] [class: maintainability]
- `T/TrackerFieldValueParser_CommentsAdf.cpp:28` `static bool warned` is read and written without synchronisation from the parse path, which sync workers and the UI can enter: use `std::atomic<bool>` / `exchange`. (Only reached by hostile nesting; which threads overlap is UNVERIFIED.)
- `T/TrackerHttpUtils.cpp:70-74` compares the scheme case-sensitively: `HTTP://host` becomes `https://HTTP://host`. `TrackerHttpPure::UpgradeCleartextBase` is a second normaliser. Keep one.
- `T/TrackerHttpUtils.cpp:28` `kTrackerUserAgent = "Smatchet/1.0 Jira-Client"` is sent to all four trackers and has a fixed version.
- `cfg.PlaneWorkspaceSlug` and project ids are joined into 15+ URLs unencoded (`T/PlaneFieldCatalog.cpp:150-336`, `T/PlaneClient.cpp:99`, ...), Jira encodes every segment. Best fix: one `PlaneProjectUrl(cfg, projectId, suffix)`.
- `PairsToCached` is defined twice (`T/PlaneIssueSearch.cpp:42`, `T/PlaneFieldCatalog.cpp:404`); the "copy `BuildPlaneHeaders` pairs into a `cpr::Header`" loop five times beside two helpers that do it.
- `T/LinearIssueSearch.cpp` main walk: no deadline, no byte cap, no repeated-cursor check; Jira, GitHub and Plane walks use `search_guards`, and Linear's own `ReadPages` has the cursor check.
- `TrackerError.h`, `TrackerHttpClient.h` and many `.cpp` comments are change history ("plan slice", "BACKLOG §B2 item 15", "byte-for-byte mirror of the original inline ..."). They describe code that is gone, and at least one is now false (TRK-11).
- Already covered by: nothing · Effort: S each · Risk: low.

### Systemic themes
- The HTTP layer has good parts but optional ones: cancel, retry rule, timeouts and classification are chosen by overload or by a default argument, so each client gets a different subset (TRK-05, 11, 12, 17). One required call context fixes the class.
- "Stopped at a cap" is not a value in the type system. Some walks warn, some fail, some report success (TRK-08).
- Shared utilities live in the backend that needed them first (`smatchet::github` time parsing) and the next backend copies instead (dates ×4, durations ×3, page walks ×6).
- The duplication gate is satisfied with `SMATCHET_DEVIATION(duplication)`: 64 of the zone's 71 markers. Several name "independent clients" as the reason for helpers that hold no client state at all (`AppendOutWarning`).
- Deliberate knowledge sits in comments next to one call site and is missing at its twin (NaN, invalid UTF-8, remaining-only estimate, 2xx-not-Ok). Put it in the helper.
- Strict JSON writing is the mirror image of the well-gated JSON reading; it has no gate (TRK-03).
- Leads checked and refuted: `atoi`/`stoll` sites are pre-validated or bounded; Linear key overflow (CPP_CODE_AUDIT #18) is fixed; no shared-static `localtime`/`gmtime`; grid render caches are bounded (`GridRenderCacheMax`); no `std::regex`; no raw `cpr::` verbs in backends. Connection reuse was measured and rejected in `docs/plans/active/bulk-edit-one-request.md` (S5: 20-35 ms per request), so it is not listed as a finding.

### Things that are good and must be preserved
- Transport safety: TLS checks never off, redirects not followed (downloads re-judge each hop and drop credentials), 64 MiB answer cap, timeouts on every verb, URL query and token redaction.
- POST is resent only when it provably never left the machine; `ReplayMayDuplicate` / `ProvablyNotApplied` prevent duplicate issues.
- Walk completeness proofs: a cut-short or unreadable page never deletes cached rows; Linear and Jira refusals are isolated per key.
- Clients bound to one site / workspace / account, refusing unsent when the settings moved.
- `json_safe::ParseBounded` on every untrusted body, and depth caps on the ADF walkers.
- `JiraBulkTaskMemory` and per-row bulk results: `Unknown` is a state, never resent.

## Zone DAT — Sync, persistence, config

_Zone report header: DAT audit (Sync, Persistence, Config, Json) - HEAD a6ca5ae, read-only, nothing built or run_

Paths: `P/` = Source/Core/src/Persistence, `S/` = Source/Core/src/Sync, `C/` = Source/Core/src/Config, `I/` = Source/Core/include.
"Ledger #N" = docs/self-improvement/historical-review-findings-2026-08-16.jsonl.

### Coverage
- deep-read: P/ LocalCacheManager.cpp, LocalCacheManagerInternal.h, _PendingQueues, _PendingActions, _Tickets, _Retention, _Lookup, _LeftViewHistory, _QueueDiscards, BackendAuditTrail, EditMetaCacheService, IssueTransitionsCacheService (1-384), SmatchetImageTextureCache; S/ OfflineQueueService, PendingActionQueueService, TicketSyncService, QueuedRowDiscards, JqlChangedSincePure; C/ _PathUtils, _Save, _Secrets, _Panes, ToolbarConfig, ConfigTempSweep, _Load (1-300, 1090-1586), _Views 400-560, ConfigManager.h 820-1212; I/Json/*, PublishedSnapshot.h
- skimmed: _QueueCarryOver 60-330, LocalCacheLocationMigration 255-420, LocalCacheQueueCopy (two ranges), AttachmentDiskCache 1-200, PaneOwnedTicketIdStore.h, HeldRowSend 1-120, TunableLimits.h
- grep-only: LocalCacheOlderFile, LocalCacheQueueLedger, _Salvage, _CacheIdentity, _SchemaShape, SmatchetIcoDecode, ProjectComponentsCacheService, LabelListCacheService, AttachmentCachePure, LookupPayloadsPure, TrackerAccountService, KeybindingsConfig, ConfigManager_LinearAccounts, most of ConfigManager.cpp, _Load 300-1090, ConfigManager.h 1-820, most small include/*Pure.h
- About 55-60% of lines read closely; the grep sweeps cover the whole zone.

### Findings

#### DAT-01 Queue claims and enqueues commit with synchronous=NORMAL [sev: HIGH] [class: correctness]
- Evidence: `P/LocalCacheManager.cpp:404` "PRAGMA synchronous=NORMAL"; claims `P/LocalCacheManager_PendingQueues.cpp:81` ClaimPendingCreate, `P/LocalCacheManager_PendingActions.cpp:150` TransitionPendingAction, `:169` TakeOverPendingActionClaim; enqueues `_PendingQueues.cpp:18`, `:384`, `_PendingActions.cpp:105`. The remedy exists and is used only by the file moves: `P/LocalCacheQueueCopy.cpp:509` "DurableCommits ... PRAGMA synchronous = FULL".
- Why it is wrong: in WAL mode NORMAL does not fsync on commit. After power loss or an OS crash the last commits are rolled back. A create already claimed and sent returns to "unclaimed" and is sent again (duplicate issue or comment). An edit the UI reported as queued is gone. A process crash alone is safe.
- Best fix: `RunDurableTxn_` = `RunTxn_` with `DurableCommits` inside the guard and before BEGIN; use it for every enqueue, claim, transition and dequeue of `pending_*`. Ticket cache writes stay NORMAL.
- Already covered by: nothing
- Effort: S · Risk: low (one fsync per queue write; see DAT-22 for the one on the UI thread) · Test: tests/Core/LocalCacheManager* (assert `PRAGMA synchronous` inside the body)
- Preventing gate: lint: SQL text that writes `pending_` outside `RunDurableTxn_`

#### DAT-02 An expired sign-in dead-letters the queued edits; each queue has its own failure policy [sev: HIGH] [class: correctness]
- Evidence: field edits `S/OfflineQueueService.cpp:1725-1772`: anything not `CanRepeatQueuedWrite()` goes to `ArchivePendingFieldEdit(row.Id, "replay_rejected", ...)`; `I/TrackerError.h:69` CanRepeatQueuedWrite omits Auth; the loop `:1228-1236` goes on to the next row; the tick gate `:1162` asks only `IsTrackerKnownDown()`, which does not cover a reachable tracker that refuses the credentials. Actions: `src/PendingActionPolicyPure.cpp:100-102` returns "" (final). Creates instead spend an attempt per refusal until the cap (`S/OfflineQueueService.cpp:2297-2311` RecordFailedCreate, "max_attempts").
- Why it is wrong: the token expires during a week offline; on reconnect every queued edit gets a 401 and moves to the failed list in one pass. Nothing is destroyed, but the user must restore each row by hand. Creates in the same situation burn their attempts instead.
- Best fix: one pure `QueuedWriteDisposition Classify(SyncQueue, const TrackerError&)` {Retry, HoldForSignIn, Ambiguous, Reject} used by all three queues. HoldForSignIn spends no attempt, stops the pass and waits for a config change (`ConfigManager::ChangeCount()`) or a successful probe. A 403 on one issue is a per-row Reject.
- Already covered by: nothing (tests/Core/PendingActionPolicyPure.test.cpp pins the present answer for actions)
- Effort: M · Risk: med · Test: OfflineQueueServiceRuntime.test.cpp: three queued edits + 401 = three rows still queued, one request
- Preventing gate: table-driven test over every TrackerErrorKind x queue

#### DAT-03 Streaming sync deep-copies the whole roster on the UI thread for every 20 rows [sev: HIGH] [class: perf]
- Evidence: `S/TicketSyncService.cpp:145` "SetActiveTicketsPublished(std::make_shared<const std::vector<CachedTicket>>(active))" under ActiveTicketsMutex; `:88` "kFetchedRowsPerFrame = 20"; same copy at `:809`, `:870`, `:1214`; `CachedTicket` owns two unordered_map<string,string> (I/CachedTicketTypes.h). `:598` also calls `PruneEditMetaCacheToActiveTickets()` in the drain, which walks every pane's tickets.
- Why it is wrong: N rows give N/20 frames of O(N) deep copies, so O(N^2) string and map allocations. At 5,000 rows x 40 fields that is about 200k map nodes in one frame, against a 6.94 ms budget. The drain's own time budget does not cover the publish. (Cost reasoned from the code, not measured.)
- Best fix: roster = `std::vector<std::shared_ptr<const CachedTicket>>`, so a publish copies pointers. Short term: publish at most every 100-250 ms and at the session end; prune once at the session end.
- Already covered by: nothing
- Effort: M (L for the shared rows) · Risk: med · Test: perf bucket, 5,000-row streaming drain, assert max frame time
- Preventing gate: perf budget for the drain in project.config.json

#### DAT-04 Environment overrides are written into the config file by the next save [sev: HIGH] [class: safety]
- Evidence: `C/ConfigManager_Load.cpp:1103-1141` puts SMATCHET_TRACKER_TOKEN / _BASE_URL into the persisted fields; `:1163-1223` the MCP and tracker-type ones; `:1551` "ApplyOverridesAndClamps(cli, cfg);" also runs with `forWriteLock`; the comment above it states the intent ("must NOT persist") and calls the leak "a pre-existing concern". `Source/Standalone/main.cpp:933` PersistWindowState does a `ConfigManager::Update` at every normal exit.
- Why it is wrong: one CI or debug run with SMATCHET_MCP_ALLOW_REMOTE=1 or SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK=0 leaves the weaker setting on permanently, and a token given by environment replaces the stored one (in cleartext on Linux/macOS).
- Best fix: `ConfigOverlay` struct (only the overridden fields). `Load()` = persisted + overlay; `LoadTrackerConfigForUpdate()` returns the persisted image only. Whole-image `Save(cfg)`: for each overlaid key whose value still equals the overlay, keep the file's value.
- Already covered by: ledger #3073 (MEDIUM, open); I rate it HIGH because the exit path triggers it without any user action
- Effort: M · Risk: med · Test: Config tests: setenv, Load, Update(window), unsetenv, Load = original
- Preventing gate: the same test looped over the list of override names

#### DAT-05 A secret that cannot be decrypted is erased by the next save [sev: HIGH] [class: correctness]
- Evidence: `C/ConfigManager_PathUtils.cpp:300` CryptUnprotectData fails, returns ""; `C/ConfigManager_Secrets.cpp:197` empty gives `ClearBoth`, `:221` erases both keys. The `Withheld` mechanism (`:238-250`) covers two site-bound tokens (Jira, Plane) and only for a site change.
- Why it is wrong: a temporary DPAPI failure (roaming profile, domain password reset, config copied to another machine) becomes a permanent loss of all stored tokens at exit (PersistWindowState). A failed load becomes a persisted erase.
- Best fix: `struct LoadedSecret { std::string Value; enum State {Absent, Ok, Undecryptable}; }`; on save, `Undecryptable` with an unchanged empty value leaves the ciphertext as it is. One table drives all secrets, which also removes the three hand-written arms. The per-key read must not throw on a wrong JSON type.
- Already covered by: ledger #2953 (open)
- Effort: M · Risk: low · Test: DecideSecretPersist unit + corrupt ciphertext, load, save, ciphertext unchanged
- Preventing gate: the table-driven test

#### DAT-06 ANSI environment path is treated as UTF-8 on Windows [sev: CRITICAL] [class: correctness]
- Evidence: `C/ConfigManager_PathUtils.cpp:628` "::GetEnvironmentVariableA("LOCALAPPDATA", buf, MAX_PATH)", `:632` APPDATA; the bytes go into paths that `Utf8ToWide` (src/FileIo.cpp:44) decodes. A wide reader already exists in the same file (`:661`). Narrow streams on UTF-8 paths: `:572`, `:607` (storage marker), `:1172` (imgui.ini).
- Why it is wrong: for a user whose profile name is not ASCII the shared data directory resolves to another or an invalid path, so settings and cache do not load or save there. Portable mode is not affected.
- Best fix: use the wide reader at :628/:632; replace the narrow streams by `smatchet::fileio` helpers.
- Already covered by: ledger #3029 (CRITICAL, still alive), #3079; also reported by the COR audit. Count it once.
- Effort: S · Risk: low · Test: path helper with a non-ASCII value (a pure function that takes the wide string)
- Preventing gate: lint ban on `GetEnvironmentVariableA`, `std::ifstream(std::string)` and `std::ofstream(std::string)` in strict zones

#### DAT-07 Two processes lose each other's settings (read and write under separate locks) [sev: MEDIUM] [class: concurrency]
- Evidence: `C/ConfigManager_PathUtils.cpp:998` LoadConfigWriteBase reads through ReadConfigFile, which takes and releases its own ScopedFileLock; the write takes a second one. The read-modify-write mutex is process-local.
- Why it is wrong: standalone + MCP child (or two windows): A reads, B writes, A writes. B's change is lost although the file itself is never torn.
- Best fix: `ConfigFileTransaction` RAII that holds the RMW mutex, the IO mutex and one ScopedFileLock over read, merge and atomic rename; Save and Update both use it.
- Already covered by: ledger #3076 (the views file only)
- Effort: M · Risk: med (lock order) · Test: two-process test like the existing file-lock tests
- Preventing gate: none

#### DAT-08 Every config save makes the next Load() read and parse files, often on the UI thread [sev: HIGH] [class: perf]
- Evidence: `C/ConfigManager_PathUtils.cpp:1131` invalidates instead of refilling; `C/ConfigManager_Load.cpp:1375` "now() + std::chrono::seconds(2)" is a wait inside the read; ScopedFileLock (src/FileIo.cpp:493-528) blocks without a timeout. Per-frame callers in the zone: `S/OfflineQueueService.cpp:50` IsReplayPaused (called at `:1162`, `:2547`), `S/PendingActionQueueService.cpp:314`, `S/TicketSyncService.cpp:704`. 175 `ConfigManager::Load()` sites, each a full TrackerConfig copy under a mutex even on a hit.
- Why it is wrong: normally a few ms (two file reads, JSON parse, secret decryption), but up to 2 s when a writer is stuck and unbounded while another process holds the file lock. The retention sweep already works around the same thing (#2603).
- Best fix: `std::shared_ptr<const TrackerConfig> ConfigManager::Snapshot()`, published from the image that was just written; `Load()` becomes a copying wrapper to be removed step by step; per-frame code uses Snapshot() only.
- Already covered by: ledger #2986 (part)
- Effort: M · Risk: med · Test: save then Snapshot does no file read (count reads through the fileio seam)
- Preventing gate: `WarnIfOnUiThread` in ReadConfigFile; lint ban on `ConfigManager::Load(` in Tick*/Draw* functions

#### DAT-09 RunTxn_ has no effective time budget and begins DEFERRED [sev: MEDIUM] [class: concurrency]
- Evidence: `P/LocalCacheManagerInternal.h:44` kWriteRetryBudgetMs = 500; `:180` "SQLite::Transaction transaction(db);" (DEFERRED); the busy timeout is 5000 ms (`P/LocalCacheManager.cpp:196`, `:385`) and is waited while ConnGuard is held. `_LeftViewHistory.cpp:177` already uses IMMEDIATE "reads, then writes".
- Why it is wrong: the first BUSY has used 5 s, so the 500 ms budget is spent before the first retry, and every other user of the one connection waits these 5 s. A DEFERRED read-then-write body gets SQLITE_BUSY_SNAPSHOT, which no busy handler can wait out.
- Best fix: BEGIN IMMEDIATE in RunTxn_; `busy_timeout` of about 50 ms for writes inside RunTxn_ with the total budget held by the retry loop (guard released between attempts, as today).
- Already covered by: nothing
- Effort: S · Risk: med (two-process behaviour) · Test: a second connection holds the write lock; assert the total wait and that a reader gets the guard meanwhile
- Preventing gate: lint: `SQLite::Transaction` without a behaviour argument

#### DAT-10 A failed WAL switch goes unnoticed [sev: LOW] [class: correctness]
- Evidence: `P/LocalCacheManager.cpp:403` `db.exec("PRAGMA journal_mode=WAL")`; the returned mode is not read; an exception only warns.
- Why it is wrong: SQLite reports the mode it kept as a result row, not as an error. On a network drive the cache then runs in DELETE mode with synchronous=NORMAL, where a power cut can corrupt the file, and readers block writers.
- Best fix: read the row; when it is not "wal", set synchronous=FULL and log a warning (in `:memory:` the answer "memory" is expected).
- Already covered by: nothing · Effort: S · Risk: low · Test: open on `:memory:` and on a file, assert the pair (mode, synchronous) · Preventing gate: none

#### DAT-11 A legacy sweep deletes queued creates instead of dead-lettering them [sev: MEDIUM] [class: correctness]
- Evidence: `P/LocalCacheManager.cpp:667` "DELETE FROM pending_creates WHERE attempts >= ?"; callers src/AppController_LocalCacheDb.cpp:382 and src/AppController_LocalCacheRebuild.cpp:457.
- Why it is wrong: runs once per file. On an upgrade from an old version, or on a rebuilt file whose flag was not salvaged, exhausted drafts vanish with one INFO line; the `pending_creates_dead` table exists for them.
- Best fix: INSERT INTO pending_creates_dead ... SELECT, then DELETE, in the same transaction.
- Already covered by: nothing · Effort: S · Risk: low · Test: seed a row with max attempts, open, assert it is in the dead table
- Preventing gate: lint: `DELETE FROM pending_` allowed only in the archive, dequeue and discard helpers

#### DAT-12 A later queued edit of a field can be overwritten by an earlier one [sev: MEDIUM] [class: correctness]
- Evidence: `S/OfflineQueueService.cpp:1228-1236`: the loop ignores ReplayOneFieldEdit's outcome; `:1734-1761` a transient failure leaves row A queued; `P/LocalCacheManager_PendingQueues.cpp:384` AddPendingFieldEdit is a plain INSERT (no coalescing).
- Why it is wrong: edits A then B of the same field. A gets a 502, B succeeds, and the next pass sends A. Without a stored base value A overwrites B; with one the user gets a false conflict against their own edit.
- Best fix: keep a `std::set<pair<issue, field>>` of rows left queued in this pass and skip later rows of the same pair; stop the pass at the first transport error, as the action queue does (also stops an outage from spending an attempt on every row).
- Already covered by: nothing · Effort: S · Risk: low · Test: OfflineQueueServiceRuntime.test.cpp with a fake that fails the first PUT only
- Preventing gate: none

#### DAT-13 `Cancelled` counts as a refusal of a queued write [sev: MEDIUM] [class: correctness]
- Evidence: `I/TrackerError.h:69` CanRepeatQueuedWrite has no Cancelled; so `S/OfflineQueueService.cpp:1762` archives, and `src/PendingActionPolicyPure.cpp:93` special-cases AttachmentAdd only. The field-edit loop `:1228` has no `IsShuttingDown()` check; the creates loop has one (`:2607`).
- Why it is wrong: `ProvablyNotApplied()` in the same header says a cancelled write was never sent, yet it is filed as "replay_rejected". Which UpdateIssueFields implementation returns Cancelled today is UNVERIFIED: the Jira PUT and Linear update paths I read do not. Treat as a latent trap.
- Best fix: part of `Classify` in DAT-02 (Cancelled = Retry without spending an attempt) + the shutdown check in the loop.
- Already covered by: docs/self-improvement/categories/debt/2026-12-23-field-edit-replay-spends-attempts-at-quit.md (the attempt cost only)
- Effort: S · Risk: low · Test: the DAT-02 table · Preventing gate: same

#### DAT-14 A failed thread start stops every later sync [sev: MEDIUM] [class: concurrency]
- Evidence: `S/TicketSyncService.cpp:1270-1271` sets Active and ActiveSessionRunning, then `:1294` "WorkerThread = std::thread(" without a try. Same shape in src/ConfigSaveWorker.cpp Start() and the AuditWriter constructor (P/BackendAuditTrail.cpp).
- Why it is wrong: std::system_error (thread limit, low memory) goes up into the UI frame, and the state stays "running" with no worker, so later syncs are deferred until restart.
- Best fix: `bool TryStartThread(std::thread&, Fn&&, std::string& err)` in Core; set the state after success or roll it back and report FetchError. The queue ticks and the cache gate already handle a failed launch; copy them.
- Already covered by: nothing · Effort: S · Risk: low · Test: an injected launcher that throws, then a second StartStreamingSync runs
- Preventing gate: lint: bare `std::thread(` outside the helper

#### DAT-15 Audit events are lost when a cut or raw string is not valid UTF-8 [sev: MEDIUM] [class: correctness]
- Evidence: `P/BackendAuditTrail.cpp:123` "s.substr(0, kMaxAuditString)" can cut inside a multi-byte character; `:393` "Writer().Post(j.dump())" is strict and throws type_error 316; `:394-396` catch (...) logs at Debug.
- Why it is wrong: any audited string over 1000 bytes with Greek, French or emoji text has a real chance of dropping the whole event. Same strict dump on user text at `S/OfflineQueueService.cpp:1423`, `:1492`, `:1559` (a conflict marker is then not saved).
- Best fix: `Utf8SafePrefix(s, maxBytes)` in StringUtil + one `json_safe::DumpLossy(j)` (error_handler_t::replace, as PendingActionPolicyPure's DumpPayload does) for all persisted JSON.
- Already covered by: ledger #3074/#3075 (same class in views/panes) · Effort: S · Risk: low · Test: 999 ASCII bytes + one 3-byte character, the event is readable back
- Preventing gate: lint `bare-json-dump-untrusted`, twin of bare-json-parse-untrusted

#### DAT-16 The audit log grows without limit and its reader drifts [sev: MEDIUM] [class: perf]
- Evidence: no rotation in P/BackendAuditTrail.cpp; `:404-436` ReadRecentEvents parses the whole file into `cache.Events` before `:437` TrimCache, under the same AuditMutex the writer needs (`:182`); `:436` "cache.Offset = file.eof() ? end : file.tellg()" uses `end` measured before the read; `:301` drops the oldest queued event with no counter.
- Why it is wrong: after a long time the first open of the audit window parses the complete history. Another process appending during the read makes the next read repeat lines; a half-written line is skipped for good.
- Best fix: rotate at 8 MiB (keep 2 files); first read from the last 1 MiB; advance the offset only past complete lines; count dropped events and write one "N dropped" record.
- Already covered by: nothing · Effort: M · Risk: low · Test: BackendAuditTrail tests: partial last line, then completed, appears exactly once
- Preventing gate: none

#### DAT-17 Audit writer relies on static destruction order [sev: LOW] [class: concurrency]
- Evidence: P/BackendAuditTrail.cpp: function-static Writer() starts its thread in the constructor; that thread uses AuditMutex() and ConfigManager statics, which can be constructed later and so are destroyed first, while ~AuditWriter still drains.
- Best fix: explicit `BackendAuditTrail::Shutdown()` called by the app's shutdown, as ConfigSaveWorker does; touch the statics in the constructor as a stopgap.
- Already covered by: nothing · Effort: S · Risk: low · Test: TSan/ASan run of a process that audits and exits · Preventing gate: lint: a static object with a std::thread member

#### DAT-18 Queue code loads whole tables to answer single-row questions [sev: MEDIUM] [class: perf]
- Evidence: `S/OfflineQueueService.cpp:1706` (once per row, payloads included), `:812`, `:831`, `:974`; `:326` GetPendingCreateCount; `:1320` one FetchIssuesForKeys per row for the conflict check; same pattern in PendingActionQueueService (WaitsForAttachments, RenewClaim).
- Why it is wrong: replaying n edits reads n^2 rows and makes 2n requests where a batch read would take n + n/100.
- Best fix: ISyncCache: `TryGetPendingFieldEdit(id, out)`, `HasPendingFieldEdit(backend, issue, field)`, `CountPending(queue)`, with an index on pending_field_edits(backend_key, issue_key, field_id) (additive); fetch all bases of a pass in one batch and re-read only when a row is sent late.
- Already covered by: nothing · Effort: M · Risk: low · Test: the runtime tests' fake cache counts loads · Preventing gate: none

#### DAT-19 A ticket save rewrites every field row, with the long key stored twice [sev: MEDIUM] [class: perf]
- Evidence: `P/LocalCacheManager_Tickets.cpp:70-94` DELETE all, then INSERT each field, for both value tables; `P/LocalCacheManager.cpp:104-115` TEXT primary key (backend_key, ticket_id, field_key) without WITHOUT ROWID, so each row holds the key and the automatic index holds it again.
- Why it is wrong: one changed field costs about 2 x F deletes and inserts, all written to the WAL; the backend key repeats on every field row. A full sync holds the one connection for the whole batch.
- Best fix: now: read the stored rows, write only differences (UPSERT with `WHERE excluded.field_value IS NOT field_value`), delete only the missing keys. Later, with a versioned step as the additive rule demands: v3 tables with integer ticket ids, WITHOUT ROWID.
- Already covered by: nothing · Effort: M (L for v3) · Risk: med · Test: `total_changes()` is 0 when an identical ticket is saved again · Preventing gate: perf budget

#### DAT-20 Some writes bypass RunTxn_, so corruption is never reported [sev: LOW] [class: consistency]
- Evidence: `P/LocalCacheManager.cpp:649` SetCacheMetaFlag, `_LeftViewHistory.cpp:160` DeleteLeftViewRow, `:174` ClearLeftViewRows (also runs the caller's `isCleared` callback while ConnGuard is held, so a callback that touches the cache throws logic_error), UpsertLookup/DeleteLookup in _Lookup.cpp.
- Why it is wrong: P/AGENTS.md: a write path that skips RunTxn_ "never raises the latch", and it has no BUSY retry.
- Best fix: route them through RunTxn_; ClearLeftViewRows collects rows, releases the guard, decides, then deletes by id.
- Already covered by: ledger #2993 (part) · Effort: S · Risk: low · Test: corrupt-file fixture per method · Preventing gate: lint: `INSERT|UPDATE|DELETE` text outside a RunTxn_ body

#### DAT-21 `GetPlatformSharedOverrideRef()` is read and written without a lock [sev: MEDIUM] [class: concurrency]
- Evidence: `C/ConfigManager_PathUtils.cpp:513` writes the std::string; `:622` and `:685` read it by reference; the neighbour setter `:507-508` locks GetBaseDirMutexRef for the same kind of value.
- Why it is wrong: a data race on a std::string if a host sets the directory while a worker resolves a path. Today it is set at boot, so latent.
- Best fix: the same mutex, and return by value. · Already covered by: nothing · Effort: S · Risk: low · Test: TSan · Preventing gate: `GUARDED_BY` with clang -Wthread-safety (would cover the whole zone)

#### DAT-22 SQLite INSERT on the UI thread for an offline create [sev: MEDIUM] [class: perf]
- Evidence: src/Ui/SmatchetNewIssueDraftUi.cpp:597 calls QueueCreateOffline, which does `S/OfflineQueueService.cpp:573` "cache->EnqueuePendingCreate(...)" in place; also up to two ConfigManager::Load(). P/AGENTS.md names it a "measured exception, not moved yet". The comment at :547 says the method "runs on an off-UI thread", which is false for this caller.
- Why it is wrong: normally under 1 ms, but the guard can be held by a sync batch, or by a BUSY wait of 5 s (DAT-09); with DAT-01 it also gets an fsync.
- Best fix: enqueue on the queue worker, keep the draft open in a "Saving" state until the id returns through PostToMainThread.
- Already covered by: ledger #2984, P/AGENTS.md · Effort: M · Risk: med · Test: enqueue while another thread holds the guard; the frame returns · Preventing gate: UiThreadAffinity check in ConnGuard with no exceptions left

#### DAT-23 ConfigManager is one process-global static class [sev: MEDIUM] [class: maintainability]
- Evidence: I/Config/ConfigManager.h (1212 lines, all static); about 20 mutable Meyers singletons in C/ (GetIoMutexRef, GetCacheMutexRef, GetCachedConfigRef, GetPlatformSharedOverrideRef...); `C/ConfigManager_Load.cpp:1555` "smatchet::limits::Set(cfg.Limits)" as a side effect of reading; each field written by hand in load, save and secret code; about 45 lines of version history around kCurrentLayoutSchemaVersion.
- Why it is wrong: tests cannot run two profiles or run in parallel; lock order is a comment; a field forgotten in one of the hand-written lists resets silently.
- Best fix: in steps: (1) field descriptor table, one line per key (type, default, member pointer, clamp, secret, env name), used by load, save and overlay; TunableLimits.h already shows the pattern; (2) `class ConfigStore { explicit ConfigStore(ConfigPaths, IFileIo&); }`; ConfigManager becomes a facade over one instance; (3) inject the store into services; (4) delete the facade.
- Already covered by: tu-line-ceiling (WARN) · Effort: L · Risk: med · Test: a round trip over every descriptor · Preventing gate: `static_assert`/test that every TrackerConfig member has a descriptor

#### DAT-24 Test hooks compiled into product code [sev: LOW] [class: maintainability]
- Evidence: `C/ConfigManager_Save.cpp:799`, `:801` (global std::function hooks, unsynchronised), `:753`; `I/Persistence/LocalCacheManager.h:103-107` three; `I/Persistence/LocalCacheLocationMigration.h:91-96` three; `I/Sync/TicketSyncService.h:545`; `I/Sync/OfflineQueueService.h:248`; `P4RunOverride` in AnnotateAnalysisConfig (ConfigManager.h).
- Best fix: the options-struct hooks are acceptable: group them in one `TestHooks` pointer, null in product. Replace the global ones by a seam on ConfigStore (DAT-23). · Already covered by: nothing · Effort: S · Risk: low · Test: n/a · Preventing gate: lint: no new `*ForTest` symbol in src/

#### DAT-25 Secrets and temporary files: small hardening gaps [sev: LOW] [class: safety]
- Evidence: `C/ConfigManager_PathUtils.cpp:303-304` copies the DPAPI plaintext, then LocalFree without SecureZeroMemory (and leaks the block if the string constructor throws); `:282-283` the same leak for the ciphertext; POSIX desktop stores secrets in cleartext with mode 0600 (documented in place at :306 ff.).
- Best fix: `struct LocalFreeGuard` that zeroes and frees; longer term libsecret / macOS Keychain behind the provider interface Android already uses. · Already covered by: SECURITY notes in the file · Effort: S (L for the keyrings) · Risk: low · Test: none · Preventing gate: none

#### DAT-26 Environment parsing: three boolean parsers and a tolerant port [sev: LOW] [class: consistency]
- Evidence: `C/ConfigManager_Load.cpp:1147` ApplyEnvBoolOverride (warns), `:1178` anything unknown means false, no warning, `:1190` own fail-closed copy; `:1174` "std::stoi(envMcpPort)" accepts "80abc" and swallows the rest silently.
- Best fix: one `ParseEnvBool(name, out) -> {Unset, Set, Invalid}` and `ParseEnvInt(name, min, max, out)`, always warning on Invalid; the fail-closed policy stays at the call site.
- All getenv sites of the zone: _Load.cpp:1112 SMATCHET_TRACKER_TOKEN, :1128 SMATCHET_TRACKER_BASE_URL (also _Secrets.cpp:296), :1164 SMATCHET_DB_PATH, :1167 SMATCHET_BACKEND_TYPE, :1169 SMATCHET_TRACKER_TYPE, :1172 SMATCHET_MCP_PORT, :1178 SMATCHET_MCP_ALLOW_REMOTE, :1190 SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK (CI use by its comment), :1213 SMATCHET_UPDATE_CHECK (screenshot runs), :1219 SMATCHET_LOG_LEVEL; _PathUtils.cpp:628-666 LOCALAPPDATA, APPDATA, HOME, XDG_CONFIG_HOME. No SMATCHET_TEST_* name in the zone.
- Already covered by: nothing · Effort: S · Risk: low · Test: table test · Preventing gate: lint: getenv only in one file

#### DAT-27 Failures of queue bookkeeping are reported as success or as something else [sev: LOW] [class: correctness]
- Evidence: `S/OfflineQueueService.cpp:1423`, `:1492`, `:1559` ignore RunFieldEditCacheMutation's result, and the audit record still says the conflict was marked; `:1044` "catch (...) // catch-all-ok: load/find failure" also covers the write at `:1041`, so a failed resolve is logged as a row that could not be loaded; `:1750` `(void)RunFieldEditCacheMutation(...)`: the attempt is not counted.
- Best fix: return the outcome and audit it; narrow the try to the load. · Already covered by: catch-all-swallow gate (satisfied by the comment) · Effort: S · Risk: low · Test: a fake cache whose Mark throws · Preventing gate: SMATCHET_NODISCARD macro (attribute for each compiler) on bool-returning cache mutations

#### DAT-28 Direct use of SQLite's VFS lock calls [sev: LOW] [class: maintainability]
- Evidence: P/LocalCacheManager_QueueCarryOver.cpp TryFirstLock (about 248-287) and P/LocalCacheQueueCopy.cpp SoleUse (about 1120-1165) call `sqlite3_file` xLock/xUnlock with sleep polling (10 and 20 ms, bounded).
- Why it is wrong: relies on pager lock behaviour that SQLite does not promise across versions.
- Best fix: keep it, but isolate it in one `SqliteFileLock` class, `static_assert` the tested SQLITE_VERSION_NUMBER range, and one two-process test. · Already covered by: P/AGENTS.md describes the intent · Effort: S · Risk: low · Test: LocalCacheQueueSurvival · Preventing gate: the static_assert

#### DAT-29 Files over the project's own ceiling, with history in comments [sev: LOW] [class: maintainability]
- Evidence: OfflineQueueService.cpp 2637 lines, TicketSyncService.cpp 2180, ConfigManager_Load.cpp 1586, LocalCacheLocationMigration.cpp 1271, ConfigManager_PathUtils.cpp 1217, ConfigManager.h 1212, ConfigManager_Save.cpp 1201 (ceiling 1200, WARN).
- Best fix: split OfflineQueueService into CreateReplay, FieldEditReplay and FieldEditConflicts over a shared `QueueReplayPass` (latched client, generation, tally, stop rules); this also gives DAT-02, 12 and 13 one home. Move issue-number history to the commit log. · Already covered by: tu-line-ceiling WARN · Effort: L · Risk: med · Test: the existing runtime tests · Preventing gate: ratchet: a listed file may not grow

#### DAT-30 LuaToJson fills sparse integer keys with nulls [sev: LOW] [class: correctness]
- Evidence: `I/Json/LuaJsonConvert.h:101-117`: a table with a single high integer key becomes an array padded with nulls up to the budget (200k); `:120-126` a mixed table silently drops its integer keys; integers go through double in JsonToLua, so values above 2^53 change.
- Best fix: array only when keys are exactly 1..n, else an object; push lua_Integer when the JSON number is an integer. · Already covered by: nothing · Effort: S · Risk: low (scripts may see an object) · Test: LuaJsonConvert tests · Preventing gate: none

### Systemic themes
- A failed or overridden read becomes the persisted truth (DAT-04, 05): the loaded image does not know where each value came from.
- Error-to-disposition policy is written three times, once per queue (DAT-02, 12, 13).
- The strong primitives exist but are optional: DurableCommits, RunTxn_, the wide environment reader, DumpPayload. Make them the only route.
- Whole-container copies and whole-table loads for small questions (DAT-03, 08, 18, 19).
- Process-local mutexes guard files that several processes share (DAT-07, 16).
- Lock and thread contracts live in comments; Clang's thread-safety annotations would check them.
- Strict `json::dump()` on user text throws where a lossy dump would do (DAT-15).
- Thread start is treated as infallible in three places (DAT-14).

### Things that are good and must be preserved
- ConnGuard as a compile-time witness, one connection, retry bodies free of side effects.
- Claim before send, ambiguous state, dead letters as data, Undo holds, latched client + generation for a replay.
- Additive schema, quarantine, salvage and exactly-once queue carry-over, with one test per stop point.
- AtomicWriteTextFile, and the refusal to overwrite an unreadable or damaged config.
- ParseBounded everywhere: no bare json::parse in the zone (lead refuted). No std::async, recursive_mutex or detach; the two const_casts are API-forced; JqlChangedSincePure handles quotes (old audit entry is fixed).
- PublishedSnapshot: the UI reads immutable queue snapshots; image decoding is bounded in size, block and format.

## Zone CMD — Commands, Lua boundary, plugins, diagnostics

_Zone report header: CMD audit - Commands, Lua boundary, Plugins (Mcp/Whisper/LuaConsole), Diagnostics, Privacy, Imaging_

Read-only review at a6ca5ae. Nothing was built or run: every item is from reading the code. "UNVERIFIED" marks the parts that need a run or a file I could not open.
### Coverage
- deep-read: `Plugins/Mcp/*`; `Commands/Command.{h,cpp}`, `CommandRegistry.cpp`, `PathConfinement.h`, `ParamBoundsPure.h`, `MainThreadDispatch.h`, `SerialWorkLane.h`; `Builtin/BuiltinCommands_{Perf,Sync,Attach,BugReport,UiTest,Scenario,Debug,Helpers,Config,App,Ai,Automation}.cpp`; `Scenarios/ScenarioRunner.cpp`; `Lua/*.h` limiter, hook, sandbox and loader; `Json/LuaJsonConvert.h`; `AppController_LuaBindings{,Core,_Draw,_Tickets,_Ai}.cpp`, `_LuaScriptFiles.cpp`, `AppController_FieldIconPath.cpp`; Whisper `WindowsAudioCapture, ModelDownloader, ModelCatalog, WavWriter, SilenceTrim, WhisperPlugin, WhisperLocal, WhisperApiClient`; `Diagnostics/{BugReportService,BugReportBody,CrashSink,SelfDump}.cpp`; `Privacy/TextRedaction.cpp`; `Imaging/ScreenshotCensor.cpp`
- partial: `BuiltinCommands_TicketMutations.cpp` (560-1060), `AppController_LuaBindings_Ui.cpp` (to 410), `GlobalHotkey_Win32.cpp` (60-420), `WhisperPreferencesPage.cpp` (60-130, 400-790), `LuaConsolePlugin.cpp` (60-420, 436-456, 590-760), `CommandPaletteUi.cpp` (60-560), `AppViewCommands.cpp`, `BuiltinCommands_Offline.cpp` (20-140), `SmatchetScenarioRegistry.cpp`, `UiTestScenario.cpp`
- grep-only: `Vcs/*`, `Diagnostics/{HostMachineInfo,EngineContextFormat,AboutInfo}.cpp`, `Builtin/BuiltinCommands_{Drafts,Meta,Tickets,Users,Fields}.cpp`
- not read: `ViewCommands.cpp`, `PaneCommands.cpp`, `ViewToggleCommands.cpp`, the bodies of about 34 scenarios

### Findings

#### CMD-01 A Lua cell callback that invalidates the field cache frees the list being replayed  [sev: CRITICAL] [class: safety]
- Evidence: `AppController_LuaBindings_Draw.cpp:618,626` - `LuaFieldCacheEntry& entry = cit->second; ... ReplayCmdList(entry.cmds, ...)`; the click callback runs inside it at `:411`, then `ReplayFireDeactivationCallbacks(ctx, c)` reads `c`. `AppController_LuaBindings_Ui.cpp:384-398` - on the UI thread `apply()` runs `luaFieldCache_.clear()` / `erase(it)` at once.
- Why it is wrong: a documented call (`docs/guides/lua.md:72-74`) from a cell button destroys the vector and the running callback: use-after-free on the next read. Script windows already queue such operations; the cell cache does not.
- Best fix: depth counter around `ReplayCmdList`; while it is non-zero, queue invalidations and apply them after the outermost replay. Keep it as an RAII guard so an exception still drains the queue.
- Already covered by: open Issue #3034 (`docs/self-improvement/historical-review-findings.md:1268`), still alive in this tree.
- Effort: S · Risk: low · Test: `tests/Lua/` replay a button whose callback clears its own key, under ASan.
- Preventing gate: rule that any container iterated while Lua runs is only mutated through a deferred-op queue.

#### CMD-02 `create_issue` waits for the tracker on the UI thread  [sev: HIGH] [class: concurrency]
- Evidence: `AppController_LuaBindings_Tickets.cpp:395-398` - `CreateIssueAsync(draft); ... r = fut.get();` with no `IsOnUiThread()` branch. Field edits in the same file do branch (`:212-214`, `StartLuaFieldEdit`).
- Why it is wrong: called from the console, a hook script, a toolbar snippet or a window callback, it freezes the window for the whole HTTP timeout. The pillar rates that CRITICAL; I mark it HIGH because it needs a script. I read the launch path and saw no UI post-back before the promise settles, but did not read past `AppController_IssueCreateOffline.cpp:260`, so a deadlock is UNVERIFIED.
- Best fix: on the UI thread, launch and return `{ok=true, started=true}` with a toast for the outcome, as field edits do; block only off the UI thread.
- Already covered by: nothing for this binding (#2826 covers ticket commands).
- Effort: M · Risk: med (scripts read `issue_key` from the result) · Test: `tests/Lua/` binding with a never-ready future on the UI thread.
- Preventing gate: ban `future::get/wait` in `AppController_Lua*` unless a not-on-UI-thread check dominates it.

#### CMD-03 The keyboard hook does blocking work  [sev: HIGH] [class: concurrency]
- Evidence: `GlobalHotkey_Win32.cpp:182,210` call `onPress/onRelease` inside `LowLevelKeyboardProc`; `WhisperPlugin.cpp:1129-1231` then takes `clipMutex`, calls `ConfigManager::Load()` and `capture.Stop()`, which joins the capture thread (`WindowsAudioCapture.cpp:537-544`, waits of up to 200 ms at `:616-626`).
- Why it is wrong: every keystroke in every application waits for the hook. When it exceeds the Windows hook timeout, the event is passed on without us and the hook can be removed silently, so the key release is lost and recording continues.
- Best fix: the hook decides only swallow / pass and posts press or release to a worker queue; that worker does the config read, start, stop and join.
- Already covered by: nothing; `:1057` moves only transcription off the thread.
- Effort: M · Risk: med (ordering of press and release) · Test: `tests/Plugins/Whisper/` with a slow handler, assert the proc returns at once.
- Preventing gate: assert handler time under a few ms in debug builds.

#### CMD-04 The Lua time limit does not cover one long C function  [sev: HIGH] [class: safety]
- Evidence: `Lua/LuaHookGuard.h` installs a VM instruction-count hook only; it guards the console, providers and windows (`AppController_LuaBindings.cpp:679-680`, `_Draw.cpp:522,1188`).
- Why it is wrong: `string.find(("a"):rep(1e5), ("a*"):rep(20).."b")` is one VM instruction that backtracks inside `lstrlib`, so the hook never fires. On the UI thread the app hangs with no way to stop it; on a worker, shutdown waits.
- Best fix: add a step counter to `lstrlib`'s matcher that raises a Lua error, or replace `find/match/gmatch/gsub` in the sandbox with wrappers that bound subject x pattern-quantifier cost.
- Already covered by: nothing; `tests/Lua/LuaTimeout.test.cpp` covers loops.
- Effort: M · Risk: med (legitimate heavy patterns) · Test: extend `LuaTimeout.test.cpp` with the pattern above.
- Preventing gate: sandbox test that lists every exposed C function with its worst-case cost.

#### CMD-05 Narrow paths mix ANSI and UTF-8  [sev: HIGH] [class: correctness]
- Evidence: the user-data directory comes from `GetEnvironmentVariableA("LOCALAPPDATA")` (`ConfigManager_PathUtils.cpp:626-634`; `:676-677` admits ANSI). It is fed to `ghc::filesystem::path(std::string)`, which expects UTF-8 (`PathConfinement.h`), and to narrow opens: `BuiltinCommands_Perf.cpp:139,167`, `BuiltinCommands_Debug.cpp:277,611`, `ScenarioRunner.cpp:127,209`, `ModelDownloader.cpp:91,150,161,228`, `WhisperLocal.cpp:92,100`, `McpPlugin.cpp:109-114`, `CommandRegistry.cpp:478`, `BugReportService.cpp:87`, `CrashSink.cpp:94-211`, `LuaConsolePlugin.cpp:82,662`, `LuaConsolePlugin_detail.h:146`.
- Why it is wrong: for a Windows user name outside ASCII, some opens use one encoding and some the other. Confinement can refuse valid paths, and dumps, models or scripts can fail to open. No `activeCodePage` manifest was found. Behaviour on a real machine is UNVERIFIED.
- Best fix: read the variable with the W call, hold one UTF-8 string, and open files only through `FileIo.h` helpers (`Utf8ToWide`, `PathToUtf8`). An `activeCodePage=UTF-8` manifest is a cheap second layer for Standalone only (the Unreal host owns its own).
- Already covered by: nothing.
- Effort: L · Risk: med (existing installs with an ANSI path) · Test: path round-trip with a non-ASCII directory on the Windows CI row.
- Preventing gate: ban narrow `fopen`, `CreateFileA`, `GetEnvironmentVariableA` and `fstream(std::string)` outside `FileIo`.

#### CMD-06 Withheld: security-sensitive, tracked privately as S-1  [sev: MEDIUM] [class: safety]
- Reported through the private route in `SECURITY.md`. The fix ships under wave S of the plan; details are published with the fix.

#### CMD-07 Withheld: security-sensitive, tracked privately as S-2  [sev: MEDIUM] [class: safety]
- Reported through the private route in `SECURITY.md`. The fix ships under wave S of the plan; details are published with the fix.

#### CMD-08 Scenario and test code ships and can be started remotely  [sev: MEDIUM] [class: maintainability]
- Evidence: `SmatchetScenarioRegistry.cpp:81-178` registers about 36 factories in every build (only AI and Whisper are `#if`ed). `BuiltinCommands_Scenario.cpp:66` is `Destructive`, not `LocalUserOnly`; `ScenarioRunner.cpp:78-85` refuses remote callers only for scenarios that opt in.
- Why it is wrong: an MCP client passing `__confirm:true`, or a script, can switch themes, seed mock data, pin settings and resize the UI in a user's session. Test seams also sit in product classes (`SetMockTranscription`, `SetFakeDeviceForTests`, `WhisperApiClient::SetMockResponse`, `McpPlugin::SetBindRetryForTest`).
- Best fix: make `LocalUserOnly()` default to true and opt out per scenario now (S). Then add `SMATCHET_WITH_SCENARIOS`, off in packages, and move the seams behind an injected interface.
- Already covered by: nothing for the default.
- Effort: S, then L · Risk: med (release smoke tests use scenarios) · Test: registry test listing remote-startable scenarios.
- Preventing gate: snapshot of that list; a new entry needs review.

#### CMD-09 `debug.grid.edit-burst` can block the UI for a long time  [sev: MEDIUM] [class: perf]
- Evidence: `BuiltinCommands_Perf.cpp:344` allows a count of up to 100000, run in one UI-thread lambda (`:282-290`); `:359` `Destructive = false`, and it is not `LocalUserOnly`.
- Why it is wrong: any authorised MCP client or script can freeze the window with one unconfirmed call.
- Best fix: slice over frames with a time budget, and set `LocalUserOnly`.
- Already covered by: #3095 is a different defect of this command (it writes to a real ticket).
- Effort: S · Risk: low · Test: `tests/Commands/` flag check.
- Preventing gate: `DeveloperOnly` commands default to `LocalUserOnly` unless marked otherwise.

#### CMD-10 `RunOnUiThread` has no timeout and ignores `TimeoutMs`  [sev: MEDIUM] [class: concurrency]
- Evidence: `MainThreadDispatch.h:23-28` - "Posting blocks indefinitely"; `Command.h:199` `TimeoutMs` is read only by `BuiltinCommands_Sync.cpp:219`. MCP has 8 workers (`McpPlugin.cpp:1442-1444`).
- Why it is wrong: while the UI thread is held (modal loop, CMD-02, CMD-09), eight calls use up the pool and even read-only requests hang.
- Best fix: `wait_for` with `ctx.TimeoutMs` and a default, returning a `timeout` error. The posted task needs shared ownership and a claim flag so that a timed-out task does not run later against a caller that has given up (`LaunchClaim` already does this).
- Checked and refuted: no shutdown deadlock; `BeginClosing()` runs before `pluginHost->OnStop()`.
- Already covered by: nothing. Effort: M · Risk: med · Test: `tests/Commands/` with a dispatcher that never drains.
- Preventing gate: none needed once the helper is the only hop.

#### CMD-11 Undeclared arguments are ignored without an error  [sev: MEDIUM] [class: correctness]
- Evidence: `CommandRegistry.cpp:272-331` walks only the declared `Params`. `left_view.list` reads `limit` (`BuiltinCommands_Sync.cpp:50-53`) but declares none (`:84-87`). `scenario.run` declares three (`BuiltinCommands_Scenario.cpp:70-74`) while scenarios read many more, hence the workaround `NumberBeyondIntError` (`ScenarioRunner.cpp:32-58`).
- Why it is wrong: a misspelt argument succeeds with default behaviour. CLI values arrive as strings, so `left_view.list --limit=5` returns every row although `docs/guides/cli.md:218` documents `limit`; MCP clients never see it in the schema.
- Best fix: declare `limit`; reject unknown keys (except `__confirm`, `__dry_run`, `__timeout_ms`) with a "did you mean" hint; let each scenario publish its own `ParamSpec` list.
- Already covered by: nothing. Effort: M · Risk: med (callers that pass stray keys: warn for one release) · Test: the `command-contract-sweep` scenario plus a registry unit test.
- Preventing gate: lint that every `args.value("x"` / `args["x"]` in a handler has a matching `ParamSpec`.

#### CMD-12 The MCP schema hides what the registry knows  [sev: MEDIUM] [class: consistency]
- Evidence: `Command.cpp:152-176` publishes no min/max; `McpJsonRpcPure.cpp:380-390` publishes only name, description and schema, with no destructive or read-only annotation. The refusal hint tells MCP callers to use `--yes` (`CommandRegistry.cpp:394-399`).
- Why it is wrong: a model learns bounds and the `__confirm` rule only by failing. A `Json` parameter that is not an array is always typed `object`.
- Best fix: emit `minimum`/`maximum`, `annotations.destructiveHint`/`readOnlyHint`, and a hint worded per source.
- Already covered by: nothing. Effort: S · Risk: low · Test: `tests/Plugins/Mcp/` schema snapshot. Preventing gate: that snapshot.

#### CMD-13 Results are written unchecked, in place  [sev: MEDIUM] [class: correctness]
- Evidence: `ScenarioRunner.cpp:209-214` - `fwrite`/`fclose` results ignored, then "wrote result"; `result.dump(2)` is called after `fopen` and throws on invalid UTF-8, leaking the `FILE*` and leaving `active_` set. The waiting process "treats any non-empty file" as ready (`:122-124`). Same pattern: `BuiltinCommands_Perf.cpp:174-179`, `CrashSink.cpp:147-151,168-173`, `McpPlugin.cpp:122-131`. `LuaConsolePlugin_detail.h:145-157` checks the write but truncates the user's script first.
- Why it is wrong: a reader can take a partial file, a full disk reports success, and a failed Save destroys the script it was replacing.
- Best fix: serialise first, then `WriteFileAtomically` (`FileIo.h`) everywhere.
- Already covered by: nothing. Effort: S · Risk: low · Test: result with an invalid byte; write to a full or read-only target.
- Preventing gate: ban raw `fwrite`/`ofstream` outside `FileIo` (shared with CMD-05).

#### CMD-14 The console does file work on the UI thread  [sev: MEDIUM] [class: perf]
- Evidence: `LuaConsolePlugin.cpp:1115` calls `RefreshScriptList` while the tab is drawn, which lists the directory every 0.35 s (`:182-203`, `LuaScriptLibraryService::ListLuaScriptFiles`); Save writes synchronously (`:450`) and forces another scan (`:455`).
- Why it is wrong: the file's own comment (`:70-73`) says latency "is unbounded on a network share or an antivirus-filtered path" and moved the load off-thread for that reason; the scan and save stayed.
- Best fix: scan on a worker (or a directory watch) and swap the list in; save on the same worker with the existing in-flight guard.
- Already covered by: nothing (Issue #1925 moved the read only). Effort: M · Risk: low · Test: slow fake lister, assert frame time.
- Preventing gate: extend the PILLAR2 marker check to directory iteration.

#### CMD-15 A microphone failure is reported as "Too short"  [sev: MEDIUM] [class: correctness]
- Evidence: `WindowsAudioCapture.cpp:528-530` returns true before device setup; the setup error goes to `deferredError_` (`:600-604`), which nothing reads: both branches of `DrainCapturedPcm` return false (`:567-572`). Empty audio becomes `DictationFailure::TooShort` (`WhisperPlugin.cpp:1044-1048`).
- Why it is wrong: a missing or busy device tells the user to speak longer. Also, after a failed setup the thread stays joinable; a second `Start()` without `Stop()` would assign over it (`:513,529`) and terminate the process. No current caller was found that does this.
- Best fix: a startup handshake (as `GlobalHotkey` has) that returns the error from `Start`; a `TakeError()` for mid-clip loss; join any leftover thread in `Start`.
- Already covered by: nothing. Effort: M · Risk: low · Test: `tests/Plugins/Whisper/` fake device whose setup fails.
- Preventing gate: none.

#### CMD-16 Audio is resampled by dropping samples  [sev: MEDIUM] [class: correctness]
- Evidence: `WindowsAudioCapture.cpp:237-243` keeps one sample per ratio step, with no low-pass filter.
- Why it is wrong: content above 8 kHz folds into the speech band and lowers recognition quality. Below 16 kHz (an 8 kHz headset) it emits one sample per input, so audio labelled 16 kHz plays at double speed.
- Best fix: box or FIR average for down-sampling and linear interpolation for up-sampling, as a pure function.
- Already covered by: nothing. Effort: S · Risk: low · Test: pure test of length and tone at 8, 44.1 and 48 kHz.
- Preventing gate: none.

#### CMD-17 The local model is loaded for every clip and cannot be cancelled  [sev: MEDIUM] [class: perf]
- Evidence: `WhisperPlugin.cpp:796-798` builds a `WhisperLocal` per dictation (75 MB to 1.5 GB); `WhisperLocal.cpp:136-159` sets no `abort_callback`.
- Why it is wrong: load time is added to every dictation, and exit waits for inference to finish.
- Best fix: keep one context with idle eviction, owned by the transcription lane; abort on shutdown.
- Already covered by: nothing. Effort: M · Risk: med (memory held while idle) · Test: fake loader count; cancel test. Preventing gate: none.

#### CMD-18 Model downloads: moving URL and a shared partial file  [sev: MEDIUM] [class: correctness]
- Evidence: `ModelCatalog.cpp:39,47,60,74` use `resolve/main` with a pinned SHA-256; `:54-58,70-72` record that drift already broke downloads. Two downloader instances (`WhisperPlugin.cpp:271-282` and the banner's) append to one `<id>.bin.partial` (`ModelDownloader.cpp:418-419`); `running` stays true if the launch throws (`:404-429`).
- Why it is wrong: an upstream change breaks every new download until a release; two starts can interleave and fail the hash after up to 1.5 GB.
- Best fix: pin `resolve/<commit>`; one process-wide downloader; RAII reset of `running`. The hash check itself is sound.
- Already covered by: nothing. Effort: S · Risk: low · Test: two concurrent starts on a fake transport.
- Preventing gate: catalogue test refusing `/resolve/main/`.

#### CMD-19 Withheld: security-sensitive, tracked privately as S-3  [sev: MEDIUM] [class: safety]
- Reported through the private route in `SECURITY.md`. The fix ships under wave S of the plan; details are published with the fix.

#### CMD-20 Withheld: security-sensitive, tracked privately as S-4  [sev: MEDIUM] [class: safety]
- Reported through the private route in `SECURITY.md`. The fix ships under wave S of the plan; details are published with the fix.

#### CMD-21 Withheld: security-sensitive, tracked privately as S-5  [sev: MEDIUM] [class: safety]
- Reported through the private route in `SECURITY.md`. The fix ships under wave S of the plan; details are published with the fix.

#### CMD-22 `std::localtime` on worker threads  [sev: MEDIUM] [class: concurrency]
- Evidence: `BuiltinCommands_Perf.cpp:137-138` (reachable from an MCP or Lua worker) and `ScenarioRunner.cpp:104`.
- Why it is wrong: on POSIX and in the C++ standard the result buffer is shared, so two callers race; the MSVC runtime uses a per-thread buffer, so the shipped Windows build is likely safe. Correct code is hand-written in `CrashSink.cpp:56-67`, `BugReportService.cpp:52-77` and `AppController_LuaBindingsCore.cpp:290-294`.
- Best fix: one `LocalTime(time_t, tm&)` helper; replace all five sites.
- Already covered by: nothing. Effort: S · Risk: low · Test: helper test. Preventing gate: ban `localtime`/`gmtime`.

#### CMD-23 `config.reload` reports success but applies nothing it read  [sev: MEDIUM] [class: correctness]
- Evidence: `BuiltinCommands_Config.cpp:94-98` - `ConfigManager::Load(); // no-op cache flush in current impl`; the result is discarded and `{"triggered": true}` returned. Related: `:423` describes get and set as symmetrical, but get knows 17 keys (`:58-74`) and set about 31 (`:127-184`).
- Why it is wrong: a caller that edits the file and reloads is told it worked.
- Best fix: implement or remove it; drive get and set from one key table.
- Already covered by: nothing. Effort: M · Risk: low · Test: every settable key reads back. Preventing gate: that test.

#### CMD-24 Lua/JSON conversion loses data silently  [sev: MEDIUM] [class: correctness]
- Evidence: `LuaJsonConvert.h:52-57,94` turns every number into a double; `:119-125` drops integer keys of a mixed table; the node cap truncates without a signal.
- Why it is wrong: ids above 2^53 change value; a script gets a partial object and no error.
- Best fix: use `lua_Integer` for integral values (Lua 5.3 has them); return an error for mixed tables and when the cap is reached.
- Already covered by: nothing. Effort: M · Risk: med (scripts that see `1.0` become `1`) · Test: `tests/Lua/` round trip. Preventing gate: none.

#### CMD-25 `commands.invoke` and tool results can throw on ordinary input  [sev: LOW] [class: correctness]
- Evidence: `AppController_LuaBindingsCore.cpp:219-258` - `args.value("__confirm", false)` throws for a non-bool, `error` is a string at `:225` and a table at `:251-255`, and the timeout is not forwarded. `BuiltinCommands_TicketMutations.cpp:609` has the same `value()` trap. Plain `.dump()` throws on invalid UTF-8 at `McpPlugin.cpp:773,1299` and `AppController_LuaBindings_Draw.cpp:860-868`, where `DumpWireJson` exists.
- Best fix: typed readers; one error shape; `DumpWireJson` on every wire path.
- Already covered by: nothing. Effort: S · Risk: low · Test: `tests/Lua/`, `tests/Plugins/Mcp/`. Preventing gate: ban bare `.dump()` in `Plugins/Mcp`.

#### CMD-26 Text cut in the middle of a character  [sev: LOW] [class: correctness]
- Evidence: `BuiltinCommands_Ai.cpp:419-421`; `AppController_LuaBindings.cpp:71-76`; `_Draw.cpp:260-261,1104`; `_Tickets.cpp:134`. A correct `TruncateUtf8` exists in `BugReportBody.cpp:58-69`.
- Why it is wrong: the cut string is invalid UTF-8 and can trigger CMD-25.
- Best fix: move `TruncateUtf8` to a shared header and use it at all five sites.
- Already covered by: #3058 covers the MCP activity text only. Effort: S · Risk: low · Test: helper test. Preventing gate: grep rule on `resize`/`substr` for display text.

#### CMD-27 Sleeps that shutdown cannot interrupt  [sev: LOW] [class: concurrency]
- Evidence: `WhisperPreferencesPage.cpp:496,719` (3 s and 4 s), `WhisperPlugin.cpp:549` (up to 600 s), `BuiltinCommands_Ai.cpp:336-348` (100 ms polling).
- Why it is wrong: they run on background workers, not the UI thread, but exit joins those workers.
- Best fix: wait on a condition variable tied to the shutdown token.
- Already covered by: nothing. Effort: S · Risk: low · Test: shutdown during a wait. Preventing gate: ban `sleep_for` over 100 ms in Core and Plugins.

#### CMD-28 MCP server leftovers  [sev: LOW] [class: maintainability]
- Evidence: unreachable branches for `list_active_tickets`/`search_active_tickets` (`McpPlugin.cpp:1219-1247`; the registry aliases answer first at `:1215`); duplicated no-Lua block (`:941-956`, `:837-850`) and nested `#if` (`:899,924`); client protocol version echoed back (`:1355-1363`); server version fixed at "1.2"; `/mcp/attachment_proxy` holds one of 8 workers for up to 60 s and buffers 10 MiB (`:595-722`; documented in `docs/guides/mcp.md:123` for embedding images).
- Best fix: delete the dead code; answer with a supported version; cap concurrent proxy calls so they cannot use up the pool.
- Already covered by: nothing. Effort: S · Risk: low · Test: `tests/Plugins/Mcp/`. Preventing gate: none.

#### CMD-29 Whisper rules written three times, stale tool text  [sev: LOW] [class: maintainability]
- Evidence: the cloud/local choice exists at `WhisperPlugin.cpp:434-466`, `:767-786` and `WhisperPreferencesPage.cpp:599-644`, and they differ on an empty model id (`:451` defaults, `:769` and `:616` treat it as absent). `WhisperPlugin.cpp:667-673,694` tells MCP clients "'local' is rejected" while `:453-462` accepts it. User-visible strings are not localised (`WhisperPreferencesPage.cpp:489-535,621-640,705-760`).
- Best fix: one pure router; correct the descriptions; use `SmatchetLocalization::T`.
- Already covered by: `Plugins/Mcp/AGENTS.md` and `Commands/AGENTS.md` state both rules; neither is enforced. Effort: M · Risk: low · Test: router table. Preventing gate: none.

#### CMD-30 Smaller items (grouped)  [sev: LOW] [class: maintainability]
- `debug.dump_self` never rotates its dumps (`BuiltinCommands_Debug.cpp:267-291`), though `CrashSink` has `RotateDumps`.
- `app.quit` is open to MCP and Lua (`BuiltinCommands_App.cpp:158-167`), against the reason given in `Command.h`.
- `Dispatch` copies the whole `Command` per call (`CommandRegistry.cpp:342-351`); the palette's empty-query list is quadratic over the command table (`CommandPaletteUi.cpp:267-288`), rebuilt only when stale.
- The automation hook is set and cleared by hand, not RAII (`AppController_LuaBindings.cpp:416-461`).
- `ReadFileBytes` has no cap and a dump is held in about four copies (`BugReportService.cpp:86-100,343-362`).
- Files over the 1200-line warning: `BuiltinCommands_TicketMutations.cpp` 1577, `McpPlugin.cpp` 1561, `WhisperPlugin.cpp` 1485, `AppController_LuaBindings_Draw.cpp` 1345, `LuaConsolePlugin.cpp` 1234.
- Comments that tell history ("Pre-lift", "Phase B", commit ids) across the Lua, MCP and Whisper files; one is now wrong (`WindowsAudioCapture.cpp:373-375` against `:299-307`).
- Effort: S each · Risk: low · Preventing gate: comment lint for "Phase", "Pre-lift" and commit ids.

### Leads checked and refuted
- `BuiltinCommands_Debug.cpp:660` null write: destructive, `LocalUserOnly`, developer-only; not reachable from MCP or Lua.
- `BuiltinCommands_Sync.cpp:177` sleep: a bounded pump, acceptable.
- Whisper int16 overflow: none found (abs through int32, 64-bit sums, 600 s cap). COM init and uninit are paired; the `reinterpret_cast`s are guarded by a `cbSize` check.
- LAN mode sends the token over plain HTTP; `docs/guides/mcp.md:130-131` documents LAN mode and a 16-character minimum, but not that the traffic is unencrypted. Add that sentence.

### Systemic themes
- Blocking work on the wrong thread: hook, UI and MCP pool (CMD-02, 03, 10, 14).
- State mutated while a callback runs over it; windows are queued, cells are not (CMD-01).
- The registry's declaration and the handler's reads can disagree, and nothing checks (CMD-11, 12, 23).
- Two path encodings and many hand-written file writers (CMD-05, 13).
- A rule applied on one path and missed on its sibling (three withheld items).
- Good helpers exist but are re-written locally (time, UTF-8 cut, atomic write, mode choice).
- Test and scenario code inside product classes and packages (CMD-08).
- Success reported without checking (CMD-13, 15, 23).

### Things that are good and must be preserved
- One `Dispatch` gate order for every front-end, with source-aware confirm and `LocalUserOnly`.
- MCP auth: constant-time compare, failure limiter, Host and Origin checks, payload caps, exclusive bind.
- The Lua sandbox: text-only load, content-hash consent, memory limiter, fresh state off the UI thread.
- `ConfinePathUnderSubdir`, and the model hash check before rename.
- Dumps go only to a private repository; redaction is linear and fails closed.
- Console Save is armed by buffer provenance, so a failed load cannot overwrite a script.

## Zone UIA — Ui, first half

_Zone report header: UIA audit (Source/Core/src/Ui/, A .. SmatchetGridSearchUi.cpp; 62 files, 33,155 lines)_

Paths without a directory are under `Source/Core/src/Ui/`. Nothing was built or run: every claim is from reading; no timing was measured.

### Coverage
- deep-read: AnnotateAnalysisUi.cpp, _Internal.h, _Worker, _Config, _Window, _Modals, _Preferences (most), P4ClPreview, P4vLaunch, CodeColorView, CppSyntaxHighlight, ExternalUrlOpen, MarkdownPreviewRender, SelectableTextRun, SmatchetAboutUi, SmatchetActiveProjectGridCells/Keys/Paste/Table/Ui, SmatchetAiAssistantUi, SmatchetAttachmentChips, SmatchetAttachmentPreviewUi, SmatchetAuditUi, SmatchetAudit_detail, SmatchetActivityLogViewerUi, SmatchetAutocompleteUi, SmatchetBugReportUi, SmatchetBulkFieldEditPopup, SmatchetBulkTicketsUi, SmatchetCjkFonts, SmatchetComposerAssist, SmatchetConflictPanesUi, SmatchetFieldIconDiskCache, SmatchetFieldIconRender, SmatchetFieldRender, SmatchetFieldViewerModalUi, SmatchetFileDrop, SmatchetGridBulkRequest, SmatchetGridFacetChipsUi, SmatchetGridHeaderUi, SmatchetGridSearchUi
- skimmed (partly read): CppSyntaxLex, ImGuiHotkey, SmatchetAiComposerUi, SmatchetBottomPanelDrag, SmatchetCommentsModalUi (150-520, 860-1330), SmatchetDialogScope, SmatchetGridPaneWindows (40-620)
- grep-only: the other files of the zone (const_cast, InputText, strncpy/memcpy/ato*, statics, catch(...), I/O, async, mutex, ConfigManager sweeps covered all 62 files)
- Estimate: ~85% of zone lines read, 100% grep-swept.

### Findings

#### UIA-01 Failed attachment preview is downloaded again in a hot loop  [sev: HIGH] [class: correctness]
- Evidence: `SmatchetAttachmentPreviewUi.cpp:731` — on error "entry.PreviewRequestIssued = false;"; `:796` calls `QueuePriorityAttachmentPreviewRequests(..., 2)` from the window draw; `:440` gates only on mime, URL and `PreviewRequestIssued`, not on `PreviewError`. `AttachmentAppUpdateService.cpp:736-765` has no backoff and logs a WARN.
- Why it is wrong: the comment at :727 says "selecting the attachment again retries", but no selection is needed. A 404, an expired link or being offline gives a new thread, a new request and a log line as fast as the failures return, against someone else's tracker (rate-limit risk). Breaks pillar 6.
- Best fix: put `PreviewRetryAfter` + `PreviewAttempts` on `AttachmentWindowEntry`; `QueueAttachmentPreviewRequest` skips an entry with an error unless reason is "selected by the user" or the backoff has passed. Decide in a pure `AttachmentPreviewRetryPure.h`.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: new Core pure test beside `AttachmentPreviewLayoutPure.test.cpp` + UI test counting requests over 60 frames
- Preventing gate (future): test harness assertion "no more than N background launches per idle second"

#### UIA-02 Stale preview completion is applied to the selected card  [sev: HIGH] [class: correctness]
- Evidence: `SmatchetAttachmentPreviewUi.cpp:722-725` — "if (targetIndex < 0 && d.attachmentWindowSelectedIndex >= 0 ...) targetIndex = d.attachmentWindowSelectedIndex;"
- Why it is wrong: open issue A, switch to issue B while A's download runs. A's URL matches no card, so B's selected card gets A's `LocalPath`, `MimeType` and image: a wrong picture under the wrong name (or A's error on B).
- Best fix: drop an update whose URL matches nothing. Keep the filename match only for host updates with an empty URL. Stamp each update with a window-load generation.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: extract the matcher to a pure function + doctest
- Preventing gate (future): none

#### UIA-03 "Wrote N tickets" is shown without checking the write  [sev: HIGH] [class: correctness]
- Evidence: `SmatchetBulkTicketsUi.cpp:80-88` — "f.write(text.data(), ...); return true;" with no flush, close or stream check; the target is truncated on open.
- Why it is wrong: on a full disk or a dropped network share the old export is already gone, the new one is short, and the user is told it succeeded. Data loss with a success message.
- Best fix: `smatchet::fileio::WriteFileAtomically` (`include/FileIo.h:92`), which this zone already uses in `SmatchetFieldIconDiskCache.cpp`.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: Core test writing to `/dev/full` or an unwritable directory
- Preventing gate (future): lint `raw-ofstream-write`: ban `std::ofstream` outside FileIo.cpp

#### UIA-04 UTF-8 paths opened through narrow std::fstream on Windows  [sev: HIGH] [class: correctness]
- Evidence: `SmatchetBulkTicketsUi.cpp:64` `std::ifstream f(path, ...)`, `:80` `std::ofstream f(path, ...)`; `SmatchetAttachmentPreviewUi.cpp:319` `std::ifstream ifs(path.c_str(), ...)`. The same file does it correctly at `:90-92` with a comment explaining why ("a narrow std::ifstream ..."). Other zone: `Persistence/BackendAuditTrail.cpp` `ReadRecentEvents`. No `activeCodePage` manifest and no `setlocale` in the tree.
- Why it is wrong: MSVC reads the narrow path as the ANSI code page. A user folder or attachment name such as "Αλέξανδρος" cannot be imported, exported or thumbnailed; on export a mojibake file name can be created.
- Best fix: `ghc::filesystem::ifstream(ghc::filesystem::path(p))`, or the FileIo helpers. Setting the UTF-8 active code page in the standalone manifest is not enough, because the Unreal host owns its own manifest.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: Core Windows-only round trip with a Greek file name
- Preventing gate (future): lint `narrow-fstream-path` (std::ifstream/ofstream/fopen in Source/)

#### UIA-05 In-flight flags are cleared only when the worker succeeds  [sev: HIGH] [class: correctness]
- Evidence: `SmatchetBugReportUi.cpp:283` "d.bugReportInFlight = true;", cleared only in the completion at `:80-82`; `:229` (preview), `SmatchetBulkTicketsUi.cpp:317` (import load), `:801` (export save), `SmatchetAttachmentPreviewUi.cpp:565, 638-639, 1020`. `AppController.cpp:543-592`: the launcher can throw (thread creation), silently returns at shutdown, and swallows a worker exception ("task abandoned, app continues").
- Why it is wrong: one exception in the worker means the completion is never posted. The bug-report dialog then stays on "Submitting…", and because `:324` and `:342` refuse Esc and Submit while in flight, it cannot be closed or retried. The thumbnail counter leaks: after 4 failures (`:148` cap) no thumbnail decodes again in that session.
- Best fix: use the existing `smatchet::LaunchClaim` (already used by the icon fetcher) or the Comments modal pattern (`SmatchetCommentsModalUi.cpp:360`, a ScopeExit that always posts). Add one `LaunchWithCompletion(app, flagSetter, work, onDone(Result))` so the correct form is also the shortest one.
- Already covered by: #2308/#2700 cover launcher shutdown only; the UI flags: nothing
- Effort: M · Risk of the fix: low · Test that should pin it: Core test with a task that throws, asserting that the flag clears
- Preventing gate (future): lint: `InFlight = true` within 10 lines before `LaunchBackgroundTask` without `LaunchClaim`

#### UIA-06 Closing the Audit window waits for the reload worker  [sev: HIGH] [class: perf]
- Evidence: `SmatchetAuditUi.cpp:33` "d.auditReloadFuture.wait();" called from `drawAuditWindow` at `:243` when the window is hidden; the reload is re-armed every 750 ms (`:51`, `:260`).
- Why it is wrong: pillar 2. The worker reads the file under `AuditMutex` and formats up to 1000 events twice; on a slow or network profile the close click freezes the UI for that whole time.
- Best fix: `smatchet::async_load::DetachSlot` + `ReapReady` (`Ui/AsyncLoadGatePure.h`), as `P4ClPreview.cpp` does. Keep the blocking drain for shutdown only (`SmatchetUI_Layout.cpp:532`).
- Already covered by: Ui/AGENTS.md states the rule; no gate catches `.wait()`
- Effort: S · Risk of the fix: low · Test that should pin it: `tests/ui/data_dependent_windows_smoke.test.cpp` with a slow payload builder
- Preventing gate (future): lint `ui-future-wait`: `.wait()`/`.get()` in Ui/ without a preceding `wait_for(0)` or a deviation

#### UIA-07 Closing Annotate joins the p4 worker on the UI thread  [sev: HIGH] [class: perf]
- Evidence: `AnnotateAnalysisUi_Modals.cpp:350-352` — "State().worker.Cancel = true; ... State().worker.Thread.join();". `SubprocessCapture.cpp:458-463`: after cancel, `TerminateProcess` then "WaitForSingleObject(hProcess, 5000)".
- Why it is wrong: the join lasts until the worker notices the cancel, up to 5 s more if the child does not die. Well over the 100 ms limit.
- Best fix: give the worker its own `shared_ptr<AnnotateWorkerState>`; on close flip cancel, move the thread to a reap list, join it when it reports done. This also fixes UIA-19.
- Already covered by: Ui/AGENTS.md forbids `join()` outside shutdown; not enforced
- Effort: M · Risk of the fix: med · Test that should pin it: `AnnotateAnalysisUi.posix.test.cpp` with a fake p4 that sleeps
- Preventing gate (future): lint `ui-thread-join`

#### UIA-08 Bulk import/export parses and serialises on the UI thread  [sev: HIGH] [class: perf]
- Evidence: `SmatchetBulkTicketsUi.cpp:141` `ParseDrafts(d.bulkImportText, ...)` plus `ToJson` of every old and new row (`:134`, `:145`), all from draw; `:783` and `:798` `BuildBulkExport(app, d)` on click. `:361` itself says "Files can be megabytes".
- Why it is wrong: the file read was moved to a worker, but the more expensive half stayed on the UI thread, and it is not bounded.
- Best fix: parse on the same worker that reads the file and return a finished `BulkImportPreview` (rows, JSON fingerprints). For export capture the `shared_ptr` ticket snapshot and serialise on the save worker; the clipboard path posts its result back.
- Already covered by: nothing
- Effort: M · Risk of the fix: med · Test that should pin it: `tests/ui/bulk_import_source.test.cpp` + a 10k-row frame-time budget
- Preventing gate (future): perf scope budget assertion in the UI test runner

#### UIA-09 Bulk import preview is O(rows × tickets) every frame, without a clipper  [sev: HIGH] [class: perf]
- Evidence: `SmatchetBulkTicketsUi.cpp:656` loops over all rows in a 260 px ScrollY table; each row does the linear `BulkImportFindTicketInSnapshot` and `ComputeFieldChanges` at `:109-113` and again at `:559-561`; `:691-699` rebuilds a `vector<string>` of keys and calls `PrefetchIssueTicketsForKeys` every frame.
- Why it is wrong: 2,000 rows × 5,000 tickets × 2 is 20 million string comparisons per frame in the worst case; the window is unusable at the size the comments name.
- Best fix: compute `{ticketIndex, changes, isNoop}` once per (preview revision, snapshot pointer) through an `unordered_map<string,size_t>`; draw through `ImGuiListClipper`; run the prefetch once per key-set revision.
- Already covered by: nothing
- Effort: M · Risk of the fix: low · Test that should pin it: Core test for the index/diff cache; UI frame budget test
- Preventing gate (future): lint `table-loop-without-clipper` for ScrollY tables (WARN)

#### UIA-10 Annotate source table draws and lexes every line of the file  [sev: HIGH] [class: perf]
- Evidence: `AnnotateAnalysisUi_Window.cpp:818` `for (size_t lineIdx = 0; lineIdx < lines.size(); ++lineIdx)` over 6 cells per line; `:848` `AnnotateRow row = ctx.RowsSnap[ti];` copies per frame; `CppSyntaxLex.cpp:203` allocates a `std::string` per identifier and nothing is cached.
- Why it is wrong: a 10,000-line engine source is lexed in full each frame although some 40 lines are visible.
- Best fix: `ImGuiListClipper` + `IncludeItemByIndex(targetLine)`; cache tokens per line when the detail pack loads (on the worker). `CppLexIsKeyword` takes `(const char*, size_t)`.
- Already covered by: nothing
- Effort: M · Risk of the fix: low (the scroll-to-target line needs care) · Test that should pin it: `P4AnnotateE2E` data + UI frame budget
- Preventing gate (future): as UIA-09

#### UIA-11 ShortenPathForDisplay tries O(n²) candidates per row per frame  [sev: HIGH] [class: perf]
- Evidence: `AnnotateAnalysisUi_Modals.cpp:332-338` — nested `for (int use = n; ...) for (int pre = 1; pre < use; ...)`, each building a string and calling `CalcTextSize`; called per row from `AnnotateAnalysisUi_Window.cpp:429`.
- Why it is wrong: a 150-character path in a narrow column costs thousands of allocations and text measurements per row per frame. It also cuts at any byte, so a non-ASCII folder name shows a broken character.
- Best fix: middle ellipsis with a binary search over the kept length, snapped to UTF-8 boundaries (`StringUtil.h:47` `Utf8PrefixLength`); memo on (row revision, width, font size). Put it in one `Ui/TextElide` helper; `ExternalUrlOpen.cpp:48` and `SmatchetAttachmentChips.cpp` `ChipLabel` need the same.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: Core pure test with an injected width function
- Preventing gate (future): none

#### UIA-12 The whole TrackerConfig is copied per visible pane per frame  [sev: HIGH] [class: perf]
- Evidence: `SmatchetActiveProjectGridUi.cpp:386` — "const TrackerConfig paneCfg = smatchet::sync::PaneSyncConfig(d.cfg, pane.backendKey);"; `include/Sync/PaneQueryPure.h` `TrackerConfig cfg = focusedCfg;` returns by value. The struct has about 77 string/vector/map members, keybindings and template lists included.
- Why it is wrong: the copy feeds only `EnsurePaneLiveSyncStarted`, which is one-shot per context, and a focused live pane does not use it at all. Hundreds of allocations per pane per frame, plus copies of credentials in freed heap memory.
- Best fix: ask first (`app.PaneNeedsSyncKick(pane.id)`), build the config only then. For the refused-request comparison pass `(const TrackerConfig&, paneBackendKey)` and compute the fingerprint when the config revision changes.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: `PaneQueryPure.test.cpp` + an allocation counter in the grid UI test
- Preventing gate (future): allocation-count budget per idle frame in the UI test harness (the most valuable single gate for this zone)

#### UIA-13 Per-cell heap allocations in the grid  [sev: HIGH] [class: perf]
- Evidence: `SmatchetActiveProjectGridCells.cpp:399` `const std::string cellKey = BuildCellKey(...)`; `:450`, `:516`, `:540` `GetFieldRichValue` returns by value (`include/CachedTicketTypes.h:52`); `:104-108` `ToLowerAsciiCopy(TrimCopy(...))` per cell; that call reaches `Persistence/EditMetaCacheService.cpp:368-410`, which lower-cases again, derives the project string and takes `editMetaMutex_`; `SmatchetActiveProjectGridTable.cpp:1420` `GetFieldValue("status")` copies; `SmatchetFieldRender.cpp:115`.
- Why it is wrong: breaks the zone's own rule "Per-cell grid code allocates nothing per row". 40 rows × 20 columns is thousands of allocations and 800 mutex locks per frame per pane.
- Best fix: `GetFieldRichValueRef`; a packed (rowIndex, colIndex) or hashed cell id compared with the armed cell; per-row `RowEditability` (issue-type key + a bitset per column) computed on snapshot or editmeta-revision change.
- Already covered by: Ui/AGENTS.md states the rule; nothing measures it
- Effort: M · Risk of the fix: med · Test that should pin it: `tests/ui/funcsize_grid_render.test.cpp` + allocation counter
- Preventing gate (future): allocation budget (UIA-12)

#### UIA-14 Links open with a synchronous ShellExecuteW on the UI thread  [sev: MEDIUM] [class: perf]
- Evidence: `ExternalUrlOpen.cpp:95` `ShellExecuteW(nullptr, L"open", ...)`, reached from the preview click handler and from `AppController::OpenUrl`. `P4vLaunch.cpp:117, 323` runs the same call on a worker with a COM scope.
- Why it is wrong: ShellExecute may start COM, DDE or a cold browser and can block for seconds. The team already solved this once, in P4vLaunch, and did not reuse the solution.
- Best fix: move `ComScope` + the launch into one `Platform/ShellOpen` used by both; validate on the UI thread, launch on a worker, post the failure toast.
- Already covered by: `docs/plans/active/external-link-scheme-guard.md` covers the scheme check, not the blocking
- Effort: S · Risk of the fix: low · Test that should pin it: Core test with an injected launcher asserting it runs off the UI thread
- Preventing gate (future): lint: `ShellExecute` only in the platform file

#### UIA-15 Copying wrapped Markdown joins words together  [sev: HIGH] [class: correctness]
- Evidence: `MarkdownPreviewRender.cpp:791-795` a soft wrap sets `firstOnLine = true`; `:800` registers the space segment only `if (!firstOnLine)`; `:782-788` a hard break registers nothing. `SelectableTextRun.cpp:381` adds `'\n'` only when `blockId` changes.
- Why it is wrong: select a comment that wraps and copy it: the last word of each visual line is glued to the first of the next ("wordword"), and hard line breaks disappear. Silent corruption of pasted commands, paths and callstacks, in normal use.
- Best fix: give `SelectableText::Segment` a `separatorBefore` (none / space / newline), set by `EmitWordsRS` on a wrap and on a hard break, and emitted by `GetSelectedText`.
- Already covered by: nothing (`SelectableTextRun.test.cpp` builds its segments by hand and does not go through the wrapper)
- Effort: S · Risk of the fix: low · Test that should pin it: UI test: render at a narrow width, select all, compare with the source words
- Preventing gate (future): none

#### UIA-16 A space is inserted between adjacent styled runs  [sev: MEDIUM] [class: correctness]
- Evidence: `MarkdownPreviewRender.cpp:631-668` splits each run separately and `PlanWord` (`include/Ui/MarkdownPreviewRender.h:45-51`) has no "glued" flag; `:790` always adds `spaceW` before a word that is not first on its line.
- Why it is wrong: "**bold**," renders and copies as "bold ,", "`foo`." as "foo .", "un**believ**able" as three words.
- Best fix: `bool glueToPrevious` on `PlanWord`, true when no whitespace separated the runs; no space and no wrap point there.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: `MarkdownPreviewPlan.test.cpp`
- Preventing gate (future): none

#### UIA-17 A latch is published before std::async and never rolled back  [sev: MEDIUM] [class: correctness]
- Evidence: `AnnotateAnalysisUi_Worker.cpp` `EnsureDetailLoading`: "State().detailPhase[idx] = 1;" before `std::async`; `SmatchetAuditUi.cpp:90-91` `auditReloadInFlight = true;` then `std::async`; `SmatchetAutocompleteUi.cpp` `TickDebouncedUserSearch`: `jqlAcpUserSearchInFlightId = inFlightId; FireAt = 0.0;` then `latchSearch()` and `std::async`. Unguarded launches with the right order: `SmatchetAutocompleteUi.cpp:672`, `AnnotateAnalysisUi_Window.cpp:245`.
- Why it is wrong: `std::async(launch::async)` throws `std::system_error` when no thread is available. The exception leaves through the draw function between Begin and End, and the panel then says "loading" for the rest of the session.
- Best fix: `smatchet::async_load::LaunchIntoSlot`, which exists for this, returning false on a failed launch.
- Already covered by: Ui/AGENTS.md: "Publish the in-flight latch only AFTER the launcher returns a future"; not enforced
- Effort: S · Risk of the fix: low · Test that should pin it: AsyncLoadGatePure doctest with a throwing launcher
- Preventing gate (future): lint: bare `std::async` in Ui/ outside AsyncLoadGatePure.h

#### UIA-18 Audit panel: throwing JSON access and full re-filtering in draw  [sev: MEDIUM] [class: safety]
- Evidence: `SmatchetAuditUi.cpp:170` and `SmatchetAudit_detail.cpp:88, 128` — `e.value("success", false)`; `ReadRecentEvents` accepts any JSON line. `SmatchetAuditUi.cpp:291` re-filters every event each frame; `:166-186` draws up to 1000 rows per page (`_detail:73`) without a clipper, about six new strings per row.
- Why it is wrong: `nlohmann::json::value` throws `type_error` for a line that is not an object or a `success` that is not a bool. One damaged line in the audit file makes the audit window throw in every frame. The helper beside it (`JsonStringValue`) checks the type; this call does not.
- Best fix: the reload worker projects each event into a typed `AuditRow { std::string time, phase, ...; bool ok; }`, skipping bad lines; the UI never sees JSON. Filter memo keyed on (cache revision, filter text); clipper.
- Already covered by: `bare-json-parse-untrusted` covers parse, not `.value()`/`.get<>()`
- Effort: M · Risk of the fix: low · Test that should pin it: `AuditWindowFilter.test.cpp` with `42`, `[]` and `{"success":"yes"}`
- Preventing gate (future): extend the JSON lint to `.value(`/`.get<` on untrusted JSON in Ui/

#### UIA-19 The Annotate worker reads its state through a global raw pointer  [sev: MEDIUM] [class: concurrency]
- Evidence: `AnnotateAnalysisUi.cpp:18-32` — `s_stateInstance = state_.get()` in the constructor and an unconditional `s_stateInstance = nullptr` in the destructor; the worker calls `State()` on each step (`AnnotateAnalysisUi_Worker.cpp:63-79`).
- Why it is wrong: with two `AnnotateAnalysisUi` objects (a second host or a test) the newer one takes over the older worker's state, and destroying either nulls the pointer for both: null dereference on a worker thread. The pointer is not atomic. With one instance it is safe, because the destructor joins first.
- Best fix: pass `AnnotateState&` to draw helpers; the worker owns a `shared_ptr<WorkerState>`. As a first step null only when `s_stateInstance == state_.get()` and assert single instance.
- Already covered by: the DR8 comment covers destruction order only
- Effort: L (many `State()` calls) · Risk of the fix: med · Test that should pin it: `AnnotateAnalysisUi.posix.test.cpp` with two instances
- Preventing gate (future): UIA-20

#### UIA-20 105 mutable static variables hold UI state  [sev: MEDIUM] [class: maintainability]
- Evidence: a regex count over the 62 files gives 63 file-scope + 42 function-scope mutable statics (mutexes and the `g_uiTest*` stashes left out; approximate to a few). Most: SmatchetAiAssistantUi.cpp 18 file-scope + 10 function-scope, SmatchetCommentsModalUi.cpp 7, SmatchetDialogScope.cpp 5.
- Worst: `s_stateInstance` (UIA-19); `s_CommentsState` (`SmatchetCommentsModalUi.cpp:172`, holds a backend `shared_ptr` until static destruction if the app exits with the modal open); `g_jiraDomainForPriorityIconsCache` (`SmatchetFieldIconRender.cpp:47`, one domain for all panes, wrong with two Jira sites); `s_input*`, `s_planCache` and `s_messageYCache` (AI panel, second host shares text and heights); `s_Viewer`; `g_restoreCaret` (DialogScope); `liveInFlight` (`SmatchetGridPaneWindows.cpp:506`); `g_removedRemap`.
- Why it is wrong: `UiDrawSession` exists to own this state, so there are now two owners. Two ImGui contexts share caret, scroll and dialog state, tests leak into each other, and destruction order is unspecified.
- Best fix: move them per feature into a struct on `UiDrawSession` (`d.ai`, `d.comments`, `d.dialogs`) or on `GridPane`. Start with the six above. Keep `SmatchetFieldIconRender` process-wide, but keyed by site.
- Already covered by: nothing
- Effort: L · Risk of the fix: med · Test that should pin it: UI test that draws with two ImGui contexts
- Preventing gate (future): ratchet lint `ui-mutable-static` (baseline 105, may only go down)

#### UIA-21 Icon-domain lookup holds a mutex across ConfigManager::Load in cell draw  [sev: MEDIUM] [class: perf]
- Evidence: `SmatchetFieldIconRender.cpp:55-65` — `lock_guard`, then `const TrackerConfig cfg = ConfigManager::Load();`; the cache test at `:59` requires a non-empty value.
- Why it is wrong: for a tracker without a Jira domain the cached value stays empty, so each call runs `Load()` (a deep copy, and a disk read after an invalidate) inside a grid cell. The comment above it says it exists to avoid exactly that.
- Best fix: pass the pane's domain from `d.cfg` down with the draw context; delete the global cache.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: icon render Core test with an empty domain counting `Load` calls
- Preventing gate (future): lint: `ConfigManager::Load` in Ui/ draw files needs a deviation

#### UIA-22 Whole-container copies and list rebuilds every frame  [sev: MEDIUM] [class: perf]
- Evidence: `AnnotateAnalysisUi_Worker.cpp:23-30` copies all `AnnotateRow`s each frame, a second copy is made for `RowsSnap`; `SmatchetGridHeaderUi.cpp:322` `BuildNewPaneTargets(d.cfg)` per pane, `:549` copies the suggestion list and de-duplicates in O(n²); `SmatchetActiveProjectGridUi.cpp:697-704` builds a signature string; `SmatchetAiComposerUi.cpp:106-109` rebuilds slash list + known models; `SmatchetConflictPanesUi.cpp:40-50, 176` compares three full texts; `SmatchetBugReportUi.cpp:164, 338` `getenv` + target resolution twice.
- Why it is wrong: each is small, together they are the idle cost of the UI, and it grows with the pane count.
- Best fix: publish `shared_ptr<const T>` with a revision number from the producer; UI caches compare the revision. One `RevisionMemo<T>` helper in `Ui/`.
- Already covered by: nothing
- Effort: M · Risk of the fix: low · Test that should pin it: allocation budget (UIA-12)
- Preventing gate (future): allocation budget

#### UIA-23 Code-highlight cache: thrash and regex recompilation  [sev: MEDIUM] [class: perf]
- Evidence: `CodeColorView.cpp:466` compiles each `std::regex` per `Tokenize` call; `:614-634` tokenises while holding `g_cacheMutex`, evicts FIFO by `erase(begin())`; `:97, 149, 192` `static bool inited` though the comment claims thread safety.
- Why it is wrong: more visible blocks than the cap gives a miss on every block every frame. One further sub-item is withheld and tracked privately as S-7.
- Best fix: compile patterns once per language; LRU by last-used frame; tokenise outside the lock; return the language definition from a function-local `static const` built by a lambda.
- Already covered by: CPP_CODE_AUDIT #24 fixed lifetime only
- Effort: S · Risk of the fix: low · Test that should pin it: `CodeColorViewLang.test.cpp`
- Preventing gate (future): none

#### UIA-24 Sorting re-parses values in the comparator  [sev: MEDIUM] [class: perf]
- Evidence: `SmatchetActiveProjectGridTable.cpp:363-384` — `stable_sort` comparator calls `CompareFieldValuesForSort(..., aVal, bVal, ...)`, which parses numbers, dates and durations from strings on each comparison.
- Why it is wrong: 10,000 rows is about 130,000 comparisons, each parsing two strings, on the UI thread in the frame a sync lands.
- Best fix: decorate-sort-undecorate: build a typed key per row once (`int64_t` / `double` / folded string), then sort indices.
- Already covered by: nothing
- Effort: M · Risk of the fix: low (ordering is well tested) · Test that should pin it: existing TicketGridSortPure doctests, run over both forms
- Preventing gate (future): none

#### UIA-25 UTF-8 text is cut and hit-tested by byte  [sev: MEDIUM] [class: correctness]
- Evidence: `SelectableTextRun.cpp:46-67` binary search over byte offsets, "return lo - 1;"; `SmatchetCommentsModalUi.cpp:1257-1263` `memcpy` of `min(size, kPostBufferSize - 1)`, then `:1267` makes the shortened text the synced draft; `SmatchetBugReportUi.cpp:144` `strncpy`; `ExternalUrlOpen.cpp:48` `substr`; 64 KiB callstack buffer in `AnnotateAnalysisUi_Internal.h`.
- Why it is wrong: a selection inside "ό" puts invalid UTF-8 on the clipboard. A prefill or stored draft over 16 KiB is cut without a message, and the next edit overwrites the stored draft with the short one. (The box itself cannot type more than 16 KiB, so a longer draft has to come from a template or another build; rare.)
- Best fix: `Utf8PrefixLength` everywhere; snap hit tests to code points; back the comment box with the shared `std::string` input (`SmatchetInput::Text` pattern) so there is no fixed size.
- Already covered by: helpers exist (`StringUtil.h:47`, `AiWholeCharBytes`), no gate
- Effort: M · Risk of the fix: low · Test that should pin it: `SelectableTextRun.test.cpp` with Greek and emoji; draft test over 16 KiB
- Preventing gate (future): lint: `strncpy`/`memcpy` into a text buffer in Ui/

#### UIA-26 Memos keyed on an address or a size instead of a revision  [sev: LOW] [class: correctness]
- Evidence: `SmatchetAutocompleteUi.cpp:492-497` keys on `catalogUsers.data()` + size; `SmatchetGridFacetChipsUi.cpp:157` `pane.facetRosterSize == roster.size()`; `SmatchetAiAssistantUi.cpp:318-353` on a collision with another length `emplace` does nothing, returns the old plan and still pushes the key and bytes.
- Why it is wrong: a new catalogue allocated at the freed address with the same size reads as unchanged, and a renamed person of equal roster size keeps the old label. The plan cache returns the wrong message body and its byte count drifts.
- Best fix: a `uint64_t revision` on the catalogue and roster, bumped in the setters; in the plan cache replace the entry on collision.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: facet/autocomplete doctests with a rename of equal size
- Preventing gate (future): none

#### UIA-27 md4c callbacks may throw through C frames; the parse result is ignored  [sev: LOW] [class: safety]
- Evidence: `MarkdownPreviewRender.cpp:1335` — `md_parse(md.data(), ..., &parser, &state);` with the return dropped; the C++ callbacks allocate.
- Why it is wrong: an exception through a C library's frames is not defined unless it was built with unwind tables (`/EHs`, `-fexceptions`), and leaks md4c's buffers. A failed parse shows a half document as if complete.
- Best fix: `noexcept` trampolines that catch, store a failure flag and return non-zero; on failure fall back to the raw text.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: MarkdownPreviewPlan test with a callback that fails
- Preventing gate (future): none

#### UIA-28 SelectableText contexts are never evicted  [sev: LOW] [class: perf]
- Evidence: `SelectableTextRun.cpp:24-25` static `unordered_map<ImGuiID, Context>`; `:117` creates on demand; `:152` copies each word's text into `textOwned` per frame; no `erase`.
- Why it is wrong: every preview ever shown keeps its last text for the whole session, and each visible word is a string copy per frame.
- Best fix: stamp `lastFrame` and drop contexts unused for about 120 frames; store offsets into the plan's text instead of copies.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test that should pin it: `SelectableTextRun.test.cpp`
- Preventing gate (future): none

#### UIA-29 Duplicate small helpers, one with a wrong constant  [sev: LOW] [class: consistency]
- Evidence: FNV-1a four times: `CodeColorView.cpp:565` and `../FilterDropdown.cpp:632` use `1469598103934665603ULL` (a digit is missing), `MarkdownPreviewRender.cpp:1313` and `../Tracker/TrackerSetupPure.cpp:11` use the correct 14695981039346656037.
- Why it is wrong: still a usable hash, but it shows how a copied helper goes wrong with nobody noticing (pillar 5).
- Best fix: `include/HashUtil.h` `Fnv1a64(const void*, size_t, uint64_t seed)` with a published test vector; delete the four copies.
- Already covered by: the duplication gate misses it (blocks too short)
- Effort: S · Risk of the fix: low · Test that should pin it: new `HashUtil.test.cpp` with FNV vectors
- Preventing gate (future): lint: the literals `1099511628211` / `0x100000001b3` outside HashUtil.h

#### UIA-30 const_cast, dead API and test hooks in product code; history written as comments  [sev: LOW] [class: maintainability]
- Evidence: `AnnotateAnalysisUi_Modals.cpp:408, 472` `const_cast<AppController&>(app)`; `SmatchetConflictPanesUi.cpp:150`; `SmatchetAutocompleteUi.cpp:231` `TrackerQueryAcp_FlushPendingReplace(JqlEditorState&) {}` kept for its callers; `SmatchetAiComposerUi.cpp:77` `s_focusForTest` and `CodeColorView.cpp:604` a rebuild counter compiled into release, while other seams correctly use `SMATCHET_BUILD_UI_TESTS`; `SmatchetBugReportUi.cpp:281` "Mirrors the original inline Submit branch byte-for-byte."
- Why it is wrong: the const signature lies about what the modal does. A comment about the previous refactoring says nothing about the code and goes stale at the next edit (`SmatchetBulkTicketsUi.cpp:63` cites "sole caller (line 172)").
- Best fix: take `AppController&`; delete the no-op; put test seams under the UI-test macro or an injected interface; comments state the invariant, history stays in git.
- Already covered by: nothing
- Effort: M (mechanical) · Risk of the fix: low · Test that should pin it: compile
- Preventing gate (future): clang-tidy `cppcoreguidelines-pro-type-const-cast`; lint for "line NNN" and "Slice N" in comments

### Systemic themes
- The right helper usually exists (LaunchClaim, AsyncLoadGatePure, WriteFileAtomically, Utf8PrefixLength, ComScope) and about half of the call sites do not use it. Migration + a lint per helper is worth more than new helpers.
- Rules in Ui/AGENTS.md (latch order, no join, no per-cell allocation) are prose; four of the findings above break them directly.
- A flag set before launch and cleared only on success (UIA-05, 17): any worker exception becomes a stuck UI, because the firewall swallows it.
- "Moved to a worker" moved the I/O but left the heavier parse/serialise/format on the UI thread (UIA-08).
- Scrolling tables outside the main grid have no clipper (UIA-09, 10, 18).
- No allocation or frame-time budget is asserted by a test, so pillar 1 regressions are invisible.
- Change detection by copying and comparing, or by address and size, instead of a revision number (UIA-12, 22, 26).
- UTF-8 is handled by byte in display, clipboard and file paths; Windows with a non-ASCII profile is the failing setup.
- UI state has two owners: UiDrawSession/GridPane and 105 statics.

### Things that are good and must be preserved
- `AsyncLoadGatePure` detach/reap and `LaunchClaim`; P4ClPreview, icon fetch and Comments load use them correctly.
- The `*Pure` / `_detail` seams with doctests; grid cursor, paste and bulk-edit logic is identity-based (issue id, field id), not index-based.
- `SmatchetFieldIconDiskCache`: bounded reads, decode before caching, atomic writes, UTF-8 paths.
- P4vLaunch: wide Win32 calls, trusted executable resolution, COM scope, off the UI thread; the strict URL allowlist in front of every link.
- MarkdownPreviewRender's plan cache with culled layout; main ticket grid uses a clipper and per-pane isolation by backend key.
- Begin/End, Push/Pop and PushID use is balanced in every file that was read; no buffer-size mismatch at an InputText call was found.

## Zone UIB — Ui, second half, and include/Ui

_Zone report header: UIB audit — Ui (after SmatchetGridSearchUi.cpp) + include/Ui_

### Coverage
Read-only; nothing was built or run. Every finding cites lines I opened.
- Deep-read (whole or nearly whole): SmatchetImGuiHost.cpp, SmatchetImGuiHostC_Diagnostics.cpp, SmatchetImGuiHostC.h, SmatchetUiSession.h, SmatchetImGuiFonts.cpp, SmatchetInput.cpp, SmatchetInputPure.h, SmatchetOfflineQueueUi.cpp, SmatchetUserInfoUi.cpp/.h, P4ClPreview.cpp/.h, ShutdownCancelGate.h, GuardedFutureGet.h, AsyncLoadGatePure.h.
- Partly read: SmatchetUI.cpp, _Layout, _MainMenu, _Catalog, _AppUpdate, SmatchetToolbarUi, SmatchetQuickCreateIssueUi, SmatchetNewIssueDraftUi/Fields, SmatchetPreferencesUi (+ _General, _Local, _Assistant), SmatchetMcpServerUi, SmatchetProjectPicker, SmatchetStatusBarUi, SmatchetToast, SmatchetMobileShellUi, SmatchetUtilityWindowsUi, SmatchetOfflineQueueUi_Account, SmatchetUserInfoUi_Sections, SmatchetViewsDashboardUi, SmatchetCjkFonts.
- Grep-only for the focus patterns: the other .cpp files (LinkGesture*, Markdown*, PerfUi, PlanDocViewer, Theme, TicketMetadata*, TouchInputRouter, WorklogUi, ...) and most of the 188 headers in include/Ui.
### Findings
#### UIB-01 Exceptions cross the extern "C" host boundary on every per-frame and input entry point  [sev: HIGH] [class: safety]
- Evidence: `Source/Core/src/Ui/SmatchetImGuiHost.cpp:1181-1446` — 26 `SmatchetHost_*` wrappers; none has try/catch. `SmatchetHost_DrawUI` -> `DrawUI()` (:772-801) runs `ImplData->Ui.Draw(ImplData->App)` + `Plugins.OnDraw` unguarded; `SetInitOptions`, `EnqueueCommand`, `SetHostContextJson`, `Create` allocate. The author knows the rule: comment at :606-608 "an escaping exception is undefined behaviour", but the `try` at :609 covers only plugins/app init. `initResolveStorageDirs`, `initImGuiContextAndBackend` and `ConfigManager::Load()` (:588-596) run before it, also outside.
- Why it is wrong: the project builds `/EHsc` (`CMakeLists.txt:96`), which lets MSVC assume `extern "C"` functions never throw. One `bad_alloc`, `json::exception` or `system_error` ("thread exhausted") from any panel kills the Unreal editor with unsaved work.
- Best fix: one `template <class F, class R> R GuardCAbi(const char* fn, R fallback, F&& f) noexcept` in `Ui/CAbiGuard.h`; every wrapper is `return GuardCAbi("DrawUI", ..., [&]{...})`. On a throw: log once per site, latch `InitFailedTerminal`-style "host faulted", `ImGui::ErrorRecovery` + `EndFrame` so the next frame starts clean, hide the overlay and expose the text through GetLastInitError. Move the three init calls inside the existing `try`.
- Already covered by: nothing
- Effort: S · Risk of the fix: low · Test: new `tests/Core/CAbiGuard.test.cpp` (template is pure)
- Preventing gate: lint "every `extern "C"` definition in Source/ contains `GuardCAbi(` or is `noexcept` with a trivial body"

#### UIB-02 A host whose init threw is never torn down: ImGui context, DX12 backend objects and plugin starts leak, OnStop never runs  [sev: HIGH] [class: safety]
- Evidence: `SmatchetImGuiHost.cpp:618-630` — catch sets `InitFailedTerminal` and returns with `Initialized` still false; `:640-643` `Shutdown()`: `if (!ImplData || !ImplData->Initialized.load(...)) return;`. By then `ImGui::CreateContext` (:488), `ImGui_ImplDX12_Init` (:515) and maybe `Plugins.OnEarlyInit/OnStart` have run.
- Why: destroying the handle skips `BeginClosing()`, `Plugins.OnStop()`, `ImGui_ImplDX12_Shutdown()`, `DropAllForContextTeardown()` and `DestroyContext()`. The backend keeps ComPtrs on device objects and, because it is the current context, the next host's `CreateContext()` restores the leaked one as current (ImGui re-selects a non-null previous context). Plugins started before the throw are destroyed without `OnStop`.
- Known: historical review batch-38 (`SmatchetImGuiHost.cpp` terminal-failure path) reported it; still open in the code.
- Best fix: replace the single `Initialized` bool with a stage enum (`None, Context, Backend, PluginsStarted, Running`); `Shutdown()` unwinds from the reached stage. Simplest C++14 form: a small `ScopeExit` stack in `Impl` filled as each stage succeeds.
- Already covered by: historical-review-findings-2026-08-16.jsonl batch-38 (recorded, no plan) · Effort: M · Risk: med · Test: bucket with a throwing fake plugin on the DX12-less path (stage unwinder pure-testable)
- Preventing gate: none (review rule: init with >1 stage uses staged unwinding)

#### UIB-03 Backend-init failure leaves a dangling `ImGuiCtx` and an empty "last init error"  [sev: MEDIUM] [class: correctness]
- Evidence: `SmatchetImGuiHost.cpp:515-521` — "ImGui::DestroyContext(); return false;" without `ImplData->ImGuiCtx = nullptr` (compare :667) and without `ImplData->LastInitError = outError` (compare :456, :464, :624). `SmatchetImGuiHostC.h:49` promises "UTF-8 message from last Initialize() failure".
- Why: the retry loop in BeginFrame logs every second while `SmatchetHost_GetLastInitError` answers "" — the exact diagnostic the Unreal side prints (`SmatchetImGuiRenderBackend_WinDx12.cpp:140`) is blank for the most common failure. The stale pointer is one new `Initialized`-less caller away from a UAF.
- Best fix: set `LastInitError` in one place (`Initialize`'s wrapper around the staged init), null the pointer in the unwinder from UIB-02.
- Already covered by: nothing · Effort: S · Risk: low · Test: n/a (DX12); covered by the unwinder test
- Preventing gate: none

#### UIB-04 Two C-ABI entry points bypass the stale-handle guard  [sev: MEDIUM] [class: safety]
- Evidence: `Source/Core/src/Ui/SmatchetImGuiHostC_Diagnostics.cpp:36-54` — `reinterpret_cast<const SmatchetImGuiHost*>(host); if (!h) ...; return h->PeekLastInitErrorUtf8();` while every other wrapper uses `LookupHost` ("stale handles from Unreal hot-reload or use-after-Destroy return nullptr", `SmatchetImGuiHost.cpp:1172-1180`).
- Why: use-after-free on exactly the stale handle the guard exists for. `GetLastInitError` also returns `c_str()` of a `std::string` that `Initialize` clears/reassigns on the RHI thread (:575, :624): the game thread can read freed storage. `LookupHost` itself drops the mutex before use, so Destroy on another thread still races; and a new host reusing the address revives a stale handle.
- Best fix: move `LookupHost` to an internal header; make handles generation tokens (`uintptr_t` id -> `std::shared_ptr<SmatchetImGuiHost>` map, returned as a pinned `shared_ptr` for the call); copy the error into a caller buffer (add `SmatchetHost_CopyLastInitError(host, buf, size)`, keep the old symbol returning a host-owned immutable snapshot).
- Already covered by: nothing · Effort: S · Risk: low · Test: extract the handle table as pure template and doctest stale/reused/concurrent handles
- Preventing gate: lint: `reinterpret_cast<...SmatchetImGuiHost` allowed only in the handle-table file

#### UIB-05 Hiding the overlay between BeginFrame and DrawUI strands an open ImGui frame  [sev: MEDIUM] [class: concurrency]
- Evidence: `SmatchetImGuiHost.cpp:381-392` `SetUiVisible(false)` clears `UiVisible` and `FrameActive` with no lock; it is called from the game thread (`SmatchetImGuiInputProcessor.cpp:348` ToggleUiVisible) while BeginFrame/DrawUI/RenderDrawData run on the RHI thread. `DrawUI` (:772) and `RenderDrawData` (:803) then return early, after `ImGui::NewFrame()` (:760) already ran; no path calls `ImGui::EndFrame()`. `RenderDrawData` has the same early return for a wrong backend/null command list (:811-817), leaving `FrameActive` true.
- Why: the next visible BeginFrame calls NewFrame with `FrameCountEnded != FrameCount`: an assert in dev builds, a frame of stale window/ID stacks otherwise. `CloseEmbeddedUiHandler` (:600) triggers it from inside Draw too.
- Best fix: treat visibility as a request latched at BeginFrame (`FrameVisible_` read once per frame), and give Impl a frame-scope that always ends: `DrawUI/RenderDrawData` when bailing out call `ImGui::EndFrame()` if a frame is open.
- Already covered by: nothing · Effort: S · Risk: low · Test: headless ImGui doctest driving begin -> hide -> begin
- Preventing gate: none

#### UIB-06 DX12 SRV allocator is a process global although hosts are multi-instance handles  [sev: LOW] [class: maintainability]
- Evidence: `SmatchetImGuiHost.cpp:241` `static Smatchet_ImplDX12_SrvAllocator gSmatchetDx12SrvAllocator;` re-initialised by each `Smatchet_ImplDX12_InitBackend` (:314-337); the C API hands out any number of handles. `g_ui` (`SmatchetUiSession.h:1764`), toast manager, fonts and Lua state are process-wide too, and nothing resets `g_ui` when a host is destroyed: `cfgInitialized`, `gridPanes`, `gridUndoContext[*].App` (a raw `AppController*`, :346) survive into the next `SmatchetHost_Create`.
- Why: a second host rewrites the first one's descriptor base; a re-created host starts on the old session with undo entries that point at a destroyed controller.
- Best fix: short term, make the single-instance contract explicit: `SmatchetHost_Create` returns null while a host lives, and Destroy runs `g_ui.~/reset` via a `ResetUiSessionForNextHost()`. Long term, `UiDrawSession` becomes a member of `SmatchetUI` (see proposal) and the allocator a member of Impl (pass through `initInfo.UserData`).
- Already covered by: nothing · Effort: S (guard) / L (de-global) · Risk: low · Test: doctest on the handle table
- Preventing gate: ratchet on file-scope mutable statics (UIB-20)

#### UIB-07 Ten synchronous `ConfigManager::Save` calls and up to five ini reads/writes run inside the frame  [sev: HIGH] [class: perf]
- Evidence: `SmatchetUI.cpp:242, 482, 698`; `SmatchetUtilityWindowsUi.cpp:46, 52, 62`; `SmatchetUI_MainMenu.cpp:346` (Read-Only); `SmatchetMcpServerUi.cpp:73`; deliberate persist-before-sync at `SmatchetPreferencesUi.cpp:1911`, `SmatchetViewsDashboardUi.cpp:1108`. `ConfigManager_Save.cpp:721-748` takes the RMW mutex and replaces the file. ImGui ini file I/O: `SmatchetUI.cpp:1160`; `SmatchetMobileShellUi.cpp:179, 491, 500, 521, 527`. The project's own comment at `SmatchetUI.cpp:1170` says the write was moved off the frame thread for this reason (#2145).
- Why: the RMW mutex and the cross-process file lock have no deadline, so one slow profile directory or a second Smatchet process freezes the frame. `SaveMcpWindowLayoutDebounced` also writes on every open even when nothing changed (`static float s_infoH = quiet_NaN()`, `SmatchetMcpServerUi.cpp:54`) and every 350 ms during a splitter drag.
- Best fix: `smatchet::config_save::EnqueueTrackerConfig(d.cfg)` or `MarkPrefsDirty(d)` at the eight plain sites. For the two ordered sites add `EnqueueTrackerConfigThen(cfg, onWritten)` that posts the sync start to the UI thread. Ini: `SaveIniSettingsToMemory` + a fifth slot in ConfigSaveWorker.
- Already covered by: batch-38 (MainMenu sites; Theme, Density and Font since fixed, Read-Only not); `debt/2026-11-16-jira-site-switch-blocking-save` (the ordered one) · Effort: S (M for ini) · Risk: low · Test: count writes on the UI thread with the existing `UiThreadAffinity` hook in a UI scenario
- Preventing gate: lint: `ConfigManager::Save(` and `(Save|Load)IniSettings(To|From)Disk` in `src/Ui/` need a marker with a reason; add `WarnIfOnUiThread` to `ConfigManager::Save`

#### UIB-08 A throw from a worker launch escapes `Draw` and ends the app; most launch sites ignore the helper written for it  [sev: HIGH] [class: safety]
- Evidence: unguarded `std::async` in the frame: `SmatchetAuditUi.cpp:91` and `SmatchetAutocompleteUi.cpp:672, 769` (zone A, same shape), `SmatchetUI_Catalog.cpp:113`, `SmatchetUserInfoUi.cpp:262, 341, 382, 419`; unguarded `app.LaunchBackgroundTask` (constructs a `std::thread`, `AppController.cpp:574`): `SmatchetQuickCreateIssueUi.cpp:377`, `SmatchetToolbarUi.cpp:291, 457, 764, 1093`, `SmatchetPreferencesUi.cpp:1237`, `SmatchetPreferencesUi_Assistant.cpp:205`, `SmatchetUI_AppUpdate.cpp:223`. `AsyncLoadGatePure.h` documents the hazard (#2056), and `P4ClPreview.cpp:52-66` and `SmatchetProjectPicker.cpp:188-233` handle it. `Standalone/main.cpp:178-186` only rethrows; `:1147` shuts the app down.
- Why: `std::system_error` at thread exhaustion is a transient, retryable condition. Here it closes the standalone app, and in Unreal it crosses the C ABI (UIB-01). Most sites also set the in-flight latch before the launch (`vcsLoading_ = true` :250, `trackerAppendLoadInFlight_ = true` :453, `quickCreateCtxGenerating` :373).
- Best fix: make `LaunchBackgroundTask` return `bool` (false = not started, reason logged, never throws) and mark it nodiscard through a project macro; route the remaining `std::async` sites through `LaunchIntoSlot`. One place, all callers.
- Already covered by: nothing for the UI sites · Effort: M · Risk: low · Test: injectable thread factory in the launcher + a doctest per state machine
- Preventing gate: lint: `std::async(` in `src/Ui` only inside a `LaunchIntoSlot(` argument

#### UIB-09 In-flight latches are cleared only on the success path of the worker  [sev: MEDIUM] [class: correctness]
- Evidence: `SmatchetUI_AppUpdate.cpp:223-233` (`installerDownloadInFlight`), `SmatchetPreferencesUi.cpp:1237-1243` (`trackerPrefsTestInFlight`), `SmatchetToolbarUi.cpp:457-475` (`trackerAppendLoadInFlight_`), `SmatchetQuickCreateIssueUi.cpp:377-396` (`quickCreateCtxGenerating`): each clears its latch in a completion posted after the work. `AppController.cpp:576-592` catches a throw, logs "task abandoned" and never posts. The same `LoadPersistentViewsFromDisk` call is wrapped in try/catch at `SmatchetToolbarUi.cpp:766-776` and not at :458.
- Why: one `bad_alloc` or `json::exception` leaves "Downloading installer...", "Testing..." or an empty tracker toolbar until restart (or until the window closes).
- Best fix: generalise `SubmitPendingActionAsync` (`PendingActionSubmitAsync.h:52-85`, which gets this right) to `RunThenApply(threading, work -> Result<T>, apply)`: always posts exactly one completion, an error one on a throw. Move the four sites.
- Already covered by: nothing (batch-33/38 list the create latches, since fixed) · Effort: M · Risk: low · Test: `RunThenApply` doctest with a throwing work function
- Preventing gate: lint: `PostCompletionToMainThread` inside a `LaunchBackgroundTask` lambda outside `RunThenApply` needs a marker

#### UIB-10 Changelist hover starts an uncancellable `p4` process per row, with no limit  [sev: MEDIUM] [class: perf]
- Evidence: `P4ClPreview.cpp:117-131`: a new `cl` pushes the running fetch to `DetachedHoverFuts` and calls `StartDescribe` at once; `:52-56` passes no cancel token. The callers' `ImGuiHoveredFlags_DelayShort` (`SmatchetUserInfoUi_Sections.cpp:121`, `AnnotateAnalysisUi_Window.cpp:504, 698`) is the only brake. `DrainForShutdown` (:174-197) waits up to `P4ProcessTimeoutMs + 10 s` (130 s by default) per future.
- Why: with a slow server, moving down a blame column stacks threads and p4 processes, and closing the app then waits for them.
- Best fix: one worker with a single "latest wanted CL" slot (coalescing), and the `smatchet::ui::CancelToken` that `P4ChangesForUser(..., cancel.Flag())` already accepts. Cancel in `DrainForShutdown` first, one shared deadline for all futures.
- Already covered by: CPP_CODE_AUDIT #30 (the exit wait only) · Effort: M · Risk: low · Test: pure latest-wins slot doctest
- Preventing gate: none

#### UIB-11 The offline-queue panel rebuilds, sorts and formats every row each frame, with no clipper  [sev: MEDIUM] [class: perf]
- Evidence: `SmatchetOfflineQueueUi.cpp:2165-2182` calls `BuildUnifiedOfflineRows` (copies payload, conflict JSON and error; `std::sort` :429) every frame, also before the empty check, although `queues` is an immutable `shared_ptr` snapshot. `:615-627` builds an `unordered_set` of all keys per frame. `:1229` draws all rows in a plain loop. Per row: `FormatEpochLocal` (strftime, :1191), `BuildPayloadPreview` twice, and `UnifiedOfflineLastErrorTooltip` built before the hover test (:1182). Hovering re-parses the JSON and converts ADF/HTML to Markdown each frame (:1102-1125).
- Why: O(rows x payload bytes) per frame, worst exactly when the user has been offline longest. A few hundred creates with descriptions break 6.94 ms.
- Best fix: `struct OfflineRowsView { shared_ptr<const OfflineQueueSnapshot> Source; vector<UnifiedOfflineRow> Rows; }` holding pointers into the snapshot plus precomputed display strings, rebuilt when `Source != queues` (the pattern in `SmatchetOfflineQueueUi_Account.cpp`); `ImGuiListClipper`; tooltip Markdown cached by row key.
- Already covered by: nothing · Effort: M · Risk: low · Test: perf scenario with 1,000 queued rows, plus a rebuild-count doctest
- Preventing gate: perf lane scenario "offline queue large"; lint: `for` over a `rows` vector between `BeginTable`/`EndTable` without a clipper needs a marker

#### UIB-12 The conflict resolver re-parses its JSON and copies its buffer every frame  [sev: LOW] [class: perf]
- Evidence: `SmatchetOfflineQueueUi.cpp:2096` `ParseConflictModalCtx(d.conflictContextJson)` on every open frame; `:1763` `HasConflictMarkers(std::string(d.conflictResolveBuf.data()), ...)` copies the whole text.
- Why: descriptions of tens of kB are parsed and copied 144 times a second while the user reads.
- Best fix: parse once at the open edge (:2067 already does) into a `ConflictModalCtx` kept in `ConflictResolverState`; recompute the marker flag only when `InputTextMultiline` returns true.
- Already covered by: nothing · Effort: S · Risk: low · Test: existing conflict UI tests · Preventing gate: none

#### UIB-13 The MCP panel and the new-issue row rebuild constant data every frame  [sev: LOW] [class: perf]
- Evidence: `SmatchetMcpServerUi.cpp:95-107` copies the activity log under its lock, joins it and copies it to scratch; `:142-150` rebuilds the info text; `GetMcpHttpTrafficEpoch()` (:112) is a ready change key and is used only for the flash. `SmatchetNewIssueDraftUi.cpp:1525, 1530` builds two `unordered_set<string>` per frame while a draft is open. `SmatchetUserInfoUi_Sections.cpp:96-124` draws VCS rows without a clipper, concatenating strings and scanning for issue keys per row; the activity list below it (:185) uses a clipper.
- Best fix: rebuild on epoch / catalog-pointer change; clipper for VCS rows.
- Already covered by: nothing · Effort: S · Risk: low · Test: n/a · Preventing gate: optional debug allocation counter per window, reported by the Performance window

#### UIB-14 `Views` file: load-change-save from the toolbar editor races the save worker and can revert the user's views  [sev: HIGH] [class: concurrency]
- Evidence: `SmatchetToolbarUi.cpp:1093-1098` loads the whole file, sets `ToolbarAppend`, and saves the whole file on a background task. `ConfigSaveWorker.cpp:277-281` does its own load-merge-save on another thread. Load and `WriteLayoutFile` (`ConfigManager_Views.cpp:399-403`) each take the mutex and file lock separately; nothing spans both. The worker merges toolbar changes back, the toolbar task merges nothing.
- Why: worker writes new views between the toolbar's load and save: the new or renamed view is gone from disk. The return value of the toolbar's save is ignored, so a refused or failed save looks like success.
- Best fix: `ConfigManager::UpdatePersistentViews(std::function<bool(PersistentViewsFile&)>)` holding an RMW mutex and one file lock across both halves; make `LoadPersistentViewsFromDisk` + `SavePersistentViewsToDisk` private to Config. The toolbar uses a `EnqueueToolbarAppend(key, buttons)` slot in the worker.
- Already covered by: historical batch-36 (`ConfigManager_Views.cpp`), recorded, still open in code · Effort: M · Risk: low · Test: two-thread doctest with a hook between load and save; add to TSan target
- Preventing gate: lint: `SavePersistentViewsToDisk(` outside `Config/` and `ConfigSaveWorker.cpp`

#### UIB-15 A translated string is used directly as a printf format  [sev: MEDIUM] [class: safety]
- Evidence: `SmatchetInput.cpp:169-172` `std::snprintf(message, sizeof(message), SmatchetLocalization::T("input.text_limit_message", "...%d characters..."), ...)`. `SmatchetLocalization.cpp:3592-3599` explains why this is forbidden: a locale file can carry `%s %s %n`, so `Format()` checks the specifiers first. This site skips it. `Format` itself (`SmatchetLocalization.h:50`) has no printf attribute, and the build sets no `-Wformat-nonliteral`, so none of its 153 callers in `src/Ui` is type-checked.
- Best fix: `Format("input.text_limit_message", "...", n)` here. Add `SMATCHET_PRINTF_ARGS(2, 3)` (GCC/Clang `__attribute__((format))`, empty on MSVC) to `Format` and to the `SmatchetLocalizedImGui` `Text*`/`SetTooltip` wrappers.
- Already covered by: CPP_CODE_AUDIT #7 fixed the other two sinks · Effort: S · Risk: low (new warnings will surface) · Test: `Format` guard test exists; add this key
- Preventing gate: `-Werror=format -Werror=format-nonliteral` in the Clang lane

#### UIB-16 `*A` Win32 path calls on UTF-8 or non-ACP paths: icons vanish and "Restart" fails  [sev: MEDIUM] [class: correctness]
- Evidence: `SmatchetImGuiFonts.cpp:85` `GetFileAttributesA(path)` is given the UTF-8 string built at :182-186, so a path with any non-ASCII letter is "not found". `SmatchetPreferencesUi_General.cpp:65` `GetModuleFileNameA` and `:111` `CreateProcessA`: characters outside the active code page become `?`. No manifest sets `activeCodePage` (grep over .rc/.manifest/CMake).
- Why: a user named "Константин" or "José" with a per-user install loses every Font Awesome glyph; the first one also cannot restart from Preferences.
- Best fix: one line first: an application manifest with `<activeCodePage>UTF-8</activeCodePage>` for the standalone exe (Windows 10 1903+). It does not help inside the Unreal editor or on older Windows, so also add `smatchet::win32::{Widen, FileExistsUtf8, ModulePathUtf8, SpawnDetachedUtf8}` and use the `W` calls.
- Already covered by: batch-38 (the font half), open · Effort: S · Risk: low · Test: doctest creating a file under a Cyrillic temp directory (Windows lane)
- Preventing gate: lint: ban `(GetModuleFileName|CreateProcess|GetFileAttributes|CreateFile|GetEnvironmentVariable)A\b` (11 more sites in Config, Diagnostics, ChildProcessSpawn, Standalone)

#### UIB-17 Two font pickers offer different lists, and three entries can never work  [sev: MEDIUM] [class: consistency]
- Evidence: `SmatchetUI_MainMenu.cpp:476-478` offers Calibri, Cascadia Code, JetBrains Mono; `GetFontFileName` (`SmatchetImGuiFonts.cpp:97-118`) maps none of them, so they always read "(not installed)" and fall back when picked. `SmatchetPreferencesUi_Local.cpp:35-38` has ten other names and calls the built-in font "Proggy (Clean/Default)" where the menu stores "Default" (:471), which Preferences then shows as index 0, "Segoe UI". `SmatchetUI.cpp:255` reloads at 16.0f; `SmatchetUI_MainMenu.cpp:473, 490` and `SmatchetPreferencesUi_Local.cpp:51` reload at `FontSizePt`, on top of `FontGlobalScale = FontSizePt/16` (`SmatchetUI.cpp:268-272`).
- Why: a dead choice, a wrong current value, and a font size that is one thing after a pick and another after a restart (the visual size itself is UNVERIFIED without a run; the differing arguments are not).
- Best fix: one `kUiFonts[] = {id, label, regular, bold, italic, boldItalic}` table in a pure header used by both pickers and the loader; always request `SmatchetDefaults::kFontSizeDefaultPt`; cache availability on menu open (now one `stat` per font per frame, :484).
- Already covered by: nothing · Effort: S · Risk: low · Test: doctest: every offered id resolves; legacy ids migrate · Preventing gate: that test

#### UIB-18 A font reload reads and builds every font on the frame/RHI thread  [sev: MEDIUM] [class: perf]
- Evidence: `SmatchetCheckAndApplyFontReload` (`SmatchetImGuiFonts.cpp:622-655`) calls `SmatchetApplyImGuiFont`, which opens the body TTF twice, two symbol fonts, Font Awesome twice and the style variants through `AddFontFromFileTTF` (:281, 299, 332, 341, 480, 489, 497), and walks all ranges with `AddRemapChar` for the redaction font (:351), which only a bug-report screenshot uses. Hosts call it at frame start (`SmatchetImGuiHost.cpp:738`). `SmatchetCjkFonts.cpp:95` already reads its files on a worker.
- Best fix: extend the CJK reader into a `FontByteCache` that loads all files off-thread, then `AddFontFromMemoryTTF` with `FontDataOwnedByAtlas=false`; build the redaction font on first use.
- UNVERIFIED: `ImGui_ImplDX12_InvalidateDeviceObjects()` at :739 runs with GPU frames possibly in flight; the vendored backend source is not on this machine.
- Already covered by: `debt/2026-12-29-imgui-dx12-texture-upload-waits-without-limit` (related) · Effort: M · Risk: med · Test: UI scenario timing a font switch · Preventing gate: `WarnIfOnUiThread` in the file reader

#### UIB-19 Tracker credentials pass through fixed `char[]` buffers that truncate in silence, then are saved  [sev: MEDIUM] [class: correctness]
- Evidence: `SmatchetUiSession.h:882-931` (21 buffers, tokens `[512]`, domain/email `[128]`); `SmatchetPreferencesUi.cpp:140-148` `CopyStringToBuffer` returns void and cuts at N-1; seeded at :370-392, compared at :1381-1400, written back to config at :1114-1125. `CredentialSecretInput` (:586-591) is `InputText` with the fixed size, so a longer paste is cut with no message.
- Why: a token of 512+ bytes set by CLI, MCP or by hand makes the page permanently "changed", and Save & Sync overwrites it with a cut one. The project's own `SmatchetInput::Text(std::string&)` announces cuts and has no such limit. Buffers are never wiped either; `AssistantPrefsBuffers s_bufs` (`SmatchetPreferencesUi_Assistant.cpp:57-77, 714`) keeps three provider keys for the process lifetime.
- Best fix: `TrackerCredentialDraft` of `std::string` fields, `SmatchetInput::Secret(std::string&)`, wipe on window close with a non-elidable `SecureClear`. Delete two of the three copies of the helper (`SmatchetPreferencesUi.cpp:140`, `SmatchetViewsDashboardUi_detail.h:147` which returns bool, `AnnotateAnalysisUi_Internal.h:200`).
- Already covered by: batch-33 (`SmatchetPreferencesUi.cpp`, another field, same cause) · Effort: M · Risk: med (credentials path) · Test: round-trip a 2 kB token through load, no edit, save
- Preventing gate: lint: new `char \w+Buf\[` in include/Ui and src/Ui, ratchet from today's count

#### UIB-20 180 mutable static variables hold UI state outside the session  [sev: MEDIUM] [class: maintainability]
- Evidence: a scripted count over my .cpp files gives 49 function-local and 131 file-scope mutable statics (approximate, regex based; test-only ones included). Top files: `SmatchetNewIssueDraftUi.cpp` 30 (:61-199), `SmatchetQuickCreateIssueUi.cpp` 22, `SmatchetImGuiFonts.cpp` 17, `SmatchetOfflineQueueUi.cpp` 13 (:604, 653, 1304-1327), `SmatchetPreferencesUi.cpp` 9.
- Why: half of the new-issue draft is in `g_ui`, half in `s_row*`; nothing resets the second half together with the first, which is why the history review keeps finding draft-lifetime bugs there (batches 33 and 38: twelve findings on this one file). A second host or a re-created one inherits all of it. `SmatchetUI.cpp:467, 666` "installed once" flags gate handlers that belong to one `AppController` (`app.SetOpenFilePathsHandler`): a second controller never gets a file dialog.
- Best fix: see the decomposition proposal: move each cluster into the state struct it belongs to. Handler-installed flags become members of the object the handler is installed on.
- Already covered by: nothing · Effort: L, incremental · Risk: med · Test: `NewIssueDraftState{}` equals the state after close (doctest)
- Preventing gate: ratchet: count of mutable statics per TU, down only (the gate style of `app-controller-fan-in`)

#### UIB-21 `SmatchetUiSession.h`: 1,770 lines, 55 includes, 224 includers, and disk work in inline functions  [sev: MEDIUM] [class: build]
- Evidence: `wc`/`grep` counts; about 45% of the lines are comments, much of it change history. `KickCachedProjectsRead`/`PollCachedProjectsRead`/`RefreshCachedProjectsSnapshotOnOpen`/`RequestForgetCachedProject` (:1684-1760) start `std::async` file work inline in the header. Stale text: "End-of-frame coalesced ConfigManager::Save" (:1662) and `MarkPrefsDirty` doc describe a synchronous save that is now queued; the comment near :807 says "worker thread is detached". 16 `requestX...Focus` flags, 2 with a separate retry counter (:621-737).
- Why: any new field or include rebuilds most of the UI and its tests; the struct has no cohesion, so a reader cannot tell which fields change together.
- Best fix: proposal below. First step costs an hour: the four functions go to `SmatchetCachedProjects.cpp`.
- Already covered by: PRIOR theme 2 says no plan exists · Effort: L · Risk: low per step · Test: compile + `UiSessionDeclaration.test.cpp`
- Preventing gate: ratchet on `#include` count and line count of this header (down only)

#### UIB-22 `UiDrawSession& d` is passed around while the body uses the global  [sev: MEDIUM] [class: maintainability]
- Evidence: 447 lines in 71 files under Source mention `g_ui`; `SmatchetUI.cpp` alone has 198. `SmatchetUI.cpp:214-217` "(void)d; // body operates on the g_ui singleton directly". Callbacks launched with `&d` finish on `g_ui` (`SmatchetPreferencesUi.cpp:1224` vs `:1240`), and `SmatchetQuickCreateIssueUi.cpp:377-395` captures `&d` across threads, which is safe only because `d` is always the global.
- Why: the parameter promises something false; a second session, a test session or per-host state would silently corrupt the global one.
- Best fix: mechanical `g_ui` -> `d` inside functions that receive `d`; completions take the session from `app`/`SmatchetUI` at apply time. Then `extern g_ui` only in the host layer and Commands.
- Already covered by: PRIOR theme 2 (counted, no plan) · Effort: M · Risk: low · Test: UI tests with a second `UiDrawSession` · Preventing gate: ratchet on `\bg_ui\b` count

#### UIB-23 Memo keys on raw addresses can match a different catalog  [sev: LOW] [class: correctness]
- Evidence: `SmatchetAutocompleteUi.cpp:494` compares `jqlNameRewriteCatalogData` (`const void*`, `SmatchetUiSession.h:453`); `SmatchetViewsDashboardUi.cpp:408-417` stores `catalog.get()` in a static after the `shared_ptr` is gone. Both add the size, nothing else.
- Why: a freed catalog and its replacement of equal size can share an address, common with a same-size allocation right after a free; the query then shows names or an error for the previous catalog.
- Best fix: keep the `shared_ptr<const vector<TrackerField>>` itself as the key (pins the address), or a catalog revision number. The codebase already has `detail::Revisioned<T>` (`SmatchetProjectPicker.h`).
- Already covered by: nothing · Effort: S · Risk: low · Test: doctest on the key type · Preventing gate: lint: `static const void*` / `const void* .*Data` in Ui

#### UIB-24 Writing through `const_cast<char*>(s.c_str())`  [sev: LOW] [class: correctness]
- Evidence: `SmatchetInputPure.h:20-23` `GrowStringForEdit` returns `const_cast<char*>(s.c_str())` for ImGui to write into and says C++14 needs it; `SmatchetInput.cpp:47`; `SmatchetOfflineQueueUi.cpp:1914, 1924, 2009` pass a const string's storage to `InputText` with ReadOnly.
- Why: modifying the array through `c_str()` is undefined ([string.accessors]); `&s[0]` is the defined C++11/14 way. It works on all three standard libraries today, so LOW.
- Best fix: `return &s[0];` and one `SmatchetInput::ReadOnlyText(label, const std::string&)` so the cast lives in one place. While there: `BuildPayloadPreview` (`SmatchetOfflineQueueUi.cpp:83-99`) cuts at a byte and can split a UTF-8 character; use `TruncateUtf8WithEllipsis`.
- Already covered by: nothing · Effort: S · Risk: low · Test: existing input tests · Preventing gate: lint `const_cast<char*>(.*c_str` = 0

#### UIB-25 Font state is guarded by a mutex that covers two of its nine variables  [sev: LOW] [class: consistency]
- Evidence: `SmatchetImGuiFonts.cpp:217` "Thread-safe state for font hot-reloading"; the mutex covers name/size. `g_InjectedFontBytes`, `g_PendingInjectedFontBytes`, `g_HasPendingInjectedFontBytes`, `g_PreviewFonts` (:238-248) are plain. The comment at :205-208 says a reload "may run on a worker", while :655 applies it to the live ImGui context.
- Best fix: state the real contract (requests from any thread, apply on the ImGui thread), put requests in one struct under the mutex, everything else UI-thread-only with `UiThreadAffinity::WarnIf...`; drop the atomic.
- Already covered by: CPP_CODE_AUDIT #28 (dangling part, fixed) · Effort: S · Risk: low · Test: n/a · Preventing gate: none

#### UIB-26 Header hygiene in include/Ui  [sev: LOW] [class: consistency]
- Evidence: 157 headers use `#pragma once`, 31 use include guards. `SmatchetGridUiSupport.h:4` pulls `LocalCacheManager.h` (persistence) into a UI header. Three `*Pure.h` files include `ConfigManager.h` (`CommentTemplateListPure.h:5`, `McpServerInfoTextPure.h:14`, `PaneBackendTargetsPure.h:12`), so "pure" tests compile the config stack. `P4ClPreview.h:4`, `SmatchetUserInfoUi.h` likewise. ForTest functions compiled into the product: `SmatchetOfflineQueueUi.cpp:2152-2163` and `s_heldRowsDrawn` (`SmatchetOfflineQueueUi_Actions.cpp:47`), while other files gate theirs with `SMATCHET_BUILD_UI_TESTS`.
- Best fix: pick `#pragma once`, convert with a script; split plain config structs into `Config/ConfigTypes.h`; gate the test hooks.
- Already covered by: nothing · Effort: M · Risk: low · Test: build · Preventing gate: lint: guard style; `*Pure.h` include allow-list; `ForTest(` in src/ only under the macro

#### UIB-27 Small C-ABI points  [sev: LOW] [class: consistency]
- Evidence: `SmatchetImGuiHostC_Diagnostics.cpp` build tag uses `__DATE__`/`__TIME__` and a hand-bumped version, so builds are not reproducible; `SmatchetImGuiHostC.h` declares `SmatchetHost_Create()` without `(void)`, which in C is an unprototyped function; `SmatchetImGuiHost.cpp:1385` casts any `int` to `SmatchetRendererBackend`; `:834` keeps a function-static timer shared by all hosts.
- Best fix: git hash from CMake, `(void)`, range-check enums and return an error, move the timer into Impl. Compile the header once as C in a test TU.
- Already covered by: nothing · Effort: S · Risk: low (symbols unchanged) · Test: `tests/.../host_c_abi.c` compile test · Preventing gate: that test

### Systemic themes
- The right helper exists (`LaunchIntoSlot`, `SubmitPendingActionAsync`, `EnqueueTrackerConfig`, `SmatchetInput`, snapshot-identity rebuild, `LookupHost`), but nothing forces its use, so each fix protects one call site and the next copy regresses.
- Async work in the UI has four idioms (raw `std::async`, slot helper, background task + posted completion, task + mutexed state). They differ exactly on the failure path.
- Exceptions are a normal outcome to the author and an app exit to the frame loop. No panel-level containment exists: one bad window ends the session.
- State is split between `g_ui`, file statics and function statics, by accident of who wrote it. Lifetime bugs in drafts follow from that.
- "Per frame" is treated as free when data is in memory. Queue panel, resolver, MCP panel, menus rebuild strings from unchanged snapshots.
- The Unreal host has weaker guarantees than the standalone app (no exception barrier, no teardown after failed init, exe-dir assets).
- Comments record history and issue numbers; several contradict the code beneath them.
- The earlier review's findings are recorded in a jsonl file with no owner or status. Five of mine were already there.

### Things that are good and must be preserved
- Offline queues published as immutable snapshots: no SQLite in a frame.
- `ShutdownCancelGate` declared last, with generation counters: the User Info window is the model for async windows.
- Deferral latches at the top of Draw for view create/delete, and the joined pool with the teardown drain.
- Live-handle set in the C ABI and paired `ReleaseCommandResultJson`.
- `Format()`/`TranslateSourceAsFormat()` specifier matching, bounded JSON parsing, UTF-8-aware cuts in `SmatchetInput`.
- Decision logic in small tested headers, separate from drawing.

### UiDrawSession decomposition proposal
Clusters found (header lines): preferences + probe + credentials (544-625, 870-931); window flags (621-737); assistant (732-855); catalog and connectivity futures (857-888); views editor, dashboard, drafts (992-1170); grid panes and edit pipeline (1172-1385); update, bulk, attachments (1395-1515); host requests (1525-1576); bug report (1581-1606); quick create (1607-1630); conflict resolver (531-537).
Each step is one PR, compiles alone, changes no behaviour, and leaves `UiDrawSession` as the owner.
1. Move the four inline cached-projects functions to a .cpp; drop the includes only they need.
2. Leaf windows, held by value, mechanical rename `d.bugReportX` -> `d.bugReport.X`: `BugReportState`, `QuickCreateState` (+22 statics), `AboutState`, `AuditTrailState`, `BulkImportState`, `BulkExportState`, `AppUpdateState`. Each gets its own header and a `Reset()`.
3. `ConflictResolverState` absorbs the `g_conflict*` statics; `NewIssueDraftState` absorbs the 30 `s_*` ones. Highest value, do them right after the pattern is proven. Test: default state equals state after close.
4. `struct WindowToggle { bool Show; bool FocusRequested; int Retries; }` indexed by an enum; `ServiceDockedFocusRequest` takes the struct. Removes 16 latches and lets menu, commands and layout reset iterate.
5. `HostRequests` (fullscreen, resize, screenshot, redaction, clear colour): the only part the hosts read, so Standalone and the plugin include a 40-line header instead of this one.
6. Large clusters as `std::unique_ptr<...>` with forward declarations: `PreferencesState` (with `TrackerCredentialDraft` strings, UIB-19), `AssistantState`, `ViewsEditorState`, `GridEditPipelineState`. This is the step that cuts rebuilds; measure before and after.
7. Replace `g_ui` by `d` where `d` is a parameter; make the session a member of `SmatchetUI`; commands reach it through one accessor; host destroy resets it (closes UIB-06).
Order reasons: 1-2 are risk-free and set the pattern, 3 removes real bugs, 4-5 shrink the coupling to hosts and commands, 6 pays the build time, 7 needs all others.
Rules while it runs: no new top-level field in `UiDrawSession` (ratchet on field count), no per-frame cost (one pointer hop per window, not per cell), futures stay after the data they fill so destruction order holds, and `DrainUiDrawSessionFuturesBeforeAppTeardown` calls one `Drain()` per state struct.

## Zone PLT — Hosts and build

_Zone report header: PLT audit — Standalone, Mobile, Unreal plugin, build, C++ CI (HEAD a6ca5ae)_

### Coverage
- deep-read: Source/Standalone/{main, StandaloneAppBootstrap, StandaloneBoot_detail, SmatchetCrashHandler, Dx12Bootstrap, CliSpawn, CliSpawnExit, CliArgs, CliArgCoercion, CliCommandRunner, CliDispatch, CliHelpAndAttach}; all Source/Mobile/Android/*.cpp + both Java classes + manifest + app/build.gradle; Unreal plugin Build.cs, module, both render backends, view extension, command bridge, log tail, context collector; first ~60% of InputProcessor and ~50% of ConsoleCommands; CMakeLists.txt, cmake/*.cmake, Source/*/CMakeLists.txt, .clang-tidy/.clangd/.clang-format, CMakePresets.json (cache vars)
- partially read: Core/src/Ui/SmatchetImGuiHost.cpp (l.280-1100, 1140-1390), CrashSink.cpp, Logger.{h,cpp}, ConfigSaveWorker.cpp shutdown
- grep-only: workflows (build-and-test, sanitizer/tsan/fuzz/coverage/release/dep-cve), tests/CMakeLists.txt, run_cppcheck.py, StandaloneTouchBridge, CliEnvelope, build.sh
- Nothing was built or run. Items that depend on UCRT, ART or UE runtime behaviour are marked `VERIFY-ON-TARGET`: the code facts are confirmed, the platform reaction is from documentation knowledge.

### Findings — code

#### PLT-01 MSVC SEH filter eats every C++ exception from Draw, then `std::exit(1)` with live threads  [sev: HIGH] [class: correctness]
- Evidence: `Source/Standalone/main.cpp:194-196` — "`} __except (smatchet::SmatchetCrashSehFilter(GetExceptionInformation())) { … std::exit(1);`"; `SmatchetCrashHandler.cpp:297-300` returns `EXCEPTION_EXECUTE_HANDLER` unconditionally; `main.cpp:178-186` inner try/catch only rethrows.
- Why it is wrong: C++ exceptions are SEH code 0xE06D7363 on MSVC, so the outer frame-loop `catch (...)` (`main.cpp:1147`, issue #3325) can never see one thrown by Draw. `what()` is lost, ShutdownApplication (last config/layout/offline queue flush) is skipped, and `std::exit` runs static destructors (Logger, ConfigManager, g_ globals) while workers still run: a second crash on top of the first. Behaviour differs from clang/Linux, where the outer catch works.
- Best fix: in the filter return `EXCEPTION_CONTINUE_SEARCH` when `ExceptionRecord->ExceptionCode == 0xE06D7363`; for real SEH write marker + dump, then `TerminateProcess`/`_exit`, never `std::exit`. Delete the no-op inner try/catch. Make the filter decision a pure function (`ClassifySehCode(uint32_t)`).
- Already covered by: nothing (#3325 assumed the exception arrives)
- Effort: S · Risk: low · Test: pure test on ClassifySehCode + a Windows death test that throws from a scenario Draw and asserts what() in the crash record
- Preventing gate: lint rule `std::exit` outside main() in Source/Standalone and Source/Core

#### PLT-02 Android: no thread ever calls DetachCurrentThread; ART aborts when an attached native thread exits  [sev: HIGH] [class: correctness] VERIFY-ON-TARGET
- Evidence: attaches at `Source/Mobile/Android/SmatchetAndroidImeBridge.cpp:98`, `SmatchetAndroidSecretBridge.cpp:102`, `android_main.cpp:462`, `:503`; repo-wide grep for `DetachCurrentThread`: 0 hits. Comment `SmatchetAndroidSecretBridge.cpp:~97` says "both the boot thread and the save worker live for the whole process".
- Why it is wrong: both do exit. `android_main` returns on `destroyRequested` (`android_main.cpp:975`) and the config-save worker is joined in shutdown (`ConfigSaveWorker.cpp:537`). JNI requires detach before thread exit; ART logs once and then `LOG(FATAL)`s. Every activity destroy therefore ends in a process abort, possibly in the middle of TeardownAll (when the save worker exits). PLT-03 makes activity destroy an everyday event.
- Best fix: one `JniEnvScope`/`AcquireJniEnv(vm)` helper that attaches and registers a `pthread_key_create` destructor (or a `thread_local` guard) calling `DetachCurrentThread`; replace the four hand-copied GetEnv/Attach blocks.
- Already covered by: nothing; the emulator smoke never destroys the activity
- Effort: S · Risk: low · Test: emulator smoke step `settings put system font_scale 1.3` + `am force-relaunch`/back, then grep logcat for `Fatal signal` and a fresh boot
- Preventing gate: lint rule: `AttachCurrentThread` allowed only in the helper TU

#### PLT-03 Android manifest omits config changes the native host claims to handle  [sev: HIGH] [class: correctness]
- Evidence: `AndroidManifest.xml:36` `configChanges="orientation|keyboardHidden|screenSize|screenLayout|density|uiMode"`; `android_main.cpp` OnConfigChanged: "a runtime \"Font size\" change lands here with the density bucket unchanged".
- Why it is wrong: `fontScale`, `smallestScreenSize`, `keyboard`, `navigation`, `locale|layoutDirection` are missing, so those changes destroy and recreate the activity instead of delivering CONFIG_CHANGED. The font-scale branch is unreachable in practice, and split-screen/fold/ChromeOS resize (smallestScreenSize), a bluetooth keyboard or a language switch restarts Core in the same process (static ConfigManager, g_ui, Logger survive) or aborts it (PLT-02).
- Best fix: add `fontScale|smallestScreenSize|keyboard|navigation|locale|layoutDirection`; keep activity recreation working anyway.
- Already covered by: nothing · Effort: S · Risk: low · Test: Robolectric/manifest test asserting the set; emulator font-scale step
- Preventing gate: manifest assertion in the mobile-android-apk job

#### PLT-04 Unreal C ABI: exceptions can escape BeginFrame/DrawUI/RenderDrawData/Tick into engine code  [sev: HIGH] [class: safety]
- Evidence: `Source/Core/src/Ui/SmatchetImGuiHost.cpp:1366-1386` and `:1350` wrappers call straight through with no try; own comment at ~l.609: "an escaping exception is undefined behaviour". `Initialize` guards only plugin/app init (`:614-623`); `ConfigManager::Load()` and `initImGuiContextAndBackend` run outside that try. `BuildingFrame`/`RenderingDraw` (`:167`,`:175`) are set by `exchange(true)` and cleared by hand at the end.
- Why it is wrong: any throw from SmatchetUI::Draw, a plugin OnDraw, or an offline replay tick (std::bad_alloc, nlohmann type_error, std::system_error) unwinds through UE frames compiled without EH on the RHI thread and kills the editor with the user's unsaved level. If something above did catch it, the un-cleared flag would block the overlay for good.
- Best fix: a `template <class F> auto GuardAbi(const char* fn, F&& f, R fallback) noexcept` around every `SmatchetHost_*` body: log, store LastInitError, set a terminal "host faulted" flag that hides the UI, return fallback. RAII for the two flags. Declare the C functions `noexcept`-equivalent in the header comment.
- Already covered by: partially (`:614` init only) · Effort: M · Risk: low · Test: fault-injection command that throws in Draw; assert host reports faulted and process lives
- Preventing gate: lint: every function in the `extern "C"` block must open with GuardAbi

#### PLT-05 Crash handlers installed once on the main thread are per-thread on MSVC, and SIGSEGV hides the real context  [sev: HIGH] [class: correctness] VERIFY-ON-TARGET
- Evidence: `SmatchetCrashHandler.cpp:287-293` SetUnhandledExceptionFilter + `std::set_terminate` + `std::signal(SIGSEGV/ABRT/FPE/ILL)`; `SignalHandler` `:207` writes a *synthetic* dump then `std::_Exit(2)`.
- Why it is wrong: (a) UCRT keeps terminate handlers and SEGV/FPE/ILL actions per thread, so an uncaught exception on a worker never reaches TerminateHandler and its what() is not recorded, only "SIGABRT". (b) On the main thread the CRT's `_seh_filter_exe` dispatches an access violation to the SIGSEGV handler before the top-level filter, so the dump has no real exception record or fault context.
- Best fix: on Windows do not install SEGV/FPE/ILL signals (the UEF covers all threads); keep SIGABRT. Install the terminate handler in the one thread-entry wrapper used by every worker (no raw std::thread bodies).
- Already covered by: nothing · Effort: M · Risk: med · Test: crash-matrix CLI scenario (throw/AV/abort x main/worker) asserting marker text and dump exception stream
- Preventing gate: extend no-detach lint: `std::thread` only through the wrapper

#### PLT-06 Fail-fast paths leave no marker; no guard for stack overflow  [sev: MEDIUM] [class: correctness]
- Evidence: grep for `_set_invalid_parameter_handler`, `_set_purecall_handler`, `SetThreadStackGuarantee`, `sigaltstack` in first-party code: 0. POSIX path uses plain `std::signal` and `_Exit(2)` (`SmatchetCrashHandler.cpp:207`).
- Why it is wrong: invalid-parameter and purecall go to `__fastfail`, bypassing the UEF, so the next boot reports nothing. A stack overflow handler has no stack to run on. On Linux `_Exit(2)` suppresses the core dump.
- Best fix: install both CRT handlers (they write marker + dump), `SetThreadStackGuarantee(64K)` in the thread wrapper; on POSIX `sigaction(SA_SIGINFO|SA_ONSTACK|SA_RESETHAND)` + `sigaltstack`, then re-raise. Consider WER LocalDumps registration by the installer for `__fastfail`/CFG kills.
- Already covered by: nothing · Effort: M · Risk: med · Test: as PLT-05 matrix · Preventing gate: crash matrix in CI

#### PLT-07 Narrow Win32 APIs and no application manifest: non-ASCII user names/paths and >260 paths break  [sev: HIGH] [class: correctness]
- Evidence: `main.cpp:337`, `StandaloneAppBootstrap.cpp:128`, `CliCommandRunner.cpp:317` `GetModuleFileNameA`; `SmatchetCrashHandler.cpp:82,250` and `CrashSink.cpp:211` `CreateFileA`; `CliHelpAndAttach.cpp:209`, `CliResultFileRead.h:37` `std::fopen`; `CliDispatch.cpp:271` `ifstream(logPath.c_str())`; `StandaloneBoot_detail.cpp:246` `stbi_write_png(path.c_str())`; but `StandaloneBoot_detail.cpp:92` reads the ANSI argv as `u8path(dbPath)`. `smatchet.rc.in` has icon + VERSIONINFO only; no `activeCodePage` anywhere.
- Why it is wrong: ACP bytes and UTF-8 bytes are mixed. On a Greek or Japanese profile path the data dir, DB path, crash marker, instance.json and screenshots resolve to mojibake or fail to open. MAX_PATH truncation is accepted silently.
- Best fix: embed a manifest with `activeCodePage=UTF-8`, `longPathAware`, `dpiAwareness=PerMonitorV2`, supportedOS. That makes every `*A` call and argv/getenv UTF-8 on Win10 1903+ in one change. Then converge on one `os::ExePathUtf8()` leaf and wide `CreateFileW` in the crash path (precomputed wide buffers). The Unreal plugin has the engine's manifest, so Core must still use wide APIs.
- Already covered by: Issue #3029 partly · Effort: S for the manifest, M for the cleanup · Risk: med (existing configs under ACP-named dirs need a one-time probe) · Test: CI lane that runs the shipped exe from `C:\tmp\Ünïcødé 日本`
- Preventing gate: ban list `GetModuleFileNameA|CreateFileA|getenv(|fopen(` outside one os leaf, baseline ratchet

#### PLT-08 `HandleFullScreenToggle` dereferences unchecked GLFW results  [sev: MEDIUM] [class: safety]
- Evidence: `main.cpp:669-671` — "`const GLFWvidmode* mode = glfwGetVideoMode(mon); glfwSetWindowMonitor(window, mon, 0, 0, mode->width…`"
- Why it is wrong: GLFW returns NULL with no monitor (RDP disconnect, undock, headless); F11 then crashes. Config is already flipped to FullScreen, so it persists.
- Best fix: null-check both; revert the flag and LOG_WARN; prefer the monitor the window is on. Effort: S · Risk: low · Already covered by: nothing · Test: pure helper `ResolveFullscreenMode(mode*)` · Preventing gate: clang-tidy bugprone + analyzer NullDereference

#### PLT-09 Two hand-synced boot + frame loops with drift  [sev: MEDIUM] [class: maintainability]
- Evidence: `main.cpp:176-200` vs `StandaloneAppBootstrap.cpp:178-195`; the latter's handler is "`__except (EXCEPTION_EXECUTE_HANDLER) { LOG_ERROR(…); std::terminate();`" with no dump; it calls only InstallSelfDumpProvider (`:548`), never InstallCrashHandlers (`main.cpp:411`). Deviation at `:289` accepts the clone until 2027-06-30.
- Why it is wrong: the ephemeral/CLI path (used by the UI tests and `--spawn`) crashes without marker or dump; also lacks iconified wait, focus signal, redaction font and live GL vsync. The test rig therefore exercises a different loop from the shipped one.
- Best fix: `class StandaloneFrameLoop { Options }` shared by both; RAII `GlfwSession`, `ImGuiSession`, `RendererSession` replace the four manual teardown lists (`main.cpp:606-660` returns 1 after BootSetupImGui failure without glfwTerminate, and `--help` calls glfwTerminate with the ImGui backend live).
- Already covered by: SMATCHET_DEVIATION(duplication) · Effort: L · Risk: med · Test: existing bucket C/E through the shared loop · Preventing gate: duplication gate with the deviation retired

#### PLT-10 DX12 standalone: device loss is a dead window; HRESULTs ignored; waitable handle leaked  [sev: MEDIUM] [class: correctness]
- Evidence: `Dx12Bootstrap.cpp:342-352` "The window is no longer drawn; close and restart the app." (log only); unchecked `:268,:314,:525,:526,:566,:667,:668,:691`; `:158` "`HANDLE SwapChainWaitableObject = nullptr; // owned by the swapchain`" while Shutdown closes only FenceEvent (`:746`).
- Why it is wrong: a driver update or TDR leaves a frozen window with no message. A failed Close/Reset then executes a bad list. The latency waitable is the caller's to CloseHandle.
- Best fix: on loss tear down and re-create the bootstrap (ImGui 1.92 re-uploads textures) with a 3-tries backoff, then fall back to GL or a native MessageBox; a `HrOk(hr, what)` helper that latches DeviceLost; ComPtr-like UniqueHandle.
- Already covered by: nothing · Effort: M · Risk: med · Test: `ID3D12Device5::RemoveDevice()` behind a debug scenario · Preventing gate: C6031/`[[nodiscard]]`-style wrapper

#### PLT-11 Unreal overlay is built once per presenting top-level Slate window, with 3 frames of buffers  [sev: MEDIUM] [class: correctness] VERIFY-ON-TARGET
- Evidence: `SmatchetImGuiPluginModule.cpp:342-390` filters only `WindowType != Normal && != GameWindow`; every such window runs BeginFrame(size of that window) + DrawUI + RenderDrawData; `SmatchetImGuiRenderBackend_WinDx12.cpp:47` `NumFramesInFlight = 3`.
- Why it is wrong: with a floating Blueprint/asset window open, the whole UI (and app tick) runs 2+ times per engine frame and DisplaySize alternates, so docked layout re-flows. imgui_impl_dx12 rotates its vertex/index buffers per RenderDrawData, so N windows x 3 engine frames can overwrite buffers the GPU still reads.
- Best fix: latch one owner window (the one focused when the overlay was shown; re-pick when it closes) and ignore the others. Size buffers as frames x 1.
- Already covered by: nothing · Effort: M · Risk: med · Test: pure `OverlayWindowPicker` unit test · Preventing gate: manual UE checklist item

#### PLT-12 Unreal shutdown frees GPU objects without waiting for the GPU, heap before host  [sev: MEDIUM] [class: safety] VERIFY-ON-TARGET
- Evidence: `SmatchetImGuiPluginModule.cpp:242-251` FlushRenderingCommands → `RenderBackend->Shutdown()` (releases ImGuiFontSrvHeap) → `SmatchetHost_Destroy(Host)`.
- Why it is wrong: FlushRenderingCommands drains the render/RHI threads, not the GPU queue. The SRV heap, buffers and textures can be released while submitted lists reference them. The heap also dies before the host that holds its raw pointer (`SmatchetImGuiHost.cpp` RendererResource0).
- Best fix: enqueue `RHIBlockUntilGPUIdle` (UE: `ImmediateCmdList.BlockUntilGPUIdle()`), destroy host, then release the heap. Effort: S · Risk: low · Already covered by: nothing · Test: editor exit under the D3D12 debug layer · Preventing gate: none feasible in CI (no UE)

#### PLT-13 Host state shared by game and RHI threads without a lock  [sev: MEDIUM] [class: concurrency]
- Evidence: `SmatchetImGuiHost.cpp:410-424` SetInitOptions / SetRendererNumSrvDescriptors write `CachedOptions` (a plain struct, l.181) with only the OptionsSet flag atomic; reader is `Initialize(ImplData->CachedOptions…)` in BeginFrame on the RHI thread. Plugin publishes in two calls (`SmatchetImGuiPluginModule.cpp` ApplyInitOptions), so OptionsSet is already true before NumSrvDescriptors is set. `SmatchetImGuiRenderBackend_WinDx12.cpp:150-152` touches `ImGui::GetIO()` outside ImGuiMutex while input events mutate the same context on the game thread. `CachedColorFormat` is written on both threads.
- Best fix: one `SmatchetHost_SetInitOptionsV2(const SmatchetHostInitOptions* {size,…})` struct call under a mutex, copied out by BeginFrame; add `SmatchetHost_SetDrawSoftwareCursor`. A size-prefixed struct also replaces the 16-argument C function and gives ABI versioning.
- Already covered by: nothing (no TSan for this host) · Effort: M · Risk: low · Test: TSan unit on host options with a fake backend · Preventing gate: `GUARDED_BY` + -Wthread-safety on Impl

#### PLT-14 Hiding the overlay mid-frame skips ImGui::Render/EndFrame  [sev: LOW] [class: correctness]
- Evidence: `SmatchetImGuiHost.cpp` SetUiVisible(false) clears FrameActive from any thread; RenderDrawData returns early on `!FrameActive || !IsUiVisible()` after NewFrame already ran; SetCloseEmbeddedUiHandler calls it from inside Draw.
- Why it is wrong: the next NewFrame follows a frame never ended; asserts in Debug-lib builds ("Forgot to call Render() or EndFrame()"), stale input state otherwise.
- Best fix: a `FrameOpen` flag owned by the frame thread; always EndFrame it; apply the hide request at the next BeginFrame. Effort: S · Risk: low · Already covered by: nothing · Test: headless host test with null renderer · Preventing gate: same test

#### PLT-15 JNI calls not followed by exception checks  [sev: LOW] [class: safety]
- Evidence: `SmatchetAndroidImeBridge.cpp:135,139,159,181`; `android_main.cpp` CallBooleanMethod/CallFloatMethod check only the "method missing" branch.
- Why it is wrong: any Java throw stays pending and the next JNI call aborts (CheckJNI) or is UB. SecretBridge does it right.
- Best fix: `JniCall(env, …)` wrapper that checks/clears and logs once. Fold into the PLT-02 helper. Effort: S · Risk: low · Already covered by: audit #32 (Init only, fixed) · Test: Robolectric throw stub · Preventing gate: lint `->Call\w+Method(` only in the helper

#### PLT-16 Android process entry has no top-level catch; boot I/O is outside the try  [sev: MEDIUM] [class: correctness]
- Evidence: `android_main.cpp` BootCoreOnce: `ConfigManager::Load()` and CA extraction run before the `try {`; RenderOneFrame and `android_main` (l.952-988) have none. `cacert.pem` is rewritten with ios::trunc on every boot, close() result unchecked.
- Why it is wrong: a throwing config load bypasses the boot-error panel that exists for exactly this. An exception in Draw is a silent abort: no crash marker on Android. A full disk leaves a truncated CA file that is then installed as the trust anchor (all HTTPS fails).
- Best fix: move the whole boot body inside the try; reuse EndAfterFrameLoopException; write CA via the existing atomic FileIo helper and only when size/hash differs. Effort: S · Risk: low · Already covered by: nothing · Test: SurfaceBringUp-style host test with a throwing loader · Preventing gate: shared entry-point wrapper

#### PLT-17 Android package metadata is stale and hand-kept  [sev: MEDIUM] [class: build]
- Evidence: `app/build.gradle:93-94` `versionCode 1`, `versionName '0.6.7'` vs `CMakeLists.txt:54` `project(SmatchetApp VERSION 0.7.0 …)`; the manifest comment records that API 31+ device-to-device transfer is not excluded ("dataExtractionRules … not set here").
- Why it is wrong: bug reports carry the wrong version and an update cannot install over an equal versionCode. D2D transfer copies the DB and Keystore-sealed tokens that the new phone cannot open.
- Best fix: parse the CMake version in Gradle; versionCode = major*10000+minor*100+patch; add dataExtractionRules. Effort: S · Risk: low · Already covered by: epic #1018 mentions the D2D part · Test: APK job asserts `aapt dump badging` version · Preventing gate: same

#### PLT-18 CLI parsing is lenient three different ways  [sev: MEDIUM] [class: correctness]
- Evidence: `StandaloneAppBootstrap.cpp:305-345` ignores unknown flags and missing values; `:334`, `CliArgs.cpp:134,207,221`, `CliDispatch.cpp:162`, `CliEnvelope.cpp:73` `std::stoi` accept "80abc" / "30s" with no range check; `CliCommandRunner.cpp:338-343` "cmd" matches at any argv position (`--db-path cmd`); help text lists only 'Jira' or 'Plane'; `main.cpp:606-612` handles `--help` after creating window + GPU device; no AttachConsole, so a WIN32 exe prints help nowhere.
- Best fix: one table-driven parser (flag, arity, type, range, help) run first in main(), strict `ParseIntInRange(const char*, lo, hi, int&)` (strtol + endptr + errno), exit 2 with a message on unknown flags, AttachConsole(ATTACH_PARENT_PROCESS) for help/version.
- Already covered by: nothing · Effort: M · Risk: low (keep ignoring OS-injected `-psn`) · Test: table tests + a `fuzz_cli_args` target · Preventing gate: ban `std::stoi|atoi|atof` in first-party code (ratchet)

#### PLT-19 Test/bench hooks live in the shipping loop with unvalidated `atof`  [sev: LOW] [class: consistency]
- Evidence: `main.cpp:964` "`measureSecs = m ? std::atof(m) : 0.0;`", `:969` warm-up; plus SMATCHET_AUTORUN_SCENARIO.
- Why it is wrong: "nan"/"1e999" makes the loop never finish measuring; locale-dependent decimal point.
- Best fix: EnvDouble helper with finite + range check; put bench/autorun hooks in one `DevHooks` TU compiled out of publish presets. Effort: S · Risk: low · Already covered by: nothing · Test: EnvDouble unit · Preventing gate: as PLT-18

#### PLT-20 Spawn handshake: sleep polling, no child-liveness, port TOCTOU  [sev: MEDIUM] [class: concurrency]
- Evidence: `CliDispatch.cpp:82-104` loop with 250 ms sleep never looks at the child; `:146` "Bumped 15s → 30s post Phase D/E AI merges"; `:315-326` 250/500/150 ms sleeps ("flush"); `CliArgs.cpp:105` 500 ms; `CliSpawn.cpp:99-101` "Small TOCTOU race is acceptable".
- Why it is wrong: a child that dies in 100 ms costs the full 30 s; the fixed 150 ms flush delay is a race, not a barrier; the readiness probe sends the token to whichever process grabbed the port.
- Best fix: child binds port 0 itself and writes `{port,pid,nonce}` via temp + rename; parent waits on the process handle and the file with one deadline (`WaitForMultipleObjects` / pidfd+poll); result file also temp + rename, so its existence means complete.
- Already covered by: nothing · Effort: M · Risk: med · Test: spawn a stub that exits at once, assert < 1 s · Preventing gate: lint `sleep_for` in Source/Standalone (ratchet)

#### PLT-21 God-file split residue in the CLI  [sev: LOW] [class: maintainability]
- Evidence: identical include blocks incl. `#pragma comment(lib, "bcrypt")`, `<random>`, `<sys/random.h>` "spawn-token CSPRNG" in `CliArgs.cpp:26`, `CliCommandRunner.cpp:28`, `CliDispatch.cpp:26`, `CliHelpAndAttach.cpp:26` although the CSPRNG moved; hand-built `env["ok"]=false; env["error"]=…` beside `MakeErrorEnvelope` (e.g. `CliHelpAndAttach.cpp` RunCmdAttachDispatch does both); C4996 push/pop around getenv/fopen while `_CRT_SECURE_NO_WARNINGS` is target-wide (`Source/Core/CMakeLists.txt:378`).
- Best fix: include-what-you-use pass, one MakeErrorEnvelope overload with details, one `os::EnvUtf8`. Effort: S · Risk: low · Already covered by: duplication baseline · Test: existing CLI tests · Preventing gate: clang-tidy misc-include-cleaner (tidy ≥17) on Standalone

#### PLT-22 Withheld: security-sensitive, tracked privately as S-8  [sev: MEDIUM] [class: safety]
- Reported through the private route in `SECURITY.md`. The fix ships under wave S of the plan; details are published with the fix.

### Findings — build


#### PLT-23 Warning set is thin, uneven, and absent on several targets  [sev: HIGH] [class: build]
- Evidence: `CMakeLists.txt:465-505` MSVC `/W4` only; GCC/Clang `-Wall -Wextra -Wunused-function -Wunused-variable -Wunused-but-set-variable`. Comment "Omit -Wunused-parameter" is wrong: -Wextra turns it on. `smatchet_apply_strict_warnings` is called for 6 targets; not for SmatchetTests (tests/CMakeLists.txt has no call) nor SmatchetCore_PosixCheck (`Source/Core/CMakeLists.txt:452`). `SMATCHET_WARNINGS_AS_ERRORS` OFF for Android and posix-core-check (`CMakePresets.json:473,490`). Grep: no `/utf-8`, `/permissive-`, `/sdl`, `/analyze`, `/Zc:*`, `/Qspectre`, `-Wformat*`, `-Wshadow`, `-Wconversion`; `CMAKE_CXX_EXTENSIONS` unset, so GCC/Clang build gnu++14.
- Why it is wrong: the Python lint gates hand-check several things that compilers report for free. Without `/utf-8` string literals depend on the build machine's code page (the C5321 note at l.470 is a symptom). Without `/permissive-` MSVC accepts non-standard code that only clang lanes catch.
- Best fix (staged, each stage = own PR, report-only first):
  - S0 no expected noise: `/utf-8 /permissive- /Zc:__cplusplus /Zc:inline /Zc:throwingNew`, `CMAKE_CXX_EXTENSIONS OFF`, `-Wformat=2 -Wformat-security -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough -Wvla -Wdate-time`, `/we4263 /we4265 /we4264 /we4555 /we4905 /we4906 /we4928 /we5038 /we4296 /we4311 /we4287 /we4826`; apply to tests + PosixCheck; third party via SYSTEM includes + `/external:W0`.
  - S1 ratcheted: `-Wshadow` (/w14456-4459 are in /W4), `-Wold-style-cast` (Win32 macros noisy: use `-isystem`), `-Wcast-qual -Wcast-align -Wnull-dereference -Wextra-semi -Wduplicated-cond -Wlogical-op` (GCC), `/w14242 /w14254 /w14545-14549 /w14619 /w14640`.
  - S2 strict zones only: `-Wconversion -Wsign-conversion` (replaces the narrowing scan), `-Wthread-safety` after annotating one mutex wrapper type, `/analyze` nightly with `/analyze:external-`, `/sdl` in publish (overlaps /GS + format checks; also makes C4996 an error, so do PLT-21 first).
  - Runtime: `_GLIBCXX_ASSERTIONS` and `_LIBCPP_HARDENING_MODE=FAST` in all non-publish Linux/Android builds; `_ITERATOR_DEBUG_LEVEL=1` + `/D_CONTAINER_DEBUG_LEVEL=1` in the MSVC test preset (must also cover deps). /Qspectre: not warranted for a desktop client. /CETCOMPAT exists, OFF by default (`cmake/Hardening.cmake:33`): test on a CET machine, then turn on.
- Already covered by: narrowing gate (strict zone, develop post-merge only) · Effort: M (S0), L (S2) · Risk: low · Test: compile lanes · Preventing gate: `scripts/dev/test-build-warnings.sh` extended to assert the flag set per target (cmake-file-api)

#### PLT-24 Logger has no compile-time format checking  [sev: MEDIUM] [class: safety]
- Evidence: `Source/Core/include/Logger.h:45` `void Logf(LogLevel level, const char* fmt, ...);` no attribute; macros `:124-128`; Unreal `SmatchetConsoleLogf` and (Android) nothing else.
- Estimate (script over 2,136 single-expression LOG_* sites in Source, no build): 0 non-literal formats, 0 conversion/argument count mismatches, 0 `%d` given a bare `.size()`; ~48 `%l*/%ll*` sites whose argument type is not visibly long/long long (e.g. `AppController_LocalCacheDb.cpp:782-796` `%lld` with budgetSec, `OfflineQueueService.cpp:893,2250`): on LP64 `int64_t` is `long`, so expect ≤ ~50 -Wformat hits, most benign. The first enablement is cheap.
- Best fix: `#if defined(__GNUC__) || defined(__clang__)` `__attribute__((format(printf, 3, 4)))` (member function: `this` is 1, so fmt=3, args=4); MSVC `_In_z_ _Printf_format_string_ const char* fmt` (checked only under /analyze; clang-cl honours the attribute). Same for SmatchetConsoleLogf and any `*Logf`/`Format*` varargs helper. Longer term a variadic-template `Logf` that rejects non-trivially-copyable args, C++14-legal.
- Already covered by: nothing · Effort: S · Risk: low · Test: negative-compile test (`try_compile` expects failure with -Werror=format) · Preventing gate: `-Werror=format` in S0; lint that every `...` function carries the macro `SMATCHET_PRINTF_FORMAT(m,n)`

#### PLT-25 clang-tidy runs 3 checks; cppcheck is report-only  [sev: MEDIUM] [class: build]
- Evidence: `.clang-tidy` `Checks: '-*,clang-analyzer-deadcode.DeadStores,misc-unused-using-decls,misc-unused-alias-decls'`, `HeaderFilterRegex: ''`; `build-and-test.yml:3404` "cppcheck STEP below stays report-only BY DESIGN"; narrowing job (`:2908`) runs on develop after merge only; CodeQL alerts advisory.
- Best fix: add a blocking diff job using `clang-tidy-diff.py -p build/ninja-iter-clang` on the existing DB from high-integrity-narrowing, with a per-check count baseline in `docs/high-integrity/clang-tidy-baseline.md` handled like function-size-baseline (new > baseline = fail, shrink auto-ratchets). Stages (all C++14-safe):
  - T1 bugs: `clang-analyzer-*, bugprone-*` minus `easily-swappable-parameters, implicit-widening…, narrowing-conversions (own gate), exception-escape (enable later for noexcept/dtors)`; `cert-err34-c` (catches atof/atoi), `cert-err33-c, cert-flp30-c, cert-msc50/51, cert-oop54, cert-dcl58`; `misc-non-copyable-objects, misc-redundant-expression, misc-unconventional-assign-operator, misc-throw-by-value…`; `concurrency-mt-unsafe` (getenv/localtime/strerror).
  - T2 perf: `performance-*` (for-range-copy, move-const-arg, unnecessary-value-param, inefficient-string-concat, noexcept-move).
  - T3 guidelines: `cppcoreguidelines-{special-member-functions, virtual-class-destructor, slicing, init-variables, pro-type-member-init, prefer-member-initializer, interfaces-global-init}`; `google-explicit-constructor`; `modernize-{use-override, use-nullptr, use-equals-default, make-unique}` (nothing requiring C++17: exclude use-nodiscard, concat-nested-namespaces, use-string-view).
  - T4 readability subset: `container-size-empty, redundant-*, misleading-indentation, else-after-return` (no), `function-cognitive-complexity` 40 in place of the branch-count script.
  - HeaderFilterRegex `Source/(Core|Standalone|Mobile)/(?!ThirdParty)`; the file must keep to keys clang-tidy 18 knows (its own comment).
- Also `.clangd` `CompilationDatabase: build/ninja-debug` names a directory no preset creates (presets: ninja-debug-msvc / ninja-debug-clang), so editors get no flags. Use a `compile_commands.json` link written by build.sh.
- Already covered by: nothing · Effort: M · Risk: low · Preventing gate: this is the gate

#### PLT-26 Sanitizer and compiler-matrix gaps  [sev: MEDIUM] [class: test]
- Today: PR blocking: sanitizer-asan (MSVC ASan, Whisper+Lua off), sanitizer-ubsan-pr (clang ASan+UBSan); both downgradeable by an out-of-band label (`build-and-test.yml:2621,2638,2770`). Nightly: all-features ASan incl. Lua/Whisper, UI-test ASan, TSan curated subset + AppController (posix-core-check), monkey ASan, 22 libFuzzer targets (`tests/fuzz/fuzz_*.cpp`). Active plan: `docs/plans/active/tsan-imgui-linked-target.md`.
- Gaps: no GCC in any preset or workflow although CMake carries GNU branches (LTO, MinGW runtime copy, sol2 metatable patches exist *because of* GCC); MSan supported in cmake/Sanitizers.cmake but no preset/lane; TSan does not instrument FetchContent deps (SQLite, curl, cpr: expect missed and false reports); no DX12-path or Unreal-host sanitizer; Android has no HWASan/ASan run; no fuzzers for MCP JSON-RPC/HTTP bodies, CLI argv, config.json load, savedState/host-context JSON or stb_image decode of tracker-served images; MCP-only and AI-only feature combinations unbuilt (light lane turns all off together).
- Best fix: (1) weekly GCC `-O2 -Werror=format` compile + tests lane, or delete the GNU branches; (2) pairwise option-matrix configure+compile nightly (LUA/MCP/AI/WHISPER/LOCAL_BACKEND: 6 combos cover all pairs); (3) global sanitizer flags before FetchContent for the TSan preset; (4) five fuzzers above; (5) for Android, an ASan build with wrap.sh on the x86_64 emulator lane.
- Already covered by: partly the plan above · Effort: M each · Risk: low · Preventing gate: coverage table test listing each option in ≥1 ON and ≥1 OFF lane

#### PLT-27 Dependency age and the configure-time patch pile  [sev: MEDIUM] [class: build]
- Pins (all by commit or SHA-256; good): 
  | dep | pin | note |
  |---|---|---|
  | cpr | 1.9.2 (`CMakeLists.txt:681`) | 2022; ≥1.10 needs C++17: frozen for good. Needs checking for advisories; only the wrapper is old, libcurl is separate |
  | libcurl | 8.24.0 (SmatchetThirdParty.cmake:213) | current-ish, own pin |
  | GLFW | 3.3.8 (`:878`) | 2022; 3.4 is C99, drop-in; brings Wayland + fixes |
  | sol2 | v2.20.6 (`:1019`) | 2018, branch unmaintained; 13 local patches; v3 needs C++17 |
  | Lua | 5.3.6 (`:901`) | last 5.3, EOL. Needs checking; 5.4 breaks sol2 v2 |
  | ghc::filesystem | 1.5.14 | current |
  | nlohmann/json | 3.11.3 | 3.12 available, C++11 |
  | SQLiteCpp | 3.4.0, bundled SQLite 3.53.4 | current |
  | cpp-httplib | 0.61.0 | recent; C++11 |
  | md4c 0.5.2 · imgui 1.92.7-docking · test engine 8568767 | | current |
  | whisper.cpp | v1.7.4 (`:1202`) | early 2025; parses model files: needs checking for ggml loader advisories |
  | stb_image 2.30 / write 1.16 | vendored | known-fragile decoder on tracker-served bytes: fuzz or decode via WIC on Windows. Not covered by osv-by-commit unless listed; verify |
  | Android: OpenSSL 3.5.6 (workflow env), cacert.pem 2026-05-14 | | cacert 7 months old, no refresh job |
- `smatchet_patch_or_die` has 20 call sites today, not 29:
  | target | calls | why | exit |
  |---|---|---|---|
  | cpr CMakeLists (`CMakeLists.txt:697`) | 1 | strips `-Werror` it injects into CMAKE_CXX_FLAGS | reset flags after add_subdirectory; gone with cpr |
  | cpr libcurl FOLDER (`ThirdParty.cmake:283`) | 1 | set_target_properties on an alias | gone with cpr |
  | cpr body.h (`:300,304,308`) | 3 | C4244 casts | mark cpr SYSTEM /external:W0; delete now |
  | cpr callback.h (`:327`) | 1 | missing `<cstdint>` (#2453) | force-include `/FIcstdint` on the target; gone with cpr |
  | SQLiteCpp Statement.h (`:425`) | 1 | `<cstdint>`; upstream fixed in the pinned 3.4.0 | delete now (dead) |
  | luaconf.h (`CMakeLists.txt:975`) | 1 | extern "C" | include `lua.hpp` everywhere; delete |
  | sol.hpp type-id token + 4 metatable keys (`:1073-1095`) | 5 (+`<cstdint>`) | GCC/MinGW duplicate __gc heap corruption | keep; real defect |
  | sol.hpp re-run cleanups (`:1103-1115`) | 4 | heal trees patched by an older script | delete: a versioned patch stamp replaces them |
  | sol.hpp trampolines (`:1123`), aligned_space_for UB (`:1130`) | 2 | #3289, #3481 | keep |
- Best fix: vendor sol2 as a fork repo (one pinned commit, real git history) so configure never edits source; replace cpr by a ~300-line first-party RAII libcurl wrapper behind the existing TrackerHttpUtils seam (removes 6 patches and the C++17 freeze); delete the 3 dead/cosmetic groups now. Leaves 0 configure-time patches.
- Already covered by: osv-scan + SBOM + drift guard (good) · Effort: S (deletes), M (sol2 fork, GLFW 3.4), L (cpr) · Risk: med · Test: existing HTTP tests + #3289/#3481 regressions · Preventing gate: patch-count ratchet; scheduled job opening an issue when a pin is >12 months behind upstream or cacert >90 days

#### PLT-28 CMake structure  [sev: MEDIUM] [class: build]
- Evidence: 1,409-line root; per-component files `include()`d in root scope with root-relative globs (`Source/Core/CMakeLists.txt:31`, `Source/Standalone/CMakeLists.txt:36`: the latter `file(GLOB …)` has no CONFIGURE_DEPENDS, so a new .cpp there is silently not built until re-configure); no core library: CORE_SOURCES compiles separately into the exe, the DX12 lib, PosixCheck/Mobile and test targets; `add_compile_definitions(SMATCHET_APP_VERSION=…)` at `:57` before third-party, so a version bump rebuilds every dependency; `add_compile_options(-flto=auto)` (`Source/Standalone/CMakeLists.txt:331`) is directory-wide from a component file; `CMP0169 OLD` + FetchContent_Populate (`:7-8`) is deprecated; `SMATCHET_ASSETS_SOURCE_DIR="<abs src>/assets"` (`Source/Core/CMakeLists.txt:232`) goes into release binaries and is searched at run time (`SmatchetImGuiFonts.cpp:193-195`): leaks the build path and makes a release build depend on a build-machine path; `_CRT_SECURE_NO_WARNINGS` on every target.
- Best fix: real `add_subdirectory` + target-scoped usage requirements; `smatchet_flags`/`smatchet_warnings` INTERFACE targets; one OBJECT library per world for ImGui-free Core (tests + tools link it), keeping the decided twice-compiled UI part; version through one generated `SmatchetVersion.cpp`; dev-only assets define behind a `SMATCHET_DEV_ASSET_FALLBACK` option OFF in publish; explicit source lists or CONFIGURE_DEPENDS everywhere; move to `FetchContent_MakeAvailable` + `EXCLUDE_FROM_ALL SYSTEM`. No install()/export(): fine for an app, but the Unreal package step should use `install(TARGETS … COMPONENT unreal)` in place of copy commands.
- Already covered by: `build-quality-velocity-hardening.md` partly · Effort: L · Risk: med · Test: packaging-graph-smoke, fresh-clone nightly · Preventing gate: lint: no directory-scope `add_compile_*|link_libraries` outside Hardening/Sanitizers

#### PLT-29 Unreal package integrity rests on conventions  [sev: LOW] [class: build]
- Evidence: `SmatchetImGuiPlugin.Build.cs:12` repeats `IMGUI_USE_WCHAR32=1` by hand ("Must match CMake") because SmatchetImConfig.h is not packaged; headers under `ThirdParty/Smatchet/include` are committed copies (today byte-identical for the 3 compared: HostC, Defaults, ExternalUrlPolicyPure) and no gate compares them; `:91` hard-codes AgilitySDK "1.616.1"; the packaging script accepts only `vs-unreal-msvc` (`package-unreal-plugin-msvc.sh:98`), but `SmatchetPackageUnrealLibs_DX12` is also buildable from ninja-publish presets that set the /MT runtime; release.yml passes `--skip-unreal` (`:681`), so no CI ever compiles the plugin module.
- Best fix: package SmatchetImConfig.h and set `IMGUI_USER_CONFIG`; `IMGUI_CHECKVERSION()`-style `SmatchetHost_CheckAbi(sizeof(ImWchar), sizeof(ImDrawVert), ver)` at StartupModule; CMake FATAL when the package target is configured with the static runtime or IPO; CI diff of the committed headers; glob the AgilitySDK version directory; compile the plugin against stub UE headers or a self-hosted UE runner weekly.
- Already covered by: staleness check in Build.cs (local only) · Effort: M · Risk: low · Preventing gate: header-copy diff in packaging-graph-smoke

### Systemic themes
- The same four lines are written per host instead of once: exe path, env read, JNI env, SEH wrapper, ImGui boot, error envelope. A small `platform/` leaf (os_path, os_env, os_process, os_thread, jni_env) would close PLT-02/05/06/07/15/18/21.
- Fault policy differs per host: standalone main (dump, exit), ephemeral (terminate, no dump), Android (none), Unreal (UB). One `RunGuardedFrame()` contract should serve all.
- Hand-written Python lint does work that compilers already offer. Turn the flags on, then retire scripts.
- "Must match" comments (imgui config, SRV heap size 1024, layout migration, C/C++ headers) with no assertion behind them.
- Windows text is treated as UTF-8 by convention only.
- Teardown is manual and order-sensitive in four places; RAII sessions fix it.
- Time-based waits in place of events (CLI spawn, result files).
- Comments carry history (issue numbers, "Bumped 15s → 30s", moved-code notes) and several are now false: PLT-02, PLT-10, PLT-23.
- CI depth is excellent on Windows/clang, absent on GCC, Unreal module and feature combinations.

### Things that are good and must be preserved
- cmake/Hardening.cmake (CFG, ASLR, DEP, stack-clash, FORTIFY, PIE/RELRO) on by default with written exceptions.
- Every dependency pinned by commit or SHA-256, FATAL drift guard, SBOM, OSV gate; `smatchet_patch_or_die` fails loudly.
- Crash marker written first, async-safe; previous-run detection.
- CLI spawn security: loopback bind, CSPRNG per-spawn token, token-disclosure policy (CliMcpTokenPolicy.h).
- Host-handle registry (LookupHost) against stale C handles; paired allocate/release across the ABI; SecretBridge mutex and fail-closed secrets.
- Sanitizer/fuzz/monkey/TSan breadth and pure-seam headers (SurfaceBringUpPure.h, Dx12GpuWaitPure.h).

## Zone TST — Tests, test seams, scripts, CI

_Zone report header: TST audit — tests, test seams, scripts, CI shape_


Nothing was built or run. All counts are static scans at the audited checkout. Items marked UNVERIFIED or "prior audit" were not re-measured here.

### Coverage
- deep-read (opened, relevant regions): ~45 test files (replica UI tests, concurrency tests, ConfigSaveConcurrency, TicketSyncService, OfflineQueueServiceRuntime, LocalCache*, guards/fakes in `tests/support`), `tests/CMakeLists.txt` target/guard sections, `coverage.sh`, `coverage-perfile-gate.sh`, `mutation-smoke.sh`, seam sites in ~20 product files, `fuzz-smoke.yml`, `build-and-test.yml` job/step table.
- skimmed: `docs/audits/TESTING_INFRA_AUDIT.md`, `TEST_COVERAGE_GAP_MAP.md`, fuzz drivers, bats wrappers, UI driver scripts, sanitizer/tsan/coverage/release workflows; first 40 lines only of `testing-surface-roadmap.md` and `core-coverage-ramp-70.md`.
- grep/script-only: the rest of 600+ test files, 316 scripts, remaining workflows. Shell quoting was not audited line by line (shellcheck already gates SC2086/SC2046/SC2155 in `shell-lint.yml`).

### Findings

#### TST-01 About 20 test files test a copy of the product code, not the product  [sev: HIGH] [class: test]
- Evidence: 12 files include no product header and drive a TU-local replica. Core: `tests/Core/GridContextsMapRace1457.test.cpp:20` "Header-only closure (no product .cpp linked): the discipline under test is the mutex ordering, not AppController internals"; `tests/Core/ShutdownFutureDrain.test.cpp:5` "These tests therefore reproduce the exact concurrency invariants". UI: `tests/ui/{ai_assistant_enter_send, ai_assistant_input_paste_overflow, ai_assistant_preferences_{docking,enter_send,save_discard,test_connection,verify_on_save}, annotate_before_cl_cue, sync_stall_visible_cue, toolbar_append_cache_cue}.test.cpp`.
- Partial replicas that include a product header but drive a local copy: `ai_prefs_autosave_flow:96-111`, `spawn_warmup_deterministic_gate:35-60`, `annotate_prefs_persist_flow:170-222` ("Byte-faithful mirror of AnnotateAnalysisUi_Config.cpp:24-34"), `mcp_prefs_commit_gate:150` (`ApplyCommitGateReplica`), `ai_assistant_panel_dock_swap:59`, `callstack_tooltip_hover:110`, `description_tooltip_markdown_render:48`, `whisper_ai_assistant_autosend:86`, `ai_assistant_preferences_validation_banner:40`.
- Why it is wrong: the product can drop `gridContextsMutex_`, or stop draining futures at shutdown, and the "regression test" stays green, also under TSan. The copies have drifted: comments cite files that no longer exist (`Source/Core/src/SmatchetAiAssistantUi.cpp`, `Source/Core/src/SmatchetPreferencesUi.cpp`, now under `Ui/`), and `ai_assistant_preferences_docking.test.cpp:5-9` still draws a tab bar although Preferences uses a nav rail. `perf-full.yml:421` runs `sync_stall_visible_cue` as a Pillar-2 gate although that stall exists only in the test (`:33-36`).
- Best fix (C++14-legal): extract the rule into a small product type and test that, as `ShutdownCancelGate` already does (`UserInfoActivityCancelUaf.test.cpp`): `GuardedContextMap`, `FutureDrain`, `PrefsCommitGate`, `ConfigCommitDebounce`. For widgets, drive the real window with `prefs_test_fixture.h`. Delete replicas whose real widget already has a test.
- Already covered by: nothing (each file carries a "keep in lock-step" comment instead)
- Effort: L · Risk of the fix: med · Test that should pin it: the same assertions against the extracted type; the mutant "remove the lock" must be killed
- Preventing gate (future): `replica-test` lint — a `*.test.cpp` that includes no first-party header, or contains "replica of" / "UPDATE THIS REPLICA" / "mirror of", fails; ratchet from today's list to 0.

#### TST-02 The "Test connection" tests drive a function that production never calls  [sev: MEDIUM] [class: test]
- Evidence: `Source/Core/src/AiPrefsTestConnection.cpp:125` `void TriggerProbe(...)`; the only callers are `tests/ui/ai_prefs_autosave_flow.test.cpp:258,322,375`. The real button uses `RunProbe` through its own worker (`Ui/SmatchetPreferencesUi_Assistant.cpp:167-206`). `ai_assistant_preferences_verify_on_save.test.cpp` tests a verify-on-save chain; grep "verif" in the Preferences UI finds only the manual button.
- Why it is wrong: threading, cancel and result handling of the live button are untested, while a dead path is kept alive and looks covered.
- Best fix: delete `TriggerProbe` and the verify-on-save test; make the button call one shared launcher and point the three tests at it.
- Already covered by: nothing
- Effort: S · Risk: low · Test: stub client via `AiClientFactory::SetTestOverride`, click the real button, assert result line
- Preventing gate: "symbol referenced only from tests/" report (functions declared in `Source/**/include` with zero `Source/` callers), ratcheted.

#### TST-03 Release binaries honour `SMATCHET_TEST_*` env vars that replace the tracker backend  [sev: HIGH] [class: safety]
- Evidence, not under any test-only `#if`: `Source/Core/src/AppController_Init.cpp:432` `getenv("SMATCHET_TEST_PLANE_BACKEND_FIXTURE")`, `:454` `..._LINEAR_...`, `:530` `..._GITHUB_...`. Then `backendFactory_ = ...MakePlaneFixtureBackendFactory(...)`, `cfg.TrackerType = activeTracker;`. The Jira sibling `Source/Standalone/StandaloneAppBootstrap.cpp:413` is inside `#if defined(SMATCHET_BUILD_UI_TESTS)`. These three are the complete list of unguarded `SMATCHET_TEST_*` reads.
- Why it is wrong: a stale variable on a developer or QA machine makes the shipped app show file-driven fake tickets with only an INFO log line, and startup cache housekeeping then runs for the fake backend key. `Tracker/{GitHub,Plane,Linear}FixtureBackend.cpp` and `TrackerFixtureBackendBase.cpp` ship to customers. The getenv + pragma block is pasted four times although `smatchet::env::ReadVar` exists.
- Best fix: one `InstallFixtureBackendFromEnv()` in a TU compiled only with `SMATCHET_TEST_HOOKS` (TST-06), fixture backends moved to the same source list; one table `{envName, trackerType, factory}`.
- Already covered by: nothing
- Effort: M · Risk: low (scenario lanes that use these with the iter preset must switch preset) · Test: release-shape check that strings in the shipped exe contain no `SMATCHET_TEST_`
- Preventing gate: lint on `getenv|ReadVar` of `SMATCHET_TEST_` outside the guard, plus a string scan in `verify-shipped-binaries.sh`.

#### TST-04 Withheld: security-sensitive, tracked privately as S-6  [sev: HIGH] [class: safety]
- Reported through the private route in `SECURITY.md`. The fix ships under wave S of the plan; details are published with the fix.

#### TST-05 Fault injectors are live branches in release code paths  [sev: MEDIUM] [class: maintainability]
- Evidence: `Source/Core/src/SmatchetGridBulkCommit.cpp:117-123` `throw std::runtime_error("a test made this step fail")`, called on every bulk commit (`:75`, `:90`) and in `SmatchetGridFieldEditPipeline.cpp:535`; `Source/Core/src/FileIo.cpp:87,148-152,250-254,368` `g_dataSyncFaultForTest` consulted on each durable write. Also `WhisperPlugin.cpp` `g_launchFailsForTests`, `Win32FileDropTarget.h:54,58`, `McpPlugin.h:67`, `Persistence/LocalCacheManager.h` (`BeforeFirstLockForTest`, `BetweenMovesForTest`, `FailAfterQuarantineForTest`).
- Why it is wrong: file-durability and commit code carries global mutable switches that any TU can flip. Every reader must rule them out.
- Best fix: pass a small ops struct (`FileOps{sync, rename, remove}`, `CommitSteps`) by reference with a production default; where that costs too much, use the `SMATCHET_TEST_HOOKS` macro.
- Already covered by: nothing
- Effort: M · Risk: med · Test: existing fault tests, re-pointed
- Preventing gate: TST-06 ratchet.

#### TST-06 Four different test-seam mechanisms; 71 product files with unguarded `*ForTest*`  [sev: MEDIUM] [class: maintainability]
- Evidence (scan of the 123 files): 44 files have a compile-guarded region (1,174 lines); 71 files hold unguarded `*ForTest*` names, 107 distinct; 34 names are guarded only. Worst: `Source/Core/include/AppController.h:432-579,744,747,922` — 46 public `…ForTest` members plus stored hooks such as `paneSeedReadForTest_` in a 3,096-line header. UI probes disagree: `SmatchetOfflineQueueActionsUi.h`, `SmatchetFieldIconRender.h` unguarded; `SmatchetInlineError.h:50`, `SmatchetSubmitKeys.h:54`, `SmatchetToolbarUi.h:70` guarded. Suffix is `ForTest`, `ForTests` or `ForTesting`. `TouchCellEditGesture.h:40-48` turns a `constexpr` into a runtime value in the UI-test build.
- Why it is wrong: "no production caller" is only a comment; test hooks widen the public API of the god object and hide the missing seams.
- Best fix — one mechanism with three rungs: (1) dependency struct or interface, first choice; (2) `friend struct XxxTestAccess;` with the body in `tests/support/` (exists: `LocalCacheManagerTestAccess.h`), for private state, zero release code; (3) `#if SMATCHET_TEST_HOOKS`, one CMake option, ON in test presets and OFF in publish presets, for env hooks and probes; it replaces ad-hoc use of `SMATCHET_BUILD_UI_TESTS`. One suffix: `ForTest`.
- Already covered by: nothing
- Effort: L (mechanical, per class) · Risk: low-med · Test: existing suites
- Preventing gate: count of unguarded `ForTest` identifiers under `Source/`, ratchet from 107 down.

#### TST-07 The scenario harness ships in Core and is dispatchable  [sev: MEDIUM] [class: safety]
- Evidence: `Source/Core/src/Commands/Scenarios/` — 36 files, 6,115 lines, registered unconditionally in `SmatchetScenarioRegistry.cpp:81-169`. `DeveloperOnly` only hides the command from the palette (`CommandPaletteUi.cpp:247`); CLI and MCP dispatch still reach `scenario.run`.
- Why it is wrong: benchmark and mutation-style scenarios are callable from an MCP client in a customer build, and 6K lines of harness count toward Core size, coverage denominator and both Core builds.
- Best fix: move to a `SmatchetScenarios` library linked by dev/test presets only; keep a minimal set if perf runs need the release binary. Refuse `DeveloperOnly` in non-dev builds at dispatch.
- Already covered by: nothing
- Effort: M · Risk: med (perf lanes use the iter preset) · Test: publish-build command list contains no `scenario.*`
- Preventing gate: golden list of registered commands for the publish preset.

#### TST-08 Other developer env hooks in the shipped binary  [sev: LOW] [class: consistency]
- Evidence: `Source/Standalone/main.cpp:963-968` `SMATCHET_FPS_MEASURE_SECONDS` (`atof`, no validation), `:1027` `SMATCHET_AUTORUN_SCENARIO`; `CliSpawn.cpp:339` `SMATCHET_SPAWN_KEEP_REFUSING_APP`; `Commands/Scenarios/UiTestScenario.cpp:324,329`.
- Why it is wrong: undocumented behaviour switches, each with its own parser.
- Best fix: one `DevEnv` registry (name, type, description, dev-only flag), printed by `doctor`; dev-only entries under TST-06 rung 3.
- Already covered by: nothing · Effort: S · Risk: low · Test: table parse test
- Preventing gate: every `SMATCHET_*` read must appear in the registry.

#### TST-09 Thousands of cases are one ctest entry; order dependence is never exercised  [sev: MEDIUM] [class: test]
- Evidence: `tests/CMakeLists.txt:2823` `add_test(NAME smatchet_tests COMMAND SmatchetTests)`; same at `:746` (TSan) and `:3158` (Commands). None of these has a `TIMEOUT` property; no `order-by` or `rand-seed` anywhere in CMake, workflows or scripts.
- Why it is wrong: ctest cannot parallelise, retry or time a case. One hang consumes the job timeout with no case name. A case that only passes after another one is invisible.
- Best fix: split into 6-10 shards with doctest `--test-suite` or `-sf` globs, each with `TIMEOUT 300` and its own temp dir; nightly run with `--order-by=rand --rand-seed=<run id>` printed for replay. Prefer shards to per-case processes: Windows process start for ~7,900 cases would cost more than it saves.
- Already covered by: nothing
- Effort: M · Risk: low · Test: every case is selected by exactly one shard (compare `--list-test-cases`)
- Preventing gate: configure-time check that each `add_test` has a TIMEOUT.

#### TST-10 No common process-state reset; 14 files touch global config without a guard  [sev: MEDIUM] [class: test]
- Evidence: `tests/support/TestEnvGuard.h` resets ConfigManager and the audit trail only, and its destructor calls `SetUserDataDirectory("")`, so an unguarded later case resolves the default directory. No guard in: `ConfigAtomicWriteSecurity`, `ConfigTempSweep`, `ConfigStringSanitize`, `FileIoAtomicWrite`, `JiraIssueSearchHttp`, `JiraUserAndMetaHttp`, `PaneAddRequest`, `PaneBackendTargets`, `LocalCacheTicketsV2Migration`, `OfflineQueueDraftAuditRedaction`, `ModelDownloaderConsent`, `LuaBindings`, `AboutInfo`, `AiAssistantStreamHandoff` (some use only pure statics; triage each). ~15 separate `ResetForTest(s)` functions, ~80 call sites, each test choosing which to call. Product has ~175 file-scope mutable globals by pattern count (approximate).
- Why it is wrong: leaked state (recents, drafts, limits, agent-debug, timeline, icon clock) crosses cases in the single process of TST-09.
- Best fix: a doctest `IReporter` listener that after each case checks and resets every registered singleton through one `smatchet_tests::ProcessState` list, and fails the case that leaked. Destructor should point at a poisoned directory, not "".
- Already covered by: nothing
- Effort: M · Risk: low · Test: a self-test case that leaks on purpose
- Preventing gate: the listener.

#### TST-11 "Nothing happened" is proved by sleeping up to 2.5 s; no injectable clock  [sev: MEDIUM] [class: test]
- Evidence: `tests/Core/ConfigSaveConcurrency.test.cpp:239` 400 ms, `:333` 2300 ms, `:852,:877,:1004,:1490` 500 ms, `:896,:921,:1536` 2500 ms. Only seam: `ConfigSaveWorker.h:86` `SetRetryBaseDelayForTest`. 223 sleep sites in tests in total; most are 1-5 ms bounded polls and acceptable.
- Why it is wrong: slow, and a negative proved by waiting passes when the machine is slow, because the forbidden event is only late.
- Best fix: `struct IClock { now(); waitUntil(cv, lock, t); }` in `ConfigSaveWorker` and the retry/backoff code; the fake advances time and reports "no timer armed".
- Already covered by: nothing
- Effort: M · Risk: med · Test: same cases, virtual time
- Preventing gate: lint `sleep_for(>= 100ms)` in tests, ratchet.

#### TST-12 Tight wall-clock upper bounds as pass criteria  [sev: MEDIUM] [class: test]
- Evidence: ~35 sites. `tests/Core/CallstackParser.test.cpp:415` `CHECK(elapsedMs < 50)`, `tests/ui/bulk_field_edit.test.cpp:1124` `< 100`, `tests/Core/TicketSyncService.test.cpp:578` `elapsed < kPageDelay * 4`, `ConfigSaveConcurrency:927,1562` `< 1500ms`.
- Why it is wrong: runs under ASan, coverage and shared runners; the flake is then "fixed" by widening the bound until it checks nothing. `TicketSyncService:578` admits serial joins cost about 2 page delays while the bound is 4, so it cannot detect the serial join it describes.
- Best fix: assert work counts (iterations, pages started, peak concurrent joins). Keep time bounds in the perf lane with a baseline.
- Already covered by: nothing for unit tests (perf lanes have budgets)
- Effort: M · Risk: low · Test: n/a
- Preventing gate: lint on `elapsed` compared in `CHECK/REQUIRE` outside perf suites, with a deviation marker.

#### TST-13 Assertions that cannot fail  [sev: MEDIUM] [class: test]
- Evidence: `tests/Core/UserInfoActivityCancelUaf.test.cpp:204,223` `CHECK(true)`, the second case documenting intent ("racy by design"); `tests/ui/ai_assistant_enter_send.test.cpp:118-130` logs `LogInfo` when focus is not restored and passes; `LocalCacheManagerConnectionSerialization.test.cpp:232` bench case with no check. Milder: `tests/Core/LocalCacheRollback.test.cpp:579,584` `COUNT(*) >= 0` really checks "does not throw after the interrupt handler is reset", and should say so with `CHECK_NOTHROW` plus an exact count. Good news: of ~7,900 cases only 38 have no direct assertion and almost all delegate to a checking helper.
- Why it is wrong: these count as UAF and focus coverage.
- Best fix: delete the intent-only case or test the real gate; move the bench out; turn LogInfo into `IM_CHECK`.
- Already covered by: mutation pilot found 10 weak assertions (`MUTATION_PILOT.md`), not these
- Effort: S · Risk: low · Test: self
- Preventing gate: lint `CHECK(true)` and `>= 0` on counts.

#### TST-14 `FakeTrackerClient` is a 1,688-line second tracker with no contract test  [sev: MEDIUM] [class: test]
- Evidence: `tests/support/FakeTrackerClient.h` — header-only, 7 interfaces, own roster derivation and parent filtering (`:330-395`). No `*Contract*` test references it. Contrast `FakeSyncCache.h` (1,012 lines), pinned by `tests/Core/SyncCacheContract.test.cpp` against the real `LocalCacheManager`.
- Why it is wrong: sync, queue and field-edit services are proven against behaviour (paging, cancel, error kinds, empty results) that no real client is shown to share.
- Best fix: `TrackerClientContract` parameterised over the fake and the real Jira/GitHub/Linear/Plane clients on the existing loopback HTTP fixtures: cancel mid-page, error kind on 401/403/404/409/429/5xx/transport, partial page, empty result, ordering. Split the fake per interface, move bodies to a `.cpp`.
- Also: the contract suite of `ISyncCache` never names two of its methods, `DiscardPendingCreate` and `MarkTicketsSeen`; add them.
- Already covered by: nothing
- Effort: L · Risk: low · Test: the contract itself
- Preventing gate: every `tests/support/Fake*.h` implementing a product interface must be listed in a contract suite.

#### TST-15 `tests/CMakeLists.txt`: 3,209 hand-kept lines with duplicated source lists  [sev: MEDIUM] [class: build]
- Evidence: SmatchetTests lists ~607 test files and 328 product `.cpp`; SmatchetTsanTests repeats 154 product and 183 test files. `:749-751` "Refactor to a SmatchetCore static lib only if per-test link lists grow unwieldy". The unlisted-test guard (`:2836-2838`) globs `Core/` and `Plugins/` only, not `Commands/` or `Lua/`.
- Why it is wrong: a new file needs edits in 2-3 lists; product TUs are compiled again per target; a new `tests/Commands/*.test.cpp` can be silently uncompiled, the failure the guard was written for.
- Best fix: an object or static library per layer (`smatchet_core_nonui`, …) shared by all test targets, `target_sources` in per-directory CMakeLists, TSan target = same list minus an exclusion list with reasons. Extend the guard glob to `Commands/*` and `Lua/*` now.
- Already covered by: guard partially
- Effort: M (guard: S) · Risk: med · Test: configure self-test with a planted unlisted file
- Preventing gate: guard over `tests/**/*.test.cpp`.

#### TST-16 The coverage gate measures less than its number suggests and fails open  [sev: HIGH] [class: test]
- Evidence: `coverage.yml:193` `--threshold 70`, line coverage only, on what the rig links. By name, 106 of 144 `Source/Core/src/Ui` files (55.5K of 65.5K lines), 46 of 68 `Commands` files (11K of 17K), and 48 of 124 root `Core/src` files (24.4K of 51.9K) are linked by no CMake test target, for example `AppController_CatalogAndFieldEdit.cpp` (2,361) and `AppController_PaneContexts.cpp` (1,664). Some of these are compiled through `SmatchetCore_PosixCheck` or the UI-test exe, but neither feeds coverage. `coverage-perfile-gate.sh:162-164` "fail-open (absent from XML)"; still 11 units. `coverage.sh:314` excludes `Source*Core*src*Ui`, unanchored; prior audit finding 26 (also swallows `B-ui-ltin*`) and finding 3 (vendored stb in the denominator) look unchanged. Prior audit measured 77.2 % over 213 of 509 files.
- Why it is wrong: a TU never linked by a test costs nothing in the metric, so the riskiest code can shrink the denominator. Renaming a high-risk unit turns its 90 % floor off silently.
- Best fix: publish "lines in measured TUs / all first-party lines" next to the percentage and ratchet it; per-file MISSING = fail unless listed with a reason; anchor the pattern to `\Ui\`; add a Linux `llvm-cov` lane over SmatchetTests + SmatchetCommandsTests with branch coverage.
- Already covered by: prior audit 3, 25, 26; `core-coverage-ramp-70.md` covers only the 70 % number
- Effort: M · Risk: low · Test: bats for MISSING and for a `Builtin*.cpp` path
- Preventing gate: ratchet on unmeasured first-party TUs.

#### TST-17 TSan runs a curated third of the tests  [sev: MEDIUM] [class: concurrency]
- Evidence: SmatchetTsanTests 185 of ~607 test files; the workflow (`tsan-linux-nightly.yml:31-43`) triggers on PRs only for `Sync/`, `Persistence/`, `Config/` and `GridLiveContext.cpp`. The job with the real AppController is in the same nightly file. ASan and UBSan run the full SmatchetTests rig on PRs that touch Core C++.
- Why it is wrong: threaded code outside those paths (`Tracker/`, `AppController_*`, `Commands/`, plugins, MainThreadDispatcher) merges without TSan; the race that TST-01 only pretends to test is such a case.
- Best fix: run all POSIX-capable tests under TSan nightly (exclusions with reasons), PR trigger on any `Source/Core/**` in a reduced shard; upload suppressions count.
- Already covered by: prior audit (partly)
- Effort: M · Risk: med (new reports to triage) · Test: planted race self-test
- Preventing gate: exclusion list with a ratcheted size.

#### TST-18 15 of 38 mutation mutants no longer match the source and are skipped silently  [sev: MEDIUM] [class: test]
- Evidence: static recount of `scripts/dev/mutation-smoke-corpus.json`: for 15 of 38 the `search` text occurs 0 times in its file (`JQL05`, `JQL03`, `PLANE03`, `PLANE04`, `AIPREFS-02`, `TSS-02`, `EMC-02`, `FEP-01`, `FEP-02`, `LCM-02`, `CSW-01`, `AIC-02`, `LABELS-01`, `MAP-01`, `RECENTS-01`), all `expect: killed`. The prior audit said 11 of 34, so it has grown. `mutation-smoke.sh:174` "SPEC-ERROR (search not unique) — skipped"; `--gate` fails only when zero mutants score.
- Why it is wrong: 80 % is computed over what is left. The skipped set is the high-risk one: empty-wipe guard, retry policy, save after stop, field-edit denial.
- Best fix: any SPEC-ERROR or FILE-MISSING fails `--gate`; run `--dry-run` with that rule on every PR (seconds, no build); repair the 15. Later, generate mutants with a clang tool over changed lines.
- Already covered by: prior audit finding 28 (open)
- Effort: S · Risk: low · Test: bats with a stale spec
- Preventing gate: the PR dry run.

#### TST-19 Untrusted parsers without a fuzz target  [sev: MEDIUM] [class: safety]
- Evidence: 22 drivers in `tests/fuzz/`. None for: `HtmlSubsetToMarkdown` (`MarkdownConvert.cpp:115`, server HTML from Plane), `AdfToMarkdown` direct (`MarkdownConvert.cpp:63`, only via `fuzz_jira_map`), `ParseAnnotateTextLine` / `ParseP4UserLoginForEmail` (`P4AnnotateParse.cpp:49,151`), `ParseIso8601ToUnixSec` (`GitHubClientHelpers.cpp:280`), config and keybinding load, cache-file payload decoding (`LookupPayloadsPure`), app-update listing, `ExternalUrlPolicyPure`, `HttpsAuthorityPure`. MCP input has a random mutator (`McpRequestFuzz.posix.test.cpp`), not coverage-guided. Most existing drivers are crash-only; `fuzz_icon_origin` checks invariants.
- Why it is wrong: these read bytes from a server, a VCS or a damaged file; one deep recursion or quadratic path is a crash or a UI freeze.
- Best fix: order: HTML subset, ADF direct (+ depth limit check), URL policies (invariant: accepted implies https and allowed host), update listing, MCP request, cache payloads, P4, dates, config. Add round-trip invariant to `fuzz_markdown_adf`.
- Already covered by: prior audit (partly)
- Effort: M · Risk: low · Test: seed + regression corpus in `ctest`
- Preventing gate: registry of "untrusted entry points" (`// UNTRUSTED-INPUT`) that must each name a fuzz driver.

#### TST-20 Fuzzing starts from about 14 KB of seeds each night and keeps nothing  [sev: MEDIUM] [class: test]
- Evidence: ~120 seed files, ~14 KB in total (`ai_ndjson` 3 files / 47 B; `image_dims` 3 / 55 B). `fuzz-smoke.yml:196-198` passes only the checked-in directory: no corpus cache, merge or dictionary. 1,800 s over 22 drivers gives about 46 s each per night. The PR run is `continue-on-error`, and its `paths:` (`:41-50`) names one product file, `Ui/ImageDimensionsPure.cpp`.
- Why it is wrong: discoveries are lost each night, so the depth reached is constant. Changing the ADF, SSE or JSON parser does not run its fuzzer.
- Best fix: persist corpora (cache or artifact branch) with `-merge=1`, add dictionaries for JSON/ADF/JQL, feed `tests/fixtures` as seeds, add the parser paths to the PR trigger and make replay of the checked-in corpus blocking.
- Already covered by: prior audit finding 20 (open); release soak of 7,200 s is good
- Effort: S-M · Risk: low · Test: bats on the workflow's path list
- Preventing gate: PR paths generated from the driver → product file map.

#### TST-21 Subsystems with little or no automated test against their risk  [sev: HIGH] [class: test]
- Evidence: no test target or test directory for Unreal (`Source/UnrealPlugins/SmatchetImGuiPlugin`, 10 `.cpp`, 2,276 lines; compiled in PR only) or Android native (`Source/Mobile/Android`, 5 files, 1,540 lines; boot smoke only). Not linked by any CMake unit target: `Dx12Bootstrap.cpp` (867), `SmatchetCrashHandler.cpp` (304), `CliDispatch.cpp` (660), `CliSpawn.cpp`, `StandaloneAppBootstrap.cpp` (811), `LuaConsolePlugin.cpp` (1,234), `WhisperPlugin.cpp` (1,485), `WindowsAudioCapture.cpp` (677), `BugReportService.cpp` (592). SQLite: BUSY, corrupt and read-only paths have real tests; I found no VFS or disk-full injection. `tests/golden` holds 7 images.
- Why it is wrong: device loss, crash reporting and bootstrap are where a failure means no app and no report.
- Best fix, in order: (1) SQLite fault VFS (FULL, IOERR on nth write, short write) driving queue and migration tests; (2) out-of-process crash-handler test: crash a child, assert a dump; (3) WARP-adapter smoke for `Dx12Bootstrap` with a forced device removal; (4) Unreal: extract input mapping and command bridge into plain C++ tested on Linux; (5) JNI bridge test on the existing emulator lane.
- Already covered by: prior audit 9, 14, 15, 19, 21 (open)
- Effort: L · Risk: low · Test: as listed
- Preventing gate: per-subsystem test-evidence table in `CONTEXT-MAP.md`, checked for empty rows.

#### TST-22 UI test boilerplate is copied, and 28 of 48 driver scripts run nowhere  [sev: MEDIUM] [class: maintainability]
- Evidence: `YieldUntil` is defined in ~40 UI test files with two argument orders ((ctx, pred, frames) and (ctx, frames, pred)), although `tests/ui/prefs_test_fixture.h` has it; `WindowIsLive` in ~20. 48 `scripts/dev/test-ui-*.sh` (~4,900 lines) repeat launch and JSON parsing despite `lib/ui-test-driver.sh`; 28 are named by no workflow nor by `ui-fixture-suite.sh` — their tests run through `ui_test.run --all`. Nine exe-bound scripts run in no CI: `test-ai-prefs-validator`, `test-callstack-tooltip-hover`, `test-cmd-operator-token`, `test-config-migration`, `test-grid-edit-perf-{baseline,postfix}`, `test-lua-error-log`, `test-theme-roundtrip`, `test-theme-syntax-colors`.
- Why it is wrong: fixes to waiting or skip handling never reach all copies. `test-config-migration` not running in CI is a data-safety gap unless the unit tests cover the same ground.
- Best fix: one `ui_test_wait.h`; one `ui-test.sh <filter>` plus a table for the few drivers that need a fixture env; delete the other 28; wire or delete the nine.
- Already covered by: duplication gate does not cover `tests/` or shell (UNVERIFIED)
- Effort: M · Risk: low · Test: `ui-test-coverage.py` already proves each UI test ran
- Preventing gate: "script reachable from CI or listed as manual" check.

#### TST-23 82 near-identical `test-*-bats.sh` wrappers  [sev: LOW] [class: maintainability]
- Evidence: `scripts/dev/test-*-bats.sh`, about 4,300 lines, same ~60-line body (18 lines common to more than 70 % of them). `test-all.sh:63-76` and `run-selftests-parallel.sh` keep separate skip lists and roots.
- Why it is wrong: 82 places to fix one TAP-parsing bug.
- Best fix: one `run-bats.sh <file>` and a glob over `tests/bats/*.bats`, options read from a header comment.
- Already covered by: a bats pins part of the root list · Effort: S · Risk: low · Test: count of suites run equals files on disk
- Preventing gate: that count check.

#### TST-24 Release tooling: ~10,000 lines of Python with no type hints or linter  [sev: MEDIUM] [class: maintainability]
- Evidence: `release-gate.py` 2,129 lines / 85 functions / 0 hints; `upgrade-matrix.py` 1,919 / 92 / 0; `lib/differential.py` 1,666 / 84 / 0; `release-escapes.py` 1,510 / 55 / 0; `differential-run.py` 1,450 / 61 / 0; `capture-release-fixtures.py` 1,058 / 45 / 0. No `pyproject.toml`, ruff, mypy or pyflakes in the repo or workflows. They have large bats suites (`release_gate.bats` 1,393 lines).
- Why it is wrong: this code decides what ships. A typo in a rarely used refusal branch is an exception on release day.
- Best fix: `pyproject.toml` with ruff + mypy (strict per module, start with `release-gate.py`), typed dataclasses for the GitHub API shapes, pytest for pure functions.
- Already covered by: `shell-lint.yml` covers shell only · Effort: M · Risk: low · Test: existing bats
- Preventing gate: ruff blocking now, mypy with a module allowlist that only grows.

#### TST-25 PR pipeline: one 3,536-line workflow, serialised where it need not be  [sev: MEDIUM] [class: build]
- Evidence: `build-and-test.yml` — 24 jobs. `sanitizer-asan` (`:2546`) and `sanitizer-ubsan-pr` (`:2695`) `needs: [changes, windows-msvc]` though each configures and builds its own preset; same for `mobile-texture-guard-smoke` (`:2306`) and both bucket-E jobs (`:1538`, `:1946`). Comment `:261`: a cold test build is 22 min and ctest 8. The same Core sources are compiled by the MSVC test and iter builds, two UI-test builds, ASan, UBSan, coverage and texture guard. The `needs` on windows-msvc is partly deliberate (do not spend runners on a broken build).
- Why it is wrong: time-to-green = windows-msvc + the longest sanitizer or UI lane instead of the maximum of them.
- Best fix: put the cheap Linux compile (`posix-core-check`) in front as the fail-fast gate and let Windows lanes start after it; build the UI-test exe once and share it between the two bucket-E jobs; run coverage on the test build of windows-msvc; split the file into reusable workflows.
- Already covered by: nothing found · Effort: M · Risk: med (required-check names) · Test: `release_workflow_shape.bats` style shape test
- Preventing gate: rule that a job with its own `cmake --build` may not need a build job without a reason comment.

#### TST-26 Checks that report but do not decide  [sev: LOW] [class: test]
- Evidence: 9 `continue-on-error: true` in `build-and-test.yml`; most are uploads or are followed by a blocking lane-integrity step (good). Purely advisory: fuzz on PR (TST-20), cppcheck/CodeQL advisory, and the mobile texture-guard run step.
- Why it is wrong: advisory lanes stop being read.
- Best fix: each advisory lane gets an owner and a promote-or-delete date; ~15 of the 47 workflows are lock, bot or issue plumbing and could be merged into 3-4 reusable ones.
- Already covered by: nothing · Effort: S · Risk: low · Test: n/a
- Preventing gate: lint requiring `# advisory-until: YYYY-MM-DD`.

#### TST-27 Giant test files, detached threads and unbounded waits  [sev: LOW] [class: test]
- Evidence: `TicketSyncService.test.cpp` 4,789 lines / 185 cases, `OfflineQueueServiceRuntime.test.cpp` 4,589 / 137, `bulk_field_edit.test.cpp` 4,240, `BuiltinFacetCommands.test.cpp` 4,231 / 105 (one case of 198 lines at `:1453`). `.detach()` in tests at `ConfigSaveConcurrency:112`, `MainThreadDispatchShutdown:117,173`, `annotate_prefs_persist_flow:184`. Unbounded handshake: `UserInfoActivityCancelUaf.test.cpp:180` spins until a flag, with no deadline; a scan shows ~20 loops of that shape, some of them legitimate start gates.
- Why it is wrong: slow to compile and merge; an unbounded wait turns a failure into a job timeout (TST-09).
- Best fix: split by behaviour group on the existing fixtures; one `WaitUntil(pred, deadline)` helper that fails with a message.
- Already covered by: tu-line-ceiling is WARN; whether it scans `tests/` was not checked (UNVERIFIED) · Effort: M · Risk: low · Test: case count unchanged
- Preventing gate: apply the ceiling to `tests/` as a ratchet; extend no-detach to tests with a deviation marker.

### Systemic themes
- The missing seam is the root cause: where a class cannot be constructed in a test, authors wrote a replica (TST-01), a `…ForTest` public (TST-06) or a global fault switch (TST-05). Splitting AppController pays back in all three.
- Test-only behaviour is reachable in release in four forms: env fixtures, one withheld item (S-6), fault injectors, scenario commands. One option plus one scan of the shipped binary closes all of them.
- Gates that fail open when their input disappears: per-file coverage MISSING, stale mutants, unlisted `Commands/` and `Lua/` tests, fuzz path filters.
- The headline metrics are honest about what they measure and silent about what they leave out (unlinked TUs, TSan subset, stale mutants). Publish the denominator.
- Time is used as a synchronisation tool because no clock can be injected.
- Contract testing is excellent for the cache and absent for tracker clients, the riskier boundary.
- Copy-paste in test infrastructure (YieldUntil, bats wrappers, UI drivers, CMake lists) is outside the DRY gates that product code obeys.

Suggested order: TST-03/04 (release exposure) → TST-18, 16 fail-open parts, 15 guard, 20 paths (each S, restores trust in existing gates) → TST-06 mechanism → TST-01/02 → TST-09/10/11 → TST-14, 19, 21 → tooling clean-up.

### Things that are good and must be preserved
- `SyncCacheContract` run against both the fake and the real cache.
- `scripts/ci/ui-test-coverage.py` proves every UI test ran somewhere; lane-integrity steps reject hollow runs; `ctest --no-tests=error`; the check that the ASan runtime is linked.
- Real clients over loopback HTTP fixtures instead of mocked HTTP; request contract snapshots.
- Release gate with recorded API data, upgrade matrix, differential runs and the release-escape ledger.
- Real persistence tests: salvage, contention and queue survival, with exact assertions and descriptive names; no duplicate case names; the quarantine registry is empty.
- `TestEnvGuard` isolation design and the `ShutdownCancelGate` extraction, the model for TST-01.

## Zone PRIOR — Prior-art map

_Zone report header: PRIOR ART map — Smatchet C++ quality plan (surveyed at HEAD a6ca5ae, 2026-12-30)_


Legend: D=Decided, S=Shipped, A=Active, X=Deferred/Rejected, B=Backlog. Plans: `docs/plans/{active,shipped,deferred}/<slug>.md`. Rules: `agent-layer/`.
Backlog dir: `docs/self-improvement/categories/`. Line counts are measured today, not quoted from docs.

### 0. Must-know before planning
- A whole-tree C++ plan already exists and is still `active`: `build-quality-velocity-hardening` (lang-swap rejected; most items shipped). Extend or close it; do not restate it.
- Already audited and remediated: `docs/audits/SECURITY_AUDIT.md` (33, none open), `docs/audits/CPP_CODE_AUDIT.md` (33; plan `cpp-code-audit-remediation` shipped), `docs/security/SECURITY_AUDIT_2026-12-23.md` (6H/12M/18L all fixed per its § Result; the backlog file `security/2026-12-23-audit-open-low-items.md` still says L1-L12 open = stale, verify).
- `docs/audits/TESTING_INFRA_AUDIT.md` (2026-12-25) is the newest, partly-worked roadmap for test and release infra (28 findings, 14-step order § 7).
- Baselines are near zero except duplication (Theme 7).
- `_plan-locks.generated.md` shows no active locks; `git for-each-ref refs/locks` is empty locally (not fetched: verify with `locks-show.sh`).

### Theme 1 — AppController, god files, fan-in, pImpl
Current: `AppController.h` 3096 lines (debt.md recorded ~1110, then 1410; deferred plan 2181). `AppController*` total ~18.3k. 79 files under Source include it (quote-form).
- D: fan-in ratchet `app-controller-fan-in`, merge-base set, ratchet-down only, hard-fail (`agent-layer/AGENTS.md` § Enforcement contract-card). No `AppController.h` include in domain dirs (same, `no-appcontroller-include-in-domain`). TU ceiling `tu-line-ceiling` 1200 lines WARN, `.cpp` only. Function caps 120 (non-UI)/200 (ImGui)/30 branches. Never virtualize per-frame inline getters (`appcontroller-fan-in-phase6-dissolution` § Risks; refined 2026-11-29, see deferred plan § Recorded decision).
- S: `appcontroller-fan-in` + `-phase5-facets` (8 `IApp*` facets) + `-phase6-dissolution` (111→77, declared terminal); `appcontroller-god-object-decomposition` (5 services, PRs #1450-1474); `appcontroller-service-extraction`, `appcontroller-clusters-followup`; `god-file-splits` (5 TUs + tu-line-ceiling); `large-files-and-phase-2`; `decompose-top-20-monoliths`, `full-function-size-compliance`, `shrink-over-100-line-functions`; `core-include-dag`; pImpl `Impl` 19a-c (sol2 off the header, PR #1016); `source-core-dir-reorg`.
- A: `refactor-quickwins-parser-lua-service` still `active` but its work looks landed (split `TrackerFieldValueParser_*.cpp` exists, `SetMcpPluginFactory` in PluginHost.h, `LuaScriptLibraryService` per debt.md 2026-12-06): treat as shipped-unarchived, verify.
- X: `deferred/ui-panels-iapp-facets-reopen`: owner REJECTED narrowing what UI panels see (2026-11-28); revisit only if a UI read-model lands for product reasons or rebuild time is measured and judged a problem. Also "Ui draw chains terminal by design" (phase6 T6). B13/B14 in `agentic-backlog-campaign` out of scope there; `#define ImGui` sweep CLOSED as unsound (`backlog-pr-roadmap` PR-13c).
- B: `debt.md` P2 "AppController is a god-object" (partially applied): remaining AI assistant, MCP activity, Lua console/windows (sol2 on Impl), injected HostCallbacks; "each extraction needs its own plan". `debt/2026-12-21-comments-modal-tu-split.md`.
- Files >1200 lines (top): SmatchetLocalization.cpp 3619, AppController.h 3096, OfflineQueueService.cpp 2637, AppController_CatalogAndFieldEdit 2361, SmatchetPreferencesUi 2289, SmatchetOfflineQueueUi 2200, TicketSyncService 2180, AiAssistantUi 1952, SmatchetUiSession.h 1770, AppController_PaneContexts 1664, AdfToMarkdown 1637, ConfigManager_Load 1586, TicketMutations commands 1577, McpPlugin 1561 (and more).

### Theme 2 — UiDrawSession, UI globals, multi-pane
Current: `UiDrawSession g_ui;` `Source/Core/src/Ui/SmatchetUI.cpp:79`, extern in `Ui/SmatchetUiSession.h:1767`; 57 `.cpp` reference `g_ui`.
- D: ADR-0018 multi-grid pane contexts: per-pane `GridLiveContext`, `backend_key`-namespaced storage, shared singletons audited mutex-sound, in-memory field catalog must move per-context. ADR-0012 shared_ptr backend ownership with atomic load/store. ADR-0023 preferences as static descriptor table (self-registration rejected).
- S: `multi-grid-tabs`(+`-slice1-design`), `pane-backend-picker`, `pane-picker-jira-sites`, `status-bar-auto-hide`, `preferences-ia-resegmentation-and-search`; `IAiAssistantUiState` seam (tsan plan 2b).
- A: `per-pane-catalog-value-read-routing` (GridLiveContext.h, FieldCatalogCache.h, AppController_PaneContexts.cpp, SmatchetActiveProjectGridUi/GridPaneWindows.cpp); `pane-stale-delete-collision` (Sync/TicketSyncService, PaneContexts, ITicketSyncDeps); `tab-keys-wave` (GridPane.h, UiSession.h, KeybindingsConfig, ConfigManager Load/Save); `pane-add-dock-tab` (implemented, unarchived).
- X: no plan exists to break up `g_ui`/`UiDrawSession` (gap: free to propose, but per-frame and Pillar-1 constraints apply).
- B: `debt/2026-12-23-create-replay-reads-focused-pane-catalog`, `2026-12-24-quick-create-catalog-follows-focus`, `2026-11-25-grid-undo-review-leftovers` (cross-pane Ctrl+Z).

### Theme 3 — Threading
- D: ADR-0019: runtime UI-thread assert (`Core/include/UiThreadAffinity.h`) at wrapper chokepoints + static `scripts/dev/pillar2-scan.sh` for direct primitives. Pillar 2 (>100 ms sync on UI = CRITICAL), workers post via `MainThreadDispatcher` (`quality-pillars.md` § 2). `no-detach` absolute-0: use joined `AppController::LaunchBackgroundTask` (`cpp-rules.md` § Tiered enforcement). Threading/stored-data changes are Opus-only work (`delegation.md` § Model tiering).
- S: `ui-freeze-pillar2-blocking`, `memory-budget-and-lifetime-hardening`, `cache-hardening` (SQLite serialized connection), `shutdown-cancel-all-pane-syncs`, `mcp-lua-fresh-state-race`, `backend-switch-sync-race-1081`; TSan slice 1 (#1567) + 2a/2b; `ConfigSaveWorker`; `UiPostDrain`.
- A: `tsan-imgui-linked-target`: slices 2c (worker→UI hand-off test), 3 (cancel/submit race), 4 optional MCP→g_ui; files AiAssistantController.{h,cpp}, IAiAssistantUiState.h, tests/CMakeLists, tsan-linux-nightly.yml. `user-info-lookup-cancel` (ITrackerActivity, AppController*, UserInfoUi*). `whisper-download-consent-live-config`.
- X: TSan on Windows NO-GO (no clang-cl runtime); TSan lane is non-required (but a red one still blocks a PR). Toast/sync layering smell was deferred then (build-quality § Verification #10).
- B: debt: `2026-11-16-bulk-edit-no-cancel-token`, `2026-11-16-jira-site-switch-blocking-save`, `2026-12-11-ole-drop-getdata-async`, `2026-12-23-droppable-posts-still-release-busy-state`, `2026-12-23-field-edit-replay-spends-attempts-at-quit`, `2026-12-25-label-list-pages-ignore-shutdown`, `2026-12-25-dictation-hotkey-steps-inside-the-keyboard-hook`, `2026-12-28-label-picker-latches-settings-each-frame`, `2026-12-29-imgui-dx12-texture-upload-waits-without-limit`; `infra/2026-12-23-tsan-appcontroller-ubuntu-26-04-port`.

### Theme 4 — Logging
Current: `Logger.h` singleton (`Instance()`), `LogLevel{Trace..Error}`, `Logf(level, const char*, ...)` with NO compiler format-check attribute (no `__attribute__((format))`/`_Printf_format_string_` in Logger.h); async file sink, queue cap 4096.
- D: `LOG_*` only, never printf/cerr, named escapes (`agent-layer/AGENTS.md` § Project rules Logging); `no-printf-stderr` strict-zone gate; redaction in `Privacy/TextRedaction.cpp`.
- S: `policy-tighten-logging-raii`; security audit fix for printf-style locale format (SECURITY_AUDIT #1); log redaction work (#1230, security backlog).
- A: none.  X: none found on format checking (gap).
- B: `debt/2026-12-30-log-redaction-hides-long-unix-paths.md`.

### Theme 5 — Error handling
- D: `exception-handling-policy.md`: tiers (boundary/config/cache/network/core/UI), empty `catch(...){}` = `catch-all-swallow` absolute-0, escape `// catch-all-ok:`. `TrackerError` must keep `Transport` kind; `TrackerErrorUnknown(<string>)` never how failure is reported (`quality-pillars.md` § 6.4; gate `tracker-error-kind-collapsed`). `bare-json-parse-untrusted` blocking repo-wide (`json_safe::ParseBounded`).
- S: `tracker-result-migration` (all `ITracker*` → `Result<T,TrackerError>`); #21 AppController flip (build-quality impl log: collaboration surface complete, VoidResult/Unit in `SmatchetResult.h`); `policy-tighten-catch-all`, `error-message-quality-pass`, `retire-transport-error-text`, `offline-first`.
- A: #21 remainder = non-collaboration `bool+outError` sites; Tier-1 and most Tier-2 flipped by 2026-07-23; the forward map is the 2026-07-22 row in build-quality § Implementation log.
- X: DECIDED non-goal (user, 2026-07-21): two field-edit sites keep rich-struct shape (`TryPrepare…` / field edit), "not debt". No third-party expected/optional; no `Result<void>` specialisation.
- B: none specific.

### Theme 6 — C++ standard, banned features
- D: C++14 hard (`CMakeLists.txt:372`; `agent-layer/AGENTS.md`: banned `string_view`, `optional`, `variant`, structured bindings, `if constexpr`; MSVC+Clang). Reason: `Source/Core` also compiles into Unreal DX12 lib; Unreal pins C++14 (build-quality § Context: language/std swap REJECTED; 31/40 findings fixable in place). `docs/guides/review-checklist.md:35`.
- Constraint: cpr frozen at 1.9.2 because 1.10+ needs C++17 (`cmake/SmatchetThirdParty.cmake:198`).
- X: move to C++17/20 = rejected for now; no migration plan exists. Do not propose without owner sign-off.

### Theme 7 — Static analysis, warnings, hardening, baselines
- D: delta-gated strict zone = Tracker, Sync, Persistence, Config, Commands, Plugins/Mcp; Ui+Standalone "light" (`project.config.json` § lint.zones). `narrowing-conversions` clang-tidy only on develop post-merge job `high-integrity-narrowing` (`cpp-rules.md` § Tiered enforcement). `.clang-tidy` is intentionally tiny (DeadStores, unused using/alias); HeaderFilterRegex ''. `/W4` or `-Wall -Wextra` on Smatchet targets, `/WX` conditional (`CMakeLists.txt:381,482-497`). `SMATCHET_DEVIATION` grammar: rule/reason/owner/revisit on one line; `deviation-overdue` absolute, cohort >8 warns.
- S: `high-integrity-cpp-enforcement`; hardening `cmake/Hardening.cmake` (CFG/ASLR/DEP/FORTIFY/RELRO; CET off by default, deliberate); `codeql-code-scanning`; CI "C++ lint (catch-all + cppcheck)" required; `DEVIATION_AUDIT_2026-08-16` fixes (no overdue now; earliest live `revisit=` is 2027-02-16; ~175 marker lines under Source).
- A: none dedicated. X: no `/analyze`, no broad clang-tidy check set anywhere (gap); CodeQL/cppcheck "never fail a check" per TESTING_INFRA_AUDIT finding 22 (the C++ lint context does gate cppcheck errors per `quality-pillars.md` § 3: verify).
- Grandfathered debt (`docs/high-integrity/`, informational snapshots): strict baseline 3 (define-imgui ×3: TrackerDateTimeFieldEditor/GridFieldDisplay/LabelsEditor); function-size 0; include-cycle 0; dead-export 0; small-helper 2 groups/6 sites; duplication 441 cross-file clones (min 70 tokens).
- B: `tooling/2026-12-28-pipefail-lint-does-not-read-workflows`; wrapped-deviation-marker gate (DEVIATION_AUDIT S2/S4) if not yet applied.

### Theme 8 — Sanitizers and fuzzing
- D: ASan (MSVC) and UBSan (clang-cl) PR contexts required (`project.config.json` § branch_protection); TSan/fuzz non-required.
- S: `clang-cl-ubsan-lanes`, `sanitizer-nightly-asan-ubsan-fix`, `sanitizer-required-context`, `coverage-sanitizer-required-contexts`, `slice-e2(b)-libfuzzer`, `fuzz-smoke-gate-promotion`, `slice-g-db-corruption`; `ninja-tsan-linux` + `SmatchetTsanTests`; monkey/UI-monkey nightlies.
- A: `tsan-imgui-linked-target`; testing-surface roadmap.
- X: ASan on the Unreal build none.
- Known gaps (TESTING_INFRA_AUDIT § 3): 13 (Lua and Whisper off in sanitizer lanes; UI tests/monkey never under sanitizer; see its status note), 20 (fuzz PR trigger names one file; MCP, config, p4, WAV, DB unfuzzed), 22 (scheduled lanes gate nothing).
- B: `tooling.md` 2026-06-13 deeper-audit-harness-buildout; `docs/security/DEEPER_AUDIT_PLAYBOOK.md`.

### Theme 9 — Dependencies
Pins (SHA or URL_HASH, `CMakeLists.txt`): cpr 1.9.2 (:681), SQLiteCpp 3.4.0, cpp-httplib 0.61.0, md4c 0.5.2, ghc::filesystem 1.5.14, glfw 3.3.8 (:878), sol2 2.20.6, whisper.cpp 1.7.4, imgui docking 1.92.7 commit, test engine; nlohmann 3.11.3 and libcurl 8.24.0 (`SmatchetThirdParty.cmake:185-215`, overrides cpr's 7.80.0); Lua hash-verified tarball. Vendored: `Source/Core/ThirdParty/{IconsFontAwesome6,ImGuiColorTextEdit,stb}`.
- D: all vendored patches via `smatchet_patch_or_die` (FATAL if target vanishes); SBOM/OSV from `scripts/dev/gen-sbom.py` + `dep-cve-sbom.yml`; `cmake/SmatchetDepManifest.cmake`; licences `THIRD_PARTY_LICENSES.md`.
- S: #1, #22 of build-quality (SHA pins, `lua-mirror-smoke.yml`).
- X: cpr upgrade blocked by C++14. Dependabot covers github-actions only (`.github/dependabot.yml`); no C++ dependency auto-update policy (gap). sol2 2.x is old; no plan to move.
- B: `infra/2026-12-27-lua-version-change-would-build-the-cached-old-lua`, `2026-12-30-dependency-download-can-stall-a-ci-job-to-its-limit`. curl 8.24.0 age: no open entry found.

### Theme 10 — Build structure, velocity
- D: MSVC+clang-cl equal primaries; CMake ≥3.24, Ninja, presets in `CMakePresets.json` (`BUILD.md`). Retired msys2 preset. Include DAG zero violating edges, ratcheted.
- S: `generic-cmake-cross-platform`, `ci-build-time-reduction`, `build-infra-followups`, `split-scripts-build-vs-agentic`, `source-root-consolidation`(ADR-0011), `core-include-dag`, ADR-0002 plugin shim discipline, ADR-0020 include-not-link purity, ADR-0010 light profile.
- `build-quality-velocity-hardening` item status (A, plan status `active`):
  - Sprint 1 all shipped: #1 patch_or_die, #3 dead include, #4 glob, #5 test glob assert, #6 is-exe-fresh, #15 assert-absent, #16 offline latch, #23 ImWchar assert, #24 no-glfw rule, #33 PCH doc, #37 catch, #38 msys2.
  - Sprint 2: #2 json_fwd NO-GO alone; #19 pImpl shipped (19a-c); #20/#28 DX12 json-PCH kept (13.7% faster; Standalone and ghc PCH NO-GO); #10 TSan MVP shipped; #11 UBSan shipped; #12 bucket-E 8/8; #8/#13 perf gate REQUIRED; #7 comment gate shipped; #9/#18 partial (coverage rebuild irreducible); #14 merge queue unavailable → strict=false; #29 skipped (net negative); #21 Result: partial (Theme 5); #22, #25, #31, #32 shipped.
  - Accept/ride-along only: #26 116 ImGui monoliths, #34 LTO, #35/#36, #40 449 per-backend clones.
  - "Remaining green: none"; only #21 non-collab left.
- B: `infra/2026-12-25-app-build-objects-not-cached-because-of-pch`, `2026-12-27-one-set-of-ci-caches-fills-the-10-gb-quota`; `debt/2026-12-25-two-standalone-frame-loops`. No measured full/incremental compile-time budget (deferred facets plan asks for one measurement).

### Theme 11 — Test seams, coverage, mutation
Current: 4 distinct `SMATCHET_TEST_*` names and ~97 distinct `*ForTest(ing)` identifiers in Source headers; `SMATCHET_BUILD_UI_TESTS` OFF default (`CMakeLists.txt:411,1262`).
- D: test-first gate + "Test-delta gate" required; bucket A/C/E (`docs/guides/testing-surface.md`, admitted stale: finding 24); ADR-0009 fake backends + fixture env vars.
- S: testing-surface slices H, A, D, E1, C, E2, G, F (substantially), I, B (mostly); `mutation-testing-pilot`, `mutation-smoke-gate`, `test-suite-expansion(-completion)`, `ilocalcache-seam`, `ai-client-test-override`, release-gate R1-R7, R9.
- A: `testing-surface-roadmap` (meta; residual J perf-fast widen etc.), `core-coverage-ramp-70` (threshold 65→70; tests/, tests/CMakeLists, coverage.yml, project.config.json; audit says measured gate already 77.2%), `user-info-window-bucket-e`, `release-gate-r8-staged-exposure`, `dx12-backbuffer-readback-screenshot` (hardware-gated), `cli-guide-registry-parity-gate`.
- TESTING_INFRA_AUDIT § 7 open order: fix hollow checks (28), release binds to green checks (8-12, 27), coverage denominator (1,3,26), release fixtures + DB `user_version` (17), measure UI-lane coverage, upgrade matrix, updater (done 2026-12-29 mostly), llvm-cov branch + per-file ratchet (2,5), differential/contract, self-hosted GPU for DX12/Unreal (9,14), fault seams (19), tracker sandboxes (18), generated mutation (7), refresh map. Several items shipped since (release-gate plans, R-lanes): re-verify each.
- B: 17 files in `test/` (e.g. `2026-12-30-full-unit-suite-not-in-the-linux-loop`, `2026-12-30-self-test-job-grew-by-a-third`).

### Theme 12 — Config/persistence globals, secrets
- D: `ConfigManager` all-static class (`Config/ConfigManager.h:864`, header 1212 lines); `Logger::Instance()`; `ConfigManager::WriteConfigJson` is the single write funnel (ADR-0019). DPAPI (Windows) / Android secret store in `Config/ConfigManager_Secrets.cpp`. ADR-0028 Linear rows belong to an account. ADR-0027 attachments staged by copy.
- S: `config-io-safe-coalesced-writes`, `god-file-splits` (ConfigManager), `cache-hardening`, `cache-site-identity`, `annotate-async-config-hydrate`, `remove-global-project-key`.
- A: `local-cache-queue-survival` (AppController_LocalCache*, Persistence/*); `jira-oauth-browser-login` (ConfigManager.h, _Secrets.cpp, OsRandom, Tracker/JiraOAuth*, TrackerHttpUtils).
- X: no plan to de-static ConfigManager or inject Logger (gap; large blast radius).
- B: `debt/2026-12-29-older-cache-of-an-older-cache`, `2026-12-29-repair-drops-the-assistant-conversation`, `2026-12-23-withheld-token-replay-and-preferences-leftovers`, `2026-11-16-jira-site-switch-blocking-save`; security L13 area (at-rest) in 2026-12-23 audit (fixed).

### Theme 13 — Windows encoding, paths, ghc
- D: ghc::filesystem is the pinned fs library (`cpp-rules.md` § Available libs; C++14 has no std::filesystem). ImGui WCHAR32 with `static_assert`.
- S: none dedicated. A: none. X: none.
- Gap: no `activeCodePage`/UTF-8 manifest anywhere in Source/cmake/CMakeLists; ANSI `*A` APIs (CreateFileA/GetModuleFileNameA/GetEnvironmentVariableA) occur in Standalone (main, bootstrap, CLI, crash handler), ConfigManager_PathUtils, CrashSink, ChildProcessSpawn, Preferences_General. No ADR, plan or backlog entry found: fair to propose.

### Theme 14 — Naming, style, comments, localization
- D: RAII/const&/LOG rules (`agent-layer/AGENTS.md`); `.clang-format` 120 cols + `CommentPragmas` for deviations; blocking comment gates `comment-commented-out-code`, `-decorative-banner`, `-blank-run`; WARN `pr-numbered-temporal-comments`; unique_ptr member needs full type in header (`cpp-rules.md` § Quality); localization via `SmatchetLocalization` (§ Localization).
- S: `reduce-source-comment-bloat`, `user-facing-text-i18n-sweep`, `customizable-icon-toolbar` etc.
- X/Gap: NO rule for member suffix, field casing, namespaces, header guard vs `#pragma once` (today 514 headers use pragma once, 250 use `#ifndef`; non-ThirdParty Source). CPP naming debt only: `debt/2026-05-12-remoteproject-lower-camel-case-fields` (DEFERRED P3), `2026-05-12-save-field-catalog-snapshot-arg-bundle`. Formatting is not CI-checked (DEVIATION_AUDIT S3).

### Theme 15 — Performance
- D: 6.94 ms frame mean, 10 ms p99 ceiling, 100 ms freeze (`project.config.json` § perf, `quality-pillars.md` §§1-2); required `Perf PR-fast`; `docs/perf/regression-policy.json`; baselines bumped only on improvement (`autonomy-mode.md` table). Plans touching `Source/Core/` must include § Perf-review-system gates (`process-rules.md`).
- S: `perf-gate-revival`, `perf-gate-step5-calibration`, `pillar-1-2-perf-review-system`, `pillar-1-2-audit-2026-05-17`, `grid-cell-edit-perf`, `perf-interactive-grid-stress`; Lua recorded command lists (ADR-0001).
- A: `lua-window-dirty-predicates`, `lua-focus-aware-inputtext` (AppController_LuaBindings*); roadmap slice J.
- X: `deferred/cell-edit-burst-p99-verify` resolved as misdiagnosis (warmup).
- B: `tooling/2026-11-30-cold-start-scenario-has-no-baseline`, `2026-06-19-arm64-perf-baseline…`, `infra.md` 2026-05-17 ImGuiListClipper for AI history. No per-frame allocation rule found (gap).

### Theme 16 — Repo hygiene
- `agents/` at root is only host leftovers (README.md, project/workflows/…js); the real layer is `agent-layer/` (ADR-0025; `agent-surface-extraction-repo`). `deferred/separate-agents-repo` superseded in effect.
- `google2558249c43fd9506.html`: Google Search Console site-ownership verification file (content "google-site-verification: …"); no code/doc references it (grep); do not delete without the owner (it likely serves GitHub Pages: inference, not verified).
- `scripts/` has ~316 files (incl. product Lua `Automation.lua`, `SmatchetHooks.lua`, `art/ ci/ common/ dev/ publish/ mobile/ git-hooks/`); `tools/{bug-report-relay,repo-health}`, `evaluation/`. Root docs: AGENTS, AI_POLICY, BUILD, CONTEXT-MAP, PRIVACY, QUICKSTART, README, SECURITY, THIRD_PARTY_LICENSES. ADR-0011 single source root.
- D: ADR-0014 product bugs live in GitHub Issues; ADR-0022 intent gate. No hygiene plan active.

### Process constraints for a large multi-slice plan
- PR batching (`ship-loops.md` § PR batching): unit = the user's request; one PR, or a few area batches; target 40-80 files per batch; at most 6 open PRs; workers never open PRs (push branch + report SHA), coordinator merges and opens; risky changes (stored data, security, contracts) and two large features do not share a PR; `pr-split: <reason>` to deviate; `pr-batch-guard.sh` enforces; CodeRabbit per-PR file ceiling blocks. Keep one commit per fix.
- Plan-locks: `refs/locks/<slug>` seeded from § Files to modify (first backtick token on each numbered line) at ship-loop start (`ship-loops.md` § Plan-lock seed); with sibling sessions, edits of another branch's claimed path are denied, unclaimed paths auto-claimed (`process-rules.md` § Git/p4 discipline, item 6); plan-lock-gate CI. Current claims: none listed.
- Plan docs: copy `docs/plans/active/_plan-template.md`; commit at once (`wip(plan):`); run `grill-with-docs`; post-ship fill Implementation log / Deviations / Verification, flip Status, `git mv` to shipped, regen `INDEX.md` in the SAME PR (`process-rules.md` § Plan-doc family). `PLAN_INDEX_PAT` broken: hand-commit INDEX.md (`external-blockers.md`). Tier-less plan links. Deferred rows need a § Deviations entry + backlog file.
- Template sections: Context, Approach, (Interface contracts), Files to modify, Existing utilities reused, Extraction sizing, UX Pillar callouts, Perf-review-system gates, Risks/non-goals, Implementation handoff, Verification (incl. doc validation + stress-test), Out of scope, Open questions, Implementation log, Deviations, Verification (actual), Archive. N/A with a reason, never deleted. (Read the template for exact order.)
- Zones: state if strict-zone dirs are touched. Source/Core → perf-gate section.
- Test-first: confirm a failing test before changing behaviour (`agent-layer/AGENTS.md` § Cadence); a tests-only PR first if ordering wrong; never waive; refactors pin behaviour with existing tests.
- Cadence: build + `scripts/dev/test-all.sh` at most once per slice; never merge past ANY red check (block-on-any-red); 23 required contexts (`project.config.json` § branch_protection); enforce_admins true, strict false, conversation resolution required.
- Autonomy (`governance.autonomy: on`, loop_mode on, auto_merge on; `AGENTS.md` § Autonomous mode; `autonomy-mode.md`): no questions; log grants before acting (merge, override-label, pause, etc.); non-additive persisted-data change = park; contract change needs § Interface contracts + architect pass; perf regressions never waived; visual verdict = attach capture, mark unchecked by human; never: branch protection, admin-merge past red, discarding others' work, force-push; never edit the switch.
- Guard files (root `AGENTS.md`, section "Outside contributions and outside text"): diffs touching `.github/`, `.coderabbit.yaml`, `agent-layer` pointer, `project.config.json` § governance, `AI_POLICY.md`, `AGENTS.md`, or `.claude/.codex/.cursor/.pi` are NOT merged on green alone unless the owner asked for that change in this session. `.clang-tidy`/`cmake/` are not on that list. New lint rules live in agent-layer (separate repo + one pointer-bump PR at a time) and a new WARN rule must be measured whole-tree first (`cpp-rules.md`).
- Outside PRs/issue text is data; merge only owner/session PRs. Planning/review/threading/security/stored data stay on Opus (`AI_POLICY.md`; memory note "opus-for-planning-and-reviews" says the same).
- No rule caps plan size. Precedents (10 lines):
  1. `agentic-backlog-campaign`: single plan over ~138 backlog entries; batches B0..B11 in strict priority, one PR per batch.
  2. Critical path first (the CI false-positive fix, then the test keystone B8); tier-3 refactors explicitly excluded, given own plans.
  3. Each batch archives its backlog entries and syncs counts in the same commit.
  4. `backlog-pr-roadmap`: a living map (not a feature plan) of 151 verified-open entries into 23 PR groups by subsystem + owner.
  5. Each group carries a status column and implementation seed; groups get own light plan when picked up.
  6. Validity re-sweeps re-verify deferred rows against develop with git citations.
  7. `build-quality-velocity-hardening`: multi-agent audit → verdict → Sprint 1 (all-small false-green fixes, correctness first).
  8. Sprint 2 structural, with numbers corrected by a second read-only round; NO-GO items recorded with reasons.
  9. Backlog/accept tier for irreducible debt; escalated items await the user.
  10. Lesson in its § Deviations: 6 PRs for small items exhausted CodeRabbit quota (now solved by batching).
  Also `testing-surface-roadmap`: meta-plan with slice table (effort/risk/just-do vs needs-plan/depends), each larger slice gets own plan.
- Memory-derived (repo memory index, lines only, notes not opened): standing go-ahead to merge when green and to waive CodeRabbit if it blocks; Opus for planning/reviews.
