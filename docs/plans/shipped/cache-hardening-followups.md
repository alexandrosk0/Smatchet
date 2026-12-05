<!-- index-summary: cache-hardening follow-ups — priority-icon streaming cap + origin fuzzer + attack-surface entry, cold-start timing + perf map rule, off-UI-thread palette ticket.create (#2580), LocalCacheDb / LocalCacheManager TU splits, TRACE logging pass -->
# Plan — Cache-hardening follow-ups
<!-- plan-date: 2026-11-30 -->

> **Slug**: `cache-hardening-followups` (matches this file's basename without `.md`).
>
> **Status**: `shipped` — W1, W3, W4 in #2583; W2, W5 in PR 2.
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

[`docs/plans/cache-hardening.md`](../cache-hardening.md) shipped (#2536–#2572). It left these follow-ups:

- **W1 — priority-icon security.** The origin fixes for #2558 and #2560 (#2559, #2562) are not listed in `docs/security/attack-surface.md`. `ProductionFetch` (`Source/Core/src/Ui/SmatchetFieldIconRender.cpp:78-98`) buffers the whole body with `cpr::Get` and only then checks `kMaxIconFileBytes` (`:93`), so a hostile server can stream an unbounded body into memory before the cap applies. `ParseHttpOrigin` / `IconUrlHostAllowed` (`SmatchetFieldIconRender_detail.cpp:144-220`) parse attacker-controlled URLs and have no fuzz driver.
- **W2 — cold start is not measured** (§ Open questions Q4). No scenario measures launch-to-first-frame or cache-open-to-publish. `AppController_LocalCacheDb.cpp` matches no `scripts/dev/perf-scenario-map.json` rule and falls back to `idle` (probed: `AppController_Init.cpp`, `SmatchetFieldIconRender.cpp` and `BuiltinCommands_TicketMutations.cpp` also fall back).
- **W3 — Issue #2580** (found by Q14). The palette's `ticket.create` blocks the UI thread. `BuiltinCommands_TicketMutations.cpp:597-598` calls `CreateIssueAsync(draft).get()`, which waits for the whole tracker round trip. `:589` runs `QueueCreateOffline` with a synchronous SQLite insert. This breaks Pillar 2.
- **W4 — TU ceiling** (§ Deviations). `AppController_LocalCacheDb.cpp` has 1,443 lines and `LocalCacheManager.cpp` has 1,301, so both are over the 1,200-line `tu-line-ceiling` WARN. The RP-4 stale comment cited at `:1134` (#2572 numbering) is now at `AppController_LocalCacheDb.cpp:1274`.
- **W5 — diagnosability.** The cache-hardening paths have no `LOG_TRACE` calls: probed with `grep -c LOG_TRACE`, every `LocalCacheManager*.cpp`, `AppController_LocalCacheDb.cpp`, `AppController_PaneOwnedPersist.cpp`, `EditMetaCacheService.cpp`, `SmatchetFieldIconDiskCache.cpp` and `SmatchetFieldIconRender.cpp` returns 0. The user asked that any cache issue be diagnosable from a Trace-level log.

After this lands: the icon fetch stops at the cap while it streams, and its origin parser is fuzzed and listed in the attack surface; cold start has a number and a map rule; the palette create never waits on the UI thread; both cache TUs are under 1,200 lines; and a Trace log shows every cache decision.

## Approach

**W1.** Route `ProductionFetch` through `CappedBodyAccumulator` and a `cpr::WriteCallback`, the pattern at `AttachmentAppUpdateService.cpp:475-483`. Keep `MakeTrackerRedirectPolicy()`, `MakeTrackerSslOptions()` and the 3 s timeout. Keep the `PILLAR2_WORKER_ONLY` marker within the scanner's 3-line window (the #2562 lesson). A body over the cap returns `R::Err("Response too large.")`, the same error as today. Add `tests/fuzz/fuzz_icon_origin.cpp`, which drives `ParseHttpOrigin`, `IconUrlHostAllowed`, `ResolveJiraIconUrlReference`, `ResolveSlugFallbackIconUrl` and `EnsureSiteOrigin` from split input bytes (URL `\n` domain). The driver asserts invariants: an allowed URL re-parses with the site's scheme, host and effective port, and nothing allowed contains `\\`, `@` in the authority, or control bytes. Add an "Image fetches" bullet for priority icons to `attack-surface.md`, covering the same-origin rule, no redirects, the streaming cap and the fuzz driver.

**W2.** Add a process-wide `StartupTimeline`, a pure header plus `.cpp` with `std::atomic<std::int64_t>` steady-clock marks: `ProcessStart` (first line of `main`, and of the Unreal module start), `CacheOpenBegin` (`LaunchStartupCacheOpen_`), `CacheOpenPublished` (end of `FinishStartupCacheOpen_`) and `FirstFramePresented` (first swap in the standalone loop). Each mark is set once, with compare-exchange from 0. A new `cold-start` scenario reads the marks in `OnFinish`. It reports `launch_to_first_frame_ms`, `launch_to_cache_publish_ms` and `cache_open_ms` as extra result rows, so `perf-run.sh` (always `--spawn`, a fresh process) captures them without changes. It is added to the map, not to PR-fast (Q-A). A new map rule maps `Source/Core/src/AppController_LocalCacheDb*.cpp`, `Source/Core/src/AppController_Init.cpp`, `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp` and `Source/Standalone/StandaloneAppBootstrap.cpp` to `cold-start` + `idle`. The glob covers the W4 companion TUs.

**W3.** Follow `ticket.set_field_bulk` (`:501-523`): with no `ctx.Threading`, fail as it does. When `IsOnUiThread() && HasFrameLoop()`, copy the draft, call `LaunchBackgroundTask`, run the live create (`.get()` on the worker) or the offline queue there, and post the result toast with `PostCompletionToMainThread`. Then return `{started:true}` at once. Everywhere else (CLI, MCP, Lua off the UI thread) keep the synchronous result. The toast reuses the existing localization keys `toast.quick_create`, `quickcreate.created`, `toast.queued_offline` and `quickcreate.queued_offline`, plus `result.Error` as the failure message, so `SmatchetLocalization.cpp` is not touched and no visual-validation pause is needed (if a new key turns out to be required, AGENTS.md exception 5 applies). Update `c.Description` the same way as the bulk command.

**W4.** These are pure moves with no logic change. Fix the stale comment in the same PR.

**W5.** This is an edge-triggered TRACE pass, done after W4 so it lands on the split files. It follows the § Interface contracts logging rules.

## Interface contracts

- **`ticket.create` result (W3)**: on the UI thread with a frame loop, it returns `{started:true, offline:<bool>}`. The outcome arrives as a toast. Off the UI thread the result is unchanged: `{ok, issueKey}` / `{queued, offlineId}` / Failure. MCP and CLI see no change, because neither has a frame loop on the UI thread. Lua on the UI thread gets `started` (the same contract as `set_field_bulk`).
- **`StartupTimeline` (W2)**: a new `Source/Core/include/StartupTimeline.h`. `enum class StartupMark { ProcessStart, CacheOpenBegin, CacheOpenPublished, FirstFramePresented }`, `void Mark(StartupMark) noexcept` (first write wins), `std::int64_t MsSinceProcessStart(StartupMark)` (-1 when unset), `void ResetForTest()`. It has no includes beyond `<atomic>`/`<cstdint>`/`<chrono>`, and the GLFW-free rule for `Source/Core/include` holds. Consumers: `AppController_LocalCacheDb.cpp`, `Source/Standalone/main.cpp`, the `cold-start` scenario and the Unreal module.
- **Scenario registry**: `cold-start` is registered in `SmatchetScenarioRegistry.cpp`. Its rows follow the existing `scenario.run` envelope (`data.rows`).
- **Logging contract (W5)**: `LOG_TRACE` only. Log ids (backend key, issue key, pane id, queue row id), counts, durations (ms), states and decision reasons. Never log secrets, tokens, URLs with query strings, summaries, descriptions, field values or comment text. Nothing is logged unconditionally per frame: per-frame sites log on a state change only. `Logf` checks the level before it formats, but it is a function, so its arguments are still evaluated: any argument that allocates (`std::to_string`, joined strings) sits behind `if (Logger::Instance().ShouldLog(LogLevel::Trace))`.
- No `ITracker*`, SQLite schema, config or MCP schema change.

## Files to modify

**W1 (PR 1)**
1. `Source/Core/src/Ui/SmatchetFieldIconRender.cpp:78-98`: streaming cap in `ProductionFetch`, plus TRACE on the fetch outcome (host only, byte count, status, ms).
2. `tests/fuzz/fuzz_icon_origin.cpp` (new), `tests/fuzz/CMakeLists.txt` (a `smatchet_add_fuzz_target` entry; closure `Ui/SmatchetFieldIconRender_detail.cpp` + `Tracker/TrackerHttpPure.cpp` and its transitive pure TUs `AiErrorRedact.cpp`, `Json/BoundedJsonParse.cpp`, copied from an existing driver that lists them), `tests/fuzz/corpus/icon_origin/` (seeds: the #2560 bypass strings, IPv6, port, protocol-relative), `tests/fuzz/README.md` (a Targets row).
3. `docs/security/attack-surface.md:16`: the priority-icon entry.
4. No new accumulator test: `tests/Core/CappedBodyAccumulator.test.cpp` already covers it. The streamed cpr path is checked by the bucket-B case in § Verification (Q-B).

**W3 (PR 1)**
5. `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp:568-622`: the background branch, toast helper, description and TRACE lines (command source, offline flag, outcome, ms; no summary text).
6. `tests/Commands/BuiltinFacetCommands.test.cpp:~1120`: new cases (see § Verification).

**W4 (PR 1)**
7. `Source/Core/src/AppController_LocalCacheDb.cpp`: keeps `:139-683` (status, open, migrations, import, reopen and rebuild entry).
8. `Source/Core/src/AppController_LocalCacheRecreate.cpp` (new): `:777-1224` (recreate worker, withdraw/release, `ToastCacheRebuildOutcome`, repair, `FinishCacheRecreate_`, pane rereads) and `RemoveLocalCacheDbFiles`, whose only caller is `:1044`.
9. `Source/Core/src/AppController_LocalCacheMaintenance.cpp` (new): `:684-776` (shutdown flush and the `kShutdown*Budget` constants), `:1225-1304` (test seams, `EnsureLocalCacheForUiTest` and the stale comment at `:1274`), and `:1305-1443` (retention sweep).
10. `Source/Core/src/Persistence/LocalCacheManager.cpp`: keeps the ctor, `ConnGuard`, tickets and sync-meta.
11. `Source/Core/src/Persistence/LocalCacheManager_Schema.cpp` (new): `QuarantinePath`, `InitFieldEditQueueSchema`, `InitTicketsV2Schema` (`:36-148`), `RebuildFreshAfterCorruption`, `ApplyWalPragmas`, `InitSchema` (`:393-535`).
12. `Source/Core/src/Persistence/LocalCacheManager_MetaAndChat.cpp` (new): cache-meta flags, one-time migrations and chat (`:1104-1301`).
13. `Source/Core/src/Persistence/LocalCacheManagerInternal.h`: declarations for any anonymous-namespace helper that now has callers in two TUs (named namespace `smatchet::persistence::detail`).

**W2 (PR 2)**
14. `Source/Core/include/StartupTimeline.h`, `Source/Core/src/StartupTimeline.cpp` (new), `tests/Core/StartupTimeline.test.cpp` (new) plus a `tests/CMakeLists.txt` entry.
15. `Source/Standalone/main.cpp` and the standalone frame loop in `StandaloneAppBootstrap.cpp`: `ProcessStart`, `FirstFramePresented`.
16. `AppController_LocalCacheDb.cpp` (`LaunchStartupCacheOpen_` `:440`, `FinishStartupCacheOpen_` `:496`): cache marks.
17. `Source/Core/src/Commands/Scenarios/ColdStartScenario.cpp` (new) and `SmatchetScenarioRegistry.cpp`.
18. `scripts/dev/perf-scenario-map.json`: the new rule.

**W5 (PR 2)**: TRACE only, in `AppController_LocalCacheDb*.cpp`, `AppController_LocalCacheRecreate.cpp`, `AppController_LocalCacheMaintenance.cpp`, `AppController_PaneOwnedPersist.cpp`, `Persistence/LocalCacheManager*.cpp` (ConnGuard wait > threshold, `RunTxn_` retries, corruption latch, salvage counts, retention sweep counts), `LocalCacheLocationMigration.cpp`, `EditMetaCacheService.cpp`, `IssueTransitionsCacheService.cpp`, `ProjectComponentsCacheService.cpp`, `AttachmentDiskCache.cpp`, `SmatchetImageTextureCache.cpp` (destroy-queue transitions), `Ui/SmatchetFieldIconDiskCache.cpp` and `Ui/SmatchetFieldIconRender.cpp` (resolve outcome, memo hit/expiry, offline skip).

CMake: Core `.cpp` files come from `GLOB_RECURSE CORE_SOURCES`, so no list edit is needed. Only the new test (row 14) and the fuzz target (row 2) need entries. `rg -l` on every new TU name returned 0 hits at authoring time.

### File-level changes

| File | Symbol | CMake variable |
|---|---|---|
| `Source/Core/src/Ui/SmatchetFieldIconRender.cpp` | `ProductionFetch` | — |
| `Source/Core/include/CappedBodyAccumulator.h` | `CappedBodyAccumulator` | — |
| `Source/Core/src/Ui/SmatchetFieldIconRender_detail.cpp` | `ParseHttpOrigin` | — |
| `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp` | `RegisterCreateCommand` | — |
| `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp` | `PostBulkTotalsToast` | — |
| `Source/Core/src/AppController_LocalCacheDb.cpp` | `RemoveLocalCacheDbFiles` | — |
| `Source/Core/src/AppController_LocalCacheDb.cpp` | `FinishStartupCacheOpen_` | — |
| `Source/Core/src/AppController_LocalCacheDb.cpp` | `EnsureLocalCacheForUiTest` | — |
| `Source/Core/src/Persistence/LocalCacheManager.cpp` | `InitTicketsV2Schema` | — |
| `tests/fuzz/CMakeLists.txt` | `smatchet_add_fuzz_target` | — |

## Existing utilities reused

- `CappedBodyAccumulator::Append` (`Source/Core/include/CappedBodyAccumulator.h:20`): the streaming cap. Its pattern is at `AttachmentAppUpdateService.cpp:475-483`.
- `MakeTrackerRedirectPolicy` / `MakeTrackerSslOptions`: the icon fetch keeps them (#2562).
- `smatchet_add_fuzz_target` (`tests/fuzz/CMakeLists.txt`): the `fuzz_ai_endpoint_sanitize` shape (`:317-323`).
- `ticket.set_field_bulk` UI-thread branch (`BuiltinCommands_TicketMutations.cpp:501-523`) and `PostBulkTotalsToast` (`:438-445`): the W3 pattern.
- `IAppThreading::LaunchBackgroundTask` and `IMainThreadPoster::PostCompletionToMainThread`: the worker and the post-back.
- `SmatchetToastManager::Instance().Push` and the localization keys `toast.quick_create` / `quickcreate.created` / `toast.queued_offline` / `quickcreate.queued_offline` (`SmatchetLocalization.cpp:57, 1253-1255`).
- `Logger::ShouldLog` (`Logger.h:41`): guards expensive TRACE arguments.
- Fake threading contexts in `tests/Commands/BuiltinFacetCommands.test.cpp:439-466` (`OnUi`, `HasFrameLoop` toggles).

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

W4 only. All counts are from develop `681dcc97`.

- `AppController_LocalCacheDb.cpp` (1,443 lines). **STAYS**: includes and `:139-683`, about 690 lines. **EXTRACT** to `AppController_LocalCacheRecreate.cpp`: `:777-1224` plus `RemoveLocalCacheDbFiles` (`:61-~100`), about 520 lines with includes. **EXTRACT** to `AppController_LocalCacheMaintenance.cpp`: `:684-776`, `:1225-1443`, about 340 lines. All three end under 1,200 lines, with room for the W2 and W5 additions.
- `LocalCacheManager.cpp` (1,301 lines). **EXTRACT** to `_Schema.cpp`: about 260 lines. **EXTRACT** to `_MetaAndChat.cpp`: about 210 lines. **STAYS**: about 850 lines, under 1,200.
- **Closure rule**: every function the moved methods call that is not already in another TU moves with its caller. If a helper has callers in two of the new TUs, it goes to `LocalCacheManagerInternal.h` (Persistence), or to a new `AppController_LocalCacheDbInternal.h` (Core `src/`) declared in a named namespace. Each new TU copies every non-self include of the original, and include-what-you-use trimming is deferred. `bash agent-layer/agents/scripts/project/test-lint-rules.sh --diff origin/develop` must show no new `duplication` or `include-cycle` failure.

## UX Pillar callouts

- **Pillar 1 (perf, 144 Hz / 6.94 ms steady-state)**: no steady-state change. W2 adds one relaxed atomic CAS per mark (four per process). The W5 per-frame sites log on edges only, and each Trace check is a level compare.
- **Pillar 2 (UI-thread never blocks > 100 ms without visible cue)**: W3 removes a UI-thread block that lasts a full tracker round trip (and an inline SQLite insert). W1 runs on a worker. No new UI-thread I/O.
- **Pillar 3 (never crash)**: W1 adds a fuzz driver and bounds memory during the fetch. The W3 worker closure copies the draft and holds only `IAppThreading*` / `IAppTicketMutations*`, which live as long as the app and are joined at shutdown, the same lifetime as `set_field_bulk`. The W4 split is a pure move.
- **Pillar 4 (accessibility — keyboard nav / font scaling / WCAG AA)**: no impact (the toast reuses existing UI).
- **Pillar 6 (offline-first)**: the W3 offline branch still queues through `QueueCreateOffline`, now on the worker, so `offline-write-bypasses-queue` stays clean. The live-create failure keeps `result.Error` and does not fall back to the queue silently (behaviour unchanged).

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI** — fires. PR 1: `cell-edit-burst` (the `LocalCacheManager*.cpp` rule) plus `idle` (the fallback for `AppController_LocalCacheDb*.cpp`, `BuiltinCommands_TicketMutations.cpp` and `SmatchetFieldIconRender.cpp`). PR 2: the new `cold-start` scenario through the new map rule, plus `cell-edit-burst`, `idle` and `priority-grid-scroll` (icon TRACE). `cold-start` stays out of `perf-pr-fast-set.json` until it has a baseline (Q-A).
2. **Pillar 2 static scanner** — fires favourably for W3, which removes `fut.get()` from the UI-thread palette path. The worker closure carries `/* PILLAR2_WORKER_ONLY */ // est-latency: ~tracker round trip (≤ HTTP timeout)`. W1 keeps the existing marker within 3 lines of `cpr::Get`.
3. **Dispatcher drain** — N/A: `MainThreadDispatcher::Drain()` is not touched. The W3 toast uses the existing completion queue.
4. **Visible-cue bucket-E harness** — N/A: no new stall over 100 ms. W3 removes one, and the toast is the cue.
5. **Marker inventory** — N/A: no `SMATCHET_UI_PERF_SCOPE` markers are added. (`StartupTimeline` marks are not perf-scope markers.)

**Pre-push local check**: `docs/guides/perf-workflow.md` § Gate-check vs baseline (Step 7) against the scenarios above, for each PR.

**Override**: `perf-out-of-band` only for an intentional, baselined regression.

## Risks / non-goals

- **W3 Lua contract shift**: a UI-thread Lua `ticket.create` now gets `{started:true}`. Accepted: it is the same rule as `set_field_bulk`, it is documented in `c.Description`, and the Lua `create_issue` binding is a separate path (out of scope).
- **W3 double submit**: the palette can fire a second create while one is in flight. Accepted: the live create is not idempotent today either. No latch is added (non-goal).
- **W1 cpr callback abort**: `cpr` reports an aborted write as an error, so `Exceeded()` is checked first so the reason stays "too large". The test reads the reason, not the cpr error code.
- **W1 fuzz closure drift**: `TrackerHttpPure.cpp` pulls `AiErrorRedact` and `BoundedJsonParse`. If that closure grows past pure TUs, move `ParseHttpOrigin` into a `SmatchetIconOriginPure.{h,cpp}` pair (pre-authorised).
- **W2 Unreal divergence**: the plugin has no `main`. Its `ProcessStart` is the module `StartupModule`. The marks are informational, and the cold-start scenario is standalone-only.
- **W4 merge conflict with W2/W5**: this is why they wait for PR 2.
- **W5 log volume / PII**: Trace is off by default. A reviewer greps each new `LOG_TRACE` for `Summary`, `Description`, `Token`, `Body` and URL arguments.
- **Dual-target build**: all of it is in `Source/Core/` and compiles for DX12. `StartupTimeline.h` stays GLFW-free.
- No save-format, schema, config, localization or MCP wire change, apart from the documented `ticket.create` UI-thread result.

## Implementation handoff

**PR 1** (the plan plus W1, W3 and W4, in parallel worktrees, then batched on one branch):

- **W1** — *Owner*: `Source/Core/src/Ui/AGENTS.md` (icon fetch) and the security docs. *Write set*: rows 1–3, `tests/fuzz/**`. *Invariants*: no redirect, same trust anchor, worker-only marker within 3 lines. *Inventory*: `SmatchetFieldIconRender.cpp:84-86:marker+cpr::Get`, `:93:post-hoc cap`; `AttachmentAppUpdateService.cpp:475-476:pattern`; `SmatchetFieldIconRender_detail.h:48, 57, 62, 66:fuzzed API`. *Order*: independent.
- **W3** — *Owner*: `Source/Core/src/Commands/AGENTS.md`. *Write set*: rows 5–6. *Invariants*: no SQLite or blocking wait on the UI thread; `offline` still goes through the queue; no new localization key. *Inventory*: `BuiltinCommands_TicketMutations.cpp:589:QueueCreateOffline`, `:597-598:CreateIssueAsync().get()`, `:513:the branch to copy`, `:609:AsyncSafe=false` (keep). *Order*: independent. Its commit carries `Fixes #2580`.
- **W4** — *Owner*: `Source/Core/src/Persistence/AGENTS.md` (LCM) and Core `AppController` (no leaf). *Write set*: rows 7–13. *Invariants*: no logic change; `ConnGuard` rules (Persistence `AGENTS.md:12`) unchanged; the stale comment at `AppController_LocalCacheDb.cpp:1274` is reworded to the open-timeout truth. After a 30 s `WaitForLocalCacheOpen` timeout, the startup open is still running, and its later publish replaces the throwaway cache; `LaunchPaneOwnedRestore_` already settled against the empty in-memory file, so the publish only drains (`AppController_PaneOwnedPersist.cpp:84-86`). The implementer confirms this against the code before writing it. *Order*: independent of W1/W3, but it must land before PR 2.

**PR 2** (W2 then W5, one branch, after PR 1 merges):

- **W2** — *Owner*: the perf tooling (`perf-gatekeeper` skill), Commands/Scenarios and Core. *Write set*: rows 14–18. *Order*: first in PR 2.
- **W5** — *Owner*: each leaf `AGENTS.md` of the files listed under W5 (Persistence, Sync, Ui). *Write set*: the W5 list; TRACE lines and `ShouldLog` guards only. *Order*: after W2, so the startup marks also log one TRACE line each.

W1 and W3 add TRACE lines to their own new code in PR 1, under the § Interface contracts logging contract. W5 covers the code that already exists.

## Verification

- **Bucket A (pure-logic doctest)**: W2 `StartupTimeline.test.cpp` (first write wins, -1 unset, ordering). W3 cases in `BuiltinFacetCommands.test.cpp`: (a) a UI thread with a frame loop returns `started` before a fake `CreateIssueAsync` future resolves, and the toast posts after it resolves; (b) the same for `offline=true` (the queue call happens on the worker thread); (c) a UI thread without a frame loop (CLI) and off the UI thread keep the synchronous `{ok, issueKey}` / `{queued, offlineId}`; (d) no threading facet gives Failure. Run with `SmatchetCommandsTests` in `build/posix-core-check`, and with `SmatchetTsanTests` (`ninja-test-linux`) for the worker/post-back race.
- **Bucket B (seam)**: W1 test through `SetIconFetchFnForTest` cannot cover the cpr path, so a loopback `httplib` server test streams 600 KiB and asserts `Err("Response too large.")` with peak body ≤ cap, if `tests/Core` already has a loopback-server rig. Otherwise it is backlogged (no silent residue).
- **Fuzz**: `fuzz_icon_origin` builds under `ninja-fuzzer-linux`. The `ctest` `-runs=0` smoke passes, and a local `-max_total_time=60` run finds nothing.
- **Bucket E (ImGui Test Engine, `cmake --build --preset ninja-ui-test-msvc`)**: N/A for new tests. The existing `bulk_field_edit` and `offline_first` suites are rerun for W3/W4. A Pillar-2 p99 check of the palette create is covered by the scenario named in the perf gate.
- **Bash-driver scenario / screenshot / sanitizer**: `scripts/dev/perf-run.sh cold-start` produces the three rows (W2). For W5, a Trace-level `--spawn` `idle` run plus a cache recreate shows TRACE lines for open, publish, recreate and sweep, with no per-frame repeat (grep the log for repeated lines over 600 frames).
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target). On Linux, `ninja-test-linux` and `posix-core-check`.
- **Lint gate**: `bash agent-layer/agents/scripts/project/test-lint-rules.sh --diff origin/develop` shows no FAIL (W4: `tu-line-ceiling` WARN cleared for both files; no `duplication` or `function-too-long` regressions). Run `clang-format -i` on every changed C++ file.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: the canonical `scripts/dev/test-docs.sh` suite is green (it enumerates the doc-validation steps; defer to the script). A red doc-validation job blocks merge even though it is non-required.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: stress-test this plan against the domain model and sharpen its terms before finalising, and record the outcome. Required for every plan.
- **Manual residue**: the W3 visual check of the toast in the running app (from #2580's notes) is covered by bucket A plus the existing toast UI. If a reviewer requests a bucket-E case, it gets a `docs/self-improvement/categories/test/` entry.

## Open questions

- **Q-A (user / perf-gatekeeper owner)**: should `cold-start` join `perf-pr-fast-set.json` after its first CI baseline, or stay map-only? Default: map-only until a baseline exists.
- **Q-B (probe, W1 implementer)**: does `tests/Core` have a loopback HTTP rig that a streamed-body test can reuse? It decides bucket B versus a backlog entry.
- **Q-C (probe, W4 implementer)**: confirm the open-timeout behaviour described for the `:1274` comment before rewording it.
- **Q-D (user)**: should W5 also add a `log.level` palette shortcut to switch to Trace at runtime, or is the config setting enough? Default: config only (non-goal).

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here (async click-driven `QueueCreateOffline`, a `ticket.create` in-flight latch, routing icon fetches through `TrackerHttpClient`, adding `cold-start` to PR-fast), and revise or delete them.

- **Async click-driven `QueueCreateOffline`** (NewIssueDraft, QuickCreate, Lua `create_issue`): still the named exception from cache-hardening, left to its own follow-up.
- **`InFlightClaim` → `LaunchClaim`** in the icon renderer: an existing debt entry; no action here.
- **Negative-memo clock seam** for the icon cache: an existing test backlog entry.
- **Icon fetches through `TrackerHttpClient`; a bounded icon worker pool**: follow-ups from cache-hardening; no action.
- **Runtime log-level toggle** (Q-D): no action unless the user asks.

## Implementation log
- `08e6ac73` · PR 1 (#2583): W1, priority-icon fetch streaming cap (`CappedBodyAccumulator` through a cpr `WriteCallback`), `fuzz_icon_origin` + 18-seed corpus, `attack-surface.md` entry, icon strings sanitised in trace lines, `DescribeIconUrlRefusal` reason fix. W3, the palette `ticket.create` runs off the UI thread (Fixes #2580), inline up-front refusals (`IAppTicketMutations::OfflineCreateRefusal`), UI-thread namespace latch for offline create, broken-promise handling. W4, a pure-move split into `AppController_LocalCacheRebuild.cpp` and `Persistence/LocalCacheManager_Tickets.cpp`, plus the stale `EnsureLocalCacheForUiTest` comment. This plan.
- PR 2 (this PR): W2, `StartupTimeline` (process start, cache-open begin, cache published, first frame), the `cold-start` scenario, perf-map rules for the cache, startup, ticket-mutation and icon files. W5, TRACE pass over the cache paths with subsystem prefixes, a "Diagnosing with a Trace log" section in `Persistence/AGENTS.md`, the `CacheTraceLogging` test, `StandaloneAppBootstrap` applying `LogMinLevel` before `Initialize`.

## Deviations from plan
- **W4 seams**: each file split two ways, not three. `AppController_LocalCacheRebuild.cpp` holds recreate/repair/reopen, and `LocalCacheManager_Tickets.cpp` holds the ticket-row methods. Both parents are under the 1,200-line ceiling, so no third TU was needed.
- **W1 test seam**: `SetIconFetchFnForTest` replaces the whole fetch, so it cannot exercise the cap. A `ProductionFetchForTest(url)` seam plus a loopback `httplib` server test (`SmatchetFieldIconFetch.posix.test.cpp`) was added instead (Q-B: a loopback rig existed).
- **W3 inline refusals**: a refusal known up front (read-only, no backend or queue, enqueue block) returns inline, as before. Only work that has started goes to the worker and reports through a toast. The new `IAppTicketMutations::OfflineCreateRefusal()` virtual does the offline checks cheaply on the UI thread.
- **W2 coverage**: `ticket-mutations` and `SmatchetFieldIconRender*.cpp` were also mapped (the plan probe found them mapped to nothing). `cold-start` waits until `--maxFrames` when the launch open degrades to session-only, so a failed open never reports a cache-open time.
- **W5 scope**: `KeyedLookupCache.h` internals are not traced, because its admission runs every frame; the services trace admission instead. Enqueue of creates and field edits keeps its existing INFO "queued … id=" lines. Backend keys like `Jira@host#hash` can be redacted by `RedactLogLine` at ingestion, which is unchanged (a user decision).
- **W5 bootstrap**: `StandaloneAppBootstrap` now applies `cfg.LogMinLevel` before `AppController::Initialize`. Before this, startup lines could never reach a Trace log. This is logging-only.
- **Open questions**: Q-A, the user added `cold-start` to `perf-pr-fast-set.json` (2026-12-04), report-only until a calibrated per-scenario policy exists. Q-B, yes (loopback rig). Q-C, confirmed (the restore stays unsettled after a 30 s open timeout). Q-D, config only.

## Verification (actual)
- PR 1 (#2583): SmatchetCommandsTests 161/161 and SmatchetTsanTests 1878/1878 (1 skipped). Mutation checks: reverting to UI-thread `.get()` fails the #2580 test, and an always-continue write callback fails the cap test. `fuzz_icon_origin` ran 61 s, 3.47M execs, no crash. CI 39/39 green.
- PR 2: SmatchetCommandsTests 171/171 and SmatchetTsanTests 1884/1884 (1 skipped). The `StartupTimeline` unit tests and the `ColdStartTimeline` and `CacheTraceLogging` tests pass. The reopen-guard mutation check fails as expected. Lint gate, `pillar2-scan` and format are clean. Two gate reviewers confirmed no findings at Medium or above, and the Lows were fixed.
- Not run: `perf-run.sh cold-start` against a real standalone build (none in the cloud containers), the MSVC/DX12 dual-target build (CI), and a Trace-level `--spawn` idle run to check for lines repeating every frame.
- SmatchetTests (posix-core-check) had one failure outside this diff: `UTF-8 value round-trips to UTF-16 (CR Bundle A1)` in `SubprocessCapturePure.test.cpp`, likely locale. CI is authoritative.

- **Gap (W5, not-run; closed 2026-12-04)**: at ship time no test checked that `StandaloneAppBootstrap::InitAppAndPlugins` applies `cfg.LogMinLevel` before `AppController::Initialize`. Closed by `AppController::InitializeAtConfiguredLogLevel` plus two `CacheTraceLogging.posix.test.cpp` doctests that run a full headless `Initialize`; see the applied entry "The standalone bootstrap's log level before Initialize has no test" in `docs/self-improvement/categories/applied.md`. Residual gap: a bootstrap edited back to a bare `Initialize` call is not caught, because the standalone TU is not linked into a test binary.
