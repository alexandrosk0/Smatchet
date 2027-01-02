# Plan — first-party quality campaign (audit 2026-12)

> **Slug**: `first-party-quality-campaign` (matches this file's basename without `.md`).
>
> **Status**: `active`
>
> **Kind**: campaign plan. It orders the work, names the best fix and the preventing gate for each group of findings, and fully specifies waves 0 and 1. A slice marked **own plan** gets its own plan-doc (and an `architect` pass where it changes a shared interface) before any code.
>
> **Evidence**: [`docs/audits/FIRST_PARTY_AUDIT_2026-12.md`](../../audits/FIRST_PARTY_AUDIT_2026-12.md) holds all 248 findings with file and line, the reasoning, the fix and the test for each. This plan cites findings by ID and does not repeat their evidence.

## Context

The owner asked (2026-12-30) for a check of the whole first-party codebase, the best solution for everything found, and a detailed plan that fixes what exists and stops it from coming back.

Nine read-only auditors covered every first-party zone at `a6ca5ae`: 1,314 C++ files (301,423 lines), the tests, the scripts and the CI workflows. They filed **248 findings: 3 critical, 48 high, 138 medium, 59 low**. The three critical entries are two distinct defects. A tenth pass mapped prior audits, plans and owner decisions so that nothing here reopens a decided question.

Limits that apply to every statement below:

- **Nothing was built, run or measured.** Each finding is a claim from reading code. Items marked UNVERIFIED or VERIFY-ON-TARGET in the register need a run on the named platform first.
- Auditors read between 35% and 85% of each zone by eye and pattern-searched the rest. Absence of a finding is not proof of absence.
- Costs stated as "per frame" are reasoned from the code, not profiled.

What the audit says about the codebase as a whole:

1. **The right helper usually exists and about half the call sites skip it.** `LaunchClaim`, `LaunchIntoSlot`, `SubmitPendingActionAsync`, `WriteFileAtomically`, `PathToUtf8`, `Utf8PrefixLength`, `json_safe::ParseBounded`, `RunBackgroundTaskFirewalled` are all correct. Each fix so far protected one call site, and the next copy regressed.
2. **Rules live in comments and leaf `AGENTS.md` prose.** Most defects are one site that missed the comment: atomic access to the backend slot, latch-after-launch, no join on the UI thread, no per-cell allocation, UTF-8 paths.
3. **Gates stop growth and measure proxies.** `AppController.h` grew from 1,410 to 3,096 lines while its fan-in gate stayed green. Several test gates fail open when their input disappears.
4. **The compiler is under-used.** Three clang-tidy checks, `/W4` only, no format checking on 2,137 log calls, no unused-result warning on `Result`.
5. **Test-only behaviour is reachable in release builds**, and about 20 test files exercise a copy of the product code instead of the product.

After this campaign: every confirmed data-loss, crash and race finding is fixed with a test that fails without the fix; each defect class has one helper that makes the correct form the shortest form; and each class has a mechanical gate (a type, a compiler flag, a clang-tidy check, a lint rule or a ratchet) so it cannot regrow unnoticed.

Related open items this plan absorbs: Issue #3034 (`CMD-01`), Issue #3029 (ANSI paths, partly), ledger #3073 (`DAT-04`), ledger #2953 (`DAT-05`).

## Approach

Three tracks run together in every wave.

**Fix (past).** Findings are grouped into slices by defect class, not by file, and ordered by harm: data loss, crashes and memory safety first; then UI-thread blocking and frame cost; then tooling; then tests; then structure. A slice lands test-first: the characterization or failing test is committed before the product change.

**Chokepoint.** Where a class has many sites, the slice first adds or widens one helper, then moves every site to it. The helper's signature should make the wrong form hard to write: `TryLaunch` returns a result that must be checked; `AtomicSharedPtr<T>` has no plain read; `GuardCAbi` wraps the whole body.

**Ratchet (future).** Every slice names its preventing gate. Gates are chosen in this order of preference, strongest first:

1. a **type** that makes the mistake uncompilable;
2. a **compiler flag or attribute** (`format`, `warn_unused_result`, `-Wthread-safety`);
3. a **clang-tidy check** with a per-check baseline;
4. a **lint rule** in the agent layer, measured over the whole tree and WARN-first before it blocks;
5. a **test** (property, contract, fuzz, allocation budget);
6. a **count ratchet**: a number in a baseline file that may only go down.

Constraints that shape every slice, all already decided and not reopened here: C++14 only; cpr stays at 1.9.2 until it is replaced, never upgraded; UI panels keep their view of `AppController`; the two field-edit sites keep their rich result struct; per-frame getters stay non-virtual; no TSan on Windows; `ghc::filesystem` stays; `.clang-tidy` keeps to keys clang-tidy 18 knows.

## Roadmap

Slices ship in area batches, as `agent-layer/docs/agent-rules/ship-loops.md` (section "PR batching") requires. Wave S items and slices that change stored data, credentials or the MCP wire format each get a pull request of their own, with a `pr-split: <reason>` line in its body. At most six pull requests are open at a time; waves 0, S and 1 may overlap, later waves start when their inputs have merged.

Size is S (under a day), M (days), L (a week or more, usually **own plan**). Risk is the risk of the fix, not of the defect.

### Wave S — security-sensitive (private)

Sixteen items (`S-1` to `S-16`) are withheld from the public register and reported through [`SECURITY.md`](../../../SECURITY.md). Each is S-sized, lands as its own pull request whose title and body name only the subsystem, runs on Opus with a `security-review` pass, and has its register entry restored when the fix ships. They sit in Core, Commands and Lua, Persistence, Diagnostics, Ui, Standalone and the updater; their order and severities are in the private report.

A public neighbour of the same class, handled in wave 4: `TST-03`.

### Wave 0 — make the gates tell the truth

Small changes that restore trust in what is already measured, and turn on checks the compiler gives for free. They come first because every later slice relies on them. Slice 0-C carries out slices 1 and 3 of the ordered roadmap in `docs/audits/TESTING_INFRA_AUDIT.md` (section 7); [`core-coverage-ramp-70`](docs/plans/core-coverage-ramp-70.md) re-measures its floor after 0-C, because the denominator changes.

| Slice | Findings | Best solution | Preventing gate | Size · risk |
|---|---|---|---|---|
| 0-A Format checking | `COR-04`, `PLT-24` | New `Source/Core/include/CompilerAttributes.h` with `SMATCHET_PRINTF_LIKE(fmt, args)`; apply to `Logger::Logf`, `SmatchetLocalization::Format`, the `SmatchetLocalizedImGui` forwarders and the Unreal console logger. Drop the parentheses around `(fmt)` in the `LOG_*` macros. Fix the four `%d`-for-`long` sites. | `-Werror=format -Werror=format-nonliteral` on Clang and GCC, `/we4473 /we4477` on MSVC; a negative-compile test | S · low |
| 0-B Warning stage S0 | `PLT-23` (S0 part) | `/utf-8 /permissive- /Zc:__cplusplus /Zc:inline /Zc:throwingNew`, `CMAKE_CXX_EXTENSIONS OFF`, `-Wformat=2 -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough -Wvla`, the `/we4263 /we4265 …` set from the register. Apply `smatchet_apply_strict_warnings` to `SmatchetTests` and `SmatchetCore_PosixCheck`; third-party code through SYSTEM includes and `/external:W0`. Report-only run first, then blocking. | `scripts/dev/test-build-warnings.sh` asserts the flag set per target | M · low |
| 0-C Fail-open test gates | `TST-18`, `TST-16` (fail-open part), `TST-15` (guard part), `TST-20` (paths part), `TST-09` (timeout part) | Mutation: any stale or missing spec fails `--gate`; repair the 15 stale mutants; dry run on every pull request. Coverage: a per-file entry missing from the report fails unless listed with a reason; anchor the `Ui` exclusion; publish "lines in measured files / all first-party lines". Unlisted-test guard globs `tests/**/*.test.cpp`. Fuzz pull-request trigger lists every parser a driver covers; corpus replay blocks. Every `add_test` has a `TIMEOUT`. | Each fix is the gate; bats cases for a stale mutant, a missing coverage unit and a planted unlisted test | S each · low |
| 0-D Stale tooling facts | `PLT-25` (`.clangd` part), `COR-22` (the contradicted contracts only) | Point `.clangd` at a real compilation database. Correct the header comments that contradict the code (`FileIo.h` lock contract, `Logger.h` retry claim) in the same pull request as their code fix in wave 1. Close the stale backlog entry `security/2026-12-23-audit-open-low-items.md`. | none | S · none |
| 0-E Ratchet ledger | all ratchet rows in § Prevention ledger | One generic counter in the agent layer (`pattern`, `scope`, `baseline`) driven by a host table `docs/high-integrity/ratchet-baseline.tsv`; a count above its baseline fails, a count below rewrites the baseline. Measure every row over the whole tree before it is committed; the audit's counts are regex estimates. | the ledger itself | M · low |

### Wave 1 — data loss, crashes, races and wrong results

A gate that a row names from slice 3-B (clang-tidy), 3-G (lint) or 4-C (fault VFS) lands in that slice. Until then the class is held by the count ratchet from 0-E and by the slice's own test.

| Slice | Findings | Best solution | Preventing gate | Size · risk |
|---|---|---|---|---|
| 1-A UTF-8 at the Windows boundary | `COR-01`, `DAT-06`, `COR-02`, `PLT-07`, `CMD-05`, `UIB-16`, `UIA-04`, `COR-16` (text half), `APP-29` (ANSI call) | Invariant: every `std::string` path in Core is UTF-8. New `Source/Core/include/Platform/Win32Text.h` (one `Utf8ToWide` / `WideToUtf8`, strict on invalid input). `fileio::ExecutablePathUtf8()`, `fileio::EnvUtf8()`, `fileio::OpenIfstream()` / `OpenOfstream()` on wide APIs; `SetUserDataDirectory` and `SetRuntimeAssetDirectory` convert at entry; `env::ReadVar` returns UTF-8; `ChildProcessSpawn` and the Preferences restart use `CreateProcessW`. Then replace the narrow stream opens and the `*A` calls. Add an application manifest (`activeCodePage` UTF-8, `longPathAware`, per-monitor DPI) to the standalone exe as a second layer; the Unreal host cannot rely on it. Existing ANSI-named state resolves to the same directory, so no migration. | Lint `win32-ansi-api` and `narrow-fstream-path`; a Windows CI lane that runs the config and spawn tests under a non-ASCII profile directory | M · med |
| 1-B Lua replay use-after-free | `CMD-01` (Issue #3034) | An RAII replay-depth counter on the field cache; while it is non-zero, `ui.invalidate_field_cache` and every other mutation of the replayed list is queued and applied when the outermost replay ends. | ASan test: a cell callback that invalidates the cache during replay; lint is not suitable | S · low |
| 1-C Backend slot and registries | `APP-02`, `APP-09`, `APP-03` | `std::atomic_load` at the two racing reads now. Then `AtomicSharedPtr<T>` (load / store / exchange only) for `GridLiveContext::Backend` and `AppController::Cache`, so a plain read does not compile. The slot stays private: `GridLiveContext::InstallBackend` remains its only writer, and ADR-0012 is amended to name the wrapper. Build both command registries in the `AppController` constructor, never reset them, delete the four lazy `const_cast` branches. `lua.<name>` commands then register at startup; the handler resolves the action by name and fails when nothing was queued. | The wrapper type; clang-tidy `cppcoreguidelines-pro-type-const-cast`; Lua bucket test for a hook-registered action | S + M · low |
| 1-D Exception barriers | `UIB-01`, `PLT-04`, `APP-01`, `APP-10`, `COR-10`, `PLT-01`, `PLT-06`, `PLT-16`, `UIA-27`, `UIA-18` (throwing access) | One rule: an exception never crosses a thread entry, a C boundary, a drained task or a destructor step. `GuardCAbi(fn, fallback, body)` in new `Source/Core/include/Ui/CAbiGuard.h` around every `SmatchetHost_*` wrapper (on a throw: log once, latch "host faulted", end the open ImGui frame, hide the overlay). `MainThreadDispatcher::Drain` and `SerialTaskQueue::Drain` run each task through the firewall helper, count the failure, continue. `StartWorkerThread(name, fn)` wraps every raw `std::thread` entry, the AI worker first. The MSVC structured-exception filter passes C++ exceptions on (`EXCEPTION_CONTINUE_SEARCH`); install invalid-parameter and pure-call handlers; Android gets a top-level catch; md4c callbacks become `noexcept` trampolines; the audit window projects JSON to typed rows on its worker. | Lint `extern-c-without-guard` and `thread-entry-without-firewall`; clang-tidy `bugprone-exception-escape` on destructors and `noexcept` functions | M · low |
| 1-E Launch and latch | `APP-06`, `UIB-08`, `UIA-17`, `UIB-09`, `UIA-05`, `APP-07`, `DAT-14`, `APP-12`, `APP-04` | `IAppThreading::TryLaunchBackgroundTask` returns `LaunchResult {Started, Refused, Failed}`, is `noexcept` and marked `SMATCHET_NODISCARD` (generalises the Whisper plugin's local `TryLaunch`). `RunThenApply(threading, work, apply)` generalises `SubmitPendingActionAsync`: exactly one completion is posted, an error one on a throw or a failed launch, through `PostCompletionToMainThread`. All `std::async` in `Ui/` goes through `LaunchIntoSlot`. Latches are published after the launch returns. The two persistence workers set `running` after the thread exists. The pool clears the task before `done` and joins outside its mutex. | The unused-result attribute; lint `bare-async-in-ui` and "in-flight flag set before launch without a claim" | M · low |
| 1-F Offline queue durability | `DAT-22`, `DAT-01`, `DAT-02`, `DAT-09`, `DAT-10`, `DAT-11`, `DAT-12`, `DAT-13`, `DAT-20` | Extends [`local-cache-queue-survival`](docs/plans/local-cache-queue-survival.md). First, `DAT-22`: the click-driven offline-create insert moves to a worker, and the named exception for it in the Persistence leaf is deleted in that pull request; otherwise the next step would add a synchronous disk flush to the UI thread. Then `RunDurableTxn_` (full synchronous commit, through the existing `DurableCommits`) for queue claims and enqueues; `BEGIN IMMEDIATE` in `RunTxn_`; a failed WAL switch is surfaced. One pure `Classify(queue, TrackerError) -> {Retry, HoldForSignIn, Ambiguous, Reject}` replaces three failure policies, so an expired sign-in holds edits instead of dead-lettering them and `Cancelled` is not a refusal. The legacy sweep dead-letters instead of deleting. A later queued edit is not overwritten by an earlier one. Every write goes through `RunTxn_`. | Table test over all `TrackerError` kinds × queues; SQLite fault VFS (slice 4-C); the existing blocking Pillar 6 lint | M · med · **stored data: each on its own PR, Opus** |
| 1-G Config integrity | `DAT-04` (ledger #3073), `DAT-05` (ledger #2953), `DAT-07`, `UIB-14`, `COR-09`, `UIB-19`, `CMD-23` | `ConfigOverrides` holds environment and command-line overrides; `Load()` is the persisted image plus the overrides, the update path sees the persisted image only. `LoadedSecret {Absent, Ok, Undecryptable}`: an undecryptable secret keeps its ciphertext on save. `ConfigFileTransaction` and `ConfigManager::UpdatePersistentViews(fn)` hold one lock across load-change-save, in-process and cross-process. `ScopedFileLock(path, timeout)` keeps its best-effort contract and its existing `Held()`, and gains a way to tell a timeout from a lock the mount cannot give: on a timeout or a lock in use the write is skipped and reported; where locking is unavailable the write proceeds as today; the audit trail never drops an event. `persistence::FileLease` moves down into `fileio` and `persistence` aliases it, so `fileio` gains no dependency on Persistence. Credentials are edited in `std::string` drafts and wiped on close. `config.reload` applies what it read or reports that it did not. | Test looped over every override name (set, load, update, unset, load equals original); lint `lock-without-timeout`; ratchet on `char …Buf[` in `Ui` | M · med · **stored data and credentials: own PRs, Opus** |
| 1-H Checked writes | `UIA-03`, `CMD-13`, `APP-13`, `COR-06`, `DAT-16` | Serialise first, then `WriteFileAtomically`, everywhere a result or export is written. The chat worker adopts the config-save stop contract (drain fully, never drop `ClearAll`). The log file sink re-queues a failed batch, reopens at once, rotates by size, and `FlushFileSink(timeout)` returns a result. The audit trail rotates by size on whole records; the Persistence leaf's "append-only" line is amended in the same pull request to say that rotation is not a rewrite. | Lint `raw-ofstream-write` (stream writes outside `FileIo`); sink test against a full device | M · low |
| 1-I Tracker write correctness | `TRK-01`, `TRK-02`, `TRK-03`, `CMD-25`, `TRK-04`, `TRK-11` | Bulk import does not resend unchanged estimates. Board numbers parse through `ParseFiniteDecimal` (no nan, inf or hex). `json_safe::DumpLossy` for logs, `tracker_json::DumpForWire` for requests; no strict `.dump()` on data from outside. `FetchIssuesForKeys` reports a failed fallback as an error. The Plane retry policy is an explicit argument. | Lint `strict-json-dump`; request-contract snapshots | M · low |
| 1-J Text that survives a round trip | `COR-03`, `COR-14`, `UIA-15`, `UIA-16`, `UIA-25`, `UIB-24`, `COR-24` (byte cuts) | `ThreeWayMerge` treats an insertion as a point and never drops a hunk without writing it or a marker block. One `AppendMarkdownText` escape and one `InlineCodeSpan` for ADF and HTML to Markdown. `SelectableText::Segment` carries its separator; adjacent styled runs are glued. Hit tests and cuts snap to code points through `Utf8PrefixLength`. `GrowStringForEdit` returns `&s[0]`. | Property tests: every line of both sides appears in the merge; ADF → Markdown → ADF equals normalised ADF; copy of wrapped text equals the source words. Lint `utf8-byte-cut` (WARN) | M · low |
| 1-K Attachment preview | `UIA-01`, `UIA-02` | Backoff and attempt count per entry, decided in a pure header; a completion whose URL matches no card is dropped; updates carry a window-load generation. | Harness assertion: no more than N background launches per idle second | S · low |
| 1-L Subprocess and outside-data parsers | `COR-07`, `COR-08`, `COR-15`, `UIB-10` | Shared `Platform/UniqueHandle.h` and `UniqueFd.h`; a `ChildProcess` owner that kills and reaps in its destructor; `poll()` with descriptors removed at end of file; process group on POSIX and a job object on Windows so a kill reaches grandchildren; `/dev/null` on the child's stdin; the child is built in the parent and uses `execve`. Stream parsers report overflow as an error. Changelist hover uses one coalescing worker with a cancel token. | Lint `raw-handle`; tests: throwing callback leaves no child, closed-stdout child uses no CPU, grandchild dies on cancel | M · med |
| 1-M Host lifecycle | `UIB-02`, `UIB-03`, `UIB-04`, `UIB-05`, `PLT-14`, `UIB-06`, `PLT-08`, `PLT-10`, `PLT-03`, `PLT-15`, `PLT-17`; VERIFY-ON-TARGET first: `PLT-02`, `PLT-05`, `PLT-11`, `PLT-12`, `PLT-13` | Staged init with an unwinder (`None, Context, Backend, PluginsStarted, Running`) so a failed init is torn down and reports its error. Handles become generation tokens resolved through one table. Visibility is latched once per frame; an open ImGui frame is always ended. One host at a time is an explicit contract until the session is de-globalised (5-D). Checked `glfwGetVideoMode`; DX12 device-removed handling; Android: `JniEnvScope`, JNI exception checks, full `configChanges`, version from one source. | Doctests on the pure handle table and unwinder; lint restricting the host `reinterpret_cast` to the table file; a C compile test of the public header | M · med |
| 1-N Dates, durations, time | `TRK-06`, `TRK-07`, `COR-18`, `CMD-22`, `COR-05` | Implements [`duration-parser-unification`](docs/plans/duration-parser-unification.md) under that plan's own names: `ParseDurationSeconds` and its three-way result in `DurationParsePure.h`. That plan is revised first to add what the audit found beyond it: a `WorkCalendar` argument, the `TRK-07` call site and the third (sort) parser. One `Source/Core/include/Iso8601Pure.h` replaces four ISO-8601 parsers and the `sscanf` one. Date-likeness comes from the field schema. One `LocalTime(time_t, tm&)`. Log lines carry an ISO-8601 UTC wall-clock time. | One table test shared by all callers; fuzz driver for the date parser; lint `no-localtime`; clang-tidy `concurrency-mt-unsafe` | M · low |
| 1-P Command surface honesty | `CMD-10`, `CMD-11`, `CMD-12`, `CMD-24`, `PLT-18`, `PLT-19`, `PLT-20` | `RunOnUiThread` honours `TimeoutMs`. Undeclared arguments, in three steps: declare the missing parameter specs (each scenario publishes its own, since `scenario.run` passes per-scenario arguments that the registry cannot see today); warn for one release; then refuse. The MCP schema publishes bounds and read-only / destructive annotations. Lua ↔ JSON numbers keep integers exact or fail. CLI numbers parse through one checked helper; the spawn handshake waits on a signal. | MCP schema snapshot test; clang-tidy `cert-err34-c` | M · low · **MCP wire format: own PR** |
| 1-Q Small UI correctness | `UIB-17`, `UIB-23`, `UIA-26`, `UIA-29`, `UIB-25` | One font table used by both pickers and the loader. Memos key on a revision or a held `shared_ptr`, never on an address and a size. One `Fnv1a64` in new `Source/Core/include/HashUtil.h` with published test vectors. Font-reload state: requests under the mutex, everything else UI-thread-only. | Doctest: every offered font id resolves; lint for the FNV literals outside `HashUtil.h` | S · low |

Active plans that change the same files, and the order that avoids a collision: [`lua-window-dirty-predicates`](docs/plans/lua-window-dirty-predicates.md) and [`lua-focus-aware-inputtext`](docs/plans/lua-focus-aware-inputtext.md) touch the Lua draw bindings, so 1-B lands first; [`jira-oauth-browser-login`](docs/plans/jira-oauth-browser-login.md) adds stored credentials, so it builds on the secret states of 1-G or lands before it, never alongside; [`tsan-imgui-linked-target`](docs/plans/tsan-imgui-linked-target.md) gives 1-D and 1-E their race lane; [`external-link-scheme-guard`](docs/plans/external-link-scheme-guard.md) owns the policy that the shell-open helper of 2-A sits behind; [`user-info-lookup-cancel`](docs/plans/user-info-lookup-cancel.md) is the first user of the cancel token that 5-F generalises.

### Wave 2 — the UI thread never waits, and a frame costs what it shows

| Slice | Findings | Best solution | Preventing gate | Size · risk |
|---|---|---|---|---|
| 2-0 Allocation budget harness | gate for `UIA-13`, `DAT-08`, `COR-13`; no finding of its own | A counting allocator hook in the UI-test build and a budget per scenario in a baseline file, ratcheted down. The first run records and does not block. It lands first in this wave; 2-B and 2-E depend on it. | The harness's own self-test: a planted per-frame allocation fails the scenario | M · low |
| 2-A No blocking call on the UI thread | `UIB-07`, `CMD-02`, `CMD-03`, `UIA-06`, `UIA-07`, `UIA-08`, `UIA-14`, `CMD-14`, `UIB-18`, `APP-18` | Config saves from `Ui/` go through `config_save::EnqueueTrackerConfig` (and `EnqueueTrackerConfigThen` where order matters); the layout file gets a slot in the save worker. Lua `create_issue` returns a job instead of calling `fut.get()`. The keyboard hook only posts. Closing a window detaches and reaps its worker (`DetachSlot` / `ReapReady`); joins happen at shutdown only. Bulk import and export parse and serialise on the worker. `ShellExecute` moves to one `Platform/ShellOpen` on a worker, behind the link-scheme policy. Fonts load through a byte cache filled off-thread. The fetch mutex is named or replaced by `try_lock` with a message. | Count ratchet on `ConfigManager::Save(` in `Ui/`, 10 to 0, with no marker escape: ADR-0019 rejected markers for wrapper calls and chose a runtime guard, which already sits in `ConfigManager::WriteConfigJson`. This slice promotes that guard to an assert in debug and sanitizer builds once the ten sites are gone, adds it to the config file reader, and amends ADR-0019. It also answers the open backlog entry `docs/self-improvement/categories/process/2026-12-08-pillar2-click-path-config-save-carve-out.md`, which proposed a marker. Lint `ui-future-wait`, `ui-thread-join`; the Pillar 2 static scanner | M · med |
| 2-B Config as an immutable snapshot | `DAT-08`, `APP-22`, `UIA-12`, `UIA-21` | `std::shared_ptr<const TrackerConfig> ConfigManager::Snapshot()`, refreshed by the save worker; one snapshot per operation, passed down. Per-frame and per-cell callers stop copying the whole config. | Ratchet on `ConfigManager::Load()` outside `Config/` (174 today); the allocation budget of 2-0 | M · low |
| 2-C Roster as shared rows | `DAT-03`, `APP-16`, `APP-08` | Rows are `std::vector<std::shared_ptr<const CachedTicket>>`; an edit replaces one pointer. Rows, revision and cache key are published as one immutable `PublishedRoster` with a single atomic store; merges use an id-to-index map. | The type (no second accessor); TSan loop; perf scenario "edit one cell in a 5,000-row pane" | L · med · **own plan**. It changes the row type and the publish only; the roster-store extraction is step 7 of 5-C and comes later |
| 2-D Tables draw what is visible | `UIA-09`, `UIA-10`, `UIA-11`, `UIB-11`, `UIB-12`, `UIB-13`, `UIA-22`, `UIA-28`, `UIA-18` (re-filtering) | `ImGuiListClipper` on every scrolling table. Row views are built once per (source snapshot, revision) and hold precomputed display strings. One `RevisionMemo<T>` helper in `Ui/`. Path eliding by binary search on code-point boundaries in one `Ui/TextElide` helper. Syntax tokens are cached per line on the worker. | Lint `table-loop-without-clipper` (WARN); perf scenarios "offline queue, 1,000 rows", "bulk import, 2,000 rows", "annotate, 10,000 lines" | M · low |
| 2-E Grid cells and sorting | `UIA-13`, `COR-17`, `UIA-24` | No heap allocation per cell: a reference-returning rich-value getter, a packed cell id, per-row editability computed when the snapshot or edit-meta revision changes. Sort by precomputed typed keys (decorate, sort, undecorate); the old comparator stays as the test oracle. | The allocation budget of 2-0; property test "new order equals old order"; perf scenario "sort 5,000 rows by key and by duration" | M · med |
| 2-F Hot helpers | `COR-13` (early return only), `COR-19`, `UIA-23`, `DAT-18`, `DAT-19`, `TRK-09`, `TRK-14` | `BuildLabelFromSource` returns its input when no translation is active. Perf scopes record into a per-call-site slot, with no lock and no search. The highlight cache compiles patterns once and evicts by last use; as cleanup, the remaining `std::regex` users in Core move to hand scanners, which also compile faster. Table loads are paged; a ticket save writes changed field rows only, with no schema change; the compact table layout that `DAT-19` also proposes is a later versioned, additive step with its own plan. Response bodies move, not copy. | Perf harness allocation count; benchmark row for `T()`; lint `no-std-regex` | M · med · `DAT-19` on its own PR |

The single most valuable new gate in this wave is an **allocation budget per idle frame** asserted by the UI test harness (slice 2-0). It turns "per-cell code allocates nothing" from prose into a failing test.

### Wave 3 — compiler, analysis and CI ratchets

| Slice | Findings | Best solution | Size · risk |
|---|---|---|---|
| 3-A Warnings S1 and S2 | `PLT-23` (rest) | S1, ratcheted: `-Wshadow -Wold-style-cast -Wcast-qual -Wcast-align -Wnull-dereference -Wextra-semi`, the `/w14…` set. S2, strict zones only: `-Wconversion -Wsign-conversion` (replaces the post-merge narrowing scan with a pre-merge one), `-Wthread-safety` once one annotated mutex wrapper exists, `/analyze` nightly, `/sdl` in publish builds. Library assertions on in all non-publish builds. | L · low |
| 3-B clang-tidy T1 to T4 | `PLT-25` | A blocking diff job (`clang-tidy-diff.py` on the existing compilation database) with a per-check count baseline in a new `docs/high-integrity/clang-tidy-baseline.md`. T1 bugs (`clang-analyzer-*`, `bugprone-*`, the `cert-*` set, `concurrency-mt-unsafe`), T2 `performance-*`, T3 the C++14-safe `cppcoreguidelines` and `modernize` subset, T4 a small readability subset. One tier per pull request. | M · low |
| 3-C `Result` and `Optional` | `COR-11`, `TRK-16` | Conditional `noexcept` moves; `T value() &&` and a deleted `const&&` overload; anonymous-union storage in place of `reinterpret_cast`; `SMATCHET_NODISCARD` on the class and on status-returning functions; move into `namespace smatchet` with a one-release `using`. Then the 13 `bool` + out-error header functions move to `Result`. | M · low |
| 3-D Sanitizers and build matrix | `PLT-26`, `TST-17` | Extends [`tsan-imgui-linked-target`](docs/plans/tsan-imgui-linked-target.md). All POSIX-capable tests under TSan nightly with a reasoned exclusion list; pull-request trigger on any `Source/Core/**`. A weekly GCC lane, or delete the GNU branches. A nightly pairwise option matrix (six combinations cover all pairs). Sanitizer flags set before `FetchContent` for the TSan preset. | M · med |
| 3-E Fuzzing | `TST-19`, `TST-20` (rest), `PLT-26` (fuzzers) | Drivers in this order: HTML subset, ADF direct, URL policies (with invariants), update listing, MCP request, cache payloads, Perforce output, dates, config load, image decode. Corpora persist between runs with `-merge=1`; dictionaries for JSON, ADF and JQL. Every entry point marked `// UNTRUSTED-INPUT` names its driver. | M · low |
| 3-F Test-run integrity | `TST-09` (rest), `TST-10`, `TST-11`, `TST-12`, `TST-13`, `TST-16` (rest), `TST-27` | Six to ten ctest shards, each with a timeout and its own temp directory; a nightly random-order run that prints its seed. A doctest listener resets and checks registered process state after each case. An injectable clock in the save worker and the retry code replaces sleeps. Work counts replace wall-clock bounds outside the perf lane. A Linux `llvm-cov` lane with branch coverage. | M · low |
| 3-G Lint rules in the agent layer | the rules named in waves 1, 2 and 4 | Listed in § Prevention ledger. Each rule: measure over the whole tree, land WARN-first with its baseline, graduate to blocking when the baseline is zero or grandfathered. Rules ship in the layer repository, then a pointer bump here. | M · low |
| 3-H Formatting, naming, dependencies | `PLT-27`, `PLT-29`, `TST-25`, `TST-26`, `TST-24` | `clang-format --dry-run` on changed lines blocks. Delete the nine dead or cosmetic configure-time patches now; fork sol2 at a pinned commit so configure never edits source; GLFW 3.4. A scheduled job opens an Issue when a pin is more than 12 months behind upstream or the CA bundle is over 90 days old. `ruff` and `mypy` on the release tooling. Advisory CI lanes carry an owner and a promote-or-delete date. Unreal package: header-copy diff and an ABI check at module start. | M · med |

### Wave 4 — tests that test the product

Slices 4-A, 4-B and 4-C are **own plan**, as the testing roadmap prescribes for its large slices. They map onto `docs/audits/TESTING_INFRA_AUDIT.md` (section 7) as follows: its slice 8 is 3-F here, its slice 11 is 4-C; this plan adds no second copy of either, and [`testing-surface-roadmap`](docs/plans/testing-surface-roadmap.md) stays the owner of the order between them.

| Slice | Findings | Best solution | Preventing gate | Size · risk |
|---|---|---|---|---|
| 4-A One test-seam mechanism | `TST-06`, `TST-03`, `TST-05`, `TST-08`, `COR-23`, `APP-24`, `UIB-26` (test hooks), `UIA-30` (test hooks) | Three rungs, in order of preference: a dependency struct or interface; a `friend struct XxxTestAccess` whose body lives in `tests/support/`; `#if SMATCHET_TEST_HOOKS`, one CMake option that is ON in test presets and OFF in publish presets and replaces ad-hoc use of `SMATCHET_BUILD_UI_TESTS`. Now: new test hooks compile only with the option. Not now: three release gates drive the published exe through scenarios and the Linear fixture hook (`scripts/publish/verify-shipped-binaries.sh`, `scripts/publish/differential-run.py`, `scripts/publish/capture-release-fixtures.py`), so removing those from publish builds is a separate plan that first gives the gates a replacement. One suffix: `ForTest`. | A scan of the shipped binary for `SMATCHET_TEST_` and `ForTest` strings against an allow-list that may only shrink; a golden list of registered commands for the publish preset; ratchet on unguarded `ForTest` names (107 today) | L · med · **own plan** |
| 4-B No replica tests | `TST-01`, `TST-02` | Extract each rule under test into a small product type (`GuardedContextMap`, `FutureDrain`, `PrefsCommitGate`), as `ShutdownCancelGate` already does, and test that. Drive real windows with `prefs_test_fixture.h`. Delete `TriggerProbe` and the tests of paths production never takes. | Lint `replica-test` (a test that includes no first-party header, or says "replica of" or "mirror of"); ratchet from today's list to zero; a "referenced only from tests" report | L · med · **own plan** |
| 4-C Missing test classes | `TST-14`, `TST-21` | `TrackerClientContract` parameterised over the fake and the four real clients on the loopback HTTP fixtures. A SQLite fault VFS (full disk, I/O error on the nth write, short write). An out-of-process crash-handler test. A WARP smoke for the DX12 bootstrap with a forced device removal. Unreal input mapping and command bridge extracted to plain C++ and tested on Linux. A JNI bridge test on the emulator lane. | Every `tests/support/Fake*.h` that implements a product interface is listed in a contract suite; a per-subsystem test-evidence table in `CONTEXT-MAP.md` with no empty row | L · low · **own plan** |
| 4-D Test infrastructure | `TST-22`, `TST-23`, `TST-15` (rest) | One `ui_test_wait.h`; one `ui-test.sh <filter>`; one `run-bats.sh <file>` over a glob; an object library per layer shared by all test targets, the TSan target as the same list minus reasoned exclusions. | "Script reachable from CI or listed as manual" check; count of suites run equals files on disk | M · low |

### Wave 5 — structure

Every slice here is **own plan**. Each moves state and locks, not just text; each step compiles alone and changes no behaviour; a finding that lives in the moved code is fixed first, in its own pull request.

| Slice | Findings | Shape | Preventing gate |
|---|---|---|---|
| 5-A Platform layer | `COR-16` (rest), `PLT-09`, `PLT-21` | `Source/Core/include/Platform/` holds text conversion, handles, descriptors, process, environment, shell open and thread start. One `StandaloneFrameLoop` for the two frame loops. `StringUtil.h` keeps one trim. | Lint: `WideCharToMultiByte` and `MultiByteToWideChar` in exactly one file |
| 5-B Background work | `APP-05`, `APP-11`, `APP-17` | `BoundedTaskPool` behind `IAppThreading` (the glossary's "background task pool" already names today's unbounded mechanism) (a few CPU and disk workers plus a bounded lane for blocking HTTP). One `CoalescingWorker` for config save, chat persist and drafts. `ShutdownSequencer`: a table of named, firewalled, timed steps called from an explicit `Shutdown()`. | Lint: `std::thread(` and `std::async(` only in the pool and named workers; `sleep_for` in Core needs an allow-list entry |
| 5-C `AppController` | `APP-25`, `APP-19`, `APP-20`, `APP-21`, `APP-23`, `APP-26` | The eleven ordered extractions in the register (§ Zone APP, Decomposition proposal): leaf services first, then cache lifecycle, roster store, pane registry, field catalog, Lua runtime, shutdown. Public calls stay as thin delegators; the includer set is not the goal. Stop rule: after step 7 if the header is under 1,500 lines and no later step has a finding or feature that needs it. | Ratchets on `AppController.h` lines (3,096), data members and mutexes (42); `-Wthread-safety` annotations on each extracted service |
| 5-D `UiDrawSession` | `UIB-20`, `UIB-21`, `UIB-22`, `UIA-19`, `UIA-20`, `COR-21` | The seven steps in the register (§ Zone UIB, decomposition proposal): move inline disk work out of the header; leaf window state structs with `Reset()`; absorb the file statics (new-issue draft and conflict resolver first); `WindowToggle`; `HostRequests`; large clusters behind pointers; then `g_ui` → `d` and the session becomes a member of `SmatchetUI`. Modal editors become a `Phase` enum plus per-phase data. | Ratchets on `g_ui` mentions (606 lines), mutable statics in `Ui/` (about 285), top-level fields, and the header's line and include counts (1,770 and 55) |
| 5-E `ConfigManager` | `DAT-23`, `DAT-17`, `DAT-21` | Field descriptor table → `ConfigStore` object → injected → static facade deleted. | Ratchet on `ConfigManager::` static calls outside `Config/` |
| 5-F Tracker contracts | `TRK-05`, `TRK-15`, `TRK-08`, `TRK-12`, `TRK-10`, `TRK-13`, `APP-14`, `APP-15`, `COR-25` | `TrackerCallContext` carries the cancel token to every write (generalising `user-info-lookup-cancel`). Readers return `Result<IssueFetch, TrackerError>`. One `PagedWalk<Cursor>` replaces six pagination loops and reports a cap as a cap. Errors are classified once, from status and kind, never from display text. `enum class TrackerKind` parsed at the config boundary plus capability questions on `ITrackerBackend`. One `StreamSession` for the three AI clients. | Lint for the four tracker-name literals outside `Tracker/` and config parsing; lint `error-text-as-data`; `-Wswitch-enum` |
| 5-G Headers and comments | `COR-20`, `UIB-26` (rest), `COR-22` (rest), `APP-28`, `UIA-30` (rest) | One guard style (`#pragma once`) by script. Headers move from the flat include root into subsystem folders. Every type in `namespace smatchet`, with `using` shims for one release. `json_fwd.hpp` in interface headers. `StringUtil.h` split by topic. Comments state the invariant and its reason; history stays in git. | `header-guard-style`; ratchets on root headers (227) and global-namespace headers (80); comment lint on added lines for "verbatim", "moved from", "used to" |
| 5-H Localization as data | `COR-13` (rest) | `Locales/*.json` as the source; a build step generates a sorted key table and per-language arrays; the active table is an immutable snapshot; lookups hash a `const char*` with no `std::string`. | Duplicate-key check in the generator; allocation assertion |
| 5-I Build structure | `PLT-28`, cpr part of `PLT-27` | Continues [`build-quality-velocity-hardening`](docs/plans/build-quality-velocity-hardening.md), whose remaining rows move here so that plan can close. Real `add_subdirectory` with target-scoped requirements; an object library per world for ImGui-free Core; version through one generated source file; the dev asset path behind an option that is OFF in publish. cpr is replaced by a first-party RAII libcurl wrapper behind `TrackerHttpUtils`, which also removes six configure-time patches. | Patch-count ratchet (20 today, target 7); lint: no directory-scope compile options outside the hardening and sanitizer files |

### Ride-along residue

Low findings with no slice of their own are fixed when another slice touches their file, or in one area sweep per subsystem at the end of wave 2. They are not dropped: `TRK-17`, `TRK-18`, `TRK-19`, `TRK-20`, `TRK-21`, `DAT-24`, `DAT-25`, `DAT-26`, `DAT-27`, `DAT-28`, `DAT-29`, `DAT-30`, `CMD-15`, `CMD-16`, `CMD-17`, `CMD-18`, `CMD-26`, `CMD-27`, `CMD-28`, `CMD-29`, `CMD-30`, `UIB-27`, `APP-27`, and the rest of `APP-29` and `COR-24`. `CMD-15` to `CMD-18` (Whisper audio and model download) form one Whisper pull request.

### Prevention ledger

Count ratchets (slice 0-E). Rows marked *measured* were counted with a plain pattern search at `a6ca5ae` while this plan was written; the others are the auditors' regex estimates. Either way the gate's first run sets the real baseline. Direction is down only.

| Metric | Today | Target | Set by |
|---|---|---|---|
| Win32 `*A` path and process calls | 16 (measured) | 0 | 1-A |
| Named narrow `std::ifstream` / `ofstream` objects | 29 (measured) | 0 outside `FileIo` | 1-A |
| `std::async(` in `Ui/` sources and headers | 18 (measured) | only inside `LaunchIntoSlot` | 1-E |
| Files using `std::regex` in `Source/Core` | 10 (measured) | 0 | 2-F |
| `ConfigManager::Load()` outside `Config/` | 174 (measured) | under 20 | 2-B |
| `ConfigManager::Save(` in `Ui/` | 10 (measured) | 0 | 2-A |
| Lines naming `g_ui` | 606 in 73 files (measured, comments included) | host layer and Commands only | 5-D |
| Mutable statics in `Ui/` | about 285 | under 30 | 5-D |
| `SmatchetUiSession.h` lines / includes | 1,770 / 55 | under 600 / 20 | 5-D |
| `AppController.h` lines / mutexes | 3,096 / 42 | under 1,500, then 900 | 5-C |
| Headers in the include root / with no namespace | 227 / 80 | 0 / 0 | 5-G |
| `#ifndef` include guards | 250 | 0 | 5-G |
| Unguarded `ForTest` names in `Source/` | 107 | 0 | 4-A |
| Replica test files | about 20 | 0 | 4-B |
| First-party files measured by no coverage lane | about 200 | published, then down | 0-C, 3-F |
| Stale mutation specs | 15 of 38 | 0, blocking | 0-C |
| TSan exclusion list | about two thirds of test files | reasoned list only | 3-D |
| Configure-time source patches | 20 | 7, then 0 with the cpr and sol2 work | 3-H, 5-I |
| `sleep_for` of 100 ms or more in tests | 44 (measured, literal milliseconds only) | allow-list only | 3-F |

New lint rules (slice 3-G), all WARN-first: `win32-ansi-api`, `narrow-fstream-path`, `raw-ofstream-write`, `bare-async-in-ui`, `ui-future-wait`, `ui-thread-join`, `thread-entry-without-firewall`, `extern-c-without-guard`, `no-std-regex`, `strict-json-dump`, `no-localtime`, `lock-without-timeout`, `raw-handle`, `utf8-byte-cut`, `table-loop-without-clipper`, `tracker-kind-literal`, `error-text-as-data`, `test-env-read-unguarded`, `replica-test`, `header-guard-style`, `comment-history`. Where a compiler flag or clang-tidy check covers the same ground (`cert-err34-c`, `concurrency-mt-unsafe`, `bugprone-exception-escape`, `-Wformat`), the lint rule is not written.

## Interface contracts

This plan changes no interface by itself. The slices below do, and each states its exact delta in its own pull request or plan. Listed here so that nobody is surprised.

- **`IAppThreading`** (1-E): adds `LaunchResult TryLaunchBackgroundTask(std::function<void()>) noexcept`. `LaunchBackgroundTask` stays as a forwarding shim until its last caller is moved, then goes. Chokepoint: `AppController::LaunchBackgroundTask` in `Source/Core/src/AppController.cpp`; the fakes in `tests/support/` implement the new method.
- **C ABI, `SmatchetImGuiHostC.h`** (1-D, 1-M): additive only. New `SmatchetHost_CopyLastInitError(host, buf, size)`; `SmatchetHost_Create(void)` gains its prototype; existing symbols keep their names. Two behaviours change: `GetLastInitError` returns a host-owned immutable snapshot, and `SmatchetHost_Create` returns null while another host is alive (`UIB-06`). The Unreal plugin's committed header copy changes in the same pull request.
- **`ScopedFileLock`** (1-G): constructor gains a timeout with a default; the existing `Held()` stays, and a second query tells a timeout from an unavailable lock. The contract stays best-effort: only a timeout or a lock in use makes a writer skip.
- **`ConfigManager`** (1-G, 2-B): adds `Snapshot()` and `UpdatePersistentViews(fn)`; `LoadPersistentViewsFromDisk` and `SavePersistentViewsToDisk` become private to `Config/`. The on-disk config and views formats do not change.
- **`Logger::Logf`, `SmatchetLocalization::Format`** (0-A): signature unchanged; a format attribute is added.
- **`Result<T, E>` / `Optional<T>`** (3-C): source compatible except that an ignored result warns, and `value()` on an rvalue returns by value.
- **Commands** (1-P, 4-A): undeclared arguments warn for one release and are then refused. This is a behaviour change for remote callers and is called out in release notes.
- **MCP tool schema** (1-P): adds `minimum`, `maximum` and the read-only / destructive annotations. Additive on the wire.
- **Lua bindings** (1-B, 1-C, 2-A): `ui.invalidate_field_cache` is deferred during a replay; `lua.<name>` commands exist for hook-registered actions and fail when nothing ran; `create_issue` no longer blocks the UI thread. `AppController_LuaStubs.cpp` follows each change.
- **`ITrackerBackend` and its role interfaces** (5-F, own plan, `architect` pass required): `TrackerCallContext` on writes (replaces the optional cancel setter, `TRK-05`); `FetchIssues` returns `Result<IssueFetch, TrackerError>` (`TRK-15`); capability questions replace tracker-name comparisons (`APP-15`). Backend-specific code stays inside the concrete client.
- **`IAppSync`, `IAppTicketMutations`** (5-C): the "unsupported" default bodies become pure virtual; fakes derive from a null base in `tests/support/` (`APP-26`).
- **SQLite cache** (1-F, 2-F): `DAT-01`, `DAT-09` and `DAT-10` change pragmas and transaction mode, not the schema. `DAT-19` changes which rows a save writes, not the schema. Any later schema change is additive only, with a migration test from the previous release's fixture.

## Files to modify

Waves 0 and 1, where the write set is known. Line numbers are in the register. Later waves are scoped per slice at execution time, and own-plan slices list their files in their own plan.

Wave 0:

1. `Source/Core/include/CompilerAttributes.h` (new) — `SMATCHET_PRINTF_LIKE`, `SMATCHET_NODISCARD` (0-A, 1-E, 3-C).
2. `Source/Core/include/Logger.h` — attribute on `Logf`; macros pass the literal unparenthesised (0-A).
3. `Source/Core/include/SmatchetLocalization.h` — attribute on `Format` (0-A).
4. `Source/Core/src/Tracker/JiraIssueSearch.cpp`, `Source/Core/src/Tracker/TrackerFieldCatalog.cpp` — the four `%d`-for-`long` log calls (0-A).
5. `Source/Core/include/SmatchetLocalizedImGui.h` — attribute on the formatting forwarders (0-A).
6. `CMakeLists.txt`, `Source/Core/CMakeLists.txt`, `tests/CMakeLists.txt`, `CMakePresets.json` — warning stage S0 on every first-party target; test timeouts; the unlisted-test guard glob (0-B, 0-C).
7. `scripts/dev/mutation-smoke.sh`, `scripts/dev/mutation-smoke-corpus.json` — stale specs fail the gate; repair 15 (0-C).
8. `scripts/dev/coverage.sh`, `scripts/dev/coverage-perfile-gate.sh` — anchored exclusion, missing unit fails, denominator published (0-C).
9. `.github/workflows/fuzz-smoke.yml` — pull-request paths and blocking replay (0-C). **Guard file: needs the owner's go-ahead in the implementing session.**
10. `.clangd` — a compilation database path that a preset creates (0-D).
11. `docs/high-integrity/ratchet-baseline.tsv` (new) plus the generic counter in the agent layer (0-E).

Wave 1, by slice:

12. `Source/Core/include/Platform/Win32Text.h` (new), `Source/Core/include/FileIo.h`, `Source/Core/src/FileIo.cpp`, `Source/Core/include/EnvUtil.h`, `Source/Core/src/Config/ConfigManager_PathUtils.cpp`, `Source/Core/src/ChildProcessSpawn.cpp`, `Source/Core/src/Ui/SmatchetPreferencesUi_General.cpp`, `Source/Core/src/Ui/SmatchetImGuiFonts.cpp`, `Source/Core/src/LuaScriptLibraryService.cpp`, `Source/Core/src/Persistence/BackendAuditTrail.cpp`, `Source/Core/src/Ui/SmatchetBulkTicketsUi.cpp`, `Source/Core/src/Ui/SmatchetAttachmentPreviewUi.cpp`, `Source/Standalone/main.cpp`, `Source/Standalone/StandaloneAppBootstrap.cpp`, plus a new manifest wired in `Source/Standalone/CMakeLists.txt` (1-A).
13. `Source/Core/src/AppController_LuaBindings_Draw.cpp`, `Source/Core/src/AppController_LuaBindings_Ui.cpp` (1-B, 1-C).
14. `Source/Core/src/AppController.cpp`, `Source/Core/src/AppController_Init.cpp`, `Source/Core/src/AppController_IssueCreateOffline.cpp`, `Source/Core/include/GridLiveContext.h`, new `Source/Core/include/AtomicSharedPtr.h` (1-C).
15. `Source/Core/include/Ui/CAbiGuard.h` (new), `Source/Core/src/Ui/SmatchetImGuiHost.cpp`, `Source/Core/src/Ui/SmatchetImGuiHostC_Diagnostics.cpp`, `Source/Core/include/MainThreadDispatcher.h`, `Source/Core/include/SerialTaskQueue.h`, `Source/Core/include/BackgroundTaskFirewall.h`, `Source/Core/src/AiAssistantController.cpp`, `Source/Standalone/SmatchetCrashHandler.cpp`, `Source/Mobile/Android/android_main.cpp`, `Source/Core/src/Ui/MarkdownPreviewRender.cpp`, `Source/Core/src/Ui/SmatchetAuditUi.cpp` (1-D).
16. `Source/Core/include/Commands/IAppThreading.h`, `Source/Core/include/LaunchClaim.h`, `Source/Core/include/Ui/PendingActionSubmitAsync.h`, `Source/Core/include/Ui/AsyncLoadGatePure.h`, `Source/Core/src/ConfigSaveWorker.cpp`, `Source/Core/src/SmatchetChatPersistWorker.cpp`, `Source/Core/src/AppController_PaneContexts.cpp`, and the launch sites the register lists under `UIB-08`, `UIA-05` and `APP-06` (1-E).
17. `Source/Core/src/Persistence/LocalCacheManager.cpp`, `Source/Core/src/Persistence/LocalCacheManagerInternal.h`, `Source/Core/src/Persistence/LocalCacheManager_PendingQueues.cpp`, `Source/Core/src/Persistence/LocalCacheManager_PendingActions.cpp`, `Source/Core/include/TrackerError.h`, `Source/Core/src/AppController_IssueCreateOffline.cpp`, `Source/Core/src/Sync/OfflineQueueService.cpp`, `Source/Core/src/Sync/PendingActionQueueService.cpp` (1-F).
18. `Source/Core/src/Config/ConfigManager_Load.cpp`, `Source/Core/src/Config/ConfigManager_Save.cpp`, `Source/Core/src/Config/ConfigManager_Secrets.cpp`, `Source/Core/src/Config/ConfigManager_Views.cpp`, `Source/Core/src/Ui/SmatchetToolbarUi.cpp`, `Source/Core/src/Ui/SmatchetPreferencesUi.cpp`, `Source/Core/include/Ui/SmatchetUiSession.h` (1-G).
19. `Source/Core/src/Logger.cpp`, `Source/Core/src/Commands/Scenarios/ScenarioRunner.cpp`, `Source/Core/src/Commands/Builtin/BuiltinCommands_Perf.cpp` (1-H).
20. `Source/Core/src/Tracker/IssueDraft.cpp`, `Source/Core/src/Tracker/JiraIssueMutation.cpp`, `Source/Core/src/Tracker/GitHubProjectsV2Pure.cpp`, `Source/Core/src/Tracker/IssueCreatePipeline.cpp` (1-I).
21. `Source/Core/src/TextMerge.cpp`, `Source/Core/src/AdfToMarkdown.cpp`, `Source/Core/src/Ui/SelectableTextRun.cpp`, `Source/Core/include/Ui/SmatchetInputPure.h` (1-J).
22. `Source/Core/src/SubprocessCapture.cpp`, `Source/Core/src/P4Annotate.cpp`, `Source/Core/src/AiSseParser.cpp`, `Source/Core/src/AiNdjsonParser.cpp`, `Source/Core/src/Ui/P4ClPreview.cpp` (1-L). `P4Annotate.cpp` is under the `p4-single-spawn` rule: exactly one `SubprocessCapture::Run(` stays.
23. `Source/Core/include/Iso8601Pure.h` (new), `Source/Core/src/Tracker/GitHubClientHelpers.cpp`, `Source/Core/src/TicketGridDurationSortPure.cpp`, `Source/Core/src/TicketGridSortPure.cpp` (1-N).
24. `Source/Core/include/HashUtil.h` (new), `Source/Core/src/Ui/CodeColorView.cpp`, `Source/Core/src/FilterDropdown.cpp` (1-Q).
25. `Source/Core/src/AttachmentAppUpdateService.cpp` and the preview window source of item 12, plus a new pure retry header beside them (1-K).
26. `Source/Core/include/Ui/SmatchetImGuiHostC.h` with its committed copy `Source/UnrealPlugins/SmatchetImGuiPlugin/ThirdParty/Smatchet/include/SmatchetImGuiHostC.h`, `Source/Standalone/Dx12Bootstrap.cpp`, and the host and Android sources of item 15 (1-M).
27. `Source/Core/include/Commands/MainThreadDispatch.h`, `Source/Core/src/Commands/CommandRegistry.cpp`, `Source/Core/src/Commands/Command.cpp`, `Source/Core/src/Commands/Builtin/BuiltinCommands_Scenario.cpp`, `Source/Core/src/Commands/Builtin/BuiltinCommands_Sync.cpp`, `Source/Plugins/Mcp/McpJsonRpcPure.cpp`, `Source/Core/include/Json/LuaJsonConvert.h`, `Source/Standalone/CliArgs.cpp`, `Source/Standalone/CliDispatch.cpp` (1-P).

New tests are listed in `tests/CMakeLists.txt` in the same pull request as the test file; configure fails on an unlisted test. New Core `.cpp` files are picked up by the Core glob. The dual-target build covers every wave-1 slice, because `SmatchetCore_DX12` compiles `Source/Core/` too.

### File-level changes

Existing symbols that slices in waves 0 and 1 change. Every name below resolves in the tree today. The option `SMATCHET_WARNINGS_AS_ERRORS` (root `CMakeLists.txt`) is turned on for every first-party target once stage S0 is clean.

| File | Symbol | Change |
|---|---|---|
| `Source/Core/include/Logger.h` | `Logf` | format attribute |
| `Source/Core/include/Ui/SmatchetInputPure.h` | `GrowStringForEdit` | returns `&s[0]` |
| `Source/Core/src/AppController.cpp` | `LaunchBackgroundTask` | forwards to `TryLaunchBackgroundTask` |
| `Source/Core/include/BackgroundTaskFirewall.h` | `RunBackgroundTaskFirewalled` | reused by both drains |
| `Source/Core/include/LaunchClaim.h` | `LaunchClaim` | basis of the launch-with-release helper |
| `Source/Core/include/Ui/AsyncLoadGatePure.h` | `LaunchIntoSlot` | the only way to call `std::async` in `Ui/` |
| `Source/Core/include/Ui/PendingActionSubmitAsync.h` | `SubmitPendingActionAsync` | generalised to `RunThenApply` |
| `Source/Core/include/FileIo.h` | `ScopedFileLock` | timeout; `Held()` kept |
| `Source/Core/include/FileIo.h` | `WriteFileAtomically` | reused by every checked write |
| `Source/Core/include/TextMerge.h` | `ThreeWayMerge` | point insertions kept |
| `Source/Core/src/AppController.cpp` | `g_TrackerIssueFetchMutex` | named or removed |
| `Source/Core/src/Persistence/LocalCacheManagerInternal.h` | `RunTxn_` | `BEGIN IMMEDIATE`; durable variant added |
| `Source/Core/src/Config/ConfigManager_Views.cpp` | `SavePersistentViewsToDisk` | private to `Config/` |
| `Source/Core/src/Ui/SmatchetImGuiHost.cpp` | `LookupHost` | moved to the handle table |

| File | CMake variable | Change |
|---|---|---|
| `Source/Core/CMakeLists.txt` | `CORE_SOURCES` | unchanged: new Core `.cpp` files are picked up by this glob, so no slice edits a source list |

## Existing utilities reused

- `RunBackgroundTaskFirewalled` — `Source/Core/include/BackgroundTaskFirewall.h:24` — the firewall both drains and every thread entry use; no second one is written.
- `LaunchClaim` — `Source/Core/include/LaunchClaim.h:34` — releases a latch on every path; the launch-with-release helper is built on it.
- `smatchet::async_load::LaunchIntoSlot` — `Source/Core/include/Ui/AsyncLoadGatePure.h:84` — the guarded `std::async` launch; `DetachSlot` and `ReapReady` beside it close windows without waiting.
- `SubmitPendingActionAsync` — `Source/Core/include/Ui/PendingActionSubmitAsync.h:53` — the one launch helper that already posts exactly one completion.
- `fileio::WriteFileAtomically` — `Source/Core/include/FileIo.h` — exclusive temp, sync policy, fail-closed publish.
- `PathToUtf8` — applied today only on the cache database path; slice 1-A applies it at the boundary.
- `Utf8PrefixLength`, `TruncateUtf8WithEllipsis` — `Source/Core/include/StringUtil.h` — every byte cut moves to these.
- `json_safe::ParseBounded` — the model for the lossy and wire dump helpers.
- `UniqueHandle`, `UniqueFd` and the prebuilt `execve` child — `Source/Core/src/ChildProcessSpawn.cpp` — lifted to shared headers, not rewritten.
- `ShutdownCancelGate` — the model for extracting a rule into a tested product type (4-B).
- `SyncCacheContract` test — the model for the tracker client contract (4-C).
- `LocalCacheManagerTestAccess.h` — the model for the friend-access test seam (4-A).
- `DurableCommits` — `Source/Core/include/Persistence/LocalCacheQueueCopy.h:49` — reused by `RunDurableTxn_`.
- `config_save::EnqueueTrackerConfig`, `MarkPrefsDirty` — the queued save every UI site moves to.
- `function-size-baseline.md` handling — the model for the clang-tidy and ratchet baselines.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

The campaign contains three large extractions. Each own plan repeats this sizing with measured numbers before its first diff; the targets here are the ones the ratchets enforce.

| Source | Today | EXTRACT | STAYS | Target |
|---|---|---|---|---|
| `Source/Core/include/AppController.h` | 3,096 lines, 42 synchronisation members | state and locks of eleven services (5-C) | facet delegators, per-frame inline getters, service ownership | under 1,500 after step 7; under 900 at the end |
| `Source/Core/include/Ui/SmatchetUiSession.h` | 1,770 lines, 55 includes | inline disk work; per-window state structs; large clusters behind pointers (5-D) | the session as owner, one member per window | under 600 lines, under 20 includes |
| `Source/Core/include/StringUtil.h` | 372 lines, 184 includers | CSV, base64, issue-key order, column-key migration (5-G) | trim and UTF-8 truncation | under 120 lines |

Each extraction must shrink its source; a split that only relocates bytes into a sibling file is rejected, which is the lesson of the companion-file splits of `AppController`.

## UX Pillar callouts

- **Pillar 1 (perf, 144 Hz / 6.94 ms steady-state)**: wave 2 removes per-frame config copies, roster deep copies, per-cell allocations and unclipped tables; no slice adds per-frame work. Extractions in wave 5 keep per-frame getters inline and non-virtual. The idle-frame allocation budget is the new guard.
- **Pillar 2 (UI-thread never blocks > 100 ms without visible cue)**: slice 2-A moves every known blocking call (config saves, `fut.get()`, joins, `ShellExecute`, font loads) off the UI thread, and 1-F moves the offline-create insert before it makes enqueues synchronous. Slice 1-G gives the config file lock a deadline, which today has none.
- **Pillar 3 (never crash)**: slices 1-B, 1-C, 1-D and 1-L remove a use-after-free, a data race, and every known path where one exception ends the process or crosses a C boundary. Sanitizer lanes widen in 3-D.
- **Pillar 4 (accessibility — keyboard nav / font scaling / WCAG AA)**: no slice targets it. `UIB-17` fixes font choices that cannot work, and the manifest in 1-A declares per-monitor DPI awareness. A visual check applies to 1-Q and 1-M (see § Verification).
- **Pillar 5 (DRY)**: the chokepoint track removes duplicated helpers (five text converters, five handle wrappers, six trims, four date parsers, three duration parsers, four hash copies) and retires their `SMATCHET_DEVIATION(rule=duplication…)` markers.
- **Pillar 6 (offline-first)**: slices 1-F and 1-G fix the cases where a queued edit or a stored secret is lost; 1-K stops a failed fetch from looping.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

This plan document changes no code. Each implementing slice declares its own gates; the expected mapping is:

1. **PR-fast CI** — fires. 1-B, 1-C, 2-E: `priority-grid-scroll`, `cell-edit-burst`. 1-D, 1-E: `idle` (dispatcher drain). 1-A, 1-G, 1-M: `cold-start`, `idle`. 2-A: `preferences-slider-drag`. 1-K: `attachment-preview-open`. 1-J: `long-text-open-large-adf`. Wave 2 adds scenarios for a large offline queue, a large bulk import, a long annotate file, a 5,000-row sort and a one-cell edit in a large pane, and registers them in `scripts/dev/perf-scenario-map.json`.
2. **Pillar 2 static scanner** — fires for 2-A (it removes sync I/O reachable from draw code; no slice adds any). Worker-only code added by 1-A and 1-H carries the worker annotation.
3. **Dispatcher drain** — fires for 1-D: `MainThreadDispatcher::Drain()` gains a per-task firewall. The cost is one try block per task; measured through `idle`.
4. **Visible-cue bucket-E harness** — N/A for waves 0 and 1 (no new stall path). `TST-01` notes that `sync_stall_visible_cue` tests a stall that exists only in the test; 4-B repoints it at the product.
5. **Marker inventory** — fires for 2-F if `COR-19` changes how scopes register; regenerate `docs/perf/MARKER_INVENTORY.md` in that pull request.

**Pre-push local check**: each slice runs `docs/guides/perf-workflow.md` § Gate-check vs baseline against its named scenarios.

**Override**: none planned. No slice intends a regression.

## Risks / non-goals

Risks:

- **A finding is wrong.** Nothing was run. Mitigation: test-first. If the characterization test cannot reproduce the defect on unmodified code, the slice stops and the register entry is marked refuted.
- **Stored data** (1-F, 1-G, 2-F): queue classification, secret persistence and durable commits change what is written and when. Mitigation: one pull request each, Opus, a migration or round-trip test from the previous release's fixture, schema changes additive only.
- **Behaviour changes that users of automation will notice**: refused undeclared arguments, deferred cache invalidation in Lua, `create_issue` no longer blocking. Mitigation: release notes; the Lua guide and the CLI guide change in the same pull request.
- **New warnings and checks flood a build.** Mitigation: every flag and check lands report-only with a baseline, then blocks; one tier per pull request.
- **Lint rule noise.** Mitigation: whole-tree measurement before a rule lands; WARN-first; prefer a type or a compiler check, so that fewer rules are written.
- **Unreal vs standalone divergence.** The manifest in 1-A does not reach the Unreal host, so the wide-API work is mandatory, not optional. `GuardCAbi` and the staged unwinder cannot be tested against a real editor in CI (`TST-21`); they are tested as pure types, and the editor run is listed as residue.
- **Dual-target compile failures.** Every new Core header must compile in `SmatchetCore_DX12`; `Platform/` headers include no GLFW or OpenGL.
- **Merge conflicts from mechanical sweeps** (guard style, header moves, `g_ui` → `d`). Mitigation: one folder per pull request, landed when few other pull requests are open; enumerate first, zero-hit grep proof after.
- **Guard files.** Slices that touch `.github/workflows/`, the `agent-layer` pointer or `project.config.json` § governance need the owner's go-ahead in the session that implements them; they are never merged on a green gate alone.
- **Localization key churn**: none planned before 5-H, which keeps every key.
- **Backend leakage into shared tracker interfaces**: 5-F adds capability questions so that shared code stops naming backends; it moves no backend detail up.

Non-goals:

- Moving to C++17 or later, or upgrading cpr past 1.9.2.
- Narrowing what UI panels see of `AppController`, or moving the two field-edit sites to `Result` (owner decisions, 2026-11-28 and 2026-07-21).
- TSan on Windows.
- Rewriting working subsystems that the audit marked as good and to be preserved (register, "Things that are good" per zone).
- Connection reuse across tracker requests (measured and rejected in `bulk-edit-one-request`).

## Implementation handoff

Order: wave 0 and wave S start at once and in parallel. Wave 1 slices 1-A to 1-G start as soon as 0-A has merged (they rely on the format attribute and the unused-result macro); 1-F and 1-G do not wait for 1-E, because a data-loss fix should not queue behind a refactor. The rest of wave 1 follows in this order: 1-H and 1-I (writes lost without an error), then 1-J, 1-L and 1-N, then 1-K, 1-M, 1-P and 1-Q. Wave 2 follows 1-E and 1-G, with 2-0 first. Waves 3 and 4 run alongside wave 2. Wave 5 slices each wait for the wave-1 fix of the findings that live in the code they move.

Model tiering, per `agent-layer/docs/agent-rules/delegation.md`: threading, security, stored-data and consent changes stay on Opus (wave S, 1-B to 1-G, 1-L, 2-C, 5-B, 5-C). Mechanical sweeps under a merged helper (the call-site half of 1-A, 1-E, 1-H, 1-N, and 5-G) may run on a cheaper tier; their diff still gets the Opus `code-review`.

| Wave / slice | Owner subsystem (leaf `AGENTS.md`) | Write set | Pre-resolved decisions |
|---|---|---|---|
| 0-A, 0-B | Core root; build (`agent-layer/docs/agent-rules/build.md`) | items 1 to 6 of § Files to modify | `##__VA_ARGS__` stays (all three compilers accept it). MSVC checks formats through `/we4477`, not `/analyze`. |
| 0-C, 0-E | scripts and tests | items 7 to 11 | Fail closed: a missing input is a failure, never a skip. |
| S | the owning leaf of each item | the files named in the private report | Pull-request text names the area only. |
| 1-A | `Config/`, Core root, `Ui/`, Standalone | item 12 | Paths are UTF-8 `std::string`; no `Utf8Path` type yet (it would touch every signature; revisit in 5-A). Conversion is strict: invalid input yields an error, not a replacement character. |
| 1-B, 1-C | no leaf for `AppController_*` (rules per `CONTEXT-MAP.md` § Code without a leaf), `Commands/` | items 13, 14 | Deferred operations run on the UI thread at the end of the outermost replay, in call order. Registries are never null after construction. |
| 1-D | `Ui/` (host), Core root, Standalone, Android | item 15 | A faulted host hides its overlay and reports through the last-error call; it does not retry on its own. A drained task that throws is counted and logged; the rest of the batch runs. |
| 1-E | Core root, `Ui/` | item 16 | `Refused` (shutting down) is not an error and is not logged at WARN. A latch is set only after `Started`. |
| 1-F | `Persistence/`, `Sync/` | item 17 | `Classify` only names the kind. What each queue does with `Ambiguous` (the request may have been applied) stays as the Sync leaf states it per action under "Never resend a write that may have landed". Additive schema only. |
| 1-G | `Config/`, `Ui/` | item 18 | Override values are never written; a whole-image save keeps the file's value for an overridden key that still equals its override. A lock that times out makes the write skip and report; a lock the mount cannot give does not. |
| 1-H, 1-I, 1-J, 1-K, 1-N, 1-P, 1-Q | the leaf of each file | items 19 to 21, 23 to 25, 27 | The old ISO-8601 parsers stay in the tests as oracles until one release after the switch. The old duration parsers do not: their output is the defect. |
| 1-L | Core root (`SubprocessCapture`), `Ui/` | item 22 | `p4-single-spawn` holds. The job object is created with kill-on-close. |
| 1-M | `Ui/` (host), Standalone, Android, Unreal plugin | item 26 | VERIFY-ON-TARGET items are reproduced on a device or editor before any fix; if they cannot be, they are parked and reported. |
| 2 to 5 | named per slice at execution time | per slice or own plan | Own-plan slices run `author-plan-doc`; 2-C, 5-B, 5-C and 5-F also run `architect`. |

Inline inventory: the register gives `file:line` for every site. For the mechanical sweeps, the implementing session re-runs the exhaustive search (the patterns are in the register's "Preventing gate" lines) and pastes the match list into its pull request, because line numbers will have moved.

Batching: each wave ships as a few area batches. Wave 1 is expected to be about 20 pull requests over its life, with at most six open.

## Verification

- **Test-first (keep this bullet)**: every slice lands its failing or characterization test before the product commit. Named pins that exist today and must be extended, not bypassed: `tests/Core/TextMerge.test.cpp` (pins only "not clean"; add the text), `tests/Core/SerialTaskQueue.test.cpp` (pins the behaviour 1-D changes; update it in the test-first commit with the reason), `tests/Core/MainThreadDispatcherDrain.test.cpp`, `tests/Core/LaunchClaim.test.cpp`, `tests/Core/SmatchetResult.test.cpp`. Slices with no behaviour change (0-B, 0-D, 5-G) state `N/A — no behaviour change` and rely on the build.
- **Bucket A (pure-logic doctest, `test-authoring` skill § Unit rig)**: the property tests of 1-J; the table tests of 1-F, 1-G and 1-N; the handle table and unwinder of 1-M; `CAbiGuard`, `AtomicSharedPtr`, `RunThenApply`, `HashUtil`, `Iso8601Pure`; the negative-compile test of 0-A.
- **Bucket E (ImGui Test Engine, `cmake --build --preset ninja-ui-test-msvc`)**: copy of wrapped Markdown (1-J); attachment preview request counts (1-K); the idle-frame allocation budget and the clipper scenarios (wave 2); both font pickers (1-Q).
- **Bash-driver scenario / screenshot / sanitizer**: ASan for 1-B; TSan for 1-C, 1-E and 2-C; the non-ASCII profile lane for 1-A; the perf scenarios named in § Perf-review-system gates.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target), plus the clang lane for every slice that adds a flag or an attribute.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green for this plan and for the register. Result for the pull request that adds this plan, 2026-12-30: 19 of 19 checks pass.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: run on 2026-12-30 in autonomous form by an independent Opus reviewer that read the ADRs, the leaf guides and the active plans. It found seven conflicts with existing decisions or release gates and thirteen smaller points; all are folded in, and the questions it settled are under § Open questions.
- **Manual residue**: (1) the Unreal editor run of `GuardCAbi` and the staged unwinder, until `TST-21` gives the plugin a test target; (2) the VERIFY-ON-TARGET Android and crash-handler items; (3) a visual check of 1-Q and of the manifest's DPI setting, which in autonomous mode is a captured screenshot listed as not checked by a human. Backlog entry: `docs/self-improvement/categories/tooling/2026-12-30-quality-campaign-manual-residue.md`.

## Open questions

Settled during the stress-test (recommended answer taken; evidence in the register):

1. *Should `Utf8Path` be a type now?* No. It would change hundreds of signatures before the boundary is fixed. Fix the boundary in 1-A, gate it with two lint rules and a CI lane, and revisit the type in 5-A.
2. *One pool or several mechanisms?* One pool plus named long-lived workers (5-B), after 1-E makes every launch report its result. A bounded pool before that would deadlock any task that waits on another task.
3. *Extend `build-quality-velocity-hardening` or start a new plan?* A new plan. That plan is mostly shipped and scoped to build velocity; this one cites it where it overlaps (`PLT-28`) and should let it close.
4. *Lint rules or compiler checks?* Compiler and clang-tidy first. A lint rule is written only where neither can see the pattern.
5. *Can test hooks leave publish builds now?* No. Three release gates drive the published exe through them. Slice 4-A keeps an allow-list and leaves removal to its own plan.
6. *Do refused undeclared arguments need a deprecation period?* Yes, one release of warnings, as `CMD-11` itself asks; `scenario.run` needs its specs declared first.
7. *Marker or ratchet for config saves in `Ui/`?* Ratchet to zero plus the runtime guard. ADR-0019 already rejected markers for wrapper calls.
8. *Does 5-C reopen the rejected narrowing of what panels see?* No. It moves state and locks behind the same facets; what the UI can reach does not change.
9. *Does the crash-handler work in 1-D conflict with ADR-0024?* No, provided it stays in `Source/Standalone` and keeps the minidump type.

Open, with who answers:

- **Owner**: is one host per process an acceptable contract for the Unreal plugin until 5-D (`UIB-06`)? The plan assumes yes.
- **Probe**: do `PLT-02`, `PLT-05`, `PLT-11`, `PLT-12` and `PLT-13` reproduce on a device and in the editor?
- **Probe**: is `DAT-03`'s roster copy visible in a profile at realistic pane sizes? If not, 2-C drops to the atomic-publish part only.
- **Probe**: which client returns `Cancelled` on the path `DAT-13` describes?

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them. This plan defers nothing that was previously promised. The sweep was run on 2026-12-30 for the three items below that are flagged and not designed (the path type, the logger, the read-model) and for the rejected narrowing of the panels' view: no stray reference, only the closed decision records in `docs/self-improvement/categories/applied.md`.

- **A `Utf8Path` value type** — follow-up inside 5-A's plan.
- **De-static the logger** — the audit proposes a leaked instance and an explicit `Shutdown()` (`COR-06`); full injection has a large blast radius and no finding that needs it. No action.
- **A UI read-model for `AppController`** — the deferred plan asks for a rebuild-time measurement first. No action here.
- **The `google…html` verification file at the repository root** — it belongs to the owner's search console; not touched.
- **The withheld items' design** — in the private report.
- **Product features and UX critique** — covered by `docs/audits/UX_DESIGN_CRITIQUE.md` and the work-item loop.

## Implementation log
*(populated post-ship per `AGENTS.md` § Plan revision after implementation — bullet per shipped commit: `<sha> · <one-line summary>`)*

- 0-B · `PLT-23` (S0 part) · every first-party target compiles with the stage S0 flags, tests and `SmatchetCore_PosixCheck` included, and warnings are errors in the POSIX and Android presets too; third-party directories are system ones. `scripts/dev/check-warning-flags.py` asserts the flags per target.
- 0-A · `COR-04`, `PLT-24` · printf-like functions are format-checked by Clang and GCC (`CompilerAttributes.h`), the four `%d`-for-`long` log calls are fixed, `tests/compile_fail/` proves the flags at configure time.
- 1-A, first part · `COR-02` (spawn, environment, bulk files), `UIB-16` (restart), `UIA-04`, `COR-16` (text half), `APP-29` (ANSI call) · `Platform/Win32Text.h` converts between UTF-8 and UTF-16 for all of Core except `FileIo`, `ConfigManager_PathUtils` and `SmatchetImGuiFonts.cpp`, which follow in the second part. It is strict for the path of a program, a folder or a file; U+FFFD stands in only in text such as a log line or the arguments given to `SubprocessCapture::Run`. A child process, its log and the Preferences restart use the wide Windows calls, `env::ReadVar` returns UTF-8, and `Platform/ExecutablePath.h` replaces three copies of the program-path idiom. A bulk import or export opens the file under the name the user gave.
- 1-G, part 1 of 4 · `DAT-04`, `DAT-05` · values from the environment and the command line are recorded beside the loaded config (`ConfigManager_Overrides.cpp`) and stay out of the file; one table and one read / write pair (`ReadStoredSecret`, `WriteStoredSecret`) replace the three platform arms of the secret code, and a stored key that cannot be decrypted stays in the file.
- 1-G, part 2 of 4 · `COR-09`, `UIB-14`, first half of `DAT-07` · `ScopedFileLock` has a deadline and tells a lock in use from one the mount cannot give; `ConfigFileTransaction` holds the lock of the settings, views or panes file from the read to the write; `UpdatePersistentViews` is the only way to write the views file; the toolbar editor saves through the save worker; a save that finds the file in use is handed to the worker or reported.
- 1-G, part 3 · rest of `DAT-07` for the settings file · `ConfigManager_OtherInstance.cpp` remembers the file as this process last read or wrote it. A save of all settings keeps what another instance changed since, unless this one changed the same settings too: then the later save wins.
- 1-G, part 4 · rest of `DAT-07` for the views file · `SavedViewsSession` holds the views as this process has them beside what it last stored. A save takes the file's version of each view, and of the active one, that did not change here since. `LoadViewsOrBootstrap` answers from the running UI's views, so that the grid, the sync and the edits of one process do not work with another instance's views, and a lost file is not begun again with a default view.
- 1-G, part 5 · `UIB-19`, `CMD-23` · the Preferences credential fields are `std::string` (`TrackerCredentialDraft.cpp`), so a stored token of any length survives a save, and they are overwritten when the window closes (`SecureClear.h`). `config.reload` gives the running window what was edited into the file, with the rules of `config.set` for the caller, and says what it did not apply (`ConfigManager_Reload.cpp`). `config.get` reads every key `config.set` takes.

## Deviations from plan
*(populated post-ship — what changed, removed, or deferred relative to the original plan, with one-line rationale per item)*

- 0-B: on cl.exe the test targets report `/W4` and do not fail on it yet, because cl.exe has never compiled them at that level and its count can only come from CI. The `/we` codes fail there from the start, and Clang and clang-cl fail on everything. Follow-up: turn on `/WX` once that count is zero.
- 0-B: `-Wdate-time`, which the register lists and the row does not, stays out. Its four hits are the build dates shown in the About box and in bug reports, on purpose.
- 0-B: `/Zc:throwingNew` and `/external:anglebrackets` go to cl.exe only; clang-cl reports them as unused arguments. The GCC and Clang flags go to clang-cl as well.
- 0-B: the `/we` codes are errors only with `SMATCHET_WARNINGS_AS_ERRORS`; without it they are warnings (`/w1`), like the GCC and Clang flags, so that external and Unreal builds do not stop on them.
- 0-B: the third-party directories become system ones through one interface target (`SmatchetSystemIncludes`), not through `SYSTEM` at each include list, because `ImGuiLib` also publishes `Source/Core/include`, which must keep its warnings.
- 0-B: the flag check runs in two places, not one. `scripts/dev/test-build-warnings.sh` runs in the Windows job only, so the build target `SmatchetWarningFlagCheck` runs the same script before any target that carries the flags is compiled (building only a target that never got them does not run it). That covers the POSIX, sanitizer, fuzz and Android lanes without a workflow change.
- 0-B: needs 0-A first. `-Wformat=2` reports every printf wrapper that has no format attribute.
- 0-B: GCC is measured, not gated. No CI lane uses it, and GCC 13 refuses `TrackerConfig` in `ConfigManager.h` (`-Wchanges-meaning`).
- 0-A: MSVC does not check our own functions. `/we4473 /we4477` are on, but they cover calls to the C runtime only, so the clang-cl lanes check the Windows code.
- 0-A: two additions. `SMATCHET_FORMAT_ARG` keeps the check through `TranslateSourceAsFormat`; `AppendInfoLine` (`McpServerInfoTextPure.h`), a printf-like function the register did not list, is marked too.
- 0-A: `-Werror=format-nonliteral` found one more defect. The text-limit toast (`SmatchetInput.cpp`) formatted a translated string without the specifier guard; it now goes through `SmatchetLocalization::Format`.
- 1-A ships in two parts. The fix for Issue #3029 was already written in another session and changes the user-data folder, the config writer and the log (`COR-01`, `DAT-06`, `PLT-07`, `CMD-05`); this part keeps out of those files so that nothing is fixed twice. The second part follows it: the converters in `FileIo`, `ConfigManager_PathUtils` and `SmatchetImGuiFonts.cpp` move to `Win32Text.h`, then the remaining `*A` calls and the manifest. The manifest changes what every `*A` call returns, so it must not come before that fix.
- 1-A: the helpers planned as `fileio::ExecutablePathUtf8()` and `fileio::EnvUtf8()` are `platform::ExecutablePath()` and `win32::EnvironmentUtf8()`, so that `EnvUtil.h` needs no `FileIo`.
- 1-A: part of `UIA-04` is refuted. The narrow stream in `SmatchetAttachmentPreviewUi.cpp` is compiled only outside Windows; the Windows thumbnail decoder opens a wide path.
- 1-A: no CI lane under a non-ASCII profile. The new tests make folders with such names themselves and run in the existing Windows jobs. The two lint rules wait until the counts in § Prevention ledger can reach 0.
- 1-A: "no migration" in the roadmap row holds for every released version. For an install whose own folder has non-ASCII letters, v0.6.7 to v0.7.0 could not save the settings at all, so there is nothing to move. Only an unreleased `develop` build can have settings in a neighbour folder with a replacement character in its name; the fix for #3029 does not pick those up. This part changes no user-data location.
- 1-G: `LoadedSecret` is the result of one read. The live config keeps only the list of unreadable keys with their ciphertext, so an unreadable key is dropped once a new one was entered, and not kept over another writer's.
- 1-G: a GitHub, Linear or bug-report key has no recorded site. When the user changes its address while the key is unreadable, or while the environment supplies another key, the stored one is removed instead of kept. A recorded site for them would be a new key in the file.
- 1-G: a new GitHub or Linear key entered while the environment gives its address is stored together with that address; beside the stored one it would later go to the wrong server. This is the one case in which an environment value is stored.
- 1-G: an unreadable AI key stays when its address changes, as a readable one does: two of them share one address field, which changes with the provider. An unreadable key can be replaced but not cleared in Preferences, whose field is already empty.
- 1-G: a value equal to its override counts as the override's until a save sees it changed. A choice that equals the override from the start is not stored.
- 1-G: an extra Jira site whose own token cannot be decrypted goes without one; it no longer falls back to the first site's.
- 1-G ships as four pull requests: `DAT-04` + `DAT-05`; the locks and the views (`COR-09`, `UIB-14`, first half of `DAT-07`); the rest of `DAT-07`; `UIB-19` + `CMD-23`. A save of all settings still writes every key as this process has it, so a second instance's change is reverted even with one lock around the save. Writing only the keys this process changed is its own pull request, and `DAT-07` stays open until then. The views file has the same gap; the panes file is last writer wins.
- 1-G: `LoadPersistentViewsFromDisk` stays public as a read. Only the write is gone from the interface.
- 1-G: a save on the UI thread waits 100 ms at most for another instance, then the worker takes it over. A read never waits on the UI thread: the file is replaced as a whole, so a read without the lock is still a complete file.
- 1-G: an instance of an older version still locks its read and its write separately and can lose a change of a newer one.
- 1-G: the lint `lock-without-timeout` belongs to the agent-layer repository and moves to 3-G. The constructor has a deadline by default, so a call without one cannot wait for ever.
- 1-G: the views file gets the same protection in a pull request of its own, so there are five instead of four.
- 1-G: settings that only make sense together are kept or written as one: a key with its address, the AI addresses with their keys and consents, the keybindings with their migration flags. The Jira sites are merged one by one (`ConfigManager_JiraSites.cpp`), whether first or extra. On the first site of the file only the address or account entered, or the token cleared, here is changed; a token entered here takes its site along, and a new token from another instance stays with its address. Two limits, both only after `config.set domain` in another instance named an extra site before this one saved: entering a token for that site here, or making it the first one here, drops the former first site and its token; and clearing the token beside an address from the environment also clears a newer one stored there for the former first site. A site without a token of its own follows the first site it was meant for. Inside any other list or the keybindings nothing is merged. After `config.set domain` named an extra site, going back in Preferences by typing the old address replaces that site and its token, as typing any other address does; `config.set domain` with the old address keeps both.
- 1-G: views are merged one by one, never inside one view. Changed by both: the later save wins; changed here and deleted there: kept; changed there and deleted here: deleted. A view added by both under one id is two views: the one saved second has another id in the file, so a pane that names it opens the other one after a restart. A file without any of the views the user made counts as lost and begun again, so the deletion of the last of them by another instance is undone; a default view the user edited cannot be told from the new one and is not restored then. An id that another instance used again, after it deleted the view or the file was lost, is still one view to this one. The panes file stays last writer wins: it describes the windows of one instance.
- 1-G: `config.reload` refuses as a whole when a tracker site, login or other restart-only setting changed, because tracker calls would go to the new site while the window shows the old one. A changed setting that `config.set` has no name for keeps its running value everywhere, and the answer names it. Both hold until the next save of the settings, after which `Load` reads the whole file, as before; that includes read-only mode. The answer and the refusal also cover what an earlier save took in and the window does not show. Limit: once a save has taken in a hand edit of a restart-only setting, `config.set` of that same setting compares with the edited value, so a later reload can refuse it or leave it out of the answer until the restart. After `config.set domain` it refuses until the restart, and names the site settings, if the command named a stored extra site or if an active site is stored. A reload also puts the settings into the cache: where a stored plain-text secret could not be encrypted at the start, the next save encrypts it, no longer the next load.
- 1-G: wiping a secret covers the edit fields of Preferences and its copies. The settings in use, the list of extra Jira sites that an edit replaces and the copy made to add one, the copies an AI connection test makes, and the copy ImGui keeps of the field edited last, still hold it. The mobile layout keeps its fields until the desktop Preferences window closes.
- 1-G: the lint against fixed text buffers is a test that scans the sources (`UiSessionDeclaration.test.cpp`): no credential in one, and 21 others at most. A lint script belongs to the agent-layer repository.
- 1-G: what is remembered holds a salted hash in place of each secret and is never stored. An instance of an older version rewrites every setting, which cannot be told from a choice, so a newer one keeps its values. Where the environment gives both the first Jira address and its token, clearing that token leaves a stored one that this run never showed, if another instance changed the sites meanwhile. Where it gives the address of a site whose older token is stored in the list of extra sites, a new token entered beside it does not replace that one; it is only ever used for that site. The settings in use are not refreshed with the other instance's values until the next start.

## Verification (actual)
*(populated post-ship — what was actually tested + result, passed / failed / not-run)*

- 0-B: report-only counts over 1,290 first-party files, before the fixes. Clang 18 and Clang 22: 15 first-party (4 of them `-Wdate-time`) and 1 third-party. GCC 13: 24 first-party (4 `-Wdate-time`), no third-party; 566 files end in the `ConfigManager.h` error named under Deviations. GCC 13 for MinGW, over the 118 files with Windows code: 9 (6 `-Wnon-virtual-dtor` on COM classes, which Clang does not report for `final` classes, 2 `-Wformat-nonliteral`, 1 `-Wcast-function-type`). 13 of those files do not compile there, so CI is the check for them. MSVC: not run here; the CI log of the pull request has the count for the test targets.
- 0-B: on develop with 0-A merged (`654a8bcd4`) and warnings as errors, Clang 18 compiles every first-party target of the Linux configurations (the full-feature one with and without the UI tests, `posix-core-check`, `ninja-test-linux`, `ninja-tsan-linux`, `ninja-fuzzer-linux`), and NDK Clang 17 compiles all of `SmatchetMobile`; at `-O0` for Linux and without precompiled headers. The app and `SmatchetMobile` are not linked here (no OpenGL library, no Android OpenSSL). `SmatchetTests` (7,321 full-feature, 7,074 in `posix-core-check`), `SmatchetCommandsTests` (579), the core subset (3,070) and `SmatchetLuaTests` (100) pass. The flag check fails on the tree before the change and passes on every configuration after it.
- 0-A: on the unmodified files Clang reports exactly the four mismatches `COR-04` lists. With the change, the whole core compiles under `posix-core-check`; the Lua, MCP, AI, Whisper and standalone sources, and 96 files with Windows code (Clang, MinGW target), have no format diagnostic. The review checked the 113 UI-test sources, which join `SmatchetStandalone`: one helper passed its format through a parameter and is now a direct call. The negative-compile test passes on Clang 18 to 21, GCC 13 and MinGW GCC, and fails without the flags. Not run here: MSVC, `SmatchetCore_DX12`, the Android NDK and an Unreal editor build.
- 1-A, first part: on the unmodified code the two characterization cases fail on Windows (MinGW build under Wine, code page 1252) and pass on Linux. With the change all 92 cases of the spawn, environment, conversion, program-path and file tests pass there, and the 58 that apply pass on Linux; `posix-core-check` builds. The new P4V case (a program name with a NUL or invalid UTF-8) passes under Wine; the two registry cases beside it need a call that Wine does not have. The file picker is tested with a stand-in dialog: a picked file whose name UTF-8 cannot carry is left out and logged. For that run the header of `ghc::filesystem` was built with its MSVC branch, because under MinGW it opens narrow names. Every changed file with Windows code compiles with MinGW without a warning. Not run here: MSVC, clang-cl, a real Windows, `SmatchetCore_DX12` and an Unreal editor build.
- 1-G, part 1: seven of the nine new cases failed on the unmodified code. With the change the Linux suite (`SmatchetTsanTests`) passes; the core and `SmatchetCommandsTests` build under `posix-core-check`; the config sources were syntax-checked with `__ANDROID__` defined. The Windows and Android storage rules run on Linux through a stand-in for the encryption. Not run here: MSVC, real DPAPI and Android Keystore, and an Unreal editor build.
- 1-G, part 2: the four characterization cases (`ConfigFileLocks.test.cpp`) fail on the code before the change and pass with it, as do thirteen new ones, among them: a stop with the files locked, released in time or never; a UI-thread save; toolbar and views saved together; a queue of audit events. Same Linux and POSIX builds as part 1; the config, lock and save worker tests (120 cases) also pass as a Windows program (MinGW under Wine, code page 1252), with `LockFileEx` and the replace and read retries. That run also showed a default window layout written over the user's own in a folder with non-ASCII letters, a fault of this part that the review found; its case fails without the fix. Not run here: MSVC and a real Windows; two real instances side by side; an Unreal editor build.
- 1-G, part 3: seven of the first eleven cases in `ConfigOtherInstance.test.cpp` fail on the code before the change; the other four hold what must not change (one instance alone, a lost or damaged file, another settings folder, both changed). The reviews found faults that only a second save shows; more than twenty further cases cover them. Same builds as part 2, with the same limits; the second instance is a direct write of the file, not a second process.
- 1-G, part 5: the new `config.reload` and `config.get` cases and the source scan fail on the code before the change. The Preferences fields are covered without a window (`TrackerCredentialDraft.posix.test.cpp`); the converted UI tests build only on the Windows lanes.
- 1-G, part 4: three of the first five cases in `ViewsOtherInstance.test.cpp` fail on the code before the change; the other two hold what must not change. The reviews added eight: a lost file, two views under one id, a failed save, the save worker. Also fixed here, an older fault that the review of part 3 found: after `config.set domain` named a stored extra Jira site and the app was started again, the first save removed the token of that site; its case failed before the fix. Two more of the same kind: a token entered after the address had changed could not be cleared again in the same run, and an account entered for such a site could cost both stored tokens. Same builds as part 3, with the same limits.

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
