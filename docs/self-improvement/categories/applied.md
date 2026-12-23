# Agent self-improvement — applied (archive)

> Format / categories / workflow / priority / triage: see
> [`../AGENT_SELF_IMPROVEMENT.md`](../../../agent-layer/docs/self-improvement/AGENT_SELF_IMPROVEMENT.md) (index + spec).
> Sibling categories: bug · process · tooling · infra · test · security · external-blockers · applied.
> Closed entries. Archive moves immediately on Status → applied. Sorted by original surface date, latest first.
> **Bounded head**: this file holds the current + previous month only; older months are
> rotated into flat `applied-YYYY-MM.md` siblings by
> [`rotate-applied-md.sh`](../../../agent-layer/agents/scripts/core/rotate-applied-md.sh)
> (run automatically by `archive-backlog-entry.sh`).
>
> **Deleted-runtime banner (2026-05-21)** — applied entries below that reference the agentic-flow C++ runtime (`AgenticHandoffController`, `AgenticTriageController`, `AgentProposalStore`, `ClaudeCodeLocalRunner`, `PrCommentWatcher`, `PrCheckRunWatcher`, `HarnessRunState`, `CoderabbitCommentClassifier`, `CiFailureClassifier`, `dispatch_source` enum, sentinel-file protocol, `agent/<proposalId>` worktrees, `coderabbit-react-loop` design, `agents/handoff-implementer.md`, `agents/pr-iterator.md`) refer to code that **no longer exists** in the tree. The runtime was removed by v1 PR1 of [`../../plans/shipped/github-tracker-backend.md`](../../plans/shipped/github-tracker-backend.md) (merge sha `b1d241bc`, 2026-05-21). The future [`../../plans/shipped/smatchet-merge-watcher.md`](../../plans/shipped/smatchet-merge-watcher.md) revives a subset of the underlying needs in a different (host-daemon) shape; concepts there are NOT identity-mapped to the deleted runtime. Entries here are preserved as historical record of what was tried.

<!-- Latest first. Append on archival. -->

- 2026-11-26 · legacy-find-field-by-id-pinned-accessor · [debt] · P3 — `AppController::FindFieldById` survives as a per-thread pinned raw-pointer accessor for callers in four files

Details:
The fix for #2501 moved every caller that goes through `IAppFields`, `IAppTicketMutations` or `IEditMetaDeps` to
`FindFieldSnapshotById`, which returns a handle that shares the lifetime of the catalog generation the field lives
in. The raw-pointer `AppController::FindFieldById` could not be removed in the same change: two of its callers sit in
files another branch held a plan-lock on (`Source/Core/src/Ui/SmatchetGridUiSupport.cpp`,
`tests/ui/grid_spreadsheet_keys.test.cpp`). It stays as a non-virtual accessor backed by a `thread_local` pin
(`Source/Core/src/AppController_CatalogAndFieldEdit.cpp`), so the pointer is valid until the calling thread's next
call. That guarantee is a documented rule, not something the type enforces, and the pin keeps one superseded
generation alive per calling thread. Two more test files were left on it to keep the change small:
`tests/ui/bulk_field_edit.test.cpp` and `tests/ui/offline_first.test.cpp`. Every remaining caller reads or copies
the field at once.

Concrete next action:
When the `input-ux-w3-grid-s4` lock lifts, move the callers in those four files to `FindFieldSnapshotById`, delete
`AppController::FindFieldById` and its pin, and drop the legacy-pin case from
`tests/Core/AppControllerFieldCatalog.posix.test.cpp`.

Resolution: applied 2026-11-28 (batch28-grid-drafts PR, branch `claude/batch28-grid-drafts`). The callers in
`SmatchetGridUiSupport.cpp`, `grid_spreadsheet_keys.test.cpp`, `bulk_field_edit.test.cpp` and `offline_first.test.cpp`
moved to `FindFieldSnapshotById`; `AppController::FindFieldById`, its `thread_local` pin and the legacy-pin case in
`AppControllerFieldCatalog.posix.test.cpp` are deleted.
Status: applied (2026-11-28; was: open)
Last-reviewed: 2026-11-28

# dup_audit delta gate false-flags a clone in UNCHANGED files (winnow boundary drift)

**Category**: tooling · **Priority**: P2 · **Status**: applied (fixed in the N12 slice-3 PR)

## What happened

N12 slice-3 (a Tracker-only refactor) tripped `dup_audit.py --diff origin/develop` with:

```
[dup] FAIL CodeColorView.cpp:97 <-> CppSyntaxLex.cpp:113 — 74-token copy-paste clone
```

Neither file was in the diff. Probe of the module confirmed both files were **byte-identical**
at the merge-base and at HEAD, yet `find_clones` surfaced an *extra* maximal-clone boundary
`(97,113)` ntok 74 at HEAD that it did not surface at base `(98,124)` ntok 71. Winnowing is
corpus-sensitive: adding tokens in an unrelated changed file shifts which shingles seed the
extension for a pre-existing clone between two unchanged files, so the drifted boundary gets a
base-absent `content_hash` and slips past the hash-only grandfathering.

## Impact

A blocking DRY gate can fail a PR over duplication in files the author never touched, keyed on the
happenstance of what other files the diff perturbs. Every "gate, don't trust" property assumes the
gate flags the author's own new duplication; this violated it.

## Fix (applied)

`new_clones_vs` now grandfathers a clone whose **every** occurrence is in a file unchanged (by
normalized token stream) vs the base — you cannot duplicate code *into* a file without changing it,
so an all-unchanged-files clone is definitionally pre-existing, whatever boundary the winnow drift
selected. Sound: it cannot mask a genuinely-new clone (a new clone has ≥1 occurrence in a changed
file). Pinned by a `--selftest` case that stubs `find_clones` to emit a drifted base-absent hash for
an unchanged pair and asserts it stays grandfathered (fails on the old code, passes on the new).

## Preventing recurrence

The selftest locks the invariant. A stronger follow-up (not done — low value): make winnowing seed
selection deterministic w.r.t. corpus so boundaries don't drift at all; deferred as the guard fully
closes the false-positive class.
  Resolution: verified-in-tree 2026-10-04 (backlog-sweep-2026-10) — dup_audit.py grandfathers clones between files whose normalized token streams are unchanged at base and head (the boundary-drift case), with selftest coverage; nothing left to do.
  Status: applied (2026-10-04)

# The grid search box still inlines the Esc-clears-search block

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-18
- **Observed on**: PR #2443 (input UX 4.4 action keys), DRY gate after its develop merge.
- **Status**: applied (2026-11-20; was: open)

## What happened

The settings search (`SmatchetPreferencesUi.cpp`, #2443) and the grid search (`SmatchetGridHeaderUi.cpp`, #2435) each had the same block that makes Esc clear the query and leave the box (clear the buffer, `ClearActiveID`, drop `InputTextDeactivatedState`). #2443 moved it to `SmatchetInput::ClearSearchOnEscape` and the settings search calls it, but `SmatchetGridHeaderUi.cpp` was held by plan-lock `pane-picker-jira-sites`, so the grid copy stayed inline and the helper carries a `SMATCHET_DEVIATION(rule=duplication)` marker (revisit 2027-01-31).

## Concrete next action

Once `pane-picker-jira-sites` is released, replace the inline block before `##GridFilter` in `SmatchetGridHeaderUi.cpp` with `SmatchetInput::ClearSearchOnEscape(pane.gridSearchInputId, pane.gridSearchBuf);` (add `#include "Ui/SmatchetInput.h"` if missing), then delete the deviation marker above `ClearSearchOnEscape` in `Source/Core/src/Ui/SmatchetInput.cpp`. The `GridSearch` bucket-E tests cover the Esc behaviour.

## Resolution

Applied 2026-11-20 (input UX Wave 2 lock deferrals, branch `claude/vigorous-khayyam-8e2d16`): the grid search box calls `SmatchetInput::ClearSearchOnEscape(pane.gridSearchInputId, pane.gridSearchBuf)` and the inline block is gone; the `SMATCHET_DEVIATION(rule=duplication)` marker above the helper is deleted. Behaviour unchanged, covered by the existing `GridSearch` bucket-E Esc cases.

- 2026-11-19 · input-ux-w2-action-keys · [debt] · P2 — Archive the `input-ux-w2-action-keys` plan (move to `shipped/` and add the INDEX row) once `docs/plans/INDEX.md` is free

Details:
PR #2443 (Wave 2 piece 4.4) left its plan under `docs/plans/active/` although the Implementation log, Deviations and
Verification (actual) are filled in. Plan-lock `pane-picker-jira-sites` (branch `claude/plus-dropdown-two-jira-261a42`)
holds `docs/plans/INDEX.md`, and both the pre-push gate and the CI `Plan-lock gate` refuse a diff that touches it, so
the index row and the `git mv` were taken out of the PR (owner instruction) instead of overriding the lock.

Concrete next action:
After #2443 merges and the lock is released: in a docs-only change, flip the plan's Status to `shipped`,
`git mv` it from `docs/plans/active/` into `docs/plans/shipped/` (same basename), delete its
`## Archive` block, run `bash agent-layer/agents/scripts/core/test-plan-index.sh --fix`, and ship it as a pure-docs PR.

Resolution: applied 2026-11-20 (input UX Wave 2 lock-deferrals PR, branch `claude/vigorous-khayyam-8e2d16`). The
plan's Status is `shipped`, it moved to `docs/plans/shipped/input-ux-w2-action-keys.md` with its `## Archive` block
deleted, and `test-plan-index.sh --fix` regenerated `docs/plans/INDEX.md`. It went in alongside the row-14 code it was
waiting on, not as a separate docs PR, so the plan's last open item and its archive land together.
Status: applied (2026-11-20; was: open)
Last-reviewed: 2026-11-20

# ConfigSaveConcurrency "flushes on Stop" can fail under the coverage lane

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-26
- **Observed on**: PR #2496 (input UX Wave 2 leftover), `Coverage (windows-2022 + OpenCppCoverage)`, attempt 1 (job 139447158443, 2026-11-25). The PR does not touch config code. Attempt 2 failed on a Chocolatey 504 while installing OpenCppCoverage; attempt 3 passed.
- **Status**: applied 2026-11-27: the cause is confirmed from the code; the test now waits for the worker's writes on disk before `Stop()`, and the product exposure is tracked as alexandrosk0/Smatchet#2529

## What happened

`tests/Core/ConfigSaveConcurrency.test.cpp`, case "config_save worker persists both config kinds and flushes on Stop", failed at line 118:

```
CHECK( ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries == 256 ) is NOT correct!
```

The case enqueues a tracker config and then an annotate config, calls `smatchet::config_save::Stop()`, and expects both on disk. The tracker check on the line before it passed. 4437 of the 4438 cases passed in that run. Locally the case passed 3 runs out of 3.

The likely cause, not confirmed: `Stop()` (`Source/Core/src/ConfigSaveWorker.cpp`) waits at most `kStopDrainBudget` (250 ms) for queued writes. After that it logs `config_save: drain budget exhausted; dropping pending config write(s)` and drops them by design. Under OpenCppCoverage instrumentation two config writes can take longer than 250 ms, so the annotate write is dropped and the test sees the old value. The test treats a best-effort drain as a guarantee.

## Concrete next action

- Confirm it: run the case in a loop under OpenCppCoverage, or with an artificial delay in the worker's write. Check whether the drain-budget warning is logged on the failing run. The failing job's log has no `drain budget exhausted` line, but that does not rule the cause out until it is known whether the test binary's `LOG_WARN` output reaches the job log at all.
- If confirmed, make the test independent of the budget. For example, wait until the worker has written both configs (poll the files, or add a test-only "queue empty" query) before calling `Stop()`. Or add a test-only override of the budget. Do not raise the shipping budget for the test's sake.
- If the warning is not logged, the cause is something else, such as write ordering between the two kinds: raise a GitHub Issue instead, since a lost config write is user-observable.

## Resolution

The cause is the `Stop()` drain budget, not write ordering between the two kinds. `Stop()` sets its deadline once, at entry (`Source/Core/src/ConfigSaveWorker.cpp:195`, `kStopDrainBudget` of 250 ms at `:31`), so the time of a write already in flight counts against the budget. The sequence that fits the failing run: the worker took the tracker slot on its own and started the whole-image tracker write (`ConfigManager::FlushPendingTrackerSave`, `:123`); the test thread then queued the annotate config and called `Stop()`. The tracker write ran past 250 ms under OpenCppCoverage, so `Stop()` cleared the still-queued annotate slot (`:210-216`) and the worker returned without writing it (`:157-159`). The value the test saw, 512, is the `AnnotateAnalysisConfig` default that `LoadAnnotateAnalysis` returns when no `annotate_analysis` section is on disk, which confirms the write never happened.

The job log had no `drain budget exhausted` line because the logger has no stdout, stderr or debugger sink (`Source/Core/src/Logger.cpp`). In the unit-test binary no file sink is set either (`SetFileSinkPath` is called only by the Standalone and Android mains), so the warning lands only in the in-memory ring buffer and is never visible in the job log.

Fix: `tests/Core/ConfigSaveConcurrency.test.cpp` no longer treats the bounded drain as a guarantee. A helper, `WaitForConfigOnDisk`, polls until the worker has written what the case expects (30 s deadline, then a clean `REQUIRE` failure), and only then calls `Stop()`. The raw-keys case had the same exposure and gets the same wait. The stale comments that promised `Stop()` flushes everything are corrected, in the test and at `Source/Core/src/Ui/SmatchetUI_Layout.cpp` (the quit-time prefs enqueue). The shipping budget is unchanged.

The same mechanism can drop a settings change made just before quit, when another config write is in flight for longer than the budget at shutdown. That is user-observable, so it is tracked as a GitHub Issue: alexandrosk0/Smatchet#2529.
Status: applied (2026-11-27; was: open)
Last-reviewed: 2026-11-27

# The reviewer's commands and the full suite both skip `test-docs.sh`, so a broken citation in a script comment reaches the gate review

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-04
- **Observed on**: the `agent-layer` pin to the-unwilling-agentic-bunch#19 (Smatchet#2389). A new comment in `scripts/dev/check-layer-pin.sh` cited the "First checkout" heading with the section-sign form the doc-anchors gate resolves against the layer's `AGENTS.md`, but only the host root `AGENTS.md` has that heading.
- **Status**: applied (2026-12-22; was: open)

## What happened

The widened layer doc-anchors gate now checks `<path>.md § <heading>` citations in scripts, JSON and YAML as well as Markdown, and it failed on that comment. Two routine checks missed it before the code-review gate caught it:

- `scripts/dev/test-all.sh --ci` lists `test-docs` in `CI_SKIP_RE`, so the full suite (2885 passed) never ran the doc gates.
- `docs/guides/review-checklist.md` never names `scripts/dev/test-docs.sh`, so a reviewer following the checklist's static-analysis commands would not run it either.

The citation also passed an earlier `test-docs.sh` run, because the new script was still untracked and the gate scans tracked files.

## Concrete next action

Add `bash scripts/dev/test-docs.sh` to the static-analysis block of `docs/guides/review-checklist.md` for any diff that touches `*.md`, `*.sh`, `*.json`, `*.yml` or the `agent-layer` gitlink. Note beside it that the gate scans tracked files only, so it must run after `git add`. Consider having `scripts/dev/pre-ship.sh` run `test-docs.sh` on the staged tree whenever the diff touches those paths.

## Resolution

The static-analysis block of `docs/guides/review-checklist.md` runs `test-docs.sh` for diffs that touch those files, with the note about tracked files. `pre-ship.sh` already runs the suite, so only the reviewer missed it.

Last-reviewed: 2026-12-22

# The UI-driver count-guard ratchet accepts a guard that never executes (dead-branch guard)

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-05
- **Observed on**: CodeRabbit review of PR #2616 (`tests/bats/ui_driver_filters.bats`, `driver_count_problems`); triaged as valid and deferred.
- **Status**: applied (2026-12-22; was: open)

## What happened

`driver_count_problems` holds every `scripts/dev/test-*.sh` that launches `"$EXE" ... ui_test.run` to the count guard `ui_test_require_counts "$PASSED" "$FAILED" || exit/return N`. It checks only that such a line exists in the non-comment body and that no numeric compare of `PASSED`/`FAILED`/`TESTED` appears on an earlier line. A guard inside `if false; then ... fi`, in a function that is never called, or after an early `exit` satisfies it, so a driver with `PASSED=None FAILED=0` could still exit 0 while the ratchet reports no problem. No driver has that shape today: all call the guard at top level (or, in `test-ui-views-columns-reorder.sh`, directly inside `evaluate_ui_json`). Other known limits: only scripts containing the literal `"$EXE"` are checked, and the compare detection is a regex on the variable names `PASSED`/`FAILED`/`TESTED`.

## Concrete next action

Tighten the ratchet structurally, not by regex alone:

- Require the guard at top-level indentation (no leading whitespace, not inside `if`/`for`/`while`/`case`/a function body), or directly inside the driver's named parser function, which the ratchet names explicitly and requires to be called.
- `test-ui-views-columns-reorder.sh` is the complication: its guard sits inside `evaluate_ui_json` (indented, in a function) and the function is invoked from the main body and from `--selftest`. The rule needs an explicit allowance for "guard inside the function that the main path calls before its numeric compare", for example by requiring the function name to appear as a call at top level after the `JSON_LINE` extraction.
- Add negative bats fixtures: guard inside `if false; then ... fi`, guard in an uncalled function, guard after `exit`; plus positive fixtures for the top-level shape and the parser-function shape.
- Optional: widen the "launches the exe" test beyond the literal `"$EXE"` (for example `"${EXE}"` or a wrapper) and the compare detection beyond the three variable names.

## Resolution

`reachable_code` in `tests/bats/ui_driver_filters.bats` drops a guard that is indented or follows an unindented `exit` before the ratchet looks. A guard counts inside `evaluate_ui_json` or `run_fixture` (the second driver of that shape, `test-ui-jira-link-gesture.sh`) only directly in its body, and only when the function is called. The three negative shapes from this entry and two more are fixtures. The optional widening past the literal `"$EXE"` was not done.

Last-reviewed: 2026-12-22

# Most hook `timeout` values in the Claude Code settings template are milliseconds, but Claude Code reads seconds

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-04
- **Observed on**: the layer's `guard-plan-lock.sh` timeout fix in `agent-layer/docs/harness/claude-code/settings.json.tmpl`, where its `3000` became `30`.
- **Status**: applied (2026-12-22; was: open)

## What happened

Claude Code reads a command hook's `"timeout"` in seconds. Most hooks in `agent-layer/docs/harness/claude-code/settings.json.tmpl`, the template `setup-harness.sh claude-code` renders into `.claude/settings.json`, carry millisecond-sized values instead: 2000, 3000, 5000, 10000, 15000, 30000, 60000 and 120000. So the effective limits are 1000 times what each author meant:

- the `PostToolUse` `Edit|Write` `lint-cpp.sh` hook (`60000`) can hold one tool call for about 16.7 hours;
- `autoregister-pr.sh` and `lint-portable-purity.sh` (`30000`) can each hold one for about 8.3 hours;
- the `Stop` hook `lint-cpp-drain.sh` (`120000`) can hold the end of a turn for about 33 hours.

A hook that hangs (a stuck `git` or `gh` call, a network wait, a lock) therefore stalls the session instead of timing out. Only the `guard-plan-lock.sh` entry has been corrected to seconds so far.

## Concrete next action

In the layer, convert every remaining `"timeout"` in `docs/harness/claude-code/settings.json.tmpl` to seconds (each value / 1000: 3000 → 3, 10000 → 10, 60000 → 60, 120000 → 120, and so on). Then check each hook's real worst-case runtime against its new limit, since a millisecond-sized budget that was always far too long may hide a hook that needs more than value / 1000 seconds (for example `lint-cpp-drain.sh` over a large drain, or `pre-ship-stop-gate.sh`), and raise any that do, with the reason in the commit message. Pin the unit with a check: a layer test that fails on any hook `timeout` above a seconds-sized ceiling (for example 600), so a millisecond value cannot come back. Bump the host pin and re-run `setup-harness.sh claude-code` so `.claude/settings.json` picks the new values up.

## Resolution

Fixed in the agent-layer repo by its PR #31 (all hook timeouts are in seconds, the largest 900), which the pinned layer already has. Its PR #53 adds the missing check: a bats case that fails on any hook timeout above 900.

Last-reviewed: 2026-12-22

# The review-ack gate never treats Unreal plugin C++ as substantive

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-27
- **Observed on**: the #2500 fix in `Source/UnrealPlugins/SmatchetImGuiPlugin/Source/SmatchetImGuiPlugin/Private/` (branch `claude/batch28-unreal-pen`).
- **Status**: applied (2026-12-22; was: open)

## What happened

`RA_CPP_GLOBS` in `agent-layer/agents/scripts/core/lib/review-ack.sh` lists `Source/Core`, `Source/Plugins`, `Source/Standalone` and `tests` only. A diff that changes only Unreal plugin C++ is therefore never substantive: pre-commit check B and `pre-ship.sh --ack-review` ask for no review artifact, and `pre-ship.sh --review-fingerprint` prints the sha256 of empty input (`e3b0c442…b855`), which a reviewer could stamp into `.review-findings.json` while it attests to nothing. The #2500 change was reviewed anyway (three skeptic lenses plus a gate code-review run), but nothing required it.

Two smaller gaps showed up in the same run: `--review-fingerprint` only prints the value although agent briefs describe it as writing `.review-findings.json`, and it fails hard (`cannot read …/review-ack.sh (incomplete checkout?)`) in a nested worktree whose `agent-layer` submodule was never initialized.

## Concrete next action

- Add `Source/UnrealPlugins/*.cpp` and `Source/UnrealPlugins/*.h` to `RA_CPP_GLOBS`, excluding `*/ThirdParty/*`, with a bats case for a plugin-only diff.
- Make `--review-fingerprint` warn (or exit non-zero) when the hashed diff is empty.
- Align the code-review agent brief with what `--review-fingerprint` does: it prints the fingerprint, and the reviewer writes the file.

## Resolution

Fixed in the agent-layer repo by its PR #32, which the pinned layer already has: `RA_CPP_GLOBS` covers Unreal plugin sources, with plugin-only cases in `review_ack_gate.bats` and `preship_review_artifact.bats`. The host PR that archives this entry makes `--review-fingerprint` warn when it hashed nothing.

Last-reviewed: 2026-12-22

# `archive-backlog-entry.sh` dies with "Argument list too long" on Windows before archiving anything

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-28
- **Observed on**: archiving `debt/2026-11-26-legacy-find-field-by-id-pinned-accessor.md` from the nested worktree `build/wt-b28b` (Git Bash, Python 3.14).
- **Status**: applied (2026-12-22; was: open)

## What happened

`bash agent-layer/agents/scripts/core/archive-backlog-entry.sh --dry-run <entry>` printed its `-> applied.md (re-depth prefix 'debt/')` line, then failed at line 98 with `/c/Python314/python: Argument list too long`. Line 98 is the `"$PY" - "$@"` call in `archive_py`, so one of its modes is handed more argv than Windows allows (about 32 KB for a whole command line), most likely the repo-wide file list for the inbound scan. Even `--dry-run` fails, so the script cannot archive any entry on this host. The entry was archived by hand (body appended under the `Latest first` marker in `applied.md`, source `git rm`'d). That was safe only because the body had no relative links and its one referrer was the generated `_plan-locks.generated.md`.

## Concrete next action

- Pass the file list to `archive_py` on stdin or through a temporary file instead of argv, and add a bats case that runs the inbound scan over more than 32 KB of path names.

Update 2026-12-01: hit again with the same error at line 98 while archiving `test/2026-11-28-catalog-restore-settle-single-drain.md` for PR #2589 (Git Bash, Python 3.14). Archived by hand again; safe only because the body had no relative links and nothing referred to it.

## Resolution

Fixed in the agent-layer repo by its PR #32, which the pinned layer already has: the file list no longer goes through argv, and `archive_backlog_entry.bats` scans a path list longer than the Windows limit. Not re-run on Windows here.

Last-reviewed: 2026-12-22

# `BASELINE_FAN_IN` (70) and the AGENTS.md fan-in row disagree with the measured includer count (71)

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-29
- **Observed on**: closing `docs/plans/deferred/ui-panels-iapp-facets-reopen.md`; `appcontroller_fan_in_audit.py` on `origin/develop` @ `061a7d7`.
- **Status**: applied (2026-12-22; was: fix)

## What happened

`BASELINE_FAN_IN = 70` in `agent-layer/agents/scripts/core/appcontroller_fan_in_audit.py` and the `app-controller-fan-in` row in `AGENTS.md` ("currently 70") say 70, but the tree has 71 `AppController.h` includers. The gate passes because the ratchet is a merge-base delta, not the constant, so the number is descriptive only.

## Concrete next action

- Decide whether the constant becomes explicit historical-floor wording or tracks the count down. Do not raise it: the rule is ratchet-down only. The fix lands in the agent-layer repo, not in the Smatchet tree.

## Resolution

Fixed in the agent-layer repo by its PR #30, which the pinned layer already has: the hard-coded count is gone and the cap is the includer set at the merge-base.

Last-reviewed: 2026-12-22

# Bucket-E headless lane: two WindowExpand dock-node cases fail intermittently on identical code

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-17
- **Observed on**: PR #2440, `Bucket-E UI tests (Mesa headless GL)`, workflow run 44003734158, head `4adb75f`. First attempt 249 of 251; a re-run of the failed job on the same head passed. The previous head, `933b940`, has the same code and passed 251 of 251.
- **Status**: applied (2026-12-22; was: fix)
- **Recurred**: 2026-12-04, PR #2596 (see § Recurrence 2026-12-04). Priority raised P3 to P2: the case has now failed on code-identical heads in at least three separate runs (#2440, develop run 44917896468 via the retry-profile entry, #2596), each costing a manual re-run of a blocking lane.

## What happened

Two cases failed on the first attempt, both on a dock-node or window-sweep precondition:

- `WindowExpand/SplitterDragAfterMinimizeKeepsDocking`, `window_expand.test.cpp:708`, `'swept'` (the helper that sweeps the splitter did not report a sweep).
- `WindowExpand/ScriptingWindowContributesTabBarToggle`, `window_expand.test.cpp:792`, `'win != nullptr && win->DockNode != nullptr'`.

Neither case touches the piece-4.6 code. `SmatchetRegisterWindowExpandTests` is registered before `SmatchetRegisterGestureKeysTests` in `tests/ui/ui_tests_registry.cpp`, so the gesture-key cleanup cannot have leaked state into them, and every `GestureKeys` case passed in the same run. The identical code passed twice (the earlier head, and the re-run), so the cause is timing or dock realisation in the headless software-GL lane, the same property that stops the panel-resize case from running there (see `2026-11-17-bucket-e-headless-lane-realises-no-edge-panel`).

A first-attempt failure on a code-identical head makes the lane's per-test verdicts, which are blocking, cost a manual re-run each time it recurs.

## Recurrence 2026-12-04

- **PR #2596**, head `e7f5f23a0c38`, check `Bucket-E UI tests (Mesa headless GL)`. The PR changes one `agent-layer` gitlink line (a docs/pin-only change), so it cannot affect a UI test.
- 1 of 396 UI tests failed: `WindowExpand/SplitterDragAfterMinimizeKeepsDocking` (log line `[0122] ... test failed.`).
- Reported sequence on identical code: one attempt passed 396/396, a later attempt failed 1/396, and one `rerun-failed-jobs` then passed. Unverified: whether the "attempts" are the in-step retry loop (`attempts=3` in `.github/workflows/build-and-test.yml`) or GitHub job attempts.
- No base comparison: the develop commit's Bucket-E run was skipped.
- Unverified: which assertion failed (`swept`, `anyMoved`, `docked` or the node-id check). The child-log artifact could not be downloaded from the sandbox (the proxy blocks that host), so only the log line above is known.
- Not a product bug per ADR-0014: no user-observable defect is evidenced, only a non-deterministic test verdict on unchanged code, so this stays backlog rather than a GitHub Issue. No open Issue names the case (searched 2026-12-04).

Hypotheses (not observed):

- Frame-count dependence under Mesa llvmpipe: after the drag and minimize steps the case waits a fixed number of frames, `ctx->Yield(3)` after `MouseUp` and `ctx->Yield(4)` after the minimize (both in `tests/ui/window_expand.test.cpp`, replaced on the fix branch), before reading the dock node, while the expand and minimize waits themselves use bounded `YieldUntil`.
- Ordering or state dependence on minimize/restore, or on a profile left by an earlier attempt: `2026-11-18-bucket-e-retry-reuses-profile` records this case failing after a killed attempt, and `.github/workflows/build-and-test.yml` has no `SMATCHET_USER_DATA` per-attempt profile (grep 2026-12-04), so the retry-profile entry's cause is not fixed as far as that grep shows (unverified in a run).

## Diagnosis 2026-12-05

Read from the Actions logs of PR #2596 (run 47114232479, head `e7f5f23a0c38`; job attempt 1 failed, job attempt 2 passed):

- The failing assertion is `window_expand.test.cpp:696 'anyMoved'`, three times in one test run (Log control sweep, Log post-minimize sweep, Views post-minimize sweep). `swept`, `docked`, `StillDocked` and the node-id check passed. Three separate sweeps failing the same way points at state, not a one-frame race, and the `Yield(3)`/`Yield(4)` counts do not gate that assertion.
- The "attempts" are the workflow's in-step retry loop. In-step attempt 1 ran the whole suite (child log `396/396 passed`) but the parent logged "transient collapse on attempt 1/3, retrying" (no parsable JSON envelope). In-step attempt 2 then failed 395/396. In the job-attempt-2 run, in-step attempt 1 was accepted at 396/396.
- The retry loop gave attempt 2 the profile attempt 1 persisted (no per-attempt `SMATCHET_USER_DATA`): the same mechanism as `../infra/2026-11-18-bucket-e-retry-reuses-profile.md`. The sweeps in the failing run had a different split count from the passing run.

Scope of the evidence: `anyMoved` was observed failing on in-step retries (#2596, develop run 44917896468). #2440 failed different assertions (`swept`, `win->DockNode != nullptr`) on what may have been a first attempt, and whether that run was an in-step or a job attempt is unverified, so the profile mechanism may not explain it.

Fix on the branch: a fresh `SMATCHET_USER_DATA`/`SMATCHET_DB_PATH` per in-step attempt; the splitter case waits on settled dock geometry and the observed node resize (bounded `YieldUntil`) instead of `Yield(3)`/`Yield(4)`, and counts either drag direction toward `anyMoved`. Not reproducible locally (Windows lane, software GL, ImGui test engine), so confirmation is CI evidence: a Bucket-E run where an in-step retry happens and the case passes, and no recurrence over subsequent runs.

Remaining (not fixed here): a fully successful attempt is treated as a collapse when the parent prints no JSON envelope (child log says 396/396, parent says collapse), which is what triggers the retry at all. Find why the `--spawn` parent loses the envelope after `app.quit` and make the lane accept a child log that reports a full pass, or fail with a clear reason.

## Concrete next action

Done on the fix branch (confirm with CI evidence, then archive): the per-attempt profile, and the two fixed `Yield` counts replaced by bounded `YieldUntil` waits. The failed attempt's `imgui.ini` is now uploaded with the child log, so a recurrence can be checked against profile state.

Still open:

- On the next occurrence, capture the child log and the `imgui-attempt-N.ini` artifact (which assertion, the `SplitterDrag[...]` `moved=` and `docked=` lines) before re-running; add the failing assertion here.
- Find why the `--spawn` parent loses its JSON envelope on a fully passing attempt (see § Diagnosis).
- `bucket-e-jira-fixture-mesa-gl` and bucket-C have their own retry loops and were not checked for the same shared-profile hazard (unverified).
- If a case still fails on a head that did not touch docking after this lands, give the two cases the same headless precondition skip `reset_layout_docking.test.cpp` uses (a logged skip when no dock node is realised). Do not widen it beyond the dock-node precondition: the cases still guard real regressions on a real-GL run.

## Resolution

No recurrence. The logs of the 56 bucket-E jobs that ran from 2026-12-17 to 2026-12-22 show no `WindowExpand` failure; the two red jobs failed on other tests, and every job finished on its first attempt. So no in-step retry was seen, and nothing here proves that the fresh profile cures one. Why a passing attempt once lost its JSON envelope was never found either; the job still warns when that happens (`no ui_test.run envelope`).

Last-reviewed: 2026-12-22

# Bucket-E: a fully passing attempt is treated as a collapse when the --spawn parent prints no JSON envelope

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-12-05
- **Observed on**: PR #2596, run 47114232479, job attempt 1 (job 144305139161), head `e7f5f23a0c38`.
- **Status**: applied (2026-12-22; was: open)

## What happened

In-step attempt 1 of the `Bucket-E UI tests (Mesa headless GL)` run step ran the whole suite: the spawned child's log ends `[ui_test] Tests Result: OK (396/396 passed)`. The step then logged `bucket-E transient collapse on attempt 1/3, retrying`, because the parent's output held no parsable `ui_test.run` JSON envelope (the parse-miss branch in `.github/workflows/build-and-test.yml` sets `status=broken`). The parent's log shows only `[spawn] sending app.quit ...` after `scenario running`, then the child log.

That false collapse is what causes the retry at all. The retry is where the shared-profile hazard fires (fixed in #2615 by a fresh per-attempt `SMATCHET_USER_DATA`), but each false collapse still costs a full extra attempt (about 4.5 minutes of a 45-minute job cap) and can turn one clean pass into a failure on the retry.

## Evidence (job log 144305139161, read back in the fix PR)

- Attempt 1 parent output: `launching ephemeral instance`, `child stdout/stderr -> <path>`, `waiting for MCP ready`, `scenario running`, `sending app.quit ...`, then nothing. No envelope, no `terminate` / `handler-error` line.
- Attempt 2 parent output: the same five lines, then the single-line `{"command":"ui_test.run","data":{...},"ok":true}` AFTER `sending app.quit ...`. The envelope reaches the captured output only at process exit.
- Why: `EmitEnvelope` wrote with `fprintf(stdout)` and never flushed, while every `[spawn]` line goes to stderr. Under `out="$(... 2>&1)"` stdout is fully buffered, so the envelope sat in the stdio buffer until exit. `SpawnAndRun` printed `sending app.quit` only after `SpawnAndRunHandleAsync` returned `kExitOk`, which is after the envelope was formatted and `fprintf`ed. So in attempt 1 the envelope existed in the parent's buffer and never reached the pipe.
- Non-flushing exits in the parent: `CliTerminateHandler` (`_Exit(4)`) and `SmatchetCrashHandler.cpp` (`_Exit(3)` on terminate, `_Exit(2)` on SIGSEGV/SIGABRT). `_Exit` does not flush stdio. `CliTerminateHandler` prints a handler-error line to stderr first and attempt 1 shows none; the crash handler's output is not in the captured log, so a teardown crash after `app.quit` stays the leading hypothesis. The new `rc=` line would read 2, 3 or 4.
- The inline parser took the span from the FIRST `{` to the LAST `}` of the whole captured output, so any JSON error object or `}` around the envelope would also have failed `json.loads`. Not observed in the real output (its non-envelope lines hold no braces); closed anyway.

## Fixed in the fix PR

- Parent: `EmitEnvelope` flushes stdout once after every branch (moved with the `Safe*` readers into `Source/Standalone/CliEnvelope.cpp` so `tests/Core/CliEnvelopeEmit.test.cpp` can pin it without linking `CliArgs.cpp`). Error envelopes go to unbuffered stderr and need nothing.
- Lane: counts are read by `scripts/ci/bucket-e-parse-counts.py` (tests: `tests/bats/bucket_e_parse_counts.bats`). It finds the envelope by its `{"command":"ui_test.run"` marker; with no envelope it falls back to the child log's last `[ui_test] Tests Result: OK|Errors (P/T passed)` line and prints a `::warning::` so the miss stays visible. `OK (0/0)`, contradictory lines, no log and no result line stay `status=broken`.
- Diagnostics: each attempt logs `parent rc=<n> captured_bytes=<n>`.

## Still open

- Root cause of attempt 1 is UNCONFIRMED. A flush that was missing explains why an envelope could be lost, but not what stopped the parent from flushing it at exit. The parent exit status was never logged. Next miss: read `bucket-E: attempt N/3 parent rc=...` plus the `::warning::` line. A non-zero rc (e.g. an access-violation code) means the parent died in teardown after `app.quit`; `rc=0` with captured bytes but no envelope points elsewhere (the result-file race, the 30 s waits, interleaving).
- Prove the fix: a CI run in which a parse miss occurs and is recovered (or no longer occurs over several runs). Then archive this entry.
- Not checked, same hazard: the `Bucket-E Jira fixture-backend` (`bucket-e-jira-fixture-mesa-gl`) and bucket-C steps have their own retry loops and may share one profile across attempts; other steps parse a `ui_test`/scenario envelope with the same greedy `re.search(r'\{.*\}', ...)` (`test-theme-roundtrip.sh`, `test-lua-error-log.sh`, `test-screenshot-diff.sh`, the mobile-texture-guard step).

## Concrete next action

- When a run shows the `::warning::bucket-E: no ui_test.run envelope` line, read that attempt's `parent rc=` line and settle the root cause (see Still open); until then keep this entry open.

## Open items from #2615

- Evidence is still missing that the fresh per-attempt profile cures the retry failure: the one Bucket-E run on the merged head passed on attempt 1, so no in-step retry has run. Archive `tooling/2026-11-17-bucket-e-windowexpand-dock-flake` and `infra/2026-11-18-bucket-e-retry-reuses-profile` after a run shows an in-step retry passing and no recurrence over the following runs. `imgui-attempt-N.ini` is now uploaded with the child log for diagnosis.
- Two Low review nits were left open: the `DragSplitter` comment says the settle wait can pass "one frame after the release" when it can pass one frame after the first wait times out (up to `kSettleFrames`); the workflow header and upload-step comments, and the dock-flake entry's "failed attempt's imgui.ini", still describe the artifact as the child log only, while every attempt's `imgui-attempt-N.ini` is uploaded.

## Resolution

The lost envelope did not come back: none of the 56 bucket-E jobs from 2026-12-17 to 2026-12-22 printed the `no ui_test.run envelope` warning, and each one ended with parent rc 0 on its first attempt. The root cause stays unknown, and no in-step retry ran in that window. The warning stays in the job, so a recurrence is visible and can be filed with its log. The two wording nits (the `DragSplitter` comment, the artifact comments) were left. The greedy envelope parse in other steps is now `tooling/2026-12-22-greedy-envelope-parse.md`.

Last-reviewed: 2026-12-22

# Coverage lane: the config_save "flushes on Stop" test failed once on identical code

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-05
- **Observed on**: 2026-11-20, PR #2440, head `ccc653a`, check `Coverage (windows-2022 + OpenCppCoverage)`, workflow run 44751074667, job 136338805874. A re-run of the failed job on the same head passed (job 136345458491). The same test passed on the earlier heads of that PR.
- **Status**: applied (2026-12-22; was: open)

## What happened

1 of 4,351 doctests failed under OpenCppCoverage; the other 4,350 and the 55 Lua tests passed:

- `tests/Core/ConfigSaveConcurrency.test.cpp:99`, `config_save worker persists both config kinds and flushes on Stop`.
- `ConfigSaveConcurrency.test.cpp:118`: `CHECK( ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries == 256 )` read back `512`, the default. The check before it, `ConfigManager::Load().TrackerType == "Plane"` (line 117), passed. So the tracker write landed and the annotate write did not.

The failed job produced no `coverage.xml`, so the Coverage check went red and the "All checks green" roll-up with it. The PR changed nothing in the config-save worker.

## Likely cause (not observed)

`Source/Core/src/ConfigSaveWorker.cpp` `Stop()` waits at most `kStopDrainBudget` (250 ms, polled every 5 ms) for queued writes, then drops whatever is still pending and logs `config_save: drain budget exhausted; dropping pending config write(s)` (`LOG_WARN`). The worker writes the slots one after another. A binary instrumented by OpenCppCoverage runs much slower (the whole suite took about five minutes), so the annotate write may have been still queued when the 250 ms elapsed. That matches "tracker written, annotate default".

Unverified: the job log was read only for the assertion text; the warning line was not searched for in the failed run's output, so the budget-exhaustion hypothesis rests on the code and the symptom only.

## Why this is backlog, not a GitHub Issue

The test passed on re-run and no user-visible defect was observed, so per ADR-0014 this is a non-deterministic test verdict. One adjacent question is a product one and is flagged for a human: on a heavily loaded machine, a config write queued shortly before quit can be dropped after 250 ms (with only a `LOG_WARN`). Whether that deserves an Issue depends on how realistic it is for users; ambiguous, so it stays here.

## Concrete next action

- On the next occurrence, search the failed job's log for `drain budget exhausted` before re-running, and record the result here (confirms or rules out the hypothesis).
- If confirmed, make the test independent of wall-clock time: wait until the worker is idle (or poll for the saved value with a bounded timeout) before asserting, instead of relying on `Stop()` to finish inside 250 ms. Do not raise the product budget just to quiet a test.
- If the cause is something else, add it here with the failing assertion.

## Resolution

Fixed by #2531, whose tests wait for the write, and by #2655, after which `Stop()` never drops a queued write.

Last-reviewed: 2026-12-22

# Field-icon bucket-E test (priority_icon_bad_bytes) deferred; LaunchIconResolve has no UI-side test

- **Category**: test
- **Priority**: P2
- **Date**: 2026-11-28
- **Observed on**: the FI (file, icon and attachment caches) workstream of `docs/plans/cache-hardening.md`, FI-5 slice.
- **Status**: applied (tests/ui/priority_icon_bad_bytes.test.cpp; memo expiry split into the negative-memo-has-no-clock-seam entry)

## What happened

The plan's Verification section lists a bucket-E test `tests/ui/priority_icon_bad_bytes.test.cpp` (one launch, a bad cached icon file removed, the fallback drawn, the negative memo expiring after a faked 5 minutes). It was not written: the Linux build environment has no GLFW/X11 and no UI test engine, so it could not be run or even linked. The disk-cache half (`SmatchetFieldIconDiskCache`) and the pure rules are covered by doctest cases that do run.

`SmatchetFieldIconRender::SetIconFetchFnForTest` was added for that test and has no caller yet. The UI-side logic in `LaunchIconResolve` (mark before launch, release exactly once, a throwing launch, one completion post, memo expiry) therefore has no automated test.

## Concrete next action

Write the bucket-E test (or a rig doctest that drives `LaunchIconResolve` through the hook with a fake fetch and a fake clock), run it where the full rig builds, and give `SetIconFetchFnForTest` its first caller.

# Shutdown tail flush: "no grid re-read" and the roster bucket-E test are not asserted

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Observed on**: the cache-hardening RP-3 / EM-4 follow-up PR (shutdown flush, user-roster latest-wins queue).
- **Status**: applied

## What happened

`docs/plans/cache-hardening.md` § Verification asks for two checks the follow-up PR does not carry:

1. `AppControllerShutdown.posix` should assert that the tail flush runs a stranded `UpdateTicket` save **without** a grid re-read. The `shuttingDown_` early return in `AppController::SaveTicketThenRefresh_` is exercised by the existing case `~AppController's tail flush saves an UpdateTicket posted after the shutdown flag` (the row reaches the file and nothing crashes), but nothing counts re-reads, so a regression that re-read at quit would not fail a test.
2. EM-4's bucket-E case `UsersRoster_SavesInOrder` in `tests/ui/offline_first.test.cpp` is replaced by the bucket-A cases `~AppController leaves the newest user roster in the cache file and never an older one` and `AppController::FlushUsersRosterSaves waits for a queued roster save`, which pin the same order and flush contract without the ImGui rig.

## Concrete next action

- Give `RefreshLocalDataCheckedImpl_` (or the posix test seam) an observable re-read counter, then assert `0` re-reads across the tail flush in the posix case above.
- Add `UsersRoster_SavesInOrder` to `tests/ui/offline_first.test.cpp` only if a roster-in-the-grid behaviour is found that the bucket-A cases cannot reach; otherwise close this half as covered.

Resolution: applied 2026-11-28 (cache-hardening wave, follow-up PR to #2548). (1) `AppController::SetLocalDataRefreshCounterForTest` counts each grid re-read the cache refresh makes; `AppControllerShutdown.posix` now asserts `0` re-reads after the tail flush runs a stranded `UpdateTicket` save. Mutation-checked: with the `shuttingDown_` early return in `SaveTicketThenRefresh_` disabled the case fails (`1 == 0`). (2) Bucket-E case `OfflineFirst/UsersRoster_SavesInOrder` added to `tests/ui/offline_first.test.cpp` (twenty stale rosters then the fixture roster; the restored roster is the newest and no stale account appears). It does not build or run in the Linux container; CI's bucket-E lane is its proof.

# The plan CI-proof gate reads the `_*.md` meta-files in `docs/plans/active/` as plans

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-25
- **Observed on**: independent review of the agent-layer bump 75e1728 -> 4334c2b (the-unwilling-agentic-bunch#23, the plan CI-proof gate). Latent: nothing has fired yet.
- **Status**: applied — host side applied: `plan-ci-proof-check.sh` excludes `docs/plans/{active,shipped}/_*` from its pathspecs and filters through `_mg_planproof_is_plan`. Layer side in the-unwilling-agentic-bunch#27 (`_mg_planproof_is_plan` skips `_*`); reached the host with the agent-layer bump in #2538.

## What happened

`_mg_planproof_is_plan` in `agent-layer/agents/scripts/core/merge-gates.d/30-plan-proof.sh` accepts any `docs/plans/active/*.md` or `docs/plans/shipped/*.md` one level deep. That glob also matches the three meta-files in `docs/plans/active/`, which are not plans:

- `_plan-template.md` has a real `## Verification` heading (line 99).
- `_plan-locks.generated.md` is bot-rendered.
- `_plan-locks-archive.md` is the archive of released locks.

Placeholder names such as `<check>` are already filtered out. But a docs-only edit to the template that adds a real check name as an example (`CI: "Sanitizer (UBSan via Clang)" green on this PR`) would be read as a proof. A docs-only PR skips that lane, so the gate would block the merge with `BLOCK: plan CI-proof skipped …`.

The host's pre-push predictor, `scripts/dev/plan-ci-proof-check.sh`, has the same scope. Its pathspecs (lines 141-143) are `docs/plans/active/*.md` and `docs/plans/shipped/*.md`, which also match `_*.md`, so it would predict the same false skip.

## Concrete next action

Make both copies skip a basename that starts with `_`:

- In the layer, add `docs/plans/active/_*|docs/plans/shipped/_*) return 1 ;;` ahead of the accepting arm in `_mg_planproof_is_plan`. Add a fixture to `agent-layer/tests/bats/merge_gates.bats` where an added `CI:` line in `_plan-template.md` is ignored.
- In the host, add the exclude pathspecs `':(exclude)docs/plans/active/_*'` and `':(exclude)docs/plans/shipped/_*'` to the three `git diff` / `git ls-files` calls in `plan-ci-proof-check.sh`.

The fix in [`2026-11-25-plan-proof-parser-hand-copied-host-vs-layer.md`](applied.md) would let the host take the layer's `_mg_planproof_is_plan` and fix both at once.

# The plan CI-proof gate turns a failed commit-status read into a final "never ran" block

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-25
- **Observed on**: independent review of the agent-layer bump 75e1728 -> 4334c2b (the-unwilling-agentic-bunch#23, the plan CI-proof gate). Latent: nothing has fired yet.
- **Status**: applied — fixed in the-unwilling-agentic-bunch#27 (a failed commit-statuses read prints UNDECIDED and holds the poll); reached the host with the agent-layer bump in #2538.

## What happened

`_mg_plan_proof_verdict` in `agent-layer/agents/scripts/core/merge-gates.sh` looks up each proof check on the PR head in two steps:

1. It reads the check runs for that name. A failed read prints `UNDECIDED` and sets `undecided=1`, so the poll holds and retries.
2. When no check run of that name exists (`absent`), it falls back to the head's commit statuses (around line 607):

   ```bash
   contexts="$(gh api "repos/${owner}/${repo}/commits/${sha}/statuses?per_page=100" --paginate \
       --jq '.[].context' 2>/dev/null || true)"
   ```

   The `|| true` swallows a failure. A transient REST error leaves `contexts` empty and `concl` stays `absent`, which the gate treats as a skip.

So a REST blip in step 2 is reported as `BLOCK: plan CI-proof skipped …`, with the proof check listed as never having run. That is rc 1, which ends the poll at once. Step 1 handles the same kind of failure as a retry.

`merge-watcher.py` re-polls every cycle, so it recovers on the next poll. An orchestrator `poll_merge_gates` call halts immediately and names the wrong cause, which sends the session hunting for a skipped lane that does not exist.

## Concrete next action

Make step 2 match step 1: drop the `|| true`, and when the `statuses` read fails, print `UNDECIDED\t the commit statuses for "<check>" (<path>) could not be read`, set `undecided=1` and `continue`. Add a fixture to `agent-layer/tests/bats/merge_gates.bats` with a stubbed `gh` whose `check-runs` call returns an empty list and whose `statuses` call fails. Assert rc 2 (undecided), not rc 1.

# The plan CI-proof parser is hand-copied between the host's pre-push check and the layer's merge gate

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-25
- **Observed on**: independent review of the agent-layer bump 75e1728 -> 4334c2b (the-unwilling-agentic-bunch#23, the plan CI-proof gate).
- **Status**: applied — `scripts/dev/plan-ci-proof-check.sh` now sources the layer's `merge-gates.d/30-plan-proof.sh` and delegates to `_mg_planproof_checks` / `_mg_planproof_is_plan`, failing closed (exit 2) when the module or a function is missing; its own copy of the parser is gone. Its bats suite now runs the layer's parser, so it is the cross-copy test.

## What happened

Two scripts decide which `CI: "<check>" green on this PR` lines in a plan's `## Verification` section count as proofs:

- the host's pre-push predictor, `scripts/dev/plan-ci-proof-check.sh` (parser around lines 85-110);
- the layer's merge-time gate, `agent-layer/agents/scripts/core/merge-gates.d/30-plan-proof.sh` (`_mg_planproof_checks`, around line 98).

The parser is the same code in both: the fence-tracking awk, the `## Verification` section awk with its added-line filter, and the `grep -oE` / `sed -E` / `grep -vE '^<[^>]*>$'` pipeline. The host copy carries a comment saying it is kept in step with the layer's, but nothing checks that. No test in the host or the layer runs both copies on the same fixtures. A search of `tests/`, `scripts/` and `.github/` for `30-plan-proof` and `_mg_planproof` finds no shared test.

If they drift, pre-ship predicts one verdict and the merge gate applies another. The point of the pre-push check is to catch at push time the skip the gate would block on at merge.

## Concrete next action

Have the host source the layer module instead of keeping its own copy. `plan-ci-proof-check.sh` sources `"$AGENT_LAYER_ROOT/agents/scripts/core/merge-gates.d/30-plan-proof.sh"`, which only defines functions and is safe to source, then calls `_mg_planproof_checks <file> <added>` and `_mg_planproof_is_plan`. Delete the host's copy of the awk/grep pipeline.

Resolve `AGENT_LAYER_ROOT` the way the other host wrappers do, through `scripts/dev/project-config.sh`, and fail closed when the mount is missing. Keep the existing host bats cases for `plan-ci-proof-check.sh`. They become the cross-copy test, because they now run the layer's parser.

Doing this also lets the `_*.md` fix in [`2026-11-25-plan-proof-gate-reads-plans-dir-meta-files-as-plans.md`](applied.md) land in one place.

# Whisper model download checks consent against the disk copy of the config

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-29
- **Status**: applied — superseded by GitHub Issue #2577 (a user-observable Pillar 2 violation lives in the Issue per ADR-0014; the concrete next action below is carried in the Issue body)

## What happened

`ModelDownloader::Start` (`Source/Plugins/Whisper/ModelDownloader.cpp`) decides whether the user consented by reading `ConfigManager::Load()`, which is the file on disk, not the live config. The banner's `DispatchDownload` and the Preferences page's Download button therefore each call `ConfigManager::Save(cfg)` synchronously from a button click, so the fresh consent timestamp is on disk before `Start` runs. That is synchronous file I/O on the UI thread (a Pillar 2 site), and the `ModelDownloader::Start` read is a second synchronous disk read.

The `whisper-prefs-plugin-surface` plan moved both buttons into the plugin unchanged, and a review found that deleting the banner's Save breaks the download (consent is refused). The Save stays until `Start` takes the live config.

## Concrete next action

Give `ModelDownloader::Start` a `const TrackerConfig&` parameter and run `CanDownloadModel` against it instead of `ConfigManager::Load()`. Then delete both `ConfigManager::Save(cfg)` calls (the callers already report the config change, and the host persists it through `MarkPrefsDirty`), and update the comment in `ModelDownloader.h` that says the buttons save first. Cover it with a bucket-E test that clicks "Download + enable" against a fake downloader that only asserts `Start` was accepted.

# `SettleCatalogRestore` assumes one `Drain()` empties the dispatcher queue

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Observed on**: the dispatcher drain deflake PR (`claude/dispatcher-drain-flake`).
- **Status**: applied — `SettleCatalogRestore` now calls `smatchet_tests::DrainAll`; the file's other two `Drain()` calls (`PumpUntil`, `PumpFor`) sit inside polling loops and need no change

## What happened

`MainThreadDispatcher::Drain()` defers the queue tail once its wall-clock budget is spent. The deflake PR replaced single-`Drain()` assumptions in the dispatcher tests with `smatchet_tests::DrainAll` (`tests/support/DrainDispatcher.h`), but left one site: `SettleCatalogRestore` in `tests/Core/AppControllerFieldCatalog.posix.test.cpp` still drains once after `FlushFieldCatalogSnapshotIo()`, and its 13 callers assert on the restored catalog. The plan-lock `batch28-grid-drafts` held that file, so the pre-push hook refused the change.

The failure needs other tasks queued ahead of the catalog install and a pass that runs over budget, on a slow Linux or coverage runner. It has not been observed.

## Concrete next action

Once `batch28-grid-drafts` releases the file, include `../support/DrainDispatcher.h` there and call `smatchet_tests::DrainAll(app.mainThreadDispatcher)` in `SettleCatalogRestore`.

# `IAppFields.h` / `IAppSync.h` Pillar-1 comments claim concrete-`AppController&` callers keep "static binding", which is wrong

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-29
- **Observed on**: CodeRabbit review of PR #2567 (closing `docs/plans/deferred/ui-panels-iapp-facets-reopen.md`); verified against `Source/Core/include/AppController.h`.
- **Status**: open

## What happened

The Pillar-1 notes in `Source/Core/include/Interfaces/IAppFields.h` and `IAppSync.h` say per-frame callers bound to the concrete `AppController&` "keep static binding". `AppController` is non-final and `GetAvailableFields`, `GetFieldCatalogError`, `GetLastTicketSyncWarning` and `GetLastTrackerConnectivityState` are declared `override`, so a call through the concrete type is still virtual unless the compiler devirtualizes it. The claim is wrong, and a reader may draw a wrong conclusion about call cost.

## Concrete next action

- Correct both comments in the next C++-touching PR: state the accepted cost (one virtual call per getter per frame; header-inlined `GetAvailableFields` cannot inline unless devirtualized) and that concrete-type callers avoid depending on a facet header, not that dispatch is static. Do not edit the headers in a docs-only PR.

# Field-icon render keeps its own InFlightClaim next to develop's LaunchClaim

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-28
- **Status**: applied (2026-12-04; was: open)

## What happened

`Source/Core/src/Ui/SmatchetFieldIconRender.cpp` owns a file-local `InFlightClaim` (one atomic release on destruction or explicitly; covers a throwing launch, a dropped-unrun task and normal completion). develop later added `smatchet::LaunchClaim` (`Source/Core/include/LaunchClaim.h`) and `IAppThreading::LaunchBackgroundTask` now tells callers to own an in-flight latch through it. Both do the same job, so there are two primitives for one contract. The local one is correct (all four paths traced in review); it just predates the shared one.

## Concrete next action

Move `LaunchIconResolve` and the synchronous revalidate path to `LaunchClaim` (`TakeForRun` in the task body, `ReleaseIfUntaken` from the launch catch), keep the existing in-flight tests green, and delete `InFlightClaim`.

## Resolution

Applied 2026-12-04 (branch `fi-icon-launchclaim-clock`). `InFlightClaim` is deleted. `LaunchIconResolve` owns the in-flight mark through a `smatchet::LaunchClaim`: the task body calls `TakeForRun`, the launch catch calls `ReleaseIfUntaken`, and a task dropped unrun releases it when its last copy goes (a Trace line `FieldIcon: resolve '...' never ran; in-flight mark released`). Once taken, `ResolveIconOnWorker` holds a second claim that its failure, offline-skip and throw paths release on destruction and that the upload completion takes (and releases under a scope guard) or, dropped unrun, releases. The synchronous revalidate path uses a stack `LaunchClaim`. New test seam `SetIconTaskLauncherForTest`; headless doctests in `tests/Core/SmatchetFieldIconResolve.posix.test.cpp` (SmatchetCommandsTests) cover a dropped-unrun task and a throwing launch. Mutation-checked: removing the release from the unrun claim fails both cases.

# The priority-icon negative memo and failure backoff cannot be tested across their five-minute window

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Status**: applied (2026-12-04; was: open)

## What happened

`tests/ui/priority_icon_bad_bytes.test.cpp` covers the bad-bytes path of the grid priority icon (corrupt cache file removed, the cell falls back, one fetch per URL). The plan's row also asked for the negative memo expiring after a faked five minutes. `SmatchetFieldIconRender.cpp` reads `std::chrono::steady_clock` directly (`kIconFetchNegativeBackoff`, the memo's `NegativeAtMs`, the DR28 failure map), so a test cannot advance time and a real five-minute wait is not acceptable. The decision function `ShouldAttemptIconResolve` is covered with explicit timestamps; the wiring that feeds it the real clock is not.

## Concrete next action

Route the three clock reads through one `NowMs()` function with a test override (same shape as `SetIconFetchFnForTest`), then extend the bucket-E test: after the first failure, advance the fake clock past the window and assert exactly one more fetch.

## Resolution

Applied 2026-12-04 (branch `fi-icon-launchclaim-clock`). The failure map, `IconInBackoff` and the priority memo's `NegativeAtMs` now read one `NowMs()`, overridable through `SetIconClockForTest` (an atomic function pointer; production pays one atomic load). `tests/ui/priority_icon_bad_bytes.test.cpp` advances a fake clock past the window and asserts exactly one more fetch (bucket-E; not built in the Linux container, CI's lane is its proof). A headless twin, `Field icon: a failed fetch is retried exactly once after the five-minute backoff` in `tests/Core/SmatchetFieldIconResolve.posix.test.cpp`, drives the same path without ImGui. Mutation-checked: dropping the clock override, or making the backoff never expire, fails it.

# Orphaned config temp files are never swept

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-28
- **Status**: applied (2026-12-04; was: open) — `Source/Core/src/Config/ConfigTempSweep.cpp` sweeps the config folder once when the config-save worker starts (`ConfigSaveWorker.cpp`): only regular-file temp siblings of the five AtomicWriteTextFile config names, older than 10 minutes, no symlinks, no recursion; `cache.configtemp:` trace line; `tests/Core/ConfigTempSweep.test.cpp` (grace mutants killed)

## What happened

`ConfigManager::AtomicWriteTextFile` (via `fileio::WriteFileAtomically`) now writes through unique `<path>.part-<pid>-<n>` temp siblings instead of a reused `<path>.tmp`. A crash between the temp write and the rename leaves an owner-only copy of the config content (which can hold secrets) beside the config file, and nothing removes it. The attachment and icon caches sweep their own orphans; the config folder does not.

## Concrete next action

Add a startup sweep of the config folder using `fileio::IsTempSiblingOf` for each config file name, with a grace age so a concurrent writer's live temp is never removed.

# No `test-ui-*.sh` driver checks that the ui_test.run counts are integers

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-29
- **Observed on**: independent review of `scripts/dev/test-ui-whisper-setup-banner.sh` (PR #2573), which was derived from `test-ui-ai-prefs-autosave-flow.sh`.
- **Status**: applied (2026-12-05; was: open) — `ui_test_require_int` / `ui_test_require_counts` in `scripts/dev/lib/ui-test-driver.sh`, called by every `ui_test.run` driver before any numeric compare; bats ratchet in `tests/bats/ui_driver_filters.bats` (PR #2616)

## What happened

The drivers parse `passed` and `failed` from the `ui_test.run` envelope and compare them with `[ ... -eq 0 ]`. A `null` or string count makes that test error out inside an `if`, which falls through to exit 0, so a broken envelope passes. The new banner driver now rejects non-integer counts; its template and the sibling drivers (about two dozen share the shape) do not. They also capture the exe output with a plain `$(...)`, which can hang if a `--spawn` child holds the pipe open, where `ui_test_capture` avoids that.

## Concrete next action

Move the integer guard (and the `ui_test_capture` capture) into `scripts/dev/lib/ui-test-driver.sh` as one helper, then switch the drivers to it. Cover it with a bats case that feeds a stub envelope with `null`, `"x"` and `-1` counts.

## Resolution

PR #2616. `scripts/dev/lib/ui-test-driver.sh` gained `ui_test_require_int` (canonical non-negative integer, at most 9 digits) and `ui_test_require_counts` (prints `Passed: 0  Failed: 1` and returns 1 on a bad count). Every driver that parses the `ui_test.run` envelope, including the older `scripts/dev/test-callstack-tooltip-hover.sh` twin, calls it before any numeric compare, so a null / string / negative / missing count is a FAILED run. `tests/bats/ui_driver_filters.bats` holds every exe-launching `scripts/dev/test-*.sh` to the guard. The `ui_test_capture` half of this entry was deliberately left out and moved to `2026-12-05-ui-test-drivers-capture-exe-output-with-plain-command-substitution.md`.

# The standalone bootstrap's log level before Initialize has no test

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-30
- **Status**: applied (2026-12-04)

## What happened

Cache-hardening follow-ups W5 (`docs/plans/cache-hardening-followups.md`) makes `StandaloneAppBootstrap::InitAppAndPlugins` (`Source/Standalone/StandaloneAppBootstrap.cpp`) call `Logger::Instance().SetMinLevel(Logger::ParseLogLevelString(cfg.LogMinLevel, LogLevel::Info))` before `ctx.app->Initialize`. `Source/Core/src/Persistence/AGENTS.md` § Diagnosing with a Trace log depends on it: with `log_min_level: trace`, the `cache.open: path plan:` and startup-open lines are in the log. `tests/Core/CacheTraceLogging.posix.test.cpp` sets the level itself and drives the AppController test seams, so if the call is removed, moved after `Initialize`, or the config field is renamed, every test still passes.

## Concrete next action

Move the two calls into a small Core helper that takes the configured level string and the Initialize arguments (as an `AppController` member, so it adds no new `AppController.h` includer under the `app-controller-fan-in` gate), call it from the bootstrap, and add a doctest that runs it with `"trace"` on a headless `AppController` and checks a `cache.open: path plan:` line at Trace. This needs a test-safe `Initialize` (no network, no plugins), which no test has today; that is the cost that kept it out of W5.

## Resolution

Applied 2026-12-04. The two calls moved into `AppController::InitializeAtConfiguredLogLevel(cfg, dbPath, backendType)` (`Source/Core/src/AppController_Init.cpp`), which applies `cfg.LogMinLevel` to the Logger and then calls `Initialize`. It is an `AppController` member, so it adds no `AppController.h` includer. `StandaloneAppBootstrap::InitAppAndPlugins`, which both standalone entry paths (the GUI `main` and the CLI `standalone::Initialize`) go through, now calls it. The Unreal host (`SmatchetImGuiHost`) and Android keep calling `Initialize` directly, so their behaviour is unchanged. `Initialize` turned out to run headless in `SmatchetCommandsTests` with a fake backend factory, `OfflineQueueTestEnvGuard` and a temp-dir cache, so no narrower seam was needed. Two doctests in `tests/Core/CacheTraceLogging.posix.test.cpp` write `log_min_level` into the test config and load it through `ConfigManager::Load`. With `trace` and a starting level of Info, a `cache.open: path plan: configured='` line is captured at Trace. With `info` and a stale Trace level, no path plan line is written. Mutation checks: setting the level after `Initialize`, dropping the call, ignoring `cfg.LogMinLevel`, and renaming the `log_min_level` config key each fail the tests. Remaining gap: a bootstrap edited back to a bare `Initialize` call is not caught, because the standalone TU is not linked into a test binary.

# The Whisper Preferences page stats the model files on every frame

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-29
- **Observed on**: independent branch review of PR #2573 (`whisper-prefs-plugin-surface`); the code moved unchanged from `SmatchetPreferencesUi_Whisper.cpp`.
- **Status**: applied

## What happened

`DrawWhisperModelPicker` in `Source/Plugins/Whisper/WhisperPreferencesPage.cpp` calls `IsModelPresent` once per catalog entry plus once more, every frame the AI & Voice page is open. Each call is a filesystem stat on the UI thread, a Pillar 2 site. The page has no cache for the answer.

## Concrete next action

Cache the presence check per model directory and refresh it when a download completes or the page opens, so the draw reads a bool. Cover it with a bucket-E test that a download completing flips the shown state.

Applied 2026-12-05 (branch `claude/whisper-model-presence-cache`). `DrawWhisperModelPicker` reads `ModelPresenceCache`, a snapshot refreshed by one background task at a time (2 s TTL; immediate on a directory change, a selected-model change or a downloader state transition; unsettled again after the page was closed longer than the TTL). The Download button stays disabled until the snapshot is settled and covers the selected model, because `ModelDownloader::Start` does not refuse an existing model. Bucket-A doctests in `tests/Plugins/Whisper/ModelPresenceCache.test.cpp` pin the logic, the launch and post release paths, and a source guard that the draw function no longer calls `IsModelPresent`.

# The subagent-eval real-mode parser turns every `file:line` citation into an info finding, so three objective dimensions carry no signal

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-04
- **Observed on**: the code-review eval of the pre-#18 prompt against the thinned one (the-unwilling-agentic-bunch#18 → Smatchet#2385), run with `scripts/dev/agent-eval-run.sh --harness=claude-print`.
- **Status**: applied (2026-12-05; was: open) — `scripts/dev/agent-eval-run.sh` real mode parses one finding per bullet under the code-review severity headings (severity from the heading, first `file:line` as location), skips the evidence sections, falls back to the citation scan only without a severity heading, and records `runMeta.parserByTrial`; paired bats cases in `tests/bats/agent_eval_run.bats` (PR #2392). The code-review case packets request that format, guarded by a bats case (PR #2408)

## What happened

`parse_findings` in `scripts/dev/agent-eval-run.sh` (the real-mode branch of the embedded assembler) appends one finding for every output line that matches the `file:line` citation regex. Each one gets `severity: "info"` and the line text as its summary. A review that cites ten lines of evidence for one bug therefore yields ten info findings, and a `## Verified clean` section that cites the code it cleared yields more. The result:

- `severity_enum` passes for any output with at least one citation, because `info` is always a valid severity (it scores 0 only when nothing is cited);
- `cited_file_line` measures only whether the review cites anything;
- `finding_count` counts citation lines, not findings.

In that eval the three dimensions scored the same for the prompt that missed the High finding in 5/5 trials and the one that caught it in 5/5. The judge-scored `correctness` dimension and a blind grading pass carried the whole result.

## Concrete next action

Parse findings from the agent's own output contract instead of from citations: take the bullets under each severity heading of the punch list (the `## Critical`, `## High`, `## Medium` and `## Low / Nits` headings that `agent-layer/agents/core/code-review.md` output format defines), with the severity from the heading and the first `file:line` in the bullet as its location. Skip `## Verified clean`. Fall back to the current citation scan only when no severity heading is found, and record which parser ran in `runMeta`. Add a case to `tests/bats/agent_eval_run.bats`: a two-finding review with extra evidence citations must parse to exactly two findings with their headings' severities.

Applied 2026-12-05. #2392 parses real-mode findings from the code-review severity headings (one finding per bullet, severity from the heading, first `file:line` as location), skips the contract evidence sections in both parsers, keeps the citation scan only as the no-severity-heading fallback, and records `runMeta.parserByTrial`; paired true-positive and zero-finding bats cases in `tests/bats/agent_eval_run.bats`, including a scorer integration test on `cr-recentlru-false-positive`. #2408 made the four code-review case packets request that format, with a bats guard on the six headings, and the-unwilling-agentic-bunch#22 documents the packet requirement in `subagent-eval.md` § Adding a case. Still open, outside this entry: the live smoke capture `docs/agent-eval/calibration/code-review/cr-dpapi-secret-loss.smoke.json` predates the new packets and needs a live re-record off-CI.

# `archive-backlog-entry.sh` fails on Windows: every `.md` path goes on one command line

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-27
- **Observed on**: archiving `test/2026-11-26-config-save-concurrency-stop-flush-flake.md` on branch `claude/batch28-followups`, Git Bash on Windows 11.
- **Status**: applied

## What happened

`bash agent-layer/agents/scripts/core/archive-backlog-entry.sh --dry-run <entry>` stopped with `/c/Python314/python: Argument list too long` (line 98). The inbound-reference step passes every tracked and untracked `.md` file in the repo to the embedded Python program as arguments (`archive_py inbound-scan "$ENTRY" "$APPLIED" "${md_files[@]}"`). The repo has enough markdown files that the joined list is over the Windows command-line limit (32 767 characters). The entry was archived by hand instead, following the script's own steps (no inbound references, no relative links in the body).

## Proposed fix

Pass the file list on stdin, or as a NUL-separated list file, and have the Python program read it from there. Both `inbound-scan` and `inbound-fix` calls need it, including the residual re-scan before `git rm`. Add a bats case that runs the inbound scan with a file list longer than 32 767 characters.

**Enumerator + replay**: `git ls-files '*.md' | wc -c` on `develop` (33 710 on 2026-11-27, over the 32 767 limit), then the `--dry-run` command above in Git Bash.

Applied 2026-12-07. the-unwilling-agentic-bunch#32 (layer 9364ee5, pinned in Smatchet by the agent-layer bump to 9364ee5) passes the `.md` list to the embedded Python program as a NUL-separated list file instead of argv, for both the inbound scan and fix and the residual re-scan; `agent-layer/tests/bats/archive_backlog_entry.bats` covers a list over 32 767 characters. This entry was archived with the fixed script in Git Bash on Windows.

- 2026-12-14 · shortcut-audit · [debt] · P3 — Shortcut parity with Chrome and other apps: tab, refresh, new, save and redo keys, Ctrl+Shift+V, fixed-key blind spots

Details:
`docs/audits/INPUT_UX_AUDIT.md` § 7.14 (findings #143 to #159, none High; #143 to #146, the tab keys, are Done; #147 to #151, #157 and #159 with the `global-action-keys` plan; #154 to #156 with `docs/plans/shipped/input-ux-grid-edit-keys.md`) compares Smatchet's keys with Chrome,
VS Code, Linear and Jira, Excel and Sheets, Gmail and Slack. No plan owns the rest yet. Grouped by the file each PR would touch:

- **Guide and help:** #158 F1 and Help, Keyboard Shortcuts, and #152 the guide table.
- **Fixed keys:** #153 one fixed-chord table for the conflict check and the System shortcuts list.

#147 to #151, #157 and #159 shipped with the `global-action-keys` plan.

Concrete next action:
Pick the next PR from the groups above. Delete each bullet as its PR lands, and update the Open rows in
`docs/audits/INPUT_UX_AUDIT.md` § 9. The tab keys (#143 to #146) shipped from `docs/plans/active/tab-keys-wave.md`.

Status: applied (flipped at archival)
Last-reviewed: 2026-12-17

- 2026-11-28 · cache-hardening · [debt] · P2 — An `ambiguous` pending comment is checked against the tracker BEFORE it is claimed, so a failed check by one Smatchet can undo another's live claim

Details:
`PendingActionQueueService::ReplayOne` takes a row read as `sending` over first (SQ-5, `TakeOverPendingActionClaim`),
but a row read as `ambiguous` still runs the tracker check (`ResolveAmbiguousComment`) before the `ambiguous` to `sending`
compare-and-set. If that check fails (a transport error), its failure write (`RecordFailure` then `UpdatePendingAction`)
matches on the row id only. With two Smatchet processes on one cache file:

1. both load the row as `ambiguous`;
2. A's check passes, A claims the row and starts sending;
3. B's check fails and B writes `ambiguous` over A's live claim;
4. about 30 s later (B's backoff) B checks again, A's slow send has not landed, B's compare-and-set wins and B sends it
   again.

It needs a transport failure on one side plus a send slower than the 30 s backoff (the tracker timeout goes up to 600 s),
and it predates SQ-5. Fix: claim `ambiguous` rows first as well (`ambiguous` to `sending`), do the tracker check holding
the claim, delete the row if the comment is found, and release it back to `ambiguous` when the check fails. That changes
the order of the offline-first replay for every ambiguous comment, so it needs its own slice and tests (a two-service
race over one `FakeSyncCache`, as in the SQ-5 take-over test). Until then the Sync leaf invariant says "never twice" only
for rows read as `sending`.

Found by the SQ-5 code review (cache-hardening plan, `docs/plans/cache-hardening.md`).

Status: applied (2026-12-22; was: open)
