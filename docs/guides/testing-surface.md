# Testing surface — overview & gap guide

**Purpose.** A standing map of *what is tested, how it gates, and where the holes
are* — so an audit of Smatchet's test coverage is a **re-run, not a re-derivation**.
Read this before proposing test work, scoping a "we need more coverage" task, or
reasoning about why a class of bug reached `develop`.

**Status.** Snapshot captured 2026-06-13 against `develop`. The numbers drift;
the *shape* (which lanes gate, which are advisory, which voids exist) is stable.
Refresh the numbers with the [§ Refresh recipe](#7-refresh-recipe) — don't trust a
stale count, re-run the one-liner.

Related: [`test-authoring` skill](../../agent-layer/agents/_shared/skills/test-authoring/SKILL.md) (the
5-bucket taxonomy authority, the verification gate and the unit-rig rules), [`quality-pillars.md`](../../agent-layer/docs/agent-rules/quality-pillars.md)
(the invariants tests defend), [`merge-gates.md`](../../agent-layer/docs/agent-rules/merge-gates.md)
(how checks become merge-blocking), [`ci-required-check-pattern.md`](../../agent-layer/docs/agent-rules/ci-required-check-pattern.md)
(why a check is/ isn't *required*). The dated whole-tree audit — measured coverage, what
ships untested, the path to 100% and the release gate — is
[`TESTING_INFRA_AUDIT.md`](../audits/TESTING_INFRA_AUDIT.md) (2026-12-25); where the
counts below differ from it, the audit is newer.

---

## 1. Inventory (snapshot 2026-06-13)

| Layer | Count | Location | Runner | Gate status |
|---|---|---|---|---|
| Unit (doctest, pure C++14) | **156** | [`tests/Core`](../../tests/Core) | ctest (`ninja-test-msvc`) | **required** — `Windows + MSVC` |
| Lua sandbox/timeout/bindings | 4 | [`tests/Lua`](../../tests/Lua) | ctest | **required** |
| MCP dispatch/envelope/schema | 4 | [`tests/Plugins/Mcp`](../../tests/Plugins/Mcp) | ctest | **required** |
| Contract snapshots (release gate R6) | 12 files | [`tests/contracts`](../../tests/contracts/README.md) | `SmatchetCommandsTests` (Linux, `Mobile — POSIX core compile gate (Linux clang)`) + `SmatchetLuaTests` (ctest) + `test-ui-contract-app-profile.sh` (bucket-E) | **blocks** on any difference; regenerated only by `scripts/dev/update-contract-snapshots.sh` |
| In-app updater (release gate R8) | 2 files | [`tests/Core/AppUpdateCheck.test.cpp`](../../tests/Core/AppUpdateCheck.test.cpp), [`tests/Core/AppUpdateListing.test.cpp`](../../tests/Core/AppUpdateListing.test.cpp) | `SmatchetTests` (ctest, Windows: adds the download and launch cases) + `SmatchetCommandsTests` (Linux) | **required**. Stand-ins only: a string or a loopback server, never GitHub. The steps are reached through `Source/Core/src/AppUpdateInternal.h`, which no other product file may include (`scripts/dev/test-updater-seam.sh`). Not covered: the dialog and the installer wizard end to end |
| Staged exposure (release gate R8) | 63 cases | [`tests/bats/release_promote.bats`](../../tests/bats/release_promote.bats) | `test-all.sh` (`test-release-promote-bats.sh`) | **required**. `release-gate.py exposure` and `promote` against a stand-in `gh`; the workflow wiring is held by `release_workflow_shape.bats`; taking an update back is proven by the "back to ..." rows of `upgrade-matrix.py` (`release_upgrade_matrix.bats`; with real installers, the installer lanes) |
| Release escapes (release gate R9) | 34 + 16 cases | [`tests/bats/release_escapes.bats`](../../tests/bats/release_escapes.bats), the `escapes:` cases of [`tests/bats/release_gate.bats`](../../tests/bats/release_gate.bats) | `test-all.sh` (`test-release-escapes-bats.sh`, `test-release-gate-bats.sh`) | **required**. `release-escapes.py check` on stand-in trees and on the ledger as committed ([`tests/release-escapes/`](../../tests/release-escapes/README.md)), which is also what re-proves every recorded test on each pull request; `release-gate.py run` and `escapes` against a stand-in `gh`. The proof reads sources and does not run the recorded tests |
| LuaConsole plugin | 1 | [`tests/Plugins/LuaConsole`](../../tests/Plugins/LuaConsole) | ctest | **required** |
| Bucket-A CLI probe (`test-*.sh`) | 39 | [`scripts/dev`](../../scripts/dev) | `test-all.sh` | partial — non-UI subset in `Windows + MSVC` |
| Bucket-E ImGui Test Engine | **58** (2026-08-29) | [`tests/ui`](../../tests/ui) | `ninja-ui-test-msvc` | **blocks** on broken harness AND on per-test failures (`status=fail` fails lane-integrity since 2026-08-29, PR #2161) |
| Bucket-C screenshot diff | **goldens** | [`tests/golden`](../../tests/golden) | Mesa headless | **blocks** on broken harness; golden-diff verdict advisory (step-level mask) |
| Bucket-D sanitizer (ASan/UBSan/TSan) | — | CI presets | ASan/UBSan/TSan | ASan+UBSan **required** (Slice C); TSan paths-scoped PR + nightly |
| bats (agentic tooling) | 34 | [`tests/bats`](../../tests/bats) | bats | pre-push + `Shell lint` |
| agent-eval | **3** | [`tests/agent-eval`](../../tests/agent-eval) | `agent_eval_run.bats` | thin |
| Fake/support fixtures | 18 | [`tests/support`](../../tests/support) | — | (shared seams) |

Source under test: **255** `.cpp` in `Source/Core/src` (largest subsystems: Ui 75,
Tracker 52, Commands 51).

**Reading the table:** the strength is the 156 pure-logic units — they span every
subsystem and gate on every PR via ctest. The residual weakness is dynamic/visual
*verdicts*: bucket-C and bucket-E now BLOCK on a broken harness (zero-pass /
lane-integrity teeth, and the all-gates-blocking flip makes every check-run block
unless its name contains `advisory`). Bucket-E's per-test verdicts BLOCK too
(lane-integrity fails on `status=fail` since 2026-08-29, PR #2161); the one
remaining step-level mask is bucket-C's per-scenario golden diff. See § 3.

---

## 2. The 5-bucket taxonomy (authority: `test-authoring` skill § Judgement)

Every verification item maps to one bucket. If it doesn't, the gap is **test
infrastructure**, never "manual forever."

| Bucket | Shape | Tactic | Gating reality |
|---|---|---|---|
| **A** Headless CLI probe | "fn X returns Y" / Lua outputs Z | `debug.<feature>_test` JSON + bash assert | required (non-UI subset) |
| **B** Scenario + `perf.snapshot` | "frame ≤ N ms" / "cache hit 100%" | `IScenario` drives N frames, asserts rows | perf-fast subset required |
| **C** Screenshot diff | "cell renders red" / "icon visible" | PNG sentinel-colour scan vs golden | lane blocks on broken harness; golden-diff verdict advisory (step mask) |
| **D** Sanitizer build | "no UAF on shutdown" / "no leak" | run scenario under ASan (`ninja-msvc-asan`) or ASan + UBSan (`ninja-clang-asan`, clang-cl from LLVM 22 — [BUILD.md § Stack facts](../../BUILD.md#stack-facts)); exit code = assertion | required (Slice C) |
| **E** ImGui Test Engine | "drag column" / "type → autocomplete" | drives real ImGui widget tree | lane blocks on broken harness and on per-test failures |

### 2.1 Bucket-E traps — docked Preferences + modals

Two harness traps that each read as a product defect ("the widget does not exist")
and each cost hours to re-derive:

- **The docked Preferences body stops being submitted.** Preferences is a docked
  tab; `beginPreferencesWindow` ([`SmatchetPreferencesUi.cpp`](../../Source/Core/src/Ui/SmatchetPreferencesUi.cpp))
  selects it only while `g_ui.requestPreferencesFocus` is armed and clears the latch
  once the tab resolves. On any later frame where a sibling tab holds the dock node,
  `Begin()` returns false and no body widget is drawn. Arming from the test coroutine is not enough —
  `ItemExists` / `ItemClick` / `ItemInfo` yield frames internally, and those run
  un-armed. Re-arm from **`GuiFunc`**, which runs every frame while the test is
  active (`ArmPreferencesFrame` in [`prefs_test_fixture.h`](../../tests/ui/prefs_test_fixture.h)
  also clears persisted collapsed sections, whose bodies never run).
- **An open `Update Available###AppUpdateAvailable` modal inhibits everything
  beneath it** — it owns `g.NavWindow` and nulls the hovered window, including over
  a test's own replica windows. One cause, three symptoms: an `ItemClick` that never
  lands, `"Unable to set NavId"` on `ItemNavActivate`, items that never register.
  Drivers that call `ui_test_isolate_home` from the shared preamble
  ([`scripts/dev/lib/ui-test-driver.sh`](../../scripts/dev/lib/ui-test-driver.sh))
  export `SMATCHET_UPDATE_CHECK=0`, so the startup check never opens it. A test that
  must run without that calls `DismissAppUpdateModal` (same header) every frame from `GuiFunc`
  — `ctx->PopupCloseAll()` closes it once but does not stop it reopening.

The same preamble boots each driver against a throwaway profile (`--seed` for a
configured one; pin it with `SMATCHET_UI_TEST_HOME`), hard-fails a stale exe
(`SMATCHET_ALLOW_STALE_EXE=1` to override), and captures a spawn through a file so
an orphaned `--spawn` child cannot wedge the run;
[`ui_driver_filters.bats`](../../tests/bats/ui_driver_filters.bats) holds every
`test-ui-*.sh` to it and to a default filter that names a registered test.

A case that cannot run logs `SKIP: <reason>` and returns, and the engine counts it as
passed. The result therefore carries a `skipped` count, and under a driver
(`SMATCHET_UITEST_FAIL_HOLLOW_RUN=1`, exported by the preamble) a run in which every case
skipped **fails**. Over all lanes, the job "Every UI test runs in a lane"
([`ui-test-coverage.py`](../../scripts/ci/ui-test-coverage.py)) fails when a test skipped in each of
them; [`not-run-in-ci.txt`](../../tests/ui/not-run-in-ci.txt) lists the exceptions with their reasons.
To check what the app writes at exit, use the quit-then-relaunch shape of
[`test-ui-window-relaunch.sh`](../../scripts/dev/test-ui-window-relaunch.sh): two launches on
one profile.

### 2.2 Unit rig — doctest facts

The generic rules (one `TEST_CASE` per public function, `CHECK` over `REQUIRE`,
capture by running, shape-not-literal, append at the end, fakes not adapters) are in
the `test-authoring` skill § Unit rig. The project facts they apply to:

- **Target and switch.** `SmatchetTests` (`add_executable` in
  [`tests/CMakeLists.txt`](../../tests/CMakeLists.txt), `main` in `tests/test_main.cpp`,
  doctest pinned via FetchContent) builds only when `SMATCHET_BUILD_TESTS=ON`. The
  option is OFF by default; `ninja-test-*`, `ninja-debug-*`, `ninja-msvc-asan`,
  `ninja-publish-msvc` and `ninja-publish-msvc-arm64` turn it on (`CMakePresets.json`;
  the Linux test/TSan/fuzzer presets turn it on too but build only their own subset
  targets). The other ASan presets leave it off — pass `-DSMATCHET_BUILD_TESTS=ON`, as CI
  does. The app targets never link test code.
  doctest is the only unit framework (no GoogleTest, no Catch2).
- **Explicit test list, globbed production sources.** The production targets collect
  `Source/Core/src/**/*.cpp` with `file(GLOB_RECURSE … CONFIGURE_DEPENDS)` in
  `Source/Core/CMakeLists.txt`, so a new production TU needs no CMake edit.
  `SmatchetTests` instead lists every test `.cpp` and every production `.cpp` it links
  (a curated per-test link closure), so a new pure helper needs BOTH its source and its
  test added there. Registration by glob is unsafe here (`process-rules.md` § "GLOB
  auto-registration of `tests/Core/*.test.cpp` is UNSAFE").
- **False-green guard.** Configure FATALs when a `tests/Core/*.test.cpp` or
  `tests/Plugins/*/*.test.cpp` on disk is referenced nowhere in `tests/CMakeLists.txt`;
  `agent-layer/agents/scripts/core/check-test-list.sh` is the fast local mirror for `tests/Core`.
- **Parallel appends.** `tests/CMakeLists.txt` carries `merge=union` in `.gitattributes`;
  append each new entry at the END of its list so parallel test PRs union cleanly.
- **Fakes, not adapters.** `SmatchetTests` does not compile `AppController.cpp`, so a
  production adapter such as `GridContextDepsAdapter.cpp` (a `*Deps` interface
  implemented against a live `AppController&`) fails the link with unresolved
  `AppController::*` symbols. Use the fakes in [`tests/support`](../../tests/support)
  (`FakeOfflineQueueDeps`, `FakeTicketSyncDeps`, `FakeFieldEditDeps`,
  `FakeConnectivityDeps`, `FakeEditMetaDeps`, `FakeSyncCache`, `FakeTrackerClient`). A test
  that needs a real headless `AppController` goes in `SmatchetCommandsTests` (Linux,
  `SMATCHET_BUILD_POSIX_CORE_CHECK=ON`, links the whole-core archive), where
  `AppControllerCacheRecreate.posix.test.cpp` uses the adapter legitimately.
- **SQLite-free sync tests.** The service-test TUs and deps fakes in
  `_smatchet_pure_sync_test_files` (`tests/CMakeLists.txt`) must not construct
  `LocalCacheManager` or include `LocalCacheManager.h` / `SqliteMemFixture.h`; configure
  FATALs if they do. They reach the cache through `FakeSyncCache` (ADR-0020).
- **Scope: prefer pure units; heavier surfaces use `tests/support` fixtures and loopback
  HTTP fixtures.** `SmatchetTests` links ImGuiLib, SQLiteCpp, cpr and cpp-httplib, so a
  database path uses `SqliteMemFixture.h` (in-memory) or `TempDbFile.h` (file-backed,
  corruption cases), and an HTTP path uses `JiraCatalogHttpFixture.h` /
  `AiHttpFixture.h` / `HttpRequestCapture.h` (in-process loopback server). Widget
  interaction and dock layout are bucket E (`tests/ui`); Lua binding glue is
  `SmatchetLuaTests` (`tests/Lua`, `LuaHostFixture.h`); untrusted-byte parsers also get a
  `tests/fuzz` target. Pure decision logic inside a heavy subsystem is lifted into a
  small header first — `OfflineQueueReplayPolicy.h` (the replay-attempt cap) is the model.
- **Other doctest targets.** `SmatchetLuaTests` (`tests/Lua`), `SmatchetCommandsTests`
  (above), and the curated ImGui-free subset `SmatchetTsanTests`, built by
  `ninja-tsan-linux` (under TSan) and by `ninja-test-linux`
  (`SMATCHET_CORE_TEST_SUBSET=ON`, no sanitizer).
- **One side of a comparison must not change what the other reads.**
  `CHECK(rule.Filter(rows) == (rows.size() == 3))` passes with Clang and fails with MSVC,
  because C++14 leaves the order of the two sides open. Store one side in a variable
  first. `Mobile — POSIX core compile gate (Linux clang)` rejects it in the changed test
  files it compiles; `tests/ui` and Windows-only tests are not checked, and the forms the
  check does not see are listed in `scripts/dev/check-operand-order.query`. Locally:
  `python3 scripts/dev/check-operand-order.py --base origin/develop`.
- **Run.** `cmake --build --preset ninja-test-msvc --target SmatchetTests`, then
  `ctest --preset ninja-test-msvc` from the repo root (equivalent:
  `cd build/ninja-test-msvc && ctest --output-on-failure`, the form CI uses). In a Linux
  container: `cmake --preset ninja-test-linux && cmake --build --preset ninja-test-linux
  && ctest --preset ninja-test-linux`.
- **Before a push from Linux**, run the whole unit suite too: the presets above leave most of it
  out, and CI runs `SmatchetTests` on Windows only.
  `cmake --preset posix-core-check -DSMATCHET_BUILD_TESTS=ON && cmake --build --preset posix-core-check
  --target SmatchetTests SmatchetCommandsTests`, then run both programs in
  `build/posix-core-check/tests/` from the repo root. After a change under `tests/support/` or
  `tests/ui/`, also run `bats tests/bats/ui_test_driver_lib.bats`: it checks the list of files a
  UI-test exe is rebuilt for. An unused parameter stops only the MSVC build (C4100); compiling
  the changed file with `-Wunused-parameter` finds it.

---

## 3. CI gating map — required vs advisory (the asymmetry)

**Required contexts on `develop`** (branch protection, [`project.config.json`](../../project.config.json) § `branch_protection`) — 9 (Slice C promoted Coverage + both sanitizers, 2026-06):

1. `Test-delta gate` — every `Source/Core/` change needs a test-file delta (ubuntu)
2. `Windows + MSVC` — ctest (units/Lua/MCP) + non-UI bucket-A
3. `Windows + MSVC (Smatchet light — AI/Whisper/MCP off)` — dual-target + DX12 compile
4. `Shell lint (shellcheck)`
5. `Doc anchors + agent contract` — doc-validation suite
6. `Perf PR-fast (windows-2022)` — diff→scenario subset (Pillar 1)
7. `Coverage (windows-2022 + OpenCppCoverage)` — line-coverage floor (`--threshold 65`)
8. `Sanitizer (ASAN via MSVC)` — Debug ASan: android-openssl ctest probes + instrumented doctest rig (Core PRs; `skipped`=success otherwise)
9. `Sanitizer (UBSan via Clang)` — RelWithDebInfo Clang ASan+UBSan ctest (Core PRs; `skipped`=success otherwise)

> **Config↔live drift caveat:** these names are only *enforced* once
> `agent-layer/agents/scripts/core/setup-branch-protection.sh` re-runs (a manual full-replace PUT
> that lives in **no** workflow). Editing `branch_protection.required_contexts` is
> inert until then — the exact gap that let the #1227 red-Coverage merge escape (live
> ruleset had 6 contexts, config listed 7). Slice C re-ran the apply script as Phase 2.

**Outside branch protection** — but NOT free-running: the all-gates-blocking flip
(`MERGE_GATES_BLOCK_ALLOWLIST_RE="."`,
[`merge-gates.d/00-common.sh`](../../agent-layer/agents/scripts/core/merge-gates.d/00-common.sh):43)
makes the merge-poller block on EVERY check-run unless its name contains
`advisory`. The only check exempt by name is `Mobile texture-guard smoke (…,
advisory)`. What remains soft is *step-level*, inside otherwise-blocking checks:

| Check | Trigger | What still doesn't block | Risk |
|---|---|---|---|
| **Bucket-C screenshot diff** | PR (`needs: windows-msvc`) | per-scenario golden-diff step mask (goldens are per-developer, 0/7 CI-native) — lane-integrity + zero-pass teeth DO block | visual regression verdict advisory until CI-native goldens |
| **Bucket-E UI tests** | PR | nothing per-test since 2026-08-29 (PR #2161): lane-integrity fails on sentinel `status=fail`; the run step's `continue-on-error` masks only the unreliable exe exit code | — |
| **Mobile texture-guard smoke (advisory)** | PR | whole check (name-exempt; until 2026-12-22 its command lacked the `cmd` token and never ran the scenario) | no mobile texture gating until green runs of the corrected command + re-graduation |
| **TSan (Linux)** | PR (paths-scoped) + nightly cron | not branch-`required` (path-filter deadlock) — but a red run still blocks the poller | data-race gating poller-level only |
| **Sanitizer-nightly / perf-full / tsan nightly** | cron | backstop, not PR-gating | regressions surface next day |

**The load-bearing consequence.** UX Pillars 1-3 (perf / no-freeze / no-crash)
are described as auto-fail. Slice C closed the biggest gap — `Coverage` +
`Sanitizer (ASAN via MSVC)` + `Sanitizer (UBSan via Clang)` are now **branch-required**,
so a direct `gh api …/merge` can no longer bypass them (GitHub rejects the merge
until each reports green or `skipped`). The residual escape is narrower than it
used to be: the **bucket-C/E** dynamic lanes no longer carry any job-level
`continue-on-error` — their broken-harness teeth (zero-pass, lane-integrity)
block, and the all-gates-blocking flip means the merge-poller
([`merge-gates.sh`](../../agent-layer/agents/scripts/core/merge-gates.sh)) blocks on the
check-runs themselves (the 2026-06-15 "`Bucket-` dropped from the allow-list"
state was superseded when the allow-list was retired; the underlying
"exe can't boot" premise was falsified 2026-06-18 — the exe boots in ~2 s under
llvmpipe; see `bucket-mesa-exe-boot` in
[`applied.md`](../self-improvement/categories/applied.md)). Bucket-E's per-test
verdicts now BLOCK (2026-08-29, PR #2161 — lane-integrity fails on sentinel
`status=fail`). What remains advisory is
one documented **step-level mask**: bucket-C's per-scenario golden diff (goldens
per-developer, not CI-native — every verdict + golden age still reports to the
job summary). **Documented escape:** PR #1180 shipped red bucket-C/E under a
`cr-out-of-band` override (postmortem owed — pre-flip state).

---

## 4. Subsystem coverage map

| Subsystem | `.cpp` | Coverage character | Hot spot |
|---|---|---|---|
| **Tracker** (strict) | 52 | Heavy **pure-mapping** (Jira/Plane/GitHub mapping, field parsers, JQL) | ✅ logic / ❌ HTTP transport |
| **Ui** | 75 | Pure-logic units + 58 bucket-E TUs (per-test verdicts blocking) | bucket-C golden verdicts non-gating |
| **Commands** (strict) | 51 | Scenario + CLI-probe + palette/fuzzy units | good |
| **Sync / Offline** (strict) | 3 | Queue-replay, conflict-merge, two-backend replay units | good |
| **Persistence** (strict) | 5 | LocalCache + migration units (happy-path) | ❌ corruption/BUSY |
| **Config** (strict) | 5 | Migration + concurrency units | good |
| **Privacy** | 1 | EmailMask / redact units | good |
| **Vcs** | 3 | VcsSubmission + P4Annotate parse/E2E units | good |
| **Diagnostics** | 3 | CrashSink, MemoryTelemetry, PerfSampleRing | good |
| **Imaging** | 1 | ParseImageDimensions, WavWriter | ❌ no fuzz |

---

## 5. Known gaps (ranked, durable)

Each gap is tagged with its backlog status — `[tracked]`, `[partial]` (a
narrower slice is tracked), or `[UNBACKLOGGED]`. The full entry → file → status
mapping is in [§ 5.1](#51-backlog-cross-reference); the tags here are the
one-glance summary.

1. **Visual *verdicts* still advisory** (narrowed twice 2026-08-29 — lanes block
   on broken harness; bucket-E per-test verdicts now BLOCK via lane-integrity,
   PR #2161). Residue = one step-level mask: bucket-C's golden diff (no CI-native
   goldens). *Highest leverage to fix.* — **[tracked]** roadmap Slice B residual (b)
   ([`testing-surface-roadmap.md`](../plans/testing-surface-roadmap.md) § Deviations).
2. **No HTTP-transport integration tests.** All Tracker coverage is `*Pure`
   mapping. The real `TrackerHttpClient` retry/backoff/429/timeout/pagination/SSL
   paths have **no fault-injection harness** — Fake fixtures stub the *client
   interface*, not the transport. — **[partial]** debt.md scripted-HTTP fixture extension (catalog paths only).
3. **No fuzz / property tests.** Parsers eat untrusted input (tracker JSON, AI
   SSE/NDJSON, p4 annotate, callstacks, markdown/ADF, WAV, image dims) — all
   example-tested only. Direct miss against the "Never crash" pillar.
   (`grep fuzz` hits only `FuzzyMatch`.) — **[partial]** `tests/fuzz/` now covers image-dims, cpp-lex, callstack, markdown/ADF, AI SSE/NDJSON (E2a/E2b) and the tracker-response *consuming* layer — GitHub/Plane/Linear JSON→`CachedTicket` mappers (E2c). MCP requests are mutated through the server's real routes in `tests/Plugins/Mcp/McpRequestFuzz.posix.test.cpp` (seeded, not coverage-guided); p4-annotate + WAV parsers still unbacklogged.
4. **Test-delta gate ≠ assertion quality.** Gate checks a test file *changed*,
   not that it *exercises* the diff — a no-op assertion passes. No mutation signal.
   — **[partial]** infra.md tracks the *inverse* (false-RED on no-runtime-surface); the false-GREEN / mutation-signal half unbacklogged.
5. **Agent fleet near-untested.** 30+ specialists; **3** agent-eval fixtures, all
   `code-review`. Prompt/routing regressions invisible.
   — **[tracked]** tooling.md subagent-eval + plan `subagent-eval-agentic-coverage.md`.
6. **Persistence corruption untested.** Cache/config open paths are happy-path;
   no truncated-DB, schema-from-future, or `SQLITE_BUSY` storm test.
   — **[UNBACKLOGGED]**.
7. **3 UI test scripts silently skipped in worktree dev** ([`test-all.sh`](../../scripts/dev/test-all.sh)
   `WORKTREE_INCOMPATIBLE_RE`). AGENTS.md mandates one-worktree-per-session → they
   run **only** in CI on a main checkout, never in the default agent loop.
   — **[resolved 2026-06-14]** re-audited (testing-surface roadmap Slice H): the regex
   was trimmed from 6 → 3 alternatives — `test-lint-hook-split`, `test-ui-callstack-tooltip`,
   and `test-ui-ai-assistant` no longer exist as scripts. The 3 survivors
   (`test-ui-views-columns-reorder`, `test-ui-funcsize-window-render-smoke`,
   `test-ui-funcsize-grid-render`) are bucket-E UI drivers needing a built UI binary +
   Mesa display; their skip guards real worktree baseline-drift and is **orthogonal** to
   the #1166 `GIT_EXEC_PATH` cold-configure fix (so still justified — not removed by it).
8. **Perf gate = fast subset.** Regression in a scenario not in the PR-fast set
   escapes to nightly `perf-full`. — **[tracked]** "8 of 15 scenarios don't emit rows[]", 7/15 baselined.

### 5.1 Backlog cross-reference

Where each gap is tracked in the self-improvement backlog
([`docs/self-improvement/categories/`](../self-improvement/categories/)). **7 of
8 gaps are now tracked** (one fully, six as a narrower slice — Gap 6 newly, via
plan [`slice-g-db-corruption.md`](../plans/shipped/slice-g-db-corruption.md)); only
the false-GREEN/mutation half of Gap 4 stays unbacklogged.

| Gap | Tracked as | File | Status |
|---|---|---|---|
| 1 — visual verdicts advisory | Slice B residual (b): CI-native goldens for bucket-C (residual (a) — bucket-E per-test verdicts — DONE 2026-08-29, PR #2161) | [`testing-surface-roadmap.md`](../plans/testing-surface-roadmap.md) § Deviations | open — **narrowed**: only bucket-C's golden-diff step mask remains |
| 2 — no HTTP-transport tests | extend scripted-HTTP fixture (`JiraCatalogHttpFixture.h`) to search/mutation/user-meta paths | [`debt.md`](../self-improvement/categories/debt.md):65 | open — **partial**: catalog-path coverage only; no general `FakeHttpTransport` fault injection |
| 3 — no fuzz / property tests | crafted-PNG-dims fuzz against `GoldenImage.h` cap | [`security.md`](../self-improvement/categories/security.md):59-60 | open — **partial**: image-dims/cpp-lex/callstack/ADF/SSE/NDJSON + tracker GitHub/Plane/Linear mappers (E2a-c) covered, MCP requests by a seeded mutation test; p4/WAV unbacklogged ([`test/2026-07-05-fuzz-surfaces-next-batch.md`](../self-improvement/categories/applied-2026-07.md)) |
| 4 — test-delta ≠ assertion quality | auto-PASS classifier for no-runtime-surface diffs | [`infra.md`](../self-improvement/categories/infra.md):60-61 | open — **inverse direction**: tracks false-RED, not the false-GREEN/mutation-signal half (unbacklogged) |
| 5 — agent fleet near-untested | subagent-eval harness graduation + trace flywheel | [`tooling.md`](../self-improvement/categories/tooling.md):505-507 + plan [`subagent-eval-agentic-coverage.md`](../plans/active/subagent-eval-agentic-coverage.md) | open — Phase 2 (flywheel) gated on Phase 0 judge calibration |
| 6 — persistence corruption untested | Slice G — cache-open corruption: Phase 1 characterization (this slice) → Phase 2 graceful-rebuild fix → G2 `SQLITE_BUSY` | plan [`slice-g-db-corruption.md`](../plans/shipped/slice-g-db-corruption.md) | open — **partial**: Phase 1 characterizes `LocalCacheManager` corrupt/truncated/empty-on-open ([`LocalCacheManagerCorruption.test.cpp`](../../tests/Core/LocalCacheManagerCorruption.test.cpp), in review); Phase 2 fix + the config open path + `SQLITE_BUSY` (G2) still open |
| 7 — worktree-skip (6→3) | skip mechanism (`WORKTREE_INCOMPATIBLE_RE`) + the `GIT_EXEC_PATH` build fix | [`applied.md`](../self-improvement/categories/applied.md):342, [`tooling.md`](../self-improvement/categories/tooling.md):196, [`infra.md`](../self-improvement/categories/infra.md):229, [`test.md`](../self-improvement/categories/test.md):63 | **resolved 2026-06-14** (Slice H): regex trimmed 6→3 (3 dead scripts removed); 3 survivors justified + orthogonal to #1166 |
| 8 — perf gate = fast subset | "8 of 15 candidate perf scenarios don't emit `rows[]`" | [`applied.md`](../self-improvement/categories/applied.md):265 (7/15 baselined) + [`tooling.md`](../self-improvement/categories/tooling.md) follow-up | open — 8 scenarios need a `rows[]` retrofit before they can gate |

**One unbacklogged item worth filing** (no current entry; candidate for a new
backlog row or GitHub Issue): the **mutation-signal half of Gap 4** — a
mutation-smoke harness (flip-and-rerun) to expose no-op assertions that the
test-delta gate waves through GREEN. (**Gap 6** is now tracked by Slice G — plan
[`slice-g-db-corruption.md`](../plans/shipped/slice-g-db-corruption.md): Phase 1
characterizes the cache open path, Phase 2 adds the fix, G2 covers `SQLITE_BUSY`.)

---

## 6. Improvement roadmap

Each item is flagged **[planned]** (a backlog entry already owns it — execute,
don't re-scope) or **[new]** (no entry — file before/with the work). Cross-ref
[§ 5.1](#51-backlog-cross-reference).

**P0 — close the gating holes**
- Drop the last **step-level mask**: establish CI-native goldens so bucket-C's
  golden-diff mask can go. (Bucket-E's per-test mask is GONE — 2026-08-29,
  PR #2161: lane-integrity fails on `status=fail`. Lane-level work — blanket `continue-on-error` removal, poller
  blocking — DONE via the all-gates-blocking flip.) **[planned]** — roadmap
  Slice B residual (b).
- ~~Add **Coverage + Sanitizer** to `required_contexts`~~ **[done, Slice C
  2026-06]** — all three are branch-required (§ 3 contexts 7–9).

**P1 — fill the dangerous voids**
- **Fault-injection HTTP fixture** (`FakeHttpTransport` injecting 429/500/timeout/
  truncated-body/partial-page) → integration tests for `TrackerHttpClient` retry +
  pagination. New `tests/support/FakeHttpTransport.h`. **[planned, narrower]** —
  debt.md:65 tracks extending the catalog-path fixture; the general transport-fault
  superset is new.
- **libFuzzer harness** under `ninja-clang-asan`: parser targets (AiSseParser,
  AiNdjsonParser, CppSyntaxLex, CallstackParser, MarkdownConvertAdf,
  ParseImageDimensions), seed corpus in `tests/fixtures/`, short in PR + long nightly.
  **[planned, narrower]** — security.md:59-60 tracks the PNG-dims target only.

**P2 — quality of the tests themselves**
- **Mutation smoke** on the hottest pure files (flip-and-rerun) to expose no-op
  assertions; or upgrade the test-delta gate to require a *coverage* delta on
  changed lines, not just a touched file. **[new]** — the false-GREEN/mutation half
  of Gap 4 has no entry.
- **DB-corruption corpus** test for cache/config open paths. **[in progress]** —
  Gap 6, now Slice G (plan [`slice-g-db-corruption.md`](../plans/shipped/slice-g-db-corruption.md)):
  Phase 1 characterizes the `LocalCacheManager` open path (this PR); Phase 2 adds the
  graceful-rebuild fix, the config open path + `SQLITE_BUSY` (G2) still to do.
- ~~Root-cause the **worktree-skip 6** so the default dev loop runs them.~~ **[done 2026-06-14,
  Slice H]** — re-audited: regex trimmed 6→3 (3 scripts deleted); 3 survivors are
  bucket-E UI drivers, their skip is justified + orthogonal to #1166 (test.md:63, infra.md:229).

**P3 — fleet + perf**
- Grow **agent-eval** beyond code-review (orchestrator routing, merge-gate decision,
  debug repro-loop fixtures). **[planned]** — tooling.md:505-507 + plan
  [`subagent-eval-agentic-coverage.md`](../plans/active/subagent-eval-agentic-coverage.md).
- Widen the perf-fast subset, or add a "touched-scenario-not-in-fast-set ⇒ run it"
  rule to the [diff→scenario map](../../scripts/dev/perf-scenario-map.json) the `perf-gatekeeper` skill reads.
  **[planned, narrower]** — applied.md:265 + the "8 of 15 scenarios" retrofit follow-up.

---

## 7. Refresh recipe

Re-run to update § 1 counts without re-deriving the analysis:

```bash
cd "$(git rev-parse --show-toplevel)"
printf "core_units=%s\n"   "$(ls tests/Core/*.test.cpp        | wc -l)"
printf "lua=%s\n"          "$(ls tests/Lua/*.test.cpp          | wc -l)"
printf "mcp=%s\n"          "$(ls tests/Plugins/Mcp/*.test.cpp  | wc -l)"
printf "bucket_e=%s\n"     "$(ls tests/ui/*.test.cpp           | wc -l)"
printf "bucket_a=%s\n"     "$(ls scripts/dev/test-*.sh         | wc -l)"
printf "bats=%s\n"         "$(ls tests/bats/*.bats             | wc -l)"
printf "goldens=%s\n"      "$(ls tests/golden/*.png            | wc -l)"
printf "agent_eval=%s\n"   "$(find tests/agent-eval -name '*.json' | wc -l)"
printf "src_cpp=%s\n"      "$(find Source/Core/src -name '*.cpp' | wc -l)"
```

Re-confirm the gating map (§ 3) when CI changes:

```bash
# required contexts
grep -A8 required_contexts project.config.json
# which jobs are advisory (continue-on-error)
grep -rn 'continue-on-error' .github/workflows/build-and-test.yml
# coverage threshold + blocking flag
grep -n 'threshold\|continue-on-error' .github/workflows/coverage.yml
```

If the *shape* changed (a lane flipped from advisory to required, a new bucket
added, a void closed), update §§ 3, 5, 6 here in the same PR — this doc is the
single source of truth for "is the testing surface covered?" and a stale answer
costs a full re-audit.
