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

- 2026-12-17 · shortcut-parity · [debt] · P3 — the fixed-key texts and the Help menu item have no French entry

Details:
`docs/plans/shipped/shortcut-fixed-keys-help.md` added user-facing text that goes through `SmatchetLocalization::T`
with an English fallback, but its French entries were not added: `Source/Core/src/SmatchetLocalization.cpp` was under
another branch's plan-lock (`att-w3-s7a-draft-chips`) while the PR merged. Under fr-FR these texts show in English:

- `menu.keyboard_shortcuts` ("Keyboard Shortcuts...", Help menu; French "Raccourcis clavier...").
- `keybindings.editor.fixedClash` ("is also used by", the editor and quick-bind warning).
- `keybindings.fixed.<id>`: one per row of `Config/FixedShortcuts.h` (the action names in System shortcuts and the warning).
- `keybindings.scope.<key>`: the 14 place headings, keys in `FixedShortcutScopeText` (`Ui/SmatchetHotkeyCapture.cpp`).

The old `keybindings.system.zenToggle`, `zenExit` and `paletteNav` entries lost their only callers; their French moves to
the new `keybindings.fixed.*` keys and the three rows are deleted.

Concrete next action:
Once the lock is free, add the rows above to the table with French text and delete the three unused ones. A test that
every `keybindings.fixed.<id>` and `keybindings.scope.*` key resolves under fr-FR would stop this recurring when a fixed
key is added.

Resolution: all the rows are in, the three unused `keybindings.system.*` rows are gone, and `tests/Core/LocalizationCoverage.test.cpp` fails when a fixed key, a place heading or any `T` / `Label` / `WindowTitle` / `Format` key has no French text. The scan found 72 more such texts; they have rows now.
Status: applied
Last-reviewed: 2026-12-23

- 2026-11-26 · offline-conflict-esc-hint-fr-row · [debt] · P3 — The conflict resolver's Esc hint has no localization row; its old row is unused

Details:
The fix for #2510 reworded the conflict resolver's "not saved" hint (shown after an Esc around a typed resolution in
`Source/Core/src/Ui/SmatchetOfflineQueueUi.cpp`, `ConflictEscUnsavedHintText`) so it makes the same promise as the
Cancel message: a cancelled resolution is kept, also if Smatchet closes. The old wording said it was kept only until
Smatchet closes, which stopped being true when cancelled resolutions moved into the persistent draft store.
`Source/Core/src/SmatchetLocalization.cpp` was locked by another session, so the call site moved to a new key,
`offline.conflict.esc_unsaved_kept`, that has no table row. `T()` returns the English call-site fallback in every
language, so fr-FR shows the English text (and logs the one-time missing-translation warning). The old row
`offline.conflict.esc_unsaved` in `SmatchetLocalization.cpp` is now unused, and its French column carries the same
wrong promise. The same workaround was used for `offline.conflict.draft_saved` (see
`2026-11-22-drafts-undo-deferred.md`, the fr-FR rows bullet).

Concrete next action:
When the lock on `SmatchetLocalization.cpp` lifts, add an English + French row for `offline.conflict.esc_unsaved_kept`
(English column identical to the call-site fallback) and delete the unused `offline.conflict.esc_unsaved` row; run
`bash agent-layer/agents/scripts/project/test-localization-drift.sh --diff origin/develop`.

Resolution: rows added for `offline.conflict.esc_unsaved_kept` and `offline.conflict.draft_saved`; the unused `esc_unsaved` and `draft_kept` rows are gone.

- 2026-11-16 · input-ux-w2-gesture-keys · [debt] · P3 — column resize on the read-only tables has no keyboard equivalent

Details:
The audit, performance, offline-queue, annotate, bulk-import and Markdown-preview tables set
`ImGuiTableFlags_Resizable`, so their column dividers are mouse-drag only. `scripts/dev/test-drag-keyboard-equivalent.sh`
does not look for that flag (it covers `BeginDragDropSource`, `IsMouseDragging`, `GetMouseDragDelta` and
`ImGuiTableFlags_Reorderable`), because a keyboard resize here needs a table-generic command and a focused-column
notion that the grid-column work (`grid.column.*`, deferred in `docs/plans/input-ux-w2-gesture-keys.md`) will define first.

Concrete next action:
- After the grid column commands land, add one `ui.table.column_grow` / `ui.table.column_shrink` pair on the same
  focus-scoped latch (`Ui/GestureKeys.h`), consumed through a small helper that wraps `ImGui::TableSetColumnWidth` for
  the focused table's current column, and add `ImGuiTableFlags_Resizable` to the script's pattern with each table marked.

Resolution: `ui.table.column_grow` / `ui.table.column_shrink` (`Shift+Alt+=` / `Shift+Alt+-`) resize the column that holds
the focused header or cell of eight read-only tables (all but the Markdown ones,
`debt/2026-12-24-markdown-table-column-keys.md`), through `ResizeTableColumnFromKeys`
(`Source/Core/include/Ui/GestureKeys.h`). `scripts/dev/test-drag-keyboard-equivalent.sh` now looks for
`ImGuiTableFlags_Resizable`. Test: bucket-E `GestureKeys/TableColumn_KeysResizeFocused`.

Status: applied
Last-reviewed: 2026-12-23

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

- 2026-11-12 · claude-code · [infra] · P1 — A delta-gated required lane skips the PR that reconfigures it, and the skip counts as a pass, so a lane change is first executed on someone else's PR
  Details: #2400 (`2e1f9a0de`) turned on UBSan and the instrumented doctest rig for the required `Sanitizer (UBSan via Clang)` check. It changed `cmake/Sanitizers.cmake`, `CMakePresets.json`, both sanitizer workflows, seven `tests/Core/*.test.cpp` files and `tests/support/StubAiClient.h`, but no `Source/Core` or `Source/Plugins` C++. The `changes` job in `.github/workflows/build-and-test.yml` sets `source_core_cpp` only for those two trees, so the lane concluded `skipped` on #2400's head (`866c18161`), and a skipped required check is a pass to branch protection and to `merge-gates.sh`. The plan named exactly this risk and this proof: "The runner's LLVM 20.1.8 may behave differently from local LLVM 22.1.6; CI on this PR is the proof" (`docs/plans/shipped/clang-cl-ubsan-lanes.md`, § Risks / non-goals; § Verification asks for the lane green "on this PR"). The lane also skipped on the develop push of `2e1f9a0de` and on the next two develop merges (#2392, #2414), none of which touched Core C++. `sanitizer-nightly.yml`'s clang job is build-only by design, so its 2026-11-10 run on `2e1f9a0de` went green without executing an instrumented binary. The new config first ran on #2407, #2409 and #2410 (2026-11-11), and crashed every one of them in `LaunchIntoSlot` (`AsyncLoadGatePure.h:86`) because clang-cl 20.1.8 miscompiles the ASan frame around a catch funclet. Three unrelated PRs were blocked on a red they did not cause until #2415.
  Already shipped by #2415: the `changes` job now also flips `source_core_cpp` on `cmake/Sanitizers.cmake` and `.github/actions/setup-pinned-llvm/*` (replayed on #2400's file list, the lane would have run, since #2400 touched `cmake/Sanitizers.cmake`); the clang-cl lanes run a pinned LLVM 22.1.6 with a version check, and `Sanitizers.cmake` refuses clang-cl < 22 under asan, so runner-image drift fails at configure instead of at run time.
  Concrete next action: (1) Finish the trigger set. Of #2400's own files, `CMakePresets.json` (the asan presets), `.github/workflows/build-and-test.yml` (the lane's job definition), `.github/workflows/sanitizer-nightly.yml` and `tests/**` (the rig the lane runs) still do not flip `source_core_cpp`, so a PR that only edits the asan presets, the lane's steps or the tests it runs still skips the sanitizer lanes. Add them to the `case` in the `changes` job (for the workflow file, a narrower test such as `git diff -U0 <range> -- .github/workflows/build-and-test.yml | grep -q sanitizer` keeps unrelated workflow edits from paying for two 25–30 minute Windows jobs). (2) Pin it with a bats case that feeds the `changes` job's detect script each lane-input path and asserts `source_core_cpp=true`, plus a docs-only path that asserts `false`, so the trigger set cannot silently shrink. (3) Build and run the instrumented rig in `sanitizer-nightly.yml`'s clang job. Today it builds the app only and executes nothing; the plan's § Approach said to turn on `SMATCHET_SANITIZE_TESTS` in the nightly clang configure line too, and that line still lacks it. With a run there, a lane-config change that every PR skips is still executed on develop within a day. (4) When a plan's `## Verification` names a CI check as the proof for the PR ("CI: \"<check>\" green on this PR"), have `pre-ship.sh` or the plan-doc lint check the PR's own `changes`-job outputs (or, at merge, the check run on the head) and refuse when that check is `skipped`: the proof the plan asked for did not run. Replayed on #2400 this blocks at merge with `Sanitizer (UBSan via Clang): skipped`.
  Status: applied — the `cmake/Sanitizers.cmake` and toolchain-pin halves shipped in #2415; (1)–(4) shipped on branch `claude/sanitizer-lane-trigger-set-m5v3x2`. (1) The `changes` job's classification moved to `scripts/ci/detect-changes.sh`, which also flips `source_core_cpp` on `CMakePresets.json`, the CMakeLists that include `Sanitizers.cmake` or call `smatchet_apply_sanitizers()` (root, `Source/Core`, `Source/Plugins`, `Source/Standalone`), `sanitizer-nightly.yml`, `tests/**` (except `tests/bats/**` and `tests/agent-eval/**`, which no compiled target reads) and on a `build-and-test.yml` diff that touches the sanitizer lanes: a changed line that mentions "sanitizer", or a changed line inside a job whose id or `name:` says sanitizer, so a changed step in the lane counts even when the line itself does not say "sanitizer". (2) `tests/bats/detect_changes.bats` pins every lane-input path to `true`, docs-only and an unrelated workflow edit to `false`, the fail-safe, and the wiring (the workflow calls the script and has no inline copy of the logic). (3) `sanitizer-nightly.yml`'s clang job configures with `SMATCHET_BUILD_TESTS` and `SMATCHET_SANITIZE_TESTS`, builds `SmatchetTests`, checks it is ASan- and UBSan-instrumented, runs it, and refuses a run that reports no test case. (4) `scripts/dev/plan-ci-proof-check.sh`, run by `pre-ship.sh`, refuses a diff that adds a `## Verification` line naming a delta-gated check as its proof "on this PR" when the classifier says that check will skip (an unchanged proof line, or a plan moved to `shipped/`, is not re-checked). `--live` also reads the PR head through `gh` and refuses on `SKIPPED`. The merge-time half of (4) is the layer's plan CI-proof gate (the-unwilling-agentic-bunch#23): `poll_merge_gates` blocks a PR that adds a proof line whose check SKIPPED or never ran on the head, with `plan-proof-out-of-band` as the waiver, listed in this repo's `merge_gates.override_labels`. The host check now reads every proof on a line and ignores fenced code blocks, as the gate does. Not covered: `safe-admin-merge.sh` and the `All checks green` aggregate do not apply the gate.
  Last-reviewed: 2026-11-23

# A bucket-E retry after a deadline trip reuses the killed attempt's profile

- **Category**: infra
- **Priority**: P2
- **Date**: 2026-11-18
- **Observed on**: PR #2439 (input UX drafts and undo), bucket-E run 43947572618 and its re-runs.
- **Status**: applied 2026-12-22 — #2615 gives each attempt a fresh `SMATCHET_USER_DATA` and `SMATCHET_DB_PATH`; an attempt that trips the CLI's `--timeout` now logs a `::warning::` that names the deadline (case in `tests/bats/bucket_e_attempt_bound.bats`). No recurrence: of 142 Bucket-E jobs with a verdict between 2026-12-11 and 2026-12-22, all 142 were decided on attempt 1, so no in-step retry has been seen live; the retry path is covered by the bats cases

## What happened

The suite outgrew the 160 s `--timeout` on llvmpipe (~163 s), so attempts 1 and 2 tripped the deadline and were killed. The retry loop then ran attempt 3 with the same user profile the killed attempts had written to (no `SMATCHET_USER_DATA` per attempt), so it booted on a non-default dock layout. It finished in time but failed `WindowExpand/SplitterDragAfterMinimizeKeepsDocking` and `WindowExpand/ScriptingWindowContributesTabBarToggle` (Log and Scripting not docked), and `ResetLayout/LiveHostProbe` logged "no canonical node realized". The failure read as a docking regression in the PR when the real cause was the deadline. The same pattern was seen earlier on #2433 and passed on a re-run.

The deadline was raised to 230 s on develop (#2438's CI change), which removed the trigger only until the suite grew again: develop run 44917896468 (2026-11-21, 338 tests) hit 230 s on all three attempts, and the retries failed `WindowExpand/SplitterDragAfterMinimizeKeepsDocking` (`anyMoved`) the same way. #2470 raised it to 300 s, the third raise of the same knob; the contamination is still there.

## Concrete next action

In `.github/workflows/build-and-test.yml` (bucket-E run step), give each attempt a fresh profile: `export SMATCHET_USER_DATA="$RUNNER_TEMP/bucket-e-home-$attempt"` (and `SMATCHET_DB_PATH` under it) before `ui_test.run`. Also print a clear `::warning::` naming the deadline when an attempt ends in "did not finish", so a timeout is never mistaken for test failures on the next attempt.

# Android APK lane downloads its whole Gradle classpath cold on every PR, so a Maven Central 429 reddens unrelated PRs

- **Category**: infra
- **Priority**: P2
- **Date**: 2026-12-11
- **Observed on**: alexandrosk0/Smatchet#2690, #2701 and #2688 on 2026-12-11. `Mobile — Android APK (Gradle assembleDebug arm64-v8a)` and `Mobile — Android emulator smoke` failed resolving the AGP classpath and the Robolectric test artifacts: Maven Central (`repo.maven.apache.org`) answered HTTP 429 Too Many Requests for every `.pom`, e.g. `Could not resolve org.jetbrains.kotlin:kotlin-stdlib-jdk8:1.9.20`. None of the three PRs touches a mobile, Android or Gradle file. The one allowed re-run failed the same way on #2688.
- **Status**: applied — fixed by #2705: the android-gradle-cache-warm workflow seeds both Android lane entries on develop (push + Mon/Thu schedule + dispatch), Robolectric's android-all jar resolves through Gradle (robolectric-deps.properties), and the warm-up retries dependency downloads with backoff on 429. Drift gate: `scripts/dev/test-android-gradle-cache-drift.sh`.

## What happened

The job has a `Cache Gradle dependencies` step (`actions/cache` on `~/.gradle/caches` + `~/.gradle/wrapper`, key from the AndroidApp Gradle files). That cache is never warm for a PR:

- The Mobile lanes skip on develop pushes, so develop never saves the cache.
- A GitHub Actions cache saved on one PR's ref is visible only to that ref and to the base branch. It is not visible to other PRs.

So every PR that triggers the lane resolves the full AGP classpath and Robolectric's runtime artifacts cold from Maven Central. When Maven Central rate-limits the hosted runners' egress, every such PR goes red at once, and the merge gate blocks on a check the diff does not touch.

## Concrete next action

1. Warm the Gradle cache on develop: run the APK job's dependency-resolution step (e.g. `./gradlew --no-daemon dependencies` for the AGP classpath, plus the Robolectric fetch) on develop pushes or on a schedule, so the base-branch cache exists for every PR to restore from.
2. Make the Robolectric artifact fetch offline-capable: set `robolectric.offline=true` with the `android-all` jars resolved through Gradle, so they land in the Gradle cache instead of `MavenArtifactFetcher`'s direct HTTP download.
3. Optional: retry the resolve step with backoff on HTTP 429 before failing the job.

Same class (lanes that skip on develop hide environment breaks until a PR trips them): [`2026-11-19-mobile-lanes-ubuntu-26-04-port.md`](applied.md).

- 2026-11-17 · input-ux-w2-text-field · [tooling] · P2 — The bucket-E lane has ~2 s of wall-clock headroom, folds a timeout into "transient collapse", and retries on the killed attempt's profile

Details:
`.github/workflows/build-and-test.yml` (Bucket-E UI tests) runs `ui_test.run --all --frames=5400 --timeout=<ms> --spawn`. Three things made PR #2438 (14 new UI tests) red for a reason none of its tests showed:

1. **Headroom.** Develop's last green run took 157.9 s of the 160 s limit (243 tests, ~33 ms per frame). Any PR that adds ~60 frames of UI test crosses it. Nothing reports elapsed time against the limit on green runs, so the erosion was invisible until a PR tripped it.
2. **A timeout is read as a collapse.** On `{"code":"timeout"}` the parent prints no `data.passed` / `data.failed`; the lane's parse-miss path sets `status=broken passed=0 failed=1` and retries, the same way as the first-frame render collapse it was written for. The deadline's quit aborts whichever test is running, so each attempt shows a different "failing" test.
3. **Retries are not independent.** The spawned app reads and writes `%LOCALAPPDATA%\Smatchet\imgui.ini` and `smatchet_config.json`; the loop does not reset them, so attempt 2 boots on the layout saved by the killed attempt 1. Attempts 2 and 3 of PR #2438 failed `PrefsSearchFilter/*` and `WindowExpand/*` (windows not docked), which pass on develop. Unproven: the saved layout is the best candidate.

PR #2438 raised `--timeout` to 230000 (the documented knob). The deeper fixes are not in that PR. It recurred on 2026-11-21 (develop run 44917896468: 338 tests, ~233 s, all three attempts timed out) and #2470 raised it to 300000, the third raise; item (a), an elapsed-vs-deadline warning on green runs, would have flagged the 206-224 s PR runs first. It recurred again on 2026-12-08 (PR #2681, run 48126334405: 425 tests exceeded the 300 s deadline on all three attempts with 425/425 passed in the child log); #2681 raised it to 400000, the fourth raise, with the outer `timeout` 420 → 520 and the job cap 45 → 50 min. Because item (b) is still open, every raise grows the job's worst case by three times the change.

Concrete next action:
In the bucket-E step: (a) print elapsed time against `--timeout` on every attempt and warn above ~85 %; (b) report `error.code == "timeout"` as its own status instead of `broken`, and do not retry it blindly; (c) delete `imgui.ini` and the config file from the throwaway profile before each attempt (the local `scripts/dev/lib/ui-test-driver.sh` already uses a throwaway profile). Cover (b) and (c) in `tests/bats/` for the lane script if it is extracted, or with a workflow-lint check.

Resolution: applied 2026-12-22. (a) Every attempt of the bucket-E step prints its elapsed time against the deadline and
warns from 85%. (b) A deadline trip without counts is its own `status=timeout`, retried once; lane-integrity still fails
on it and says the suite ran out of time. (c) Each attempt already ran on a fresh profile (#2615). The deadline rose from
400 s to 480 s: 56 runs of 2026-12-17..22 used up to 93% of it on a clean pass (superseded before merge by #2880's raise to
560 s, which the suite's growth needs). Pinned in
`tests/bats/bucket_e_attempt_bound.bats`.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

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

- 2026-11-17 · dropdown-recents-w1 · [debt] · P3 — FilterDropdown: mouse movement does not clear `KeyNavigated`, and a Space press can toggle the wrong row for one frame

Details:
PR #2432 (shared dropdown recents + type-to-filter + tick-box Space/Enter) merged with two CodeRabbit second-round
findings deferred on purpose (owner direction: get the PR in, defer what is left). Both are in
`Source/Core/src/FilterDropdown.cpp`:

- Mouse move never clears `st.KeyNavigated`, so after an arrow-key move the keyboard highlight keeps
  winning over a hovered row until the filter text changes. Hover should hand the highlight back to the mouse.
- One-frame Space race (thread `discussion_r4586638903`): if the keyboard-navigated row disappears on the frame
  Space is pressed, `SpaceToggles` has already returned true before `st.KeyNavigated` is cleared (about
  line 583), and the toggle at about line 767 then acts on the replacement default row even when it does
  not match the filter. The toggle decision has to be evaluated against the updated highlight.

A prepared patch for both is `dropdown-2432-deferred-cr-fixes.patch` in the side-session notes folder of session
`local_05cefdbc-3277-4e93-89b8-32d4d9a66166` (outside the repo, machine-local; re-derive from the two
descriptions above if it is gone).

Concrete next action:
Apply the patch (or re-implement), add a bucket-E case to `scripts/dev/test-ui-filter-dropdown.sh`
(arrow to a row, hover another, Space toggles the hovered one; filter the navigated row away and press Space in
the same frame toggles nothing that fails the filter), run the dropdown and bulk-field-edit suites.

Status: applied (flipped at archival)
Last-reviewed: 2026-11-17

# `postmortem-owed.sh` judges a merged PR by a `CR findings` context posted after the merge

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-03
- **Observed on**: PR #2370 (merged 2026-11-01T14:43:38Z) and PR #2376 (merged 2026-11-02T00:57:38Z). Both are in the 2026-11-03 `cr-out-of-band` entry in [`postmortems.md`](../postmortems.md).
- **Status**: applied (2026-12-22; was: open)

## What happened

Both PRs merged through the gate poller with `cr-out-of-band` and a `cr-disposition:` label. When the PR was closed, the labels came off:
- #2370: `unlabeled` at 14:44:05Z, 27 s after the merge;
- #2376: `unlabeled` at 00:58:03Z, 25 s after the merge.

Each `unlabeled` event re-ran `CR finding gate`, which posted a new `pending` `CR findings (0 actionable)` context on the merged head, at 14:47:47Z and 01:01:13Z.

Run from a checkout whose `merge-snapshots.jsonl` lacked those PRs' rows (#2374 had not merged there yet), the SessionStart nudge reported both as `cr-context-not-green: PENDING`. Neither merge crossed a pending CR context: at merge time the newest one was `success` ("cr-out-of-band + cr-disposition set — gate overridden", 14:28:34Z and 00:55:08Z).

## Why

In `agent-layer/agents/scripts/core/postmortem-owed.sh`, field 9 of `JQ_ROWS` selects the latest `CR findings` StatusContext on the head by `createdAt`, with no `mergedAt` bound. Field 7 (`required-never-terminal`) already keeps only runs that existed at the merge, and its comment explains why: a post-merge re-run is not evidence about the merge.

Today the snapshot's `overrideLabels` usually masks the bug. But a PR whose CR context was green at the merge and was re-run afterwards, without a waiver and without a snapshot row, reads as an escape.

## Proposed fix

In the layer, filter field 9 like field 7. Keep only `CR findings` contexts whose `createdAt` is at or before `mergedAt`, and keep a context with no timestamp, because unknown is not the same as after. Pin it with a bats case: a merged head with a `success` context before the merge and a `pending` one after it is not flagged. The control case, `pending` before the merge, is still flagged.

**Enumerator + replay**: the enumerator is the head's status list (`GET repos/alexandrosk0/Smatchet/commits/<head>/statuses`, `CR findings` contexts), with `mergedAt` from `gh pr view`. Replayed on #2370 (`20548836c`) and #2376 (`0e24e946f`), the bounded pick is `success` on both, so neither is flagged. On #2371 (`772a5b854`) and #2380 (`c52ceeb58`), the pre-merge pick is still `pending`, so both stay flagged, correctly.

## Resolution

Fixed in the agent-layer repo by its PR #48: a `CR findings` context created after the merge no longer counts; one with no timestamp still does.

Last-reviewed: 2026-12-22

# `postmortem-owed.sh` flags a `plan-lock-out-of-band` label whose gate passed on the merged head

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-20
- **Observed on**: PR #2443 (merged 2026-11-20T00:43:43Z as `8cf3bb91a`), in the 2026-11-20 entry in [`postmortems.md`](../postmortems.md); PR #2440 (merged 2026-11-20T15:30:36Z as `79baaa7a4`) and PR #2441 (merged 2026-11-20T04:45:35Z as `3d1ff166f`), both with `Plan-lock gate` green on the merged head, in the [later 2026-11-20 entry](../postmortems.md#2026-11-20--pr-2440-2441--override-cr-out-of-band--plan-lock-out-of-band-on-both-coderabbit-skipped-on-both-merged-heads-plan-lock-gate-green-on-both); PR #2494 (merged 2026-11-25T20:27:03Z as `62dbf3d08`), `Plan-lock gate` green on the merged head, in the [2026-11-26 entry](../postmortems.md#2026-11-26--pr-2488-2494--override-plan-lock-out-of-band-on-both-red-check-plan-lock-gate-on-2488-cr-out-of-band-on-2494).
- **Status**: applied (2026-12-22; was: open)

## What happened

#2443 got `plan-lock-out-of-band` at 2026-11-19T13:19:28Z. At that point `Plan-lock gate` was red: two workflow files overlapped `ci-mobile-ubuntu-24-04-pin`, the lock #2454 held for the same runner pin. #2443 then reverted its own copy of the pin, #2454 merged, and the lock was released. `Plan-lock gate` on #2443's merged head (`6cf8ae608`) passed, so at merge the label waived nothing.

The SessionStart nudge still listed `PR #2443 — override: plan-lock-out-of-band`. That cost a postmortem with nothing to analyse.

## Why

`snapshot_trigger` in `agent-layer/agents/scripts/core/postmortem-owed.sh` emits `override: <label>` for every entry in the row's `overrideLabels`, whatever `redChecks` says. The live fallback works the same way from the PR's labels.

For `plan-lock-out-of-band`, the check is known: the label waives `Plan-lock gate` and nothing else. The row's `redChecks` already says whether that check was red. `safe-admin-merge.sh`'s `downgraded_red_checks` puts `Plan-lock gate` there when it is red, as #2432's row shows.

## Proposed fix

In `snapshot_trigger`, drop the `override: plan-lock-out-of-band` part when `redChecks` does not contain `Plan-lock gate`, and only for a row whose `gates` is `GATES_PASSED`. That verdict is written at the decision instant, so its `redChecks` is lossless.

Keep the trigger in two cases:
- for a `BACKFILLED` row, whose `redChecks` was read from the live rollup after the merge (lossy, ADR-0017);
- on the live-fallback path.

Leave `cr-out-of-band` as it is. The CodeRabbit signal is spread over a check run, a status context and review states, and `redChecks` does not capture all of it. #2451 and #2454 both record `redChecks: []` under a real waiver.

Pin the change with a bats case. A `GATES_PASSED` row with `overrideLabels: ["plan-lock-out-of-band"]` and `redChecks: []` yields no trigger. The same row with `redChecks: ["Plan-lock gate"]`, or as `BACKFILLED`, still yields `override: plan-lock-out-of-band`.

**Enumerator + replay**: the enumerator is the rows of `docs/self-improvement/merge-snapshots.jsonl` where `overrideLabels` contains `plan-lock-out-of-band`.
- #2432's `GATES_PASSED` row has `Plan-lock gate` in `redChecks`, so it stays flagged, which is correct.
- #2443's row is `BACKFILLED`, so this fix would still flag it. Only a merge through a sanctioned actor (`safe-merge.sh`, the merge-watcher) gets the precision, which is one more reason to merge through one.

## Resolution

Fixed in the agent-layer repo by its PR #48: the `plan-lock-out-of-band` trigger is dropped only for a `GATES_PASSED` row whose `redChecks` lacks the plan-lock gate. Backfilled rows and the live fallback keep it.

Last-reviewed: 2026-12-22

# `postmortem-owed.sh` drops a `cr-out-of-band` waiver that turned its own gate green

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-29
- **Observed on**: PR #2561, #2563, #2566, #2567, #2571, #2572 and #2574, in the 2026-11-29 entry in [`postmortems.md`](../postmortems.md). Again on 2026-12-05: `postmortem-owed.sh --list` named only #2618 of the twenty-one waived merges in the 2026-12-05 entry in [`postmortems.md`](../postmortems.md), including #2616, #2619 and #2621, which have rows carrying `cr-out-of-band`. Again on 2026-12-08: after a GitHub 502 the fallback to the last 30 merges no longer reached #2620, merged 2026-12-05 past a red `Plan-lock gate` with no ledger entry (see the 2026-12-08 PR #2620 entry in [`postmortems.md`](../postmortems.md)). Again on 2026-12-11: a GitHub 504 sent the fetch to the last 30 merges, which no longer reached #2642 or #2659, both merged under `cr-out-of-band` with no ledger entry (see the 2026-12-11 entry in [`postmortems.md`](../postmortems.md)).
- **Status**: applied (2026-12-22; was: open)

## What happened

All seven merged under `cr-out-of-band`. On each head the newest `CR findings (0 actionable)` status was `success` with the description `cr-out-of-band + cr-disposition set — gate overridden`.

Run at `agent-layer` `4b71217`, against `postmortems.md` as `develop` had it:
- with merge-snapshot rows for the seven, the script listed #2566, #2567, #2572 and #2574, and not #2561, #2563 or #2571;
- with an empty snapshot ledger (`SNAPSHOT_LEDGER` pointed at an empty file), it reported no gate escape over the window.

The SessionStart nudge reads the checkout's ledger, which often has no row yet for a recent merge.

## Why

Two places in `agent-layer/agents/scripts/core/postmortem-owed.sh` read a `success` on `CR findings` as the gate ruling green on its own:
- the Core-scoped de-noise branch in the trigger-1 loop, which drops a sole `override: cr-out-of-band` trigger on a PR with no `Source/Core/src/*.cpp` change;
- the `cr-out-of-band` arm of `override_is_moot`, on the live-fallback path, whatever the diff touches.

The waiver is what posts that `success`. So in the normal case, where the label works, the script concludes that it dismissed nothing. #2561, #2563 and #2571 fit the first place. The empty-ledger run fits the second.

## Proposed fix

Treat the status as the gate's own ruling only when the label did not cause it: a `success` whose description ends `gate overridden` is load-bearing. Read the description with the conclusion, in both places, and keep the trigger when it cannot be read.

Bats cases, each with a PR that has no Core source change and the same PR with one:
- label present, status `success` overridden: listed, on the snapshot path and on the live path;
- label present, status `success` from a real clean review: not listed.

**Enumerator + replay**: the rows of `docs/self-improvement/merge-snapshots.jsonl` whose `overrideLabels` contains `cr-out-of-band`. On the seven above, the fixed script lists all seven with and without their rows.

## Resolution

Fixed in the agent-layer repo by its PR #48: a success status that the label itself produced (`gate overridden`) keeps the trigger, on the snapshot and the live path.

Last-reviewed: 2026-12-22

# The merge gate cannot see a required workflow's run that was cancelled before any job started, so GitHub stays BLOCKED with every gate green

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-11
- **Observed on**: PR #2402 (head `f7c41fab5c`). `merge-gates.sh` and `safe-admin-merge.sh` both reported every gating check green, while GitHub's `mergeStateStatus` stayed `BLOCKED` for hours.
- **Status**: applied (2026-12-22; was: open)

## What happened

The `Perf PR-fast` workflow ran three times for the head's `pull_request` event on 2026-11-09. One run (42677019167) was cancelled by its concurrency group before any job started. It left a completed/cancelled check suite with zero check runs. The other two runs reported `Perf PR-fast (windows-2022)` as `skipped`.

The gate reads check runs, so the zero-job run is invisible to it:

- `merge-gates.sh` printed `GATES_PASSED`, with CI at 22/22. Its duplicate check-name WARN named only `Independent review (enforcement surface)`, a non-required check whose newer run was green.
- `safe-admin-merge.sh` printed `GREEN … genuine stale-BLOCKED carve-out`. Then `gh pr merge --admin` failed with `Required status check "Perf PR-fast (windows-2022)" is expected`. That was the first message that named the blocker.
- All 23 required contexts were reported on the head and passing or skipped. There were no rulesets, threads or required reviews.

Re-running 42677019167 created its jobs: `Detect` succeeded and `Perf PR-fast` was skipped. `mergeStateStatus` went to `CLEAN`, and the armed auto-merge landed the PR within seconds. Earlier re-runs of the other two Perf runs had not cleared it.

## Concrete next action

In `merge-gates.sh`, when GitHub reports `BLOCKED` and every gate passes, list the head's check suites over REST (`commits/<sha>/check-suites`). Flag any `github-actions` suite that is `completed` with `conclusion: cancelled` and `latest_check_runs_count: 0`. Resolve its run id from `actions/runs?check_suite_id=<id>` and print `gh run rerun <run-id>` in the BLOCK line, beside the duplicate check-name WARN. Add the zero-job shape to `docs/agent-rules/merge-gates.md` § Duplicate check-name divergence, with a bats fixture in `tests/bats/merge_gates.bats`.

## Second shape: suites stuck `queued` with zero runs (PRs #2401, #2408, #2412)

On 2026-11-11T20:34Z, `labeled` events on #2401, #2408 and #2412 each created eight `github-actions` check suites that never started: `status: queued`, `latest_check_runs_count: 0`. They belonged to the label-triggered workflows (`Perf PR-fast`, `Coverage gate (test-delta)`, `CR finding gate`, `All checks green`).

- GitHub refused `gh run cancel` and `--force` on all of them with HTTP 409 `Cannot cancel a workflow run that has not been queued yet`, and a queued run cannot be re-run.
- `mergeStateStatus` stayed `BLOCKED` with every required context green on the head. `safe-admin-merge.sh` printed `GREEN … genuine stale-BLOCKED carve-out`, then `gh pr merge --admin` failed with `3 of 23 required status checks are expected`.
- The only route found was a new head. #2412 got one from a push, and #2401 and #2408 from `gh pr update-branch`; the normal gate poll then merged each PR.

The next action above should cover this shape too: flag a `queued` suite with zero runs that is older than a few minutes, and print `gh pr update-branch <pr>` rather than `gh run rerun`, since a run that never started can be neither cancelled nor re-run.

## Third shape: a usage-capped Bugbot leaves its check run `queued` (PR #2410)

On 2026-11-12T20:13Z `Cursor Bugbot` posted `Bugbot couldn't run - usage limit reached` on #2410 head `64a65ceb6b`, but its `Bugbot Review` check run stayed `queued`. `merge-gates.sh` passes a usage-capped Bugbot by its no-wedge rule; the `All checks green (block-on-any-red)` roll-up does not. It listed `PENDING  Cursor Bugbot (queued)` and failed after its 10200s budget (`still pending after 10200s — a timeout is red`). A `gh pr update-branch` gave Bugbot a fresh attempt, which finished `skipping`.

Next action for this shape: in `.github/workflows/all-checks-green.yml` (and its poll script), treat a `Cursor Bugbot` check run that is still `queued` after the settle window as terminal when the PR carries a `cursor[bot]` `usage limit reached` comment newer than the head commit, mirroring `merge-gates.sh`'s no-wedge rule, with a bats fixture. ([postmortem](../postmortems.md#2026-11-13--pr-2410--override-cr-out-of-band--cr-dispositioncr-auto-review-disabled-after-coderabbit-reviewed-the-last-code-commit-and-only-develop-merge-ins-followed))

## Resolution

Fixed in the agent-layer repo by its PR #50. When `BLOCKED` is all that is left, the gate names cancelled suites, zero-job cancelled suites and suites stuck in `queued`, each with the command that clears it. `all-checks-green.sh` treats a usage-capped Bugbot whose run stays queued as finished, unless the context is required.

Last-reviewed: 2026-12-22

# `merge-gates.sh` does not name the cancelled check suite behind an all-green but BLOCKED PR

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-25
- **Observed on**: PR #2483 (head `c1b80e7df`, merged 2026-11-25T13:58:03Z as `1c0d9d6ef`), earlier on #2468 and #2482; in the 2026-11-25 entry in [`postmortems.md`](../postmortems.md); later on #2494 and #2496, in the [2026-11-26 entry](../postmortems.md#2026-11-26--pr-2488-2494--override-plan-lock-out-of-band-on-both-red-check-plan-lock-gate-on-2488-cr-out-of-band-on-2494)
- **Status**: applied (2026-12-22; was: open)

## What happened

#2483 sat at `mergeStateStatus: BLOCKED` for about a day. Every required context was `success`, `statusCheckRollup.state` was `SUCCESS`, there were no review threads and no required reviews, and GitHub refused a plain squash merge ("base branch policy prohibits the merge"). The poll printed the same line each round: `BLOCK: GitHub mergeStateStatus=BLOCKED`, and it already warns about named stale contexts.

The blocker was two attempt-1 workflow runs, `Perf PR-fast` (45394384422) and `All checks green` (45394384325), cancelled by workflow concurrency when overlapping label and body events fired runs together. Later attempts passed, but the cancelled check suites (122829554677, 122829554299) stayed on the head. Neither showed up in the PR's check list, which collapses runs by name. They were found with `GET /commits/<sha>/check-suites`. Re-running the two runs one at a time cleared the state to CLEAN, and the PR merged with no rebase and no new CI.

## Why

`merge-gates.sh` reads the aggregated rollup, where the passing attempt hides the cancelled one. Its stale-context warning lists check names from the collapsed rollup, so it can miss a suite whose cancelled attempt is the only trace.

## Proposed fix

When the poll ends with `mergeStateStatus=BLOCKED` while the rollup is all green, list the head's check suites with `conclusion=cancelled` and print each suite's workflow run id and the command that clears it (`gh run rerun <id>`, one at a time, because concurrency cancels simultaneous reruns). Pin it with a bats case over a fixture of a green rollup plus one cancelled suite.

**Enumerator + replay**: the head's `check-suites` response, filtered to `conclusion == "cancelled"`. On #2483's head it yields exactly the two suites above.

## Resolution

Fixed in the agent-layer repo by its PR #50, together with the zero-job case of 2026-11-11.

Last-reviewed: 2026-12-22

# A merge-snapshot row stays uncommitted in whichever worktree armed the merge

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-26
- **Observed on**: PR #2423, #2431, #2436, #2447, #2485, #2488, #2492, #2497, #2498: each had a complete row in a worktree's working copy and none on `develop` (2026-11-26). Related, archived in `applied-2026-06.md`: `merge-snapshot-ledger-uncommitted-on-shared-tree-loss-risk`. Later the same day: #2382 and #2519, in the [backfill entry](../postmortems.md#2026-11-26--pr-2367-2373-2377-2383-2388-2393-2399-2519--override-cr-out-of-band-on-all-eight-with-cr-dispositioncr-auto-review-disabled). On 2026-11-28 `develop` lacked rows for 34 merges: six sat uncommitted in two worktrees (#2480, #2516, #2528, #2530, #2531, #2541), and seven came from a session poller that calls `gh pr merge` and writes no row. Later that day `develop` also lacked rows for #2547, #2552, #2554, #2555, #2556, #2557, #2559, #2562, #2564 and #2565. On 2026-11-29 it lacked rows for #2561, #2563, #2566, #2567, #2568, #2570, #2571, #2572, #2573 and #2574; the rows for #2563 and #2567 sat uncommitted in one worktree. On 2026-12-05 `develop` lacked rows for 33 merges between #2569 and #2626; the rows for #2575, #2589 and #2609 sat uncommitted in worktrees, and #2618 was merged by a session poller that writes no row.
- **Status**: applied (2026-12-22; was: open)

## What happened

`develop` had no snapshot row for 21 PRs merged between 2026-11-13 and 2026-11-26. For nine of them the merge actor had written the row (`mergeActor: orchestrator-automerge`, with `crState`), but only into the `docs/self-improvement/merge-snapshots.jsonl` working copy of the worktree it ran from: `awaiting-instructions-4d76da`, `review-other-sessions-5e4cdd`, `views-grid-ui-issues-7f7751`, `quizzical-franklin-25dc39` and `sharp-maxwell-2d04ea`. Nobody committed them. Removing or resetting any of those worktrees would have dropped the rows, and a backfill would then record `redChecks` from the live rollup instead of the decision instant.

## Why

The writer appends to a file in the caller's tree and stops there. Getting the row to `develop` is a separate manual step that the session which armed the merge often never takes, and the `merge-snapshot holes` nudge reads `develop` only, for a 6 h window.

## Proposed fix

Make the harvest find stranded rows: a `git-janitor` step (and the SessionStart nudge) that reads `git diff HEAD -- docs/self-improvement/merge-snapshots.jsonl` in every `git worktree list` entry and reports rows whose `pr` + `mergeCommit` are absent from `origin/develop`, so the next ledger PR copies them instead of backfilling. The worktree removal paths should refuse, or save the rows first, when such a row exists. Pin it with a bats case over a fixture repo with one linked worktree holding an uncommitted row.

**Enumerator + replay**: the loop above, over this host's worktrees on 2026-11-26, yields the nine PRs listed, plus a row for #2382 (merged 2026-11-03), which is also absent from `develop`.

## Resolution

Fixed in the agent-layer repo by its PR #53: `merge-snapshot-holes.sh` names rows that only a worktree holds, in the SessionStart nudge and in `--list`, and `--stranded <worktree>` answers for a caller about to remove one. git-janitor's steps and the host's `worktree.sh rm` refuse on it.

Last-reviewed: 2026-12-22

# A stale `merge-gates.sh` only warns, so an in-session poller merges on out-of-date gate logic

- **Category**: tooling
- **Priority**: P1
- **Date**: 2026-11-26
- **Observed on**: PR #2490, #2494, #2496, #2515 (merged 2026-11-25 and 2026-11-26), in the 2026-11-26 entry in [`postmortems.md`](../postmortems.md). Related, archived as applied: `2026-08-06-gate-tooling-run-from-stale-session-branch`.
- **Status**: applied (2026-12-22; was: open)

## What happened

A coordinator session polled and merged from its own long-lived worktree, whose `agent-layer` checkout was still at `75e1728`. `develop` moved the pin to `4334c2b` in #2492, adding the plan CI-proof gate to `merge-gates.sh`. Four later merges were judged without that gate and returned `GATES_PASSED`.

## Why

The freshness check exists and reports `stale` for that checkout, but `MERGE_GATES_FRESHNESS` defaults to `warn`, so the poll still passes. The session's poller script printed only the `Poll` summary line when the gates passed, which dropped the warning. Nothing makes a caller that is about to merge ask for `block`.

## Proposed fix

Refuse `GATES_PASSED` on a stale checkout by default (`block`), keeping `warn` as the explicit opt-out for read-only status polls. If a global default flip is too broad, have `merge-gates.sh` emit the staleness verdict on the `GATE_SNAPSHOT` / `GATE_HEAD` output and have every merge actor, including a hand-written poller, require it to be `fresh`. Pin it with a bats case that sets the fingerprint test seam to differing blobs and no `MERGE_GATES_FRESHNESS`, and asserts no `GATES_PASSED`.

**Enumerator + replay**: `script_freshness_verdict` over the gate file set. On the coordinator's checkout it yields `stale`; on a worktree at `origin/develop` `97dd196cd` it yields `fresh`.

## Resolution

Fixed in the agent-layer repo by its PR #50: `MERGE_GATES_FRESHNESS` defaults to `block`, and `warn` is the opt-out for a status poll.

Last-reviewed: 2026-12-22

# fleet-preflight reports a false fan-out width for any list in the script

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-23
- **Observed on**: the Batch 33 historical review, preflighting its review workflow script.
- **Status**: applied (2026-12-25; was: open)

## What happened

`agent-layer/agents/scripts/core/fleet-preflight.sh` (check 6) takes the longest array literal anywhere in the script as the fan-out width. A JSON-schema `required` list or a list of allowed values with more entries than there are slots therefore raises the width warning, and `--strict` fails, although the script never runs that many agents at once. A script that bounds its own concurrency is reported the same way. The review script had to build its lists from a split string to get past it.

## Concrete next action

- Count only arrays passed to `parallel(` or `pipeline(`, directly or through a named constant, and skip arrays that hold only string literals inside a schema object.
- Add bats cases: a long `required` list with a small fan-out passes, and a long item list passed to `pipeline(` still warns.

## Resolution

Fixed in the agent-layer repo by its PR #67; it takes effect here with the next pointer bump. Check 6 follows what `parallel()` and `pipeline()` are given to its list and ignores every other list. A list that is changed after its declaration, sliced or computed gets a note instead of a guess. Bats cases cover a long `required` list, `.map()`, spreads and each unreadable shape.

Last-reviewed: 2026-12-25

# `merge-gates.sh` reports an Actions outage while a required check's job is still queued behind its parent

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-27
- **Observed on**: PR #2523 (merged 2026-11-27), three `safe-merge.sh` runs in one session.
- **Status**: applied (2026-12-22; was: open)

## What happened

1. The first `safe-merge.sh` run ended `ESCALATE: ACTIONS UNAVAILABLE` (rc 7). Three required contexts (`Sanitizer (ASAN via MSVC)`, `Sanitizer (UBSan via Clang)`, `Bucket launch-smoke (Mesa GL)`) had no check run yet because they are jobs that `needs:` the still-running `Windows + MSVC` job. The probe's verdict was "3 required context(s) absent on head for 15 consecutive polls AND zero workflow runs created repo-wide since" the poll began. The head's own run had been created before that, and was still running, so a quiet repo read as GitHub Actions being down. `MERGE_GATES_OUTAGE_POLLS=60` only made the run wait longer before the same verdict.
2. Adding the `cr-out-of-band` and `cr-disposition:*` labels started duplicate workflow runs that GitHub cancelled at once. One cancelled run owned the `Test-delta gate` check, so `mergeStateStatus` stayed `BLOCKED` with every check green until that run was re-run by hand (`gh run rerun <id>`).
3. After re-running one failed job (a known flake), the aggregate `All checks green (block-on-any-red)` check stayed red from the first attempt and needed its own re-run.

## Why

The outage probe looks only at runs created since the poll began. It does not ask whether a run already in progress on the head will still create the missing checks, so it cannot tell "not created yet because the parent job has not finished" from "never going to be created". The gate poll also reads cancelled duplicate runs as final instead of looking for the newest run of each check.

## Proposed fix

- In the outage probe, before declaring an outage, list the head's workflow runs (`gh api repos/{o}/{r}/actions/runs?head_sha=<sha>`); if any is `in_progress` or `queued`, treat missing required contexts as pending.
- When `mergeStateStatus` is `BLOCKED` with all checks green, report the cancelled runs on the head by name and id, so the operator re-runs the right one instead of searching.
- Note in `merge-gates.md` that a job re-run leaves the aggregate check stale and needs its own re-run.

**Enumerator + replay**: PR #2523, head `03fee57107f4`: the first `safe-merge.sh` run returned rc 7 while the head's `build-and-test` run was still `in_progress`.

## Resolution

The false outage exit (part 1) was fixed by the agent-layer repo's PR #43, the other two parts by its PR #50: cancelled runs are named, and `merge-gates.md` says a job re-run leaves the aggregate check stale.

Last-reviewed: 2026-12-22

# clang-tidy 18 rejects the project config and silently uses its default checks

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-12-24
- **Observed on**: gate review of the combined cloud PR, on Linux with clang-tidy 18.1.3
- **Status**: applied (2026-12-25; was: open)

## What happened

`.clang-tidy` has the key `ExcludeHeaderFilterRegex`. clang-tidy 18 does not know it: it prints "Error parsing", falls back to its default checks and still exits 0. The project's `misc-unused-*` checks then never run, and the result looks clean.

## What would close it

The lint wrapper fails when the output holds "Error parsing", or the key moves to the command line for the versions that know it.

## Resolution

`.clang-tidy` drops the key for `HeaderFilterRegex: ''`, which every version from 18 to 22 knows and which keeps third-party headers out for the lint hook too. First-party headers are not reported either, as before on 18 to 21. `scripts/dev/local/run-clang-tidy.sh` stops when clang-tidy reports "Error parsing". `tests/bats/run_clang_tidy_config.bats` covers both.

Last-reviewed: 2026-12-25

# `SMATCHET_DEVIATION` accepts free prose in `revisit=`, so a marker can never fall due

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-27
- **Observed on**: PR #2523 (merged 2026-11-27), the two duplication markers in `BuiltinCommands_Fields.cpp` (`revisit=when a shared command-registration builder lands`). The gate code review flagged it LOW.
- **Status**: applied (2026-12-22; was: open)

## What happened

`deviation-malformed` checks that a marker is whole on one line with `rule`, `reason`, `owner` and `revisit`, but not what `revisit` holds. `deviation-overdue` can only fire on a date. A `revisit=` written as a condition is accepted and is never overdue, so the marker never comes back for review. Existing markers in the tree already use this form, so the new ones copied it.

## Proposed fix

Require `revisit=` to start with an ISO date (`YYYY-MM-DD`), optionally followed by the condition in prose (`revisit=2027-03-01 or when a shared command-registration builder lands`). Grandfather today's prose markers in a baseline and make the rule delta-gated, so only new markers must carry a date. Pin it in the lint bats suite with one dated and one prose marker.

**Enumerator + replay**: `grep -rn "SMATCHET_DEVIATION(" Source | grep -v "revisit=[0-9]\{4\}-"` lists the markers that can never fall due.

## Resolution

Fixed in the agent-layer repo by its PR #52, as a warning and not a failure: `deviation-undated` names an added marker whose `revisit=` is neither a date nor `never`. Existing prose markers are left alone because only added lines are read.

Last-reviewed: 2026-12-22

# Bucket-E under headless Mesa never realises an edge panel, so the keyboard panel-resize case cannot run there

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-17
- **Observed on**: PR #2440, `Bucket-E UI tests (Mesa headless GL)`, case `GestureKeys/PanelResize_KeysNudgeAVisiblePanel`. The case's own log line read `bottom node=0 parent=0 isVisible=0 windows=-1 showLog=1`, and no side bar was visible either.
- **Status**: applied (2026-12-22; was: open)

## What happened

`view.panel.grow` / `view.panel.shrink` (piece 4.6) resize the bottom panel or a side bar through `SmatchetBottomPanelDrag::NudgePanelExtent`. The bucket-E case that presses the keys needs a realised, visible dock node. In the headless software-GL lane it has none: `DockBuilderGetNode(kBottomPanel)` is null at that point, and `SmatchetBottomPanelDrag::Expand` only sets show flags, so it cannot make one. `tests/ui/reset_layout_docking.test.cpp` already records the same property ("In Mesa-headless none are realized even when healthy") and skips on it.

The case now skips with a logged reason when the headless lane realises no node, and fails on a real-GL run. The keys, the command and the panel handlers are therefore not exercised end to end in CI. What does run: the bounds of the nudge (`NudgeTargetExtent` doctests, Linux and MSVC), command registration and the default bindings (bucket-E case A), and the `panel=focused`-with-no-panel result.

## Concrete next action

- Add a bucket-E primitive that gives a test a live bottom panel under the headless lane: either a seam that builds the default dock tree for the test (the `DockBuilder` calls the default layout makes, then a settle), or a headless-realisable fixture node that `EdgePanelNode` accepts (a parent and a host window).
- Then drop the skip in `PanelResize_KeysNudgeAVisiblePanel` and run the mutation check on `NudgePanelExtent`.

## Resolution

The case no longer skips. When the bottom dock node is missing it resets the layout to the default and opens the panel, which gives the headless lane a live panel (that repair came with an earlier change; only the skip was left). CI shows it works: in the bucket-E jobs of runs 50923365877 (develop) and 51124417601 the case resets the layout, resizes the bottom panel, and passes both key checks. The mutation check on `NudgePanelExtent` was not run: no Linux build of the UI tests exists.

Last-reviewed: 2026-12-22

# The duplication gate flags built-in command registration boilerplate after any retype in it

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-27
- **Observed on**: PR #2523 (merged 2026-11-27), `Source/Core/src/Commands/Builtin/BuiltinCommands_Fields.cpp`.
- **Status**: applied (2026-12-22; was: open)

## What happened

Retyping one local (`const TrackerField*` to `std::shared_ptr<const TrackerField>`) in the `fields.get` and `fields.icon_for` handlers re-hashed their windows, and `dup_audit.py --diff origin/develop` reported new clones against `BuiltinCommands_Attach.cpp`. The shared lines are the `MakeCommand` registration shape every command bucket writes by construction: read args, one lookup, fill `Params`, `Register`. A shared helper would couple independent command buckets, so both blocks got a `SMATCHET_DEVIATION(rule=duplication)` marker.

The marker placement was also a trap: a marker above the block, with a `// clang-format on` line between it and the clone start, did not suppress the finding. It only worked once the off / marker / on triple sat inside the block, after the opening `{`.

## Proposed fix

- In `dup_audit.py`, skip comment-only lines (including `clang-format off/on`) when looking for the nearest line above a clone, so a marker wrapped for clang-format still counts.
- Consider a per-path normaliser that masks the `MakeCommand(...)` registration skeleton in `Commands/Builtin/*.cpp`, or a shared registration builder, so a type change inside a handler does not surface the boilerplate as a new clone.

**Enumerator + replay**: `python agent-layer/agents/scripts/core/dup_audit.py --diff origin/develop` on PR #2523's head without the markers.

## Resolution

Fixed in the agent-layer repo by its PR #52: a marker whole on one line counts through the comment lines directly above the clone. The optional `MakeCommand` normaliser was not added: it would hide real clones in the command files.

Last-reviewed: 2026-12-22

# Four checks still read the command envelope with a greedy first-`{`-to-last-`}` match

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-22
- **Observed on**: closing `2026-12-05-bucket-e-clean-attempt-treated-as-collapse`, whose "not checked" list named them.
- **Status**: applied (2026-12-25; was: open)

## What happened

`re.search(r'\{.*\}', text, re.S)` takes everything from the first `{` to the last `}` in the output. A log line with a brace before or after the JSON envelope makes the match invalid JSON, and the check then reports a parse failure for a run that passed. It is in `scripts/dev/test-theme-roundtrip.sh`, `scripts/dev/test-lua-error-log.sh`, `scripts/dev/test-screenshot-diff.sh` and the mobile texture-guard step of `.github/workflows/build-and-test.yml`. No failure from it has been seen; this was found by reading.

## Concrete next action

Read the envelope the way the bucket-E step does since #2615 (scan for a JSON object that has the expected keys), from one shared helper in `scripts/dev/lib/`, with a bats case that puts a brace before and after the envelope. `test-theme-roundtrip.sh` is also edited by #2806, so start after that merges.

## Resolution

All four read the envelope through `scripts/dev/lib/cli_envelope.py`, which tries every `{"` as the start of an object and takes the last one that is an envelope, so an error printed after a result still fails the run. It did not have to wait for #2806, which changes other lines of `test-theme-roundtrip.sh`. `tests/bats/bucket_e_parse_counts.bats` covers the helper with braces on both sides, runs each driver's reader, and fails when a first-brace-to-last-brace parse comes back.

Last-reviewed: 2026-12-25

# The ledger's override-label projection drops `bugbot-out-of-band`

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-28
- **Observed on**: the merge-snapshot rows for PR #2559 and #2562. Both PRs carried `cr-out-of-band` and `bugbot-out-of-band`; the projection returned only `cr-out-of-band`. Again on 2026-11-29 for #2572 and #2574, corrected the same way.
- **Status**: applied (2026-12-22; was: open)

## What happened

`override_labels_csv` in `agent-layer/agents/scripts/core/safe-admin-merge.sh` keeps the labels listed in `merge_gates.override_labels` of the resolved config, plus a hardcoded fallback set. In the backfill run `MERGE_GATES_CONFIG_FILE` pointed at the host `project.config.json`, whose list has no `bugbot-out-of-band`. The fallback set has none either. The layer's own `project.config.json` does list it.

`postmortem-owed.sh` resolves the host list too, through `scripts/dev/project-config.sh`, with no fallback set. So for a merge with no snapshot row it does not see this label.

`merge-gates.sh` honours the label, and `safe-merge.sh` and `git-janitor.sh` build their rows with this projection, so their rows can lose a waiver. The two rows above were corrected by hand to match the labels on GitHub.

## Concrete next action

Add `bugbot-out-of-band` to the fallback set in `override_labels_csv` and to `merge_gates.override_labels` in the host `project.config.json`.

Bats coverage: a view carrying `bugbot-out-of-band` keeps it with the config unreadable and with a config that omits it. Also assert that every label the gate filter honours is in the fallback set, so the next new label cannot be dropped the same way.

## Resolution

Fixed in the agent-layer repo by its PR #50 (the fallback set) and by the host PR that adds `bugbot-out-of-band` to `merge_gates.override_labels`.

Last-reviewed: 2026-12-22

# A plan-lock claim does not name open PRs that already edit the claimed files

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-28
- **Observed on**: PR #2528, which opened on 2026-11-27 and by its merge on 2026-11-28 recorded waivers for two locks claimed that day over files it already edited, in the 2026-11-28 entry in [`postmortems.md`](../postmortems.md).
- **Status**: applied (2026-12-22; was: open)

## What happened

`lock-claim.sh` records a write set without asking which open PRs already change those files. The older PR learns of the claim when its own gate next judges it, and then needs a waiver or has to wait for work that started after it.

## Concrete next action

After a successful claim, list the open PRs whose changed files intersect the write set (`gh pr list --state open --json number,headRefName,files`), excluding the claiming branch, and print them as a WARN with the overlapping paths. Keep it advisory, and skip it with a notice when `gh` is unavailable.

Bats coverage: a fake `gh` reporting one open PR with an overlapping file yields the WARN and a zero exit; a disjoint one yields no output.

## Resolution

Fixed in the agent-layer repo by its PR #53: after a claim, `open-pr-overlap.sh` names open PRs that already edit the claimed files. It is advisory and has a 30 s total limit.

Last-reviewed: 2026-12-22

# `sort-applied-md.sh` treats an unknown flag as a normal run and rewrites `applied.md`

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-04
- **Observed on**: a read-only code-review agent reviewing PR #2589.
- **Status**: applied (2026-12-22; was: open)

## What happened

The reviewer ran `bash agent-layer/agents/scripts/core/sort-applied-md.sh --help` to read its usage. The script only checks `"${1:-}" = "--check"`, so `--help` fell through to the default mode and re-sorted `docs/self-improvement/categories/applied.md` in place. The agent noticed and restored the file with `git checkout`, so nothing shipped. A read-only reviewer should not be able to change the tree by asking a script for usage.

Other layer scripts may share the shape (a mutating default reached by any unrecognised argument). That was not audited.

## Concrete next action

- Make `sort-applied-md.sh` accept only no arguments or `--check`, print usage on `-h` / `--help` and exit 0, and exit 2 with usage on anything else. Add a bats case that runs it with `--help` and an unknown flag against a fixture and asserts the file is unchanged.
- Sweep `agent-layer/agents/scripts/core/*.sh` for scripts whose default mode writes files and that do not reject unknown arguments, and apply the same pattern.

## Resolution

Fixed in the agent-layer repo by its PR #53: five scripts that write by default print usage on `--help` and exit 2 on anything unknown, before doing anything.

Last-reviewed: 2026-12-22

# `historical-review-ledger-reconcile.sh` reads a shipped plan as a superseded finding

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-11
- **Observed on**: the 2026-12-11 reconcile in [`historical-review-findings.md`](../historical-review-findings.md), findings F72 (#2461) and F76, F77 (#2465).
- **Status**: applied (2026-12-22; was: open)

## What happened

The reconcile marked #2461 and #2465 `LIKELY-SUPERSEDED (fully superseded at develop)`. Both cite a plan under `docs/plans/active/` that has since moved to `docs/plans/shipped/`. The cited lines are unchanged in the shipped copies, so all three findings are still open.

Every one of the 67 open rows also carried `[dedup-hint: closed-issue/develop mention — verify]`. Each PR number appears somewhere on develop, so the hint was set on every row and told nothing apart.

## Why

The supersession probe is per PR, not per finding: the reconcile runs `historical-review-survivors.sh --pr <pr>` and reports `FULLY SUPERSEDED` when no line the PR introduced survives at develop. A path missing at develop counts as gone (`gone_paths`), and only renames inside the same commit are followed (`RENAME_ADDED`). A later plan archive (`git mv` from `active/` to `shipped/`) removes the path, so every line looks gone. The dedup hint comes from `finding-already-fixed.sh "<pr>" "#<pr>"`: a closed Issue that mentions the number, or any develop commit that changed the number of occurrences of `#<pr>` (`git log -S`). The batch that records a finding writes `#<pr>` into the findings ledger, so that commit alone sets the hint for every swept PR.

## Concrete next action

- In `historical-review-survivors.sh`, follow later renames when testing survival, for example by resolving the path with `git log --follow --name-only` from the PR's merge commit to develop, or by trying the other plan tiers for a `docs/plans/<tier>/<slug>.md` path.
- Exclude commits that touch only `docs/self-improvement/historical-review-findings.md` (and other self-improvement ledgers) from the `git log -S` probe, or drop the hint when it fires on every row.
- Add a bats case: a finding on a plan that moved `active/` → `shipped/` with the line unchanged stays `OPEN`.

## Resolution

Fixed in the agent-layer repo by its PR #53: survival follows a plan between tiers and a renamed file from the commit that moved it, and the `git log -S` probe leaves out the self-improvement ledgers.

Last-reviewed: 2026-12-22

# `test_doc_anchors.py` skips tier-less `docs/plans/<slug>.md § X` citations, so the section name in a plan cross-reference is never checked

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-04
- **Observed on**: the DX12 readback plan's `docs/plans/dx12-standalone-win-arm64.md § …` citations (Smatchet#2389), where a wrong section name sat unchecked through several review rounds.
- **Status**: applied (2026-12-22; was: open)

## What happened

`agent-layer/docs/agent-rules/process-rules.md` § Archive on revision requires plan cross-references in the tier-less form `docs/plans/<slug>.md`, so a plan can move between active, shipped and deferred without a reference sweep. `test-markdown-links.sh` resolves that form to whichever tier holds the file (`plan_tierless_target`). `test_doc_anchors.py` does not: a tier-less path names no existing file, so the citation is counted under "Skipped (path names no existing file)" (48 in Smatchet today), and its section name is never checked. A wrong section therefore passes, and so does a dangling plan path.

## Concrete next action

In the layer, teach `cited_files` in `agents/scripts/core/test_doc_anchors.py` the same tier resolution as `test-markdown-links.sh` (`docs/plans/<slug>.md` → the first of `active/`, `shipped/`, `deferred/` that holds `<slug>.md`), with bats cases for a good and a broken tier-less citation. Then add a WARN, delta-scoped to changed lines, for a citation whose path resolves to no file at all, so a typo in the path is reported instead of skipped.

## Resolution

Fixed in the agent-layer repo by its PR #52: a tier-less plan citation is resolved in `active/`, `shipped/` or `deferred/`, and an added citation of a plan that exists nowhere gets a warning.

Last-reviewed: 2026-12-22

# The review ack's fingerprint covers only the first-party C++ diff, so a post-review edit to a gate script, workflow, doc or the layer pin leaves the ack fresh

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-04
- **Observed on**: Smatchet#2389. After the code-review gate's High finding, `scripts/dev/check-layer-pin.sh` changed, and the recorded fingerprint (`a3377c35…`) did not move.
- **Status**: applied (2026-12-22; was: open)

## What happened

`ra_fingerprint` in `agent-layer/agents/scripts/core/lib/review-ack.sh` hashes `git diff -- "${RA_CPP_GLOBS[@]}"` only (`Source/Core`, `Source/Plugins`, `Source/Standalone`, `tests`), in both staged and branch mode. `.review-findings.json` and `.review-ack` are pinned to that hash, so an edit made after the review to any other file still matches the ack:

- a gate or hook script;
- a CI workflow;
- `project.config.json`;
- the `agent-layer` gitlink, which swaps every gate script at once;
- docs.

`record-review-verdict.sh` and `pre-ship.sh --ack-review` then accept the stale review. Here the edit was the reviewed fix, so no harm was done, but nothing distinguished it from an unreviewed change.

## Concrete next action

In the layer, add a second component to the fingerprint: a hash of the non-C++ diff over the review-enforcement surface (`RA_ENFORCEMENT_GLOBS`, which already lists those paths), or of the whole diff. `.review-findings.json` and the ack then go stale on any post-review edit there. Keep the C++-only "substantive" test as it is, since it decides whether proof is required at all. Add bats cases for both: an edit to `scripts/dev/*.sh` after the ack must refuse the verdict, and an edit to a doc outside the surface must not, if the whole-diff variant is not chosen. Until then, document in `agents/core/code-review.md` § Gate artifacts that only the C++ diff is pinned.

## Resolution

Fixed in the agent-layer repo by its PR #51: the fingerprint also covers the review-enforcement files, so an edit there after the review makes the ack stale.

Last-reviewed: 2026-12-22

# The review gates never read `.review-findings.json` `outcome`, so a partial review can still open the push gate

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-04
- **Observed on**: the gate review of the layer's code-review prompt fix that came out of the code-review eval (pre-#18 prompt against the thinned one).
- **Status**: applied (2026-12-22; was: open)

## What happened

The layer's code-review prompt now forbids recording the ack or writing the review artifact when a review ended `partial` because it skipped a Read-first criterion (the skill, the checklist, a touched leaf). Only the prompt enforces that. The layer's `record-review-verdict.sh` and the host's `scripts/dev/pre-ship.sh --ack-review` read the artifact through one shared parser, `ra_findings_fingerprint` in `agent-layer/agents/scripts/core/lib/review-ack.sh`; it checks the fingerprint against the diff and never reads anything else. A reviewer that skips the criteria and writes the artifact anyway opens the push gate exactly as a full review does. The eval measured that skip in 6/16 trials of the thinned prompt.

## Concrete next action

A two-repo change. In the layer: have the code-review prompt write a `criteria_skipped` list (empty when every Read-first criterion was applied) into the artifact, add an `ra_findings_criteria_skipped` reader beside `ra_findings_fingerprint` in `lib/review-ack.sh`, and have `record-review-verdict.sh` refuse a substantive diff whose list is non-empty, naming the skipped criteria. Key on that field, not on `outcome`: a review can end `partial` for other reasons (a missing analyzer) and still be a valid gate review. Accept a missing field for one release with a WARN so older artifacts do not wedge. Then, in the host, pin the layer and call the same reader from `scripts/dev/pre-ship.sh --ack-review`. Add bats cases for an empty list, a non-empty list and a missing field.

## Resolution

Fixed in the agent-layer repo by its PR #51 (the `criteria_skipped` list, its reader and `record-review-verdict.sh`) and by the host PR that makes `pre-ship.sh --ack-review` read it. A missing list is only a warning for now.

Last-reviewed: 2026-12-22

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

# The subagent-eval runner never checks out the case's `repoRef`, so a prompt that delegates its criteria to repo files is measured without them

- **Category**: tooling
- **Priority**: P1
- **Date**: 2026-11-04
- **Observed on**: the code-review eval of the pre-#18 prompt against the thinned one (the-unwilling-agentic-bunch#18 → Smatchet#2385).
- **Status**: applied (2026-12-22; was: open)

## What happened

`scripts/dev/agent-eval-run.sh` runs the harness exe in the caller's working directory. It exports `SMATCHET_AGENT_PROMPT_ROOT` for the prompt, but it never checks out the case's `repoRef`, and it provides neither the host docs nor the `agent-layer/` of the side under test. The thinned code-review prompt moved its review criteria into "Read first" files (the adversarial-code-review skill and the checklist named by `docs.review_checklist`). In a plain historical checkout those files are missing or from another era, so the eval measures a different prompt than production runs. The checkout era also has to match the side: the pre-#18 prompt with today's docs, or the reverse, mixes eras.

The eval worked around this with a scratch overlay script. For each (side, case) it created a detached worktree at `repoRef`, overlaid that side's `AGENTS.md`, `CONTEXT-MAP.md`, `project.config.json`, `docs/guides/**` and leaf `AGENTS.md` files, extracted the side's layer pin at `agent-layer/`, and hid the overlay from `git status` (assume-unchanged plus a per-checkout excludes file). Runs 1 and 2, before the overlay, gave results that the production-faithful runs 3 and 4 did not reproduce.

## Concrete next action

Add `--checkout=<era-host-commit>` to `agent-eval-run.sh`. It creates a detached worktree at the case's `repoRef`, overlays the docs listed above from the era commit, extracts that commit's `agent-layer` gitlink at `agent-layer/`, hides the overlay from git, runs the trials with that worktree as the exe's working directory, and removes the worktree on exit. Record the era commit and layer pin in `runMeta`. Make it the default when the case has a `repoRef`, with the `--prompt-root` worktree's HEAD as the era commit, and document in `agent-layer/docs/agent-rules/subagent-eval.md` (the two-worktree recipe) that base and head each need their own era.

## Resolution

`scripts/dev/agent-eval-run.sh` runs each live trial in a throwaway repository at the case's `repoRef`, whose history ends there, with the rule docs and the `agent-layer/` mount taken from the `--prompt-root` side. `--checkout=<commit>|none` overrides it, and `runMeta.eraCommit` / `runMeta.layerPin` record what was used. `agent_eval_run.bats` covers it with stub harnesses. The recipe in `subagent-eval.md` is updated by the agent-layer repo's PR #53. No live model run was made, so existing scores were not re-measured. `cr-reads-as-empty-user-catalog.json` names a commit that a normal clone lacks: fetch it first, or the runner stops and says so.

Last-reviewed: 2026-12-22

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

- 2026-11-02 · orchestrator · [test] · P3 — CR finding gate bats tests decide verdicts with a copy of the action's shell logic

  `tests/bats/cr_finding_gate.bats` runs the jq stages it extracts from
  `.github/actions/cr-finding-gate/action.yml` (check-run selection, the `coderabbitai` app filter, the
  status/conclusion to `cr_ctx` mapping). The step after that is not extracted: `verdict()` re-implements the
  SKIPPED to SUCCESS rewrite and decide()'s pass / fail / retry branches with its own `case`. A regression in
  the action's shell decision can leave every check-run test green. The SKIPPED-rewrite and GraphQL-query
  tests are literal greps. The model has drifted before: the `verdict()` comment records it diverged from
  decide() until the manual-review arm was added. Raised by CodeRabbit on #2379 (Trivial, heavy lift),
  declined there as out of that fix's scope.

  Concrete next actions:
  1. Move decide()'s `cr_ctx` / `cr_desc` decision block into a sourced helper script that both the action
     and the bats suite call, then delete `verdict()`'s copy.
  2. Or add an execution test that runs the action's real step body against stubbed `gh api graphql`
     responses built from a recorded `statusCheckRollup` payload, covering SKIPPED (must not pass),
     SUCCESS and FAILURE.

  Status: applied
  Last-reviewed: 2026-11-02

Applied 2026-12-22. `verdict()` in `tests/bats/cr_finding_gate.bats` no longer decides anything. It runs the real `decide()`, extracted from the action with `gh` and `post` stubbed, and names what it posted. An outcome it does not know prints as `unmapped`. Checked by mutation: dropping the SKIPPED rewrite's manual-review text, or turning the FAILURE arm into a pass, now fails the check-run tests. The action did not change.

# Three of the four code-review eval cases carry a diff with no `+`/`-` lines, so "introduced by this diff" is undecidable

- **Category**: test
- **Priority**: P2
- **Date**: 2026-11-04
- **Observed on**: the code-review eval of the pre-#18 prompt against the thinned one (the-unwilling-agentic-bunch#18 → Smatchet#2385).
- **Status**: applied

## What happened

The `diff` field of `tests/agent-eval/code-review/cr-dpapi-secret-loss.json`, `cr-env-cred-routing.json` and `cr-recentlru-false-positive.json` holds only context lines: zero added or removed lines. Only `cr-reads-as-empty-user-catalog.json` has a real diff (50 changed lines). The review method tells the agent to report bugs the change introduces and to drop pre-existing ones, so on a context-only diff a correct reviewer may legitimately demote the seeded defect. One trial did exactly that on dpapi: it found the erase-before-encrypt bug and filed it as info, "pre-existing, not introduced by this diff". The grade then depends on how the agent reads an ill-formed case, not on review quality.

## Concrete next action

Regenerate each of the three diffs so the seeded lines appear as `+` lines. The commit each case's `description` names is the fix, not the introducer, so `git show` of it prints the seeded lines as `-` lines. For dpapi and env-cred use the introducing commit `cd66e28c` (#357; `git show cd66e28c -- Source_Core/src/ConfigManager.cpp`) or the reverse of the fix (`git diff c76256de c76256de^ -- Source_Core/src/ConfigManager.cpp`); for recentlru use the reverse of the cleanup (`git diff 42aecd27 42aecd27^ -- <file>`). Then add a check to `tests/agent-eval/validate_schema.py` that a case whose `referenceOutcome` expects findings has at least one `+`/`-` line in its diff. A no-defect case such as recentlru keeps a real diff too, since the false-positive bait should be in changed code.

Applied 2026-12-22. All three cases carry real diffs. dpapi uses the Windows persist hunk of cd66e28c. env-cred uses the hunk of 923f0e0d that added the two mappers, renumbered to repoRef; the reverse of the fix was not used because its removed comments state the answer. recentlru uses the reverse of the 42aecd27 loop hunk. `validate_schema.py` rejects a case whose inline diff has no added or removed line, no-defect cases included.

# 31 `test-ui-*.sh` drivers capture the exe output with a plain `$(...)`, which can wedge on a `--spawn` child

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-05
- **Observed on**: resolving `2026-11-29-ui-test-drivers-do-not-guard-counts-as-integers` (PR #2616), which fixed the integer guard only and left the capture swap as this follow-up.
- **Status**: applied (2026-12-25; was: open)

## What happened

Of the drivers under `scripts/dev/test-ui-*.sh` that run `"$EXE" cmd ui_test.run`, 31 capture the output with `RAW_OUTPUT="$("$EXE" cmd ui_test.run ... 2>&1 || true)"`. When the `--spawn` grandchild inherits the pipe and outlives the CLI, the `$(...)` waits for EOF and the driver hangs forever, with no wall-clock bound. `ui_test_capture` in `scripts/dev/lib/ui-test-driver.sh` avoids this (output goes to a temp file, `timeout -k5`, stdin from `/dev/null`) and only 3 drivers use it today.

## Concrete next action

Switch the 31 plain-`$(...)` drivers to `ui_test_capture <secs> "$EXE" cmd ui_test.run ...` and read `UI_TEST_OUTPUT`. Report `ui_test_timed_out` as a FAILED row, as the 3 migrated drivers do. The swap changes timeout semantics across the fleet, so pick one generous default (the retry-loop drivers need a per-attempt bound) and keep it overridable by env var. Add a bats ratchet in `tests/bats/ui_driver_filters.bats` that reds on a driver launching `"$EXE"` through `$(...)`, mirroring the count-guard ratchet from #2616, and a stub-exe case that holds the pipe open.

## Resolution

Landed on develop with PR #3081, which carries #2806. All 42 `test-ui-*.sh` drivers that call `ui_test.run` launch it through `ui_test_capture` or `ui_test_capture_or_fail`, and none uses a plain `$(...)`. A run killed at its limit prints `Passed: 0  Failed: 1` and exits 1. Most drivers default to 240 s, set by `UI_TEST_TIMEOUT`.

`tests/bats/bucket_e_attempt_bound.bats` reds on a workflow or script that captures a `--spawn` run through a pipe. `tests/bats/ui_test_driver_lib.bats` covers a grandchild that holds the pipe open, and runs every `ui_test_capture_or_fail` driver against a hung stub. The other 17 drivers were run by hand against a hung stub on be379aca8, and each reported a failed row.

Last-reviewed: 2026-12-25

# The Whisper autosend scenario driver can hang, and fails on the shared profile

- **Category**: test
- **Priority**: P2
- **Date**: 2026-11-26
- **Observed on**: PR #2496 (input UX Wave 2 leftover, one dictation reload drain), local verification.
- **Status**: applied

## What happened

`scripts/dev/test-whisper-ai-assistant-autosend.sh` first probes `Smatchet.exe cmd commands.list --spawn` to see whether `whisper.status` is registered. On the developer's machine it ran against the default user-data profile, which other sessions' instances share, and failed in two ways:

- One run hung for 1 h 45 min. The ephemeral child (`--ephemeral --mcp-port …`) listened on its port and wrote nothing to its spawn log. The probe has no timeout, so the script waited until the child was killed. It then printed `SKIP: whisper.status not registered (SMATCHET_WITH_WHISPER=OFF)`, although Whisper was compiled in.
- Later runs failed fast: `--spawn: ephemeral instance rejected the MCP auth token (HTTP 401) — spawn token handshake failed.`, again reported as the Whisper-OFF SKIP.

With `SMATCHET_USER_DATA` set to a fresh directory the scenario passed 7/7. The bucket-E drivers do not hit this, because `scripts/dev/lib/ui-test-driver.sh` isolates the profile. This scenario driver does not source it.

A probe failure is reported as "Whisper is off" and exits 0, so on a machine where the probe breaks the scenario never runs and still looks green.

## Concrete next action

- Isolate the profile the way the bucket-E drivers do: a throwaway `SMATCHET_USER_DATA` and `SMATCHET_UPDATE_CHECK=0`, from the shared preamble if it fits.
- Put a timeout on the probe and on the `scenario.run --spawn` call.
- Tell a failed probe (non-zero exit, `"ok":false`, or a timeout) apart from a probe that answered without `whisper.status`. Only the second is a SKIP; the first is a FAIL.
- Check `scripts/dev/test-whisper-roundtrip.sh`, which uses the same probe shape.

Applied 2026-12-22. `ui_test_probe` in `scripts/dev/lib/ui-test-driver.sh` tells found, absent and no answer apart. `test-whisper-ai-assistant-autosend.sh`, `test-whisper-roundtrip.sh` and `test-ai-assistant.sh` (same probe shape) use it with a throwaway profile, a 60 s probe timeout and a 180 s run timeout. No answer is a FAIL; only an answer without the feature is a SKIP. Covered by `tests/bats/ui_test_driver_lib.bats`.

# `ubuntu-latest` flipped to 26.04 and reddened every Mobile lane for ~a day; lanes pinned to `ubuntu-24.04` until ported

- **Category**: infra
- **Priority**: P2
- **Date**: 2026-11-19
- **Observed on**: PR runs from 2026-11-18T17:18Z onward (first red 44357118897; last green 44321778430, 2026-11-18T14:12Z) — `Mobile — POSIX core compile gate (Linux clang)`, `Mobile — Android NDK arm64-v8a (.so configure+link)`, `Mobile — Android emulator smoke (x86_64, boot APK + first frame)` red on every PR; develop pushes skip these lanes, so develop's own runs stayed green and showed nothing.
- **Status**: applied 2026-12-22 — ported. (1) The cpr `<cstdint>` patch was already on develop (#2453). The NDK link flags came from the host's `openssl.pc`, not from CMake 4: `FindOpenSSL` appends the static libraries pkg-config lists there, on CMake 3.28 and 4.5 alike (reproduced locally with a stub `.pc`: `zstd;:libjitterentropy.a` on `OpenSSL::Crypto`). The Android branch of `smatchet_prepare_cpr` now points pkg-config at the target OpenSSL only; the `CMAKE_DISABLE_FIND_PACKAGE_PkgConfig` candidate below fails on CMake before 3.31. No image component was added to the cache keys: the OpenSSL entry is NDK output, and Ninja rebuilds whatever the FetchContent entry carries because `build/` is not cached. (2) The lanes name `ubuntu-26.04` explicitly instead of following `ubuntu-latest`. (3) With an explicit image the lanes no longer move without a commit, so no scheduled develop run was added

## What happened

The job logs' `Image:` line moved from `ubuntu-24.04` (image 20261111.127.1; CMake 3.31, host clang 18, perl 5.38) to `ubuntu-26.04` (image 20261111.196.1; CMake 4.4, host clang 21, perl 5.40; the NDK lanes use NDK clang 17 on both) between those two runs, with no repo commit involved. Two independent breaks:

1. **POSIX lane:** bundled cpr 1.9.2 `include/cpr/callback.h:15` fails with `unknown type name 'intptr_t'` — the header never includes `<cstdint>` and the 26.04 libstdc++ no longer pulls it in transitively. Fix on the port: add `<cstdint>` through `smatchet_patch_cpr_after_fetch` (`cmake/SmatchetThirdParty.cmake`), which already patches `body.h` the same way (`smatchet_patch_or_die`).
2. **NDK / APK / emulator lanes:** the link of `libSmatchetMobile.so` fails with `ld.lld: error: unable to find library -l:libjitterentropy.a` and `-lzstd`. Those are host (26.04 OpenSSL) link flags; with CMake 4.4 the configure log also shows `Looking for dlopen in dl;-pthread;OpenSSL::SSL;OpenSSL::Crypto - not found` (found on 3.31.6) and a newly found `libz`. Working hypothesis, unverified: CMake 4's FindOpenSSL pulls static link deps from the host `openssl.pc` via pkg-config. Candidate fix to try on the port: `-DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON` (or `PKG_CONFIG_LIBDIR=${OPENSSL_PREFIX}/lib/pkgconfig`) in the Android configure step.

## Concrete next action

1. Reproduce both on a `ubuntu-26.04` runner (a branch with `runs-on: ubuntu-26.04` on the pinned jobs), apply the two fixes above, then drop the pins in `build-and-test.yml` (`mobile-posix-core-check`, `mobile-android-ndk`, `mobile-android-apk`), `mobile-emulator-smoke.yml`, and the two sibling lanes that build the same `posix-core-check` preset and were pinned preemptively: `monkey-nightly.yml` and `linear-live-smoke.yml`. When doing so, add `${{ env.ImageOS }}` to the OpenSSL/FetchContent cache keys (they carry no image component today, so a 24.04-built cache would restore on 26.04 and could mask the pkg-config question).
2. Decide whether Mobile lanes should stay pinned to an explicit LTS image permanently (24.04 is supported to 2029); the Windows x64 lanes already pin `windows-2022` for the same reason.
3. The three `build-and-test.yml` Mobile lanes skip on develop pushes, so a runner-image regression is invisible until a PR touches them; consider a scheduled develop run of these lanes.

Same class (hosted image moved with no introducing commit): [`2026-10-05-runner-image-toolset-change-reds-a-push-only-lane.md`](infra/2026-10-05-runner-image-toolset-change-reds-a-push-only-lane.md).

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

# OfflineConflictModalPanes reports a pass with every case skipped

- **Category**: test
- **Priority**: P2
- **Date**: 2026-11-27
- **Observed on**: a Linux bucket-E run for the dialog-contract Esc-sites follow-up (`ui_test.run --name=OfflineConflictModalPanes --spawn`).
- **Status**: applied (2026-12-22)

## What happened

`tests/ui/offline_conflict_modal_panes.test.cpp` (`EnterConflictHost`) logs `SKIP: SMATCHET_UITEST_WITH_LOCAL_CACHE not set …` and returns when the local-cache opt-in is missing. The test engine counts a case that returns early as passed, so a run without the variable reports `passed 19 / failed 0` while no case touched the resolver. A first baseline and a mutation run both read as green or as "survived" for that reason; the group only executed once `SMATCHET_UITEST_WITH_LOCAL_CACHE=1` was exported.

Nothing in the result says a case skipped: the count of skipped cases is only in the per-test log, which the spawn driver does not print.

## Concrete next action

- Make the skip visible in the result: either fail the case when a required env variable is missing and the run is not under the software-GL carve-out, or have the driver (`scripts/dev/test-ui-*.sh`, `scripts/dev/lib/ui-test-driver.sh`) count `SKIP:` lines in the spawn log and print `skipped N` next to the pass count.
- Export `SMATCHET_UITEST_WITH_LOCAL_CACHE=1` in whichever driver runs this group, so a local run covers the resolver by default. Half done 2026-11-27: `scripts/dev/test-ui-offline-conflict-modal.sh` runs the group with the variable set (20/20 locally). It is not in CI yet: two cases fail deterministically under Mesa in the `bucket-e-jira-fixture-mesa-gl` job (`test/2026-11-27-conflict-modal-panes-two-cases-fail-under-mesa.md`), so the driver joins that job's hard-gate loop once those are fixed. The two other actions stay open.
- Check the other groups that begin with a `SKIP:` guard (`data_dependent_windows_smoke.test.cpp` uses the same variable) for the same fail-open shape.

## Progress 2026-11-28

`test-ui-offline-conflict-modal.sh` exports `SMATCHET_UITEST_REQUIRE_LOCAL_CACHE=1`, and `EnterConflictHost` then fails the case (`IM_ERRORF`, "required gate missing") instead of skipping when `SMATCHET_UITEST_WITH_LOCAL_CACHE` is missing. The shared result envelope is unchanged; a driver-level `skipped N` count stays a separate action.

Applied 2026-12-22. The generic part is done for every driver: a run in which every case skipped fails, and the result carries a `skipped` count (`UiTestOutcomeFormat`, `UiTestScenario`, `scripts/dev/lib/ui-test-driver.sh`). `DataDependentWindowsSmoke` is covered by the same rule. The driver now also runs in CI.

# Two OfflineConflictModalPanes cases fail under Mesa in CI

- **Category**: test
- **Priority**: P2
- **Date**: 2026-11-27
- **Observed on**: the `Bucket-E Jira fixture-backend (Mesa GL, hard)` job of PR #2531 (run 46066840748), driver `scripts/dev/test-ui-offline-conflict-modal.sh`, both attempts.
- **Status**: applied (2026-12-22)

## What happened

With `SMATCHET_UITEST_WITH_LOCAL_CACHE=1` the group runs for real. Locally (hardware GL, Windows) all 20 cases pass. On the Windows llvmpipe runner 18 of 20 pass and the same two fail on both attempts:

- `Text_CancelKeepsWhatWasTyped`: the `Cancel` click lands while a toast window (`##toast_hit_1`) covers it — the engine logs `Failed to move window '##toast_hit_1'! While trying to make space to click … over window 'ResolveMergeConflict'` and `Window 'ResolveMergeConflict' is not active (after aiming)`. The reopen succeeds, but the typed draft is not restored (`SmatchetOfflineConflictDraftRestoredForTest()` false; the text is the untouched conflict instead of `X` + conflict).
- `ConflictRow_ClickAndSpaceDoNotOpen`: `ItemClick '**/Conflict'` cannot hover the row — hovered id is 0 in `Smatchet - Active Project` although the row is found at the targeted position.

Both point at window state the driver does not control: the wrapped `test-ui-jira-deterministic-backend.sh` starts an unseeded profile (a fresh profile's toasts, and possibly its first-run banners, stay up; the log shows only the toast), unlike the `--seed` click-driving siblings. Whether the draft-not-restored result is only a consequence of the misdirected click, or a real Cancel-path bug when the modal is not the active window, is not established.

## Concrete next action

- Run the group under Mesa locally or in a scratch CI run with the profile seeded (or toasts dismissed before each case) and see whether both cases pass.
- If `Text_CancelKeepsWhatWasTyped` still fails with the modal not active, treat it as a product bug (Cancel through an inactive modal loses the draft) and file a GitHub Issue.
- Then add `test-ui-offline-conflict-modal` to the hard-gate loop of the `bucket-e-jira-fixture-mesa-gl` job.

## Progress 2026-11-28

- `Text_CancelKeepsWhatWasTyped`: root cause found, and it was a product bug. The engine moves the covering toast with `WindowMove` → `WindowFocus` → `ImGui::FocusWindow(toast)`, which runs `ClosePopupsOverWindow` and closes the resolver without Cancel, so the typed draft was dropped. The product's own `SetWindowFocus` (MCP `pane.focus` / `pane.next` / `pane.prev`) closes it the same way. `DrawOfflineConflictModal` now keeps the draft on the open-to-closed transition; the new case `Text_ClosedFromOutsideKeepsWhatWasTyped` covers both paths. `RunKeyboardCase` dismisses live toasts before each case.
- `ConflictRow_ClickAndSpaceDoNotOpen`: not fixed. The case now logs `row-diag` lines (row and window rects, the host clip and scroll, and every window under the aim point with the reason the hover search passes over it) so the next CI run names the cause. The CI log points at geometry, not a held ActiveId: the hovered window is the root host, not the table child.

Applied 2026-12-22. Root cause of the open case: the CI desktop is 1024 pixels wide, and the conflict row spans every column of the table, scrolled-out ones too. `ItemClick` aims at the middle of that rect, which in a narrow window lies to the right of the table, over the host window. Reproduced on Linux by forcing a 1024x720 window (1 of 21 failed, the same case); the case now clicks the visible part of the row and passes there. `test-ui-offline-conflict-modal` is in the hard-gate loop of the `bucket-e-jira-fixture-mesa-gl` job. The same narrow window showed that `DiscardChangesConfirm_MouseClickOnCancelWorks` could click through a toast; it now dismisses toasts first.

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

- 2026-12-11 · input-ux-prefs-remainders · [debt] · P3 — After "Skip for now", tracker hotkeys still fire although their menu items are greyed out

Details:
"Skip for now (read-only)" (INPUT_UX_AUDIT #83) lifts the first-run menu lock for the session but leaves
`BackendHasBeenReachable` false, so `SmatchetUI_MainMenu.cpp` greys out Open Project View, Import Issues,
Bulk Import and MCP Server. Their shortcuts (Ctrl+O, Ctrl+Shift+I, Ctrl+Shift+K) still go through
`dispatchKeybindings` in `SmatchetUI.cpp` to the registry commands, which do not check reachability; only
`ui.command_palette` gates itself. Before the skip the gap existed too, but the forced Preferences window hid it.

Fix: gate the same commands in the dispatcher (or in the commands' own enable predicate) on the reachability flag
the menu reads, so a hotkey and its menu item agree. Found by the code review of the first-run PR.

Status: applied (2026-12-22; was: open)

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

# A checklist severity row whose scope or exception lives only in its `§` section is misread by the code-review row walk

- **Category**: process
- **Priority**: P2
- **Date**: 2026-11-04
- **Observed on**: Smatchet#2393. That PR pairs the empty-cache checklist row with layer the-unwilling-agentic-bunch#20, which makes the code-review agent walk the checklist's severity rows.
- **Status**: applied — 2026-12-22, option 1, the-unwilling-agentic-bunch#56: step 4 of the `code-review` agent counts the section a row cites as part of the row. The code-review eval was not re-run: it needs live models.

## What happened

Layer `agent-layer/agents/core/code-review.md` (version 10), process step 4, walks each row of the checklist's `## Severity in this project` table against the lines the diff adds, changes or removes. A matched row is a finding "unless the row's own text names an exception". Two rows of `docs/guides/review-checklist.md` kept part of their rule only in the section their `(§ …)` points to:

- **The empty-cache High row** had lost its "unless intended and stated" exception. That was one cause the code-review eval found; the other was reviewers skipping the Read-first files.
- **The human-eyes verification Critical row** kept both its scope and its exception in § Verification residue. The scope is the test plan, PR body and linked plan, which are not diff lines. The exception is a bucket-E follow-up already tracked in the backlog.

Read literally, the walk then files a false Critical on the tracked bucket-E case, which blocks the ack, or it falsely clears a residue that sits only in the PR body. Smatchet#2393 moved both rows' scope and exception inline. Nothing stops the next new row from repeating the pattern.

## Concrete next action

Pick one of these:

1. **Change the layer** (`agents/core/code-review.md` step 4): a row includes the section its `(§ …)` names. That removes the inline-duplication pressure.
2. **Add a host doc gate** that fails a severity-table row which cites a `§` section whose body states an exception ("Exception:", "unless") the row text lacks.

Option 1 is the smaller change. Re-run the code-review eval's catalog case afterwards, because the eval measured the inline-row form.

# A Perf PR-fast re-run was in flight when #2450 merged and failed after the merge

- **Category**: process
- **Priority**: P2
- **Date**: 2026-11-21
- **Observed on**: PR #2450 (merged 2026-11-20T21:41:34Z as `934601455`), in the 2026-11-21 entry in [`postmortems.md`](../postmortems.md)
- **Status**: applied — 2026-12-22, no gate change needed. The failing step of job 136586334932 was the `concurrent-sync` scenario: `FAIL: warmup scenario.run did not produce …`, with "No regressions" in its table, so it was a harness failure and not a perf regression. The re-run started 86 seconds before the merge while an earlier run on the same head had passed. #2708 since moved the spawn output out of the pipe that hid the cause, and `All checks green (block-on-any-red)` waits for in-flight checks.

## What happened

`Perf PR-fast (windows-2022)` on #2450's merged head `dbd2e073e` has three runs. Two passed (02:47Z and 10:57Z). The third is a re-run of the 10:57Z run (run 44723562221): it started at 21:40:32Z, one minute before the merge, and finished `FAILURE` at 22:02:38Z, 21 minutes after it. The `postmortem-owed` nudge flagged `red-check: Perf PR-fast (windows-2022)`. The failing step was not identified: the tail of the failed-step log shows only checkout cleanup.

## Why

Unknown. Two readings fit: the merge poller read the rollup before the re-run replaced the earlier success, or the poller saw the re-run as pending and a path that does not wait for pending checks merged. The row in `merge-snapshots.jsonl` is `BACKFILLED` with `redChecks: []`, so the ledger cannot tell them apart (ADR-0017: backfilled projections are read from the live rollup after the merge).

## Proposed fix

1. Read the failed step of run 44723562221 (job 136586334932) and decide whether the failure is real or a runner flake.
2. Find out who started the 21:40Z re-run and why, and which merge path ran at 21:41Z.
3. If a re-run can start between the last poll and the merge, make the merge call re-read the rollup (the `--match-head-commit` guard does not cover a re-run on the same head).

# An autonomous merge that lands late loses its `approval` stamp on the backfilled merge row

- **Category**: infra
- **Priority**: P3
- **Date**: 2026-12-14
- **Observed on**: CodeRabbit on alexandrosk0/Smatchet#2721 (thread on the `agent-layer` pointer), deferred from that PR as a heavy lift.
- **Status**: applied — 2026-12-22, the-unwilling-agentic-bunch#55: `git-janitor.sh` stamps `approval: autonomous` on a backfilled row from a `merge` grant for that PR logged within the day before the merge; bats covers it.

## What happens

With autonomous mode on, `safe-merge.sh` exports `SNAPSHOT_APPROVAL=autonomous` and logs a `merge` grant before it arms the merge. It then waits about 120 seconds for the merge to land and writes the merge row. If the merge lands after that wait, the script exits without writing a row. A later `git-janitor.sh` backfill writes the row instead, but it runs in a different process that never saw `SNAPSHOT_APPROVAL`, so the row has no `approval` field. `merge-snapshot-append.sh`'s idempotency guard then stops any later correction.

The audit trail itself survives: the `merge` grant row in `docs/self-improvement/autonomy-grants.jsonl` is written before the arm and names the PR. Only the convenience stamp on the merge row is lost. `AI_POLICY.md` and `autonomy-mode.md` already say a missing `approval` field is not proof of a human approval.

## Concrete next action

1. When the janitor backfills a merge row, look up a `merge` grant for the same PR in the grants ledger and set `approval: autonomous` from it. Alternatively, persist the approval next to the merge obligation that `safe-merge.sh` already files.
2. Add a bats case: arm under autonomy, let the merge land after the wait, backfill, and assert that the row carries `approval`.

# The annotate checked settings fields have no bucket-E case

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-18
- **Observed on**: review of the tolerant-parsing branch (`docs/plans/input-ux-w2-tolerant-parsing.md`, § Deviations) after it merged the shared text field.
- **Status**: applied (2026-12-22)

## What happened

`DrawCheckedSettingField` in `Source/Core/src/Ui/AnnotateAnalysisUi_Preferences.cpp` saves the p4 / p4vc executable and the AI chat URL only when the edit ends on text the normaliser accepts, writes back the cleaned form ("Copy as path" quotes removed), and shows the reason under the field otherwise. The normalisers and `TrackerInputNormalise::AcceptedOr` are unit-tested, but nothing drives the field itself: a regression in the commit path (saving refused text, or not writing back the cleaned form) would pass every test.

## Concrete next action

Add `TolerantParse` cases in `tests/ui/tolerant_parse_inline_error.test.cpp` that open Preferences > Connections > Perforce, type `"C:\Perforce\p4.exe"` with quotes and press Enter (field shows the unquoted path, config saved once), then type a folder path and click away (inline error shown, config keeps the previous path).

Applied 2026-12-22. `TolerantParse/PerforcePathField_CleansQuotesAndRefusesAFolder` in `tests/ui/tolerant_parse_inline_error.test.cpp` types a quoted path (the field and the saved config hold it unquoted) and then a folder (reason shown, old path kept after clicking away). The p4vc and AI chat URL fields use the same function and have no case of their own.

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

# P4 path rows: review leftovers (debt)

**Priority:** P3 · **Filed:** 2026-12-11 · **Source:** code review of the p4/p4vc path-row change (INPUT_UX_AUDIT #82/#128)

The Perforce executable rows in Preferences now have Browse, an existence check and a worker-run `p4 -V`. The review's Mediums were fixed (latch cleared on a failed launch or a throwing check; no probe for the unset default; only a file named `p4` is run). Left over:

- **Browse side effects.** The Win32 open-file handler saves the picked folder as `cfg.LastImportDirectory`, so the next attachment picker opens in the Perforce folder; the dialog also opens with no initial folder instead of the current executable's folder.
- **Verdict vs field.** The verdict line describes the saved value; while the field holds an unsaved edit or a parse error it can disagree. Hide it when the field text differs from the saved value.
- **`gen` is dead.** No new check starts while one is in flight, so the generation check never discards a result. Drop it, or let a value change start a new check and keep `gen` to discard the stale one.
- **Probe timeout.** A file named `p4` that hangs still holds "Checking..." (and app exit) for `P4ProcessTimeoutMs` (120 s). A short probe timeout needs a `timeoutMs` parameter on `P4RunCommand` (keeping the single spawn site).
- **Localization.** "Browse..." and "Checking..." have no catalog entries (neighbouring row labels have none either).

Status: applied (2026-12-22; was: open; the two missing catalog rows wait with the others in `2026-12-11-shortcut-capture-follow-ups`)

# A hung bucket-E attempt outlives its `timeout 520` and burns the whole 50-minute job

- **Category**: infra
- **Priority**: P2
- **Date**: 2026-12-11
- **Observed on**: alexandrosk0/Smatchet#2705, `Bucket-E UI tests (Mesa headless GL)` job 149856950053 (run 48745446533). Attempt 1/3 started at 09:01:43Z and printed nothing more until the job was cancelled at its 50-minute cap (09:38:39Z), about 37 minutes later. The post-job cleanup then logged `Terminate orphan process: pid (3580) (Smatchet)`. The PR touched no C++, UI or Windows code; the one re-run passed in normal time.
- **Status**: applied. CI capture to a file with a reap and a log line at the bound (#2708); the `--spawn` child inherits only its own stdio (#2709, `tests/Core/ChildProcessSpawn.test.cpp`); 2026-12-22: every remaining `$(…)` capture of a `--spawn` run under `scripts/` is bounded through `ui_test_capture` / `ui_test_capture_or_fail`, and the lint in `tests/bats/bucket_e_attempt_bound.bats` covers every script and a `$(` that spans lines. The in-step retry of a killed attempt is proven by that bats file, not by a live CI hang: none has occurred since #2708.

## What happened

The test step runs `out="$(… timeout 520 ./Smatchet.exe cmd ui_test.run --all … --spawn --yes 2>&1)"`. The `timeout 520` should end each attempt after about 9 minutes, after which the loop reaps orphans with `taskkill` and retries. Here the first attempt never returned, so neither the reap nor attempts 2 and 3 ran, and the job ran out its 50-minute cap.

Cause (confirmed by reading the code and by a reproduction): `timeout` signals only the parent `Smatchet.exe`. The `--spawn` child was created with `CreateProcessA(…, bInheritHandles=TRUE, …)` and no handle list, so it inherited every inheritable handle of the parent, including the write end of the `$(…)` pipe on the parent's stdout and stderr. Command substitution waits for EOF on that pipe, not for the parent to exit, so a hung child that outlives the parent keeps the substitution blocked indefinitely. The `taskkill //F //IM Smatchet.exe //T` that would free it runs only after the substitution returns. The orphan the runner terminated at job end fits this.

## Concrete next action

1. Make the per-attempt bound cover the whole process tree: e.g. redirect the command's output to a file instead of capturing it with `$(…)` (so no pipe is held open), and run a background watchdog that does `taskkill //F //IM Smatchet.exe //T` at the deadline; or have the parent pass the child a non-inherited handle for its output.
2. Log a line when an attempt is killed by the outer bound, so a hang reads as a timeout in the step log rather than as silence followed by a job cancel.
3. Add a bats or workflow-lint check that the attempt's process tree is reaped on the deadline path, not only after a normal return.

Related: [`2026-11-18-bucket-e-retry-reuses-profile.md`](applied.md) (same retry loop).

## Fix

- **Cause confirmed.** `LaunchEphemeralInstance` (`Source/Standalone/CliSpawn.cpp`) calls `CreateProcessA(..., bInheritHandles=TRUE, ...)`. The child's own stdout and stderr go to its log file, but every inheritable handle the parent holds is inherited too, including the parent's stdout pipe. The job log fits: one orphan `Smatchet` (the child) was left once the parent was gone. `tests/bats/bucket_e_attempt_bound.bats` reproduces it with a stub whose child sits outside `timeout`'s process group: the pre-fix step prints `attempt 1/3` and nothing more, and never reaches `taskkill`.
- **CI side (this fix).** The bucket-E step runs each attempt through `ui_test_capture` (`scripts/dev/lib/ui-test-driver.sh`). Output goes to a file under `timeout -k 5 520` (840 s since), so nothing waits for a pipe EOF. A killed attempt logs `::warning::bucket-E: attempt N/3 hit the 520s per-attempt bound`, is reaped by `taskkill //F //IM Smatchet.exe //T`. It is then judged like the CLI's own deadline path: by the child log's `Tests Result` line when there is one, otherwise as a collapse that is retried. The step's mask and the lane-integrity step are unchanged. The same pipe capture is removed from launch-smoke, DX12-on-WARP, mobile-texture-guard, bucket-C (`test-screenshot-diff.sh`), `perf-run.sh`, the `perf-full.yml` scenario list, and the six drivers in the Jira fixture-backend job, and the nightly `test-ui-sync-stall-visible-cue.sh`. That job's three driver loops that had no reap now reap after each attempt. The bulk-edit and spreadsheet drivers no longer retry a killed run in-driver. Launch-smoke, DX12-on-WARP and texture-guard give the child 10 s to finish its teardown, then kill it with a warning (`ui_test_reap_lingering`). A lint case in the bats file fails any workflow step, or any script a workflow runs (found from the workflows, following `exec`), that captures a `--spawn` run through `$(…)`, `<(…)`, a backtick or a pipe.
- **Product side (#2709).** `LaunchEphemeralInstance` now spawns through `ChildProcessSpawn::SpawnDetached`: the child inherits only its log and a null stdin (Windows handle list; POSIX descriptor sweep), so no caller's capture pipe can be wedged by it.
- **Rest of the drivers (2026-12-22).** 39 scripts moved off `$(…)`. A killed run prints one timeout line and a failed row and is not retried beside its orphan. The feature probes of three scripts used to read a hung probe as "feature off" and skip; they now fail.
- **Rest of the drivers (2026-12-22).** The remaining scripts moved off `$(…)`. A killed run prints one timeout line and a failed row and is not retried beside its orphan. A run judged only by its `ok: true` envelope fails when it was killed after printing it. The three scripts whose hung feature probe read as "feature off" and skipped now fail through `ui_test_probe`.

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

# Bucket E cannot draw a GitHub or Linear grid pane

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-05
- **Status**: applied (2026-12-22)

## What happened

Input UX Wave 3 S3 (`docs/plans/input-ux-w3-filter-without-jql.md`) planned a bucket-E case: an `OR` typed in a GitHub pane's search box shows the "will ignore part of the query" line before Enter. The UI-test harness has one deterministic backend, the Jira fixture (`SMATCHET_TEST_JIRA_BACKEND_FIXTURE`, `tests/support/ScriptedTrackerBackendFactory.h`). A pane's `backendKey` follows the app's tracker type (`syncFocusedPaneWithActiveView`), and an unfocused pane's key drives `EnsurePaneContextLive`, so a test cannot make one pane a GitHub pane without switching the whole app's tracker. The decision behind the line, `GridSearchQueryProblem` (`Source/Core/include/Ui/GridSearchBoxPure.h`), is covered in bucket A for GitHub, Linear, Plane and Jira; the line widget is covered in bucket E on a Jira pane. What no test covers is the wiring that passes a GitHub or Linear pane's backend key to it. S6's planned bucket-E case "two panes on different trackers" needs the same thing. So do the #2489 status-picker cases in [`2026-12-11-status-picker-split-has-no-two-tracker-bucket-e-case.md`](applied.md).

## Concrete next action

Let the UI-test boot add a second, non-Jira credentialed backend in the fixture (the factory already returns a bare `FakeTrackerClient(<kind>)` for any other kind), so the "+" pane menu offers a GitHub pane, and add the S3 case to `tests/ui/grid_search_apply.test.cpp` on that pane.

Applied 2026-12-22. No boot change was needed: a tab added for another tracker (`pane.new {"backend":"GitHub"}`) gets the bare fake client. `tests/ui/two_tracker_panes.h` opens such a tab, gives its client a field catalog and closes it again. A new tab can take a closed tab's id, and with it that tab's client and field catalog, so the helper first retires every closed tab's context. The GitHub cases the plan left out are `GridSearch/GitHubPane_NamesTheClausesItIgnores` (fails when the box is given a fixed Jira backend), `GridSearch/GitHubPane_EnterAppliesAndEmptyBoxListsIt` and `GridFacetChips/GitHubPane_IsClosedIsAStatusChip`. Still bucket A only: the Linear and Plane cases and GitHub's single-select label picker (`tests/Core/GridFacetChipsPure.test.cpp`), whose decisions are pure functions of the backend.

# No bucket-E case covers the status pickers in a split over two trackers

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-11
- **Observed on**: PR #2690 (Issue #2489). The code-review LOW finding was "the routing is tested only at the service level".
- **Blocked by**: [`2026-12-05-bucket-e-has-no-github-or-linear-grid-pane.md`](applied.md)
- **Status**: applied (2026-12-22)

## What happened

#2489 changed both status pickers so they ask the tracker of the row's own pane, not the focused pane's tracker:

- the bulk "Set Status for N rows..." picker: `RefreshStatusPick` in `Source/Core/src/Ui/SmatchetBulkFieldEditPopup.cpp` latches `LatchPendingActionTargetForPane(req.PaneId)` once per pass;
- the single-cell status combo: `RenderSingleSelectEditor` in `Source/Core/src/TicketFieldEditor.cpp` latches `LatchDrawingPaneTarget`.

Bucket A covers the service's routing in `tests/Core/IssueTransitionsCacheService.test.cpp`:

- the other pane's tracker is asked, and the focused one is not;
- a retired pane starts no fetch;
- a remembered workflow loads only under its own key.

Bucket A does not reach the two UI call sites. If either one latched focus again, the suite would still pass.

A bucket-E case needs two panes on two different trackers. The harness cannot build that yet:

- It has one deterministic backend, the Jira fixture. `ScriptedTrackerBackendFactory` returns a bare `FakeTrackerClient(<kind>)` for any other kind, and that client has transitions off.
- A pane's `backendKey` follows the app's tracker type, so a test cannot make one pane a GitHub pane on its own. The blocking entry above tracks this.

There is a second difficulty. A real click on the other pane moves ImGui focus, and `pane.focus` calls `FocusWindow`, which closes the bulk modal. So the case has to get "rows in pane A, focus on pane B" in some way other than a click.

## Concrete next action

Once the blocking entry gives bucket E a credentialed non-Jira pane (e.g. `pane.new {"backend":"GitHub"}` against the fixture boot), add two cases to `tests/ui/bulk_field_edit.test.cpp`, reusing its `Setup` / `SelectRows` / `OpenBulkPopup` helpers and the fixture's `env.Fake`.

1. **Bulk picker.** Primary pane on the Jira fixture, with transitions scripted for three rows as in `Status_OffersOnlyMovesEveryRowAllows`. A second pane on the bare GitHub `FakeTrackerClient` (no transitions). Open the status picker on the primary pane's rows, then make the GitHub pane the focused context without an ImGui `FocusWindow`; a small `AppController` test seam may be needed. Assert two things:
   - `env.Fake->FetchIssueTransitionsCalls()` reaches 3;
   - `StatusCache.Applicable && From == Live`.

   Before #2489 the focused GitHub tracker answered "not applicable", so the picker fell back to the catalog list and no fetch ran.
2. **Single-cell combo.** The same two panes. Open the status combo in a primary-pane cell while the GitHub pane holds focus, and assert that the Jira fixture received the fetch for that row.

Both cases must fail on a build that latches the focused pane at either call site. Check this once by reverting the call-site latch locally before landing.

Applied 2026-12-22. `tests/ui/bulk_field_edit.test.cpp` has both cases: `Status_AsksTheRowsTrackerWhileAnotherPaneIsFocused` (bulk picker) and `StatusCombo_AsksTheRowsTrackerWhileAnotherPaneIsFocused` (cell combo). Both failed on a build in which each call site latched the focused pane. No `AppController` seam was needed: the test holds `g_ui.focusedPaneId` on the GitHub pane while the popup is open.

- 2026-11-23 · orchestrator · [test] · P2 — No bucket-E test drives the grid's catalog read-only cue and its Retry button
  Details: When a grid pane's columns resolve no field in its catalog, `NoteAndCueCatalogReadOnly` (`Source/Core/src/Ui/SmatchetActiveProjectGridUi.cpp`) draws a cue above the table, with a tooltip. It offers Retry (`DrawCatalogCueRetry`) for the Unavailable cue, and for NotLoaded once the pane has a stored catalog request (`PaneCatalogFetchStatus::CanRetry`: a cold-start pane whose catalog fetch never ran has none, so it shows no Retry), and logs each cue change from `LogCatalogCueChange`. Those log lines start `Grid pane='<id>' cells are read-only for a catalog reason:`, followed by `field catalog still not available (` for a repeat of the same failure and `cells are editable again.` when the pane recovers. The cue decision (`ChooseGridCatalogCue`), the coverage helpers and the controller status (`GetPaneCatalogFetchStatus`, `IsGridCatalogFetchForPane`) have doctest coverage. Nothing covers the drawn part:
  - the cue text and tooltip appear over a drawn table and never over the welcome, loading or error states;
  - Retry appears only when the fetch can run again, and clicking it calls `RetryPaneFieldCatalog`;
  - Retry moves to its own line in a narrow pane instead of being clipped;
  - one log line is written per cue change.
  So the test plan of alexandrosk0/Smatchet#2481 keeps two manual checks: a visual sign-off and a Windows app run that looks for those log lines.
  Concrete next action: Add a bucket-E test under `tests/ui/`, registered in `tests/ui/ui_tests_registry.cpp` and `tests/ui/CMakeLists.txt`. It drives one grid pane, through the scenario seam the other `tests/ui/*` grid tests use, into each blocked state in turn: fetch running (Loading), fetch parked for the backend (AwaitingBackend), no catalog and no fetch (NotLoaded), then a failed fetch (Unavailable). In each state it asserts:
  - the cue's text item is drawn above the table, and its tooltip opens on hover;
  - `Retry` is present for Unavailable and for NotLoaded with a stored catalog request, absent for Loading, AwaitingBackend and a NotLoaded pane with no stored request, and clicking it starts the pane's catalog fetch;
  - at a narrow pane width, `Retry`'s rect lies inside the window's content region;
  - the captured log gains exactly one `Grid pane='<id>' cells are read-only for a catalog reason:` line per state change.
  Once the test lands, drop the manual items from the test plan of the next change to the cue.
  Status: applied (2026-12-22)
  Last-reviewed: 2026-11-23

  Applied 2026-12-22. `GridPanes/CatalogCueSaysWhyAndRetryRecovers` in `tests/ui/grid_pane_windows.test.cpp` drives a GitHub pane beside a healthy Jira pane through Unavailable, AwaitingBackend and None, and the Jira pane through Unresolved. It checks the tooltip, where Retry sits in a wide and in a narrow pane, that Retry shows only for Unavailable, that a click fetches again, and one log line per change. Not drawn by a test: Loading (the fake answers at once) and NotLoaded; both keep their doctest coverage of `ChooseGridCatalogCue`. No case checks that the cue stays away from the welcome, loading and error states: those replace the table, and the cue is drawn with the table. How the cue looks is still a judgement for a person.

# The unreadable-settings startup toast has no on-screen test and no French row

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-23
- **Observed on**: PR #2829 (Issue #2646)
- **Status**: applied

## What happened

A settings file that exists but cannot be read now raises a startup toast (`config.unreadable`, text in `Source/Core/include/Ui/StartupConfigWarningText.h`). Unit tests cover when the warning is raised and which text is chosen. Nothing covers the toast on screen: it is longer than the damaged-file text and nobody has checked that it wraps and stays readable in its 12 s.

`config.unreadable` also has no row in `SmatchetLocalization.cpp`, so French users see it in English. That file was under the `att-w3-s7b-comments` plan-lock when #2829 was written.

## What would close it

1. A bucket-E case that starts the app with a settings file over the 64 MiB read cap (unreadable on every platform) and asserts that the toast is shown with its full text inside the window.
2. A French row for `config.unreadable` once the lock is released.

## Resolution

Applied 2026-12-23. `StartupConfigToast` in `tests/ui/startup_config_toast.test.cpp`, run by `scripts/dev/test-ui-startup-config-toast.sh` on a settings file just over the 64 MiB cap, checks that the app raises the toast, that every character of its text is drawn inside the toast and inside the window, in English and in French, and that the app leaves the file alone while it runs. The French row had already landed.

Status: applied (2026-12-23; was: open)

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

- 2026-11-25 · input-ux-w3-grid-spreadsheet · [debt] · P2 — Grid key-edit (Wave 3, S2) review mediums: Enter/Space claimed with no editable cell, typed characters lost, dropdown type-to-edit untested

Details:
The code-review of S2 (PR #2483, `SmatchetActiveProjectGridKeys.cpp`) found three Medium items that merged unchanged:

- **Enter / Space / F2 / KeypadEnter are owner-claimed every eligible frame** (`kEditKeys`, `SmatchetActiveProjectGridKeys.cpp`
  near the claim at line ~305), even with no active cell or a read-only one. ImGui nav activation needs no key owner, so Enter or
  Space on any other focusable item in the grid window (toolbar, ID selectable) does nothing. Claim the keys only when the active
  cell passes `GridCellEditable`.
- **Fast typing can lose characters.** While a `KeyEdit` request waits (an off-screen cell scrolls in, up to 3 frames) a second
  typed character overwrites `KeyEditSeed`, so the first is lost; a character landing in the frame the editor opens, before the
  InputText is active, is dropped. The test only covers `qr` typed in one frame. Append to the pending seed when the request
  targets the same cell.
- **Dropdown type-to-edit test gap** (`tests/ui/grid_spreadsheet_keys.test.cpp` near line 747): the case asserts only that the popup
  opens; nothing pins that the re-queued character (`AddInputCharactersUTF8`) reaches the dropdown filter, which
  `docs/guides/keyboard-shortcuts.md` promises.

Five Low nits came with it: `GridCellEditable` runs every eligible frame before any key is known pressed; `StartEditingField`
does not reset `PendingGridInputTextSelectAll`; `InlineEditTabPressed` ignores Ctrl (Ctrl+Tab in a cell editor commits and
moves, and blocks ImGui window switching); `TypedSeed` reads `io.KeyCtrl` / `io.KeyAlt` instead of `ImGuiEffectiveKeyCtrl`
(Unreal host); the editable RenderPlan set is listed twice (`GridCellEditable` and `StartEditFromKey`).

Concrete next action:
One PR on `SmatchetActiveProjectGridKeys.cpp` / `TicketFieldEditor.cpp` / `SpreadsheetState.h`: the editable-gated owner claim,
the seed append, a bucket-E case that types into a dropdown cell and asserts the filter text, then the Low nits.

Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-11-25

# Whisper preferences hardware probes have no bucket-E seam

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Status**: applied (2026-12-22)

## What happened

`docs/plans/whisper-prefs-plugin-surface.md` moves the Whisper preferences page and the first-run banner into `Source/Plugins/Whisper`. Its § Verification covers the page and banner structure with bucket-E tests (`tests/ui/funcsize_preferences_tabs.test.cpp`, `tests/ui/whisper_setup_banner.test.cpp`). Four probes still depend on real hardware or network and stay manual: hotkey hot-rebind (Win32 hook), the microphone test (WASAPI), and the cloud and local transcription round trips.

## Concrete next action

Add a bucket-E test that drives the Whisper page with `WhisperPlugin::SetMockTranscription` and a fake capture seam in `WindowsAudioCapture`, so the mic test and the transcription round trip run without a device or the network. Then cover hotkey hot-rebind with a seam over `GlobalHotkey_Win32` (register / unregister calls recorded by a fake). The existing `WhisperDictationScenario` already uses the mock transcription seam and is the starting point.

Applied 2026-12-22. Three stand-ins: a capture device (`WindowsAudioCapture::SetFakeDeviceForTests`), an OS key hook that records register / unregister calls and lets the test fire the key (`GlobalHotkey_Win32::SetFakeHookForTests`), and the existing `WhisperPlugin::SetMockTranscription`, which the page's end-to-end test now honours. `tests/ui/whisper_hotkey_capture.test.cpp` covers the hot rebind (order of calls, live callbacks, refusal shown and cleared), the microphone test (no device, working, all-zero samples) and the end-to-end test (no key, no device, transcript). `scripts/dev/test-ui-shortcut-capture.sh` runs them. No test covers WASAPI itself, the real hook's registration or key events, or a real cloud or local transcription.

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

# The Lua console autocomplete popup has no bucket-E case

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-11
- **Status**: applied (2026-12-22)

## What happened

Input UX audit #105 (PR #2688) made the Lua console's autocomplete open as you type and take Up/Down/Tab/Enter/Esc. The decisions are covered in bucket A (`tests/Plugins/LuaConsole/LuaAutocompletePure.test.cpp` for the prefix, ranking, open/close and key rules; `tests/Core/TextEditorReplaceBeforeCaret.test.cpp` for the one-step undo of an accept). The ImGui wiring in `LuaConsolePlugin::DrawAutocompletePopup` / `HandleAutocompleteKeys` is not covered: drawing the popup under the caret, key ownership (`SetKeyOwner`) so the editor does not also act on Up/Down/Tab/Enter, and clicking a row. An independent review of that PR found a regression only this layer would show: a click on a row moved focus to the popup's child window, the editor read as unfocused the next frame, and the popup closed before the release could insert the row. It is fixed with `ImGuiItemFlags_NoFocus` on the rows, but that fix has only been checked by reading the code against the pinned Dear ImGui source, not by running it. The PR's manual check (type `to`, then Up/Down/Tab/Esc, click a row, Ctrl+Space on an empty word) is still undone.

## Concrete next action

Add a bucket-E case under `tests/ui/` (ImGui Test Engine; see the `test-authoring` skill). It opens the Lua console, types `to` into `##lua_text_editor`, and waits past `kAutoOpenDebounceSeconds`. It then asserts the popup lists `tostring`, presses Down then Tab and checks the text is `tostring`, presses Ctrl+Z and checks it is `to` again, clicks a row and checks it was inserted with the editor still focused, and presses Esc and checks the popup stays shut while the user keeps typing.

Applied 2026-12-22. Three bucket-E cases (group `LuaConsole` in `tests/ui/funcsize_window_render_smoke.test.cpp`) drive the popup: Up/Down/Enter/Tab go to the list and not the editor, Esc keeps it shut for the word, a click inserts and the editor keeps the keyboard. They found a bug, fixed here: Esc closed the list but also moved the keyboard focus out of the editor, because ImGui acts on Esc before the popup claimed it.

# The New Issue row's description composer has no bucket-E case

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-11
- **Status**: applied (2026-12-22)

## What happened

Slice S3 of `docs/plans/input-ux-w3-description-templates.md` put the composer bar (Template picker, Ctrl+P preview) on two hosts: Quick Create and the grid's New Issue row. `tests/ui/description_composer.test.cpp` covers Quick Create only. The row has its own key handling in `HandleDraftRowKeys` (`SmatchetNewIssueDraftUi.cpp`): Esc discards the draft and Ctrl+Enter submits it, and S3 made both work while the preview has the focus. The opus review of S3 found the preview-focus check first covered the whole grid window, so Esc in the grid filter or in the Template combo would have discarded the draft. It was fixed by scoping the check to the preview child, but only Quick Create's side is exercised by a test. The row needs a description column in the view and a draft row open, which the Quick Create test does not set up.

## Concrete next action

Add a bucket-E case beside the Quick Create ones (reuse the draft-row fixtures in `tests/ui/data_dependent_windows_smoke.test.cpp`: `RenderNewIssueDraftRow`, `RowDraftScope`). Open a draft row with a description column. Pick a template and check `FieldValues["description"]`. Turn the preview on with Ctrl+P and press Esc with the Template combo open: the combo closes and the draft stays. Then press Esc with the preview focused: the discard flow starts. Finally, Ctrl+P typed in the grid filter must not toggle the preview.

Applied 2026-12-22. `DescriptionComposer/NewIssueRow_TemplatePreviewAndEsc` (`tests/ui/description_composer.test.cpp`) picks a template in the row, shows the preview, and checks that Esc in the Template list or in another field closes only that, while Esc with the preview focused asks to discard.

# Orphaned config temp files are never swept

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-28
- **Status**: applied (2026-12-04; was: open) — `Source/Core/src/Config/ConfigTempSweep.cpp` sweeps the config folder once when the config-save worker starts (`ConfigSaveWorker.cpp`): only regular-file temp siblings of the five AtomicWriteTextFile config names, older than 10 minutes, no symlinks, no recursion; `cache.configtemp:` trace line; `tests/Core/ConfigTempSweep.test.cpp` (grace mutants killed)

## What happened

`ConfigManager::AtomicWriteTextFile` (via `fileio::WriteFileAtomically`) now writes through unique `<path>.part-<pid>-<n>` temp siblings instead of a reused `<path>.tmp`. A crash between the temp write and the rename leaves an owner-only copy of the config content (which can hold secrets) beside the config file, and nothing removes it. The attachment and icon caches sweep their own orphans; the config folder does not.

## Concrete next action

Add a startup sweep of the config folder using `fileio::IsTempSiblingOf` for each config file name, with a grace age so a concurrent writer's live temp is never removed.

- 2026-11-26 · input-ux-w2-dictation-drain · [debt] · P3 — Dictation appends at the end of a field, not at the caret

Details:
`docs/plans/shipped/input-ux-w2-dictation-drain.md` (Wave 2 leftover, PR #2496) made dictated text survive the
next keystroke in every routed field. It kept insertion where it was, at the end of the text: the plan lists
"splice at the caret" as a non-goal.

- The router's splice (`DictationInsertionRouter_Whisper.cpp`, `insertAt`) inserts at the registered entry's
  cursor only when the entry has one. `SmatchetLocalizedImGui::HookDictationOnLastItem`
  registers every routed field with a null cursor, so text goes to the end.
- `SmatchetLocalizedImGui::ApplyPendingDictationReload` then calls `ReloadUserBufAndMoveToEnd`, which puts the
  caret after the end of the text, which is right only for an append.

So a user who places the caret mid-sentence and dictates gets the words at the end of the field.

Why debt and not a GitHub Issue: appending has been the insertion behaviour since dictation shipped, and the plan
kept it on purpose. Nothing regressed and no text is lost. If a user reports it as a bug, open an Issue
(`area:` the dictation subsystem) and link it here.

Concrete next action:
Have the hook pass the active widget's caret (`ImGuiInputTextState::GetCursorPos()`, or the selection when there
is one) to the router. Splice there and replace a selection. Reload with the caret after the inserted text
(`ReloadUserBufAndKeepSelection` with the selection set to that point), not at the end. Extend
`OfflineFirst/Comments_DictatedTextIsKeptAsDraft` with a caret-in-the-middle case.

Status: applied (2026-12-22; was: open)

- 2026-11-24 · left-view-history-stale-ci-step-name · [debt] · P3 — An active plan quotes a CI step name that PR #2486 renamed

Details:
`docs/plans/active/left-view-history-grid.md` (§ Deviations, the "CI wiring for the bucket-E driver, landed late"
bullet) quotes the `.github/workflows/build-and-test.yml` step as "Run grid search + grid panes + left-view history
bucket-E (hard)". PR #2486 (Input UX Wave 2 create drafts, merged as 4eed00a06) added the data-dependent windows
driver to that step and renamed it to "Run grid search + grid panes + left-view history + data-dependent windows
bucket-E (hard)". That plan sits under another plan's lock, so it was not edited from here. Nothing breaks; a reader
searching the workflow for the quoted name finds no match.

Concrete next action: the next time `left-view-history-grid` updates its plan, change the quoted step name to the
current one (or drop the quote and name the driver `test-ui-left-view-history` only).

Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-11-17 · dropdown-recents-w1 · [debt] · P3 — Deferred review findings from PR #2432 (4 Medium, 9 Low): coverage gaps and small contract drift

Details:
The pre-merge adversarial code review of PR #2432 (head 9e03b4a0b00e) returned 13 findings, 0 critical, 0 high.
All were deferred on purpose. Grouped by theme:

Test coverage:
- No bucket-E case for the bulk-edit multi-value (tick-box) picker in `Source/Core/src/Ui/SmatchetBulkFieldEditPopup.cpp`.
- No bucket-E case for the splice caller, for the footer hints, or for the seeding glue.

Duplication / structure:
- `ResolveOptionList` duplicates what `PickRowComponents` already does (DRY, Pillar 5).
- `DrawActions` is at 27 branches (cap 30) and `RegisterSetFieldBulkCommand` is 109 lines (cap 120): split before the next feature touches them.

Dialog and popup contract:
- The bulk confirm dialog sits outside the #2437 dialog contract; the #2435 discard confirms are outside it too.
- Ctrl+F calls `SetWindowFocus`, which closes non-modal popups.
- `HostIsModal` is not documented in `Source/Core/include/FilterDropdown.h` and needs a contract note there, and Enter in a modal-hosted tick-box dropdown does nothing.
- The quick-create `IsPopupOpen` check looks at any window, not just the quick-create popup.

Behaviour edges:
- `CanEditFieldForIssue` reads the focused pane's backend key rather than the issue's own backend.
- The 160-byte UTF-8 trim was flagged in review (Low); re-read it and confirm it cannot split a multi-byte sequence.
- The #2434 deferrals have no backlog entries of their own.

Checked 2026-12-22. Landed now: the bulk confirm uses the shared dialog and closes on Esc, and grid cells ask their own
pane's tracker whether a field may be edited. Landed earlier: the tick-box bulk cases (`BulkFieldEdit/Labels_*`), the
footer-hint case, one shared components list, the `HostIsModal` note with Enter meaning Done, Ctrl+F leaving open popups
alone, and the UTF-8 trim that steps back to a character start. Quick create has no `IsPopupOpen` check any more, and the
two long functions are under their caps, which the size gate enforces.

Left out: separate cases for the splice caller and the seeding glue (only their pure parts are tested), and the #2434
deferrals, which never got entries and were not looked up again. The two draft discard confirms that still draw their
own buttons (New Issue, Quick Create) are listed in `debt/2026-11-22-dialog-contract-deferred.md`.

Concrete next action:
Take them in the order coverage, DRY, contract notes. Delete each bullet as it lands; close this entry when empty.
The bulk-edit follow-ups belong to the `bulk-edit-finish` session, so check with it before touching the bulk popup.

Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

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

# No test runs the keybinding seed migrations together on one load

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-18
- **Observed on**: PR #2443 (input UX 4.4 action keys), review of its develop merge; PR #2440 (input UX 4.6 gesture keys), review of its develop merge.
- **Status**: applied

## What happened

Three one-time keybinding seed migrations now run in `ConfigManager_Load.cpp`: `MigrateGridSearchFocusKeybindingV1` (`migrated_grid_search_focus_hotkey_v1`, from #2435) and `MigrateActionKeysV1` (`migrated_action_keys_v1`, `preferences.search.focus` / `view.next` / `view.previous`, from #2443). A third, `MigrateGestureKeybindingsV1` (`migrated_gesture_keys_v1`, the seven `ui.list.*` / `ui.splitter.*` / `view.panel.*` rows, from #2440), runs first: `LoadListFields` calls the gesture seed, then the grid-search seed, then (after the zoom passes) the action-keys seed. `tests/Core/ConfigMigration.test.cpp` tests each on its own. Nothing loads a config that needs all three, so an ordering or flag mix-up between them would not be caught.

## Concrete next action

Add a doctest case to `tests/Core/ConfigMigration.test.cpp`: write a pre-migration config missing all eleven rows, load it, assert each of `grid.search.focus`, `preferences.search.focus`, `view.next`, `view.previous` and the seven gesture rows (`ui.list.move_up`, `ui.list.move_down`, `ui.list.remove`, `ui.splitter.grow`, `ui.splitter.shrink`, `view.panel.grow`, `view.panel.shrink`) appears exactly once and all three flags are set; then Save, Load again, and assert no row was seeded a second time.

Applied 2026-12-22. `ConfigMigration.test.cpp` has a case that loads a configuration with every keybinding seed pending: one load adds each default row that a seed carries once, with all its combos, and rows removed afterwards stay removed on the next load. The case walks `KeybindingsConfig::Defaults()`, so a new default row fails it until a seed adds the row to older configurations.

# No test covers the transitions prune call in `AppController::PruneEditMetaCacheToActiveTickets`

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Observed on**: PR #2537, merged under `tests-out-of-band`; see the 2026-11-28 entry in [`postmortems.md`](../postmortems.md).
- **Status**: applied

## What happened

#2537 made `AppController::PruneEditMetaCacheToActiveTickets` also call `IssueTransitionsCacheService::PruneLiveToActiveTickets`. The callee has tests in `tests/Core/IssueTransitionsCacheService.test.cpp`. Nothing under `tests/` calls the `AppController` method, so removing the new call would leave the suite green. The authoring host could not build an `AppController` posix test.

## Concrete next action

Add an `AppController` posix test that seeds a live transitions entry for an issue outside the active tickets, calls the prune hook, and asserts the entry is gone while an active issue's entry stays.

Applied 2026-12-22. `AppControllerTransitionsPrune.posix.test.cpp` drives `AppController::PruneEditMetaCacheToActiveTickets` with more live sets than the cap and one issue listed by a pane: only that issue stays live. Removing the `PruneLiveToActiveTickets` call makes the test fail.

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

- 2026-11-13 · shared-dropdown-recents review · [debt] · P3 — grid cell pickers key their recent picks by the focused pane's tracker, not the pane being drawn

Details:
The single-select, multi-select and labels cell editors build the recents scope with
`app.FocusedCacheBackendKey()` (`Source/Core/src/TicketFieldEditor.cpp`, the two
`smatchet::recents::MakeScopeKey` calls; `Source/Core/src/Tracker/TrackerLabelsEditor.cpp`, one call).
The grid's own context for a pane is `PaneCacheBackendKey(pane.id)`. With two panes on different tracker
instances, a pick made in a cell of the pane that does not hold focus is recorded under the other
instance's scope. Option ids are often small numbers ("3", "10000") that exist on both instances, so
the Recent section there can list a value nobody picked on that instance. Same class as
`2026-10-04-pane-display-value-resolution-uses-focused-backend.md`.

The project picker (`Source/Core/src/Ui/SmatchetProjectPicker.cpp`) has a split of its own: its project
list, its recents scope and the backend the create forms submit to are all the focused tracker's
(`LaunchIssueCreate_` latches `focusedContext()`), while its saved-catalog rows are matched on the
callers' `d.cfg` (`ResolveBackendKindAndEndpoint(cfg, …)`), the configured-tracker snapshot of
`ConfigManager::Load()`. That `backendKind`/`endpoint` pair also shapes the live list: it picks the row
key (`detail::AllProjectKey`: the id for Plane, `key` otherwise) and the label (`MakeRowLabel`). When the
focused pane is not the configured tracker, the popup lists the focused tracker's projects plus the
configured tracker's saved-catalog rows, and with a Jira config over a focused Plane pane the live rows
key on an empty `key` and are dropped. The Recent seed only takes keys the
focused tracker's list holds, so every seeded row is a valid pick there; a key that exists on both
trackers (say "PROJ") can still be seeded on the strength of its use on the other one. Scoping the
recents by `d.cfg` instead would be wrong (it breaks the match with the list and the submit target).

Concrete next action:
- Carry the drawn pane's cache backend key into `TicketFieldEditor::DispatchEditorByPlan` (it already
  receives the ticket and the field) and into `TrackerLabelsEditor`'s draw call, and build the scope
  from it. Add a doctest on the scope a two-pane fixture produces, or a bucket-E case with two panes.
- Resolve `SmatchetProjectPicker`'s `backendKind`/`endpoint` from the focused pane's connection (not
  `d.cfg`) for the row keys, labels and saved-catalog rows alike, so the list, the saved-catalog rows and
  the recents scope name the tracker the create submits to.

Resolution: `TicketFieldEditor::RenderFieldCell` and `TrackerLabelsEditor::RenderLabelsFieldEditor` take the drawn
pane's cache backend key and scope the recent picks by it. `SmatchetProjectPicker::Draw` takes the configuration and
resolves the tracker kind and endpoint from the focused pane's key (`detail::IdentityForCacheKey`), so the list, the
saved-catalog rows and the recents name one tracker. Covered by `FilterDropdown/Cell_RecentsFollowTheDrawnPane` and
doctests in `tests/Core/ProjectPickerFilter.test.cpp`.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-11-13 · shared-dropdown-recents review · [debt] · P3 — the project picker copies and rebuilds its whole row list on every frame its popup is open

Details:
`SmatchetProjectPicker::Draw` (`Source/Core/src/Ui/SmatchetProjectPicker.cpp`) calls
`DrawProjectListStatus` and `BuildProjectRows` each frame while the combo is open: a copy of the fetched
project list, a key and a label string per project, and a scan of that list for each saved-catalog row
(at most 16). Before the shared dropdown the copy ran only while the "All projects" section was
expanded; now the list is always shown, so it runs for the whole time the popup is open. It is
invisible on a tracker with tens of projects and an allocation load per frame on a site with thousands.

Concrete next action:
- Keep the built rows in the picker `State`, keyed on the fetch generation and the saved-catalog
  generation, and rebuild only when either changes. Measure the open-popup frame with a 5,000-project
  fixture before and after (`perf-measure` skill).

Resolution: The picker `State` keeps the built rows and rebuilds them only when the project list, the saved-catalog
rows or the tracker change; the fetched list is no longer copied per frame. The per-frame work left is the
dropdown's own item list, which holds pointers into those rows. No 5,000-project timing was taken.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

# A spawned UI-test run that crashes after writing its result still passes

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-23
- **Observed on**: a filtered `ui_test.run --spawn` (`DialogContract`) on Linux, and the code review of the fix.
- **Status**: applied

## What happened

Filtered bucket-E runs crashed on the frame after the last test, because destroying the test engine left the ImGui item hook on. The fix is `DestroyUiTestEngine` in `Source/Core/src/Commands/Scenarios/UiTestScenario.cpp`. In a build without MCP the run is in-process, so the drivers saw the missing result and failed. Two gaps remain, the first read from the source only, the second reproduced in a small harness but not in the app:

1. **The `--spawn` parent does not look at the child again once the result file exists.** `AwaitSpawnResultFile` returns `kExitOk` and the caller sends `app.quit` and returns `kExitOk` (`Source/Standalone/CliDispatch.cpp`). A child that dies in between is reported as a pass.
2. **Cancelling in the middle of a test can assert before the teardown.** `UiTestScenario::OnCancel` calls `ImGuiTestEngine_GetResult`, which asserts while a test is running. In a build with asserts on, the timeout path then loses the partial results it exists to print.

## Concrete next action

- After `app.quit`, wait a bounded time for the child and report a crash exit code as a failure, with a test that makes the child exit non-zero after its result is written.
- In `OnCancel`, stop the engine (or count the finished tests from the test list) before reading the result, with a run cancelled mid-test.

## Resolution

Applied 2026-12-23. After `app.quit` the `--spawn` parent waits up to 10 s for the app to exit and only then prints the result. An app that exits with a non-zero code fails the command: exit code 4 and a `child-died` error with the exit code and log tail, and no result on stdout (`Source/Standalone/CliSpawnExit.cpp`). An app still shutting down after 10 s is named on stderr and the run passes. `OnCancel` counts the finished tests from the test list and names the test it stopped, and destroying the engine now tells a test in progress to give up. Tests: `tests/Core/CliSpawnExit.test.cpp`, `scripts/dev/test-spawn-outcome.sh` for both cases on the real app, and a `child-died` stub in `tests/bats/ui_test_driver_lib.bats` that every driver must fail on.

Status: applied (2026-12-23; was: open)

- 2026-11-16 · input-ux-w2-text-field · [debt] · P2 — Dictation cannot target a std::string field, so composers stay on fixed buffers

Details:
`DictationInsertionRouter` splices dictated text into a registered `char*` with a registered capacity and
keeps a sticky shadow of that pointer (`DictationInsertionRouter.h`, CPP_CODE_AUDIT #21). A `std::string`
moves its storage when it grows, so registering one would let the shadow splice into freed memory.
`SmatchetInput::Text` and `Multiline` therefore register nothing, and `SmatchetInput::TextBuf` (fixed
buffer) keeps the hook. The comment box, worklog description, AI composer, Quick Create and new-issue
description take dictation today and so were not moved to `std::string` by the shared text field
(INPUT_UX_AUDIT.md #2, #102). The comment-template detail editor in Preferences (Title, ID and Body,
`SmatchetPreferencesUi_Templates.cpp`) was moved, and so lost dictation: waived in the plan's Risks, to be
restored by the same router change. So did the Annotate settings rows (p4 / p4vc executables, AI chat URL,
the Timelapse and Changelist command templates, path remaps) in `AnnotateAnalysisUi_Preferences.cpp`.

Concrete next action:
Give `IDictationHost` / `DictationInsertionRouter` a string target: register a `std::string*` plus its item id
and splice by `resize` + `memmove`, re-reading the string every time (never caching `c_str()`), and unregister
it when the widget is blurred. Then let `SmatchetInput::Text` and `Multiline` register their string, and
move the composers. Cover it in `tests/Core/DictationInsertionRouter.test.cpp` (including a string that
grows between register and splice) and the AI-assistant dictation bucket-E test.

Resolution: the router keeps the item id of a focused std::string field and the text waiting for it, never a pointer
(`RegisterStringTarget`, `TakeStringTargetText`, `UnregisterStringTarget`). `SmatchetInput::Text` and `Multiline`
append that text themselves on their next draw, so the comment-template editor and the Annotate rows take dictation
again. Tests: three router cases in `tests/Core/DictationInsertionRouter.test.cpp` and the bucket-E
`TextField/StringFieldsTakeDictation`. Moving the composers to `Multiline` is tracked in
`2026-11-16-text-field-migration-blocked-surfaces.md`.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

# `--spawn` scripts can run against the developer's running app and real profile

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-21
- **Observed on**: the PR that isolated `scripts/dev/test-command-contract.sh`.
- **Status**: applied

## What happened

Two separate hazards, both seen on `test-command-contract.sh`:

1. **Attach instead of spawn.** `cmd <name> --spawn` first talks to whatever answers on the resolved port (`--mcp-port`, `SMATCHET_MCP_PORT`, `instance.json` under the user-data dir, else the default) and launches its own instance only when nothing answers. With a Smatchet already running, a script that passes no `--mcp-port` drives that instance. `SMATCHET_TEST_PORT=<n>` in front of the command does nothing: the binary never reads it.
2. **Real profile.** Without `SMATCHET_USER_DATA`, `main.cpp` dispatches `cmd` before it resolves the platform profile, so the CLI parent reads no saved MCP token and mints a spawn token, while the `--ephemeral` child loads the saved one: the handshake fails (HTTP 401) and the child is left running. App startup also writes config migrations into the profile. The log sink follows `LOCALAPPDATA`, not `SMATCHET_USER_DATA`.

## Other scripts with the same gap (read from the source, not run)

| Script under `scripts/dev/` | Profile isolated | `--mcp-port` |
|---|---|---|
| `test-ai-assistant.sh` | no | no (sets `SMATCHET_TEST_PORT`) |
| `test-whisper-ai-assistant-autosend.sh` | no | no (sets `SMATCHET_TEST_PORT`) |
| `test-whisper-roundtrip.sh` | no | no (sets `SMATCHET_TEST_PORT`) |
| `test-ai-prefs-validator.sh` | no | no |
| `test-grid-edit-perf-baseline.sh`, `test-grid-edit-perf-postfix.sh` | no | no |
| `perf-run.sh` | no | no |
| `test-callstack-tooltip-hover.sh` | no | yes |
| `test-lua-error-log.sh` | no | yes |
| `test-theme-roundtrip.sh` | no | yes |
| `test-spawn-mcp-default-auth.sh` | yes | no |

`local/manual-*.sh` also pass neither; the AI ones need the real profile's provider keys by design. `test-ui-automation-reload-hooks-race.sh` opts out of isolation with a stated reason.

The bucket-E drivers isolate without moving `LOCALAPPDATA` (only `test-ui-window-expand.sh` passes `--shadow-platform-dirs`), so their app logs still land in `%LOCALAPPDATA%\Smatchet`.

## What would close it

Give each script the two things `test-command-contract.sh` now has: `ui_test_isolate_home` and an explicit `--mcp-port`. Extend the `tests/bats/ui_driver_filters.bats` preamble ratchet to every script that passes `--spawn`. Product side, worth a GitHub Issue: `cmd --spawn` should work on a machine with a saved token, a failed spawn handshake should stop the child it launched, and `--spawn` attaching to a running instance should say so.

## Resolution

Applied 2026-12-23. `ui_test_isolate_home` now also exports `SMATCHET_MCP_PORT` (`SMATCHET_TEST_PORT`, or a random port), so every script that calls it launches its own app even while another Smatchet answers on the default port. The scripts in the table that did not call it do now; `test-spawn-mcp-default-auth.sh`, which needs two profiles of its own, sets the port only. `tests/bats/ui_driver_filters.bats` fails on any script under `scripts/dev/` that passes `--spawn` without a profile and a port of its own. Checked on Linux with a second app running on the default port: each converted script launched its own. The product side (the saved token, the child left running after a failed handshake, and saying when `--spawn` attached) is a separate change to `Source/Standalone/`, on branch `claude/ui-test-crash-reporting`.

Status: applied (2026-12-23; was: open)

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

- 2026-12-22 · issue-2734-review · [debt] · P3 — An off-UI-thread write target can pair one client with another site's key, and a rebuilt client has no shutdown cancel token

Details:
Found by the reviews of the #2734 fix; both predate it.

- **Latch race.** `LatchTargetFrom` (`Source/Core/src/AppController_IssueCreateOffline.cpp`) loads the context's backend, then its cache key, and `TicketSyncService::SwapBackendIfTrackerChanged` sets the backend, then the key. A command latching on an MCP thread while the UI thread swaps sites can get the old client with the new key, or the new client with the old key. The live write goes to the client's own site, but a write that then falls back to the offline queue is filed under the other site and replays there.
- **Cancel token.** `AppController::InitBackends` gives the startup client the shutdown cancel token; `GridContextDepsAdapter::SetBackend` does not, so after any tracker or site switch a field write blocked in the HTTP retry window is not aborted at quit.

Concrete next action:
Publish the backend and its key as one value (one `shared_ptr` to a pair, or both under one lock) and latch that, with a test that swaps between the two reads. Call `SetMutationCancelToken` in `GridContextDepsAdapter::SetBackend`, with a test that switches the backend and checks that the new client got the token.

Status: applied (2026-12-23; was: open) — #2871. `GridLiveContext::InstallBackend` publishes the client and its key under one lock and `LatchBackend` reads them back as one value; the write targets, live create, ticket prefetch and (through `IOfflineQueueDeps::LatchReplayBackend`) the three offline replay ticks use it. `GridContextDepsAdapter::SetBackend` passes the shutdown cancel token on, and `~AppController` raises it in builds without Lua too (#2895).
Last-reviewed: 2026-12-22

- 2026-12-16 · templates-s4 · [debt] · P3 — Ctrl+B and Ctrl+I do nothing in the description and comment boxes

Details:
Audit #55 phase 3 asks for formatting shortcuts. `docs/plans/shipped/input-ux-w3-description-templates.md` left them out: a focused
text field would have to own its Ctrl chords, and today the keybinding dispatcher may run a command bound to the same chord.

Concrete next action:
Plan the dispatcher rule first (a focused text field keeps its Ctrl chords), then wrap the selection in `**` / `*` from the
composer's existing input callback in `SmatchetComposerAssist.cpp`.

Status: applied (2026-12-24; was: open) — `FormatsText` in `Ui/ActionKeysPure.h` keeps the two chords from the keybinding dispatcher while a description or comment box has the caret, and `Ui/MarkdownFormatPure.h` wraps or unwraps the selection. Both keys are in `Config/FixedShortcuts.h` and `docs/guides/keyboard-shortcuts.md`.
Last-reviewed: 2026-12-24

- 2026-12-05 · W3 filter S5 review (CodeRabbit, PR #2629) · [debt] · P3 — the query autocomplete's user search asks the focused pane's tracker, not the pane that launched it

Details:
`TrackerQueryAcp_TickDebouncedUserSearch` and `TrackerQueryAcp_TickAccountIdResolve`
(`Source/Core/src/Ui/SmatchetAutocompleteUi.cpp`) start a worker that calls the `IAppUsers` facet
(`SearchUsersByQuery`, `FetchUsersByAccountIds`). `AppController` answers both from the focused context
(`SearchUsersByQueryTyped` through `callFocusedCollaboration_`), which it reads when the worker runs. Both
hosts of the shell inherit that: the Views editor (since S4) and the grid search box (S5). The box with the
caret is in the focused pane, so the trackers agree in practice. The gap is the moment between the launch and
the worker's read: if focus moves to a pane on another tracker instance then, that tracker answers, and the
first box's state keeps the rows when the caret comes back (its owner key did not change). A pick there could
put the other instance's account id in a query sent to the first one. Same class as
`2026-10-04-pane-display-value-resolution-uses-focused-backend.md` and
the 2026-11-13 dropdown-recents entry (fixed, in this file).

Fixed 2026-12-22 for the search: each box passes its own pane's cache backend key (`TrackerQueryAcp_TickPaneUserSearch`),
sends nothing while another pane has the focus, and sends again a search the tracker layer refused because the focus had
left. Covered by `GridSearch/Suggest_UserSearchLatchesThePaneItStartedFrom`.
Fixed 2026-12-24 for the account-id lookup, the same way: `FetchUsersByAccountIdsForBackendTyped` refuses a pane on
another site (it replaces the unbound `FetchUsersByAccountIds`, which nothing else called), and
`TrackerQueryAcp_TickPaneAccountIdResolve` asks again, without using up a retry, when the focus had left. Covered by
`GridSearch/Suggest_AccountIdLookupLatchesThePaneItStartedFrom` and the `Pane-bound account-id lookup` doctest.

Status: applied

# Ctrl+Shift+V trips an ImGui assertion in a build with asserts on

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-23
- **Observed on**: PR #2857, a local Linux UI-test build under Xvfb with asserts on.
- **Status**: applied

## What happened

`ui_test.run --name=PasteAsPlainText_CtrlShiftV --spawn` ends with exit code 134, and `ui_test.run --all` stops at the same case, so a full UI run cannot finish in that build:

```text
imgui.cpp:11619: ImGui::ErrorCheckEndFrameSanityChecks(): Assertion `(key_mods == 0 || g.IO.KeyMods == key_mods) && "Mismatching io.KeyCtrl/io.KeyShift/io.KeyAlt/io.KeySuper vs io.KeyMods"' failed.
```

For the paste-as-plain-text chord, `Source/Core/src/Ui/SmatchetUI.cpp` (`if (pasteAsPlain)`) takes Shift out of `io.KeyMods` and `io.KeyShift` in the middle of the frame. At the end of the frame ImGui builds the modifiers again from the keys that are down, which still include Shift, and asserts that they equal `io.KeyMods`.

A build with `NDEBUG` compiles the check out. In a build with asserts on, a person pressing Ctrl+Shift+V should hit it too; only the test was run.

## Concrete next action

1. Put `io.KeyMods` and `io.KeyShift` back before the frame ends, once the text fields and the script editor have read them.
2. Done when `PasteAsPlainText_CtrlShiftV` and `ui_test.run --all` finish in a UI-test build with asserts on.

## Resolution (2026-12-25)

`SmatchetUI::EndFrame` puts Shift back in `io.KeyMods` and `io.KeyShift` after every window of the frame has drawn, and all four hosts call it before `ImGui::Render()`. `PasteAsPlainText_CtrlShiftV` finishes and passes in a Linux Debug UI-test build with asserts on, where it aborted before, and the whole UI run finishes there: 679 of 679 passed, 306 skipped. The code that hides Shift is now in `SmatchetUI_Keybindings.cpp`. CI compiles the assertion out, so the test also holds the chord down and checks that it pastes repeatedly, which stops working when Shift is not put back.

# The unreadable views and panes toasts have no on-screen test

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-24
- **Observed on**: Issue #2898 (PR #3165)
- **Status**: applied

## What happened

An unreadable or damaged `smatchet_views.json` or `smatchet_panes.json` raises a startup toast (`layout.unreadable`, `layout.damaged`; text in `Source/Core/include/Ui/StartupConfigWarningText.h`). Unit tests cover when each is raised and which text is chosen. `StartupConfigToast` covers only the settings-file toast on screen.

## What would close it

Extend `tests/ui/startup_config_toast.test.cpp` and its driver script with a views file and a panes file over the 64 MiB read cap, and check that each toast shows its whole text in English and in French.

Resolution: `StartupConfigToast/UnreadableViewsAndPanesToastsShowTheirWholeText`: the driver starts the app on a settings, a views and a panes file over the read cap; the app raises a toast for each layout file, and the unreadable and damaged texts are drawn whole in English and in French.

# Two small follow-ups for the new spawn drivers in CI

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-24
- **Observed on**: independent review of the combined cloud PR (#3021, #3026, #3166)
- **Status**: applied

## What happened

- `scripts/dev/test-spawn-mcp-default-auth.sh` does not set `SMATCHET_DB_PATH`. By reading, its app may open the local cache in the current directory instead of the throwaway profile. The other new drivers get the path from `ui_test_isolate_home`.
- The Jira fixture job of `build-and-test.yml` has a 45 minute limit, took about 25 minutes before, and now runs three more drivers with two attempts each. If several of them retry, the job could be cancelled and hide which driver failed. It would still be red.

## What would close it

Set the path in the script, and raise the job's limit or split the job once its new normal duration is known.

Resolution: with no `SMATCHET_DB_PATH` the cache already goes into the throwaway profile (checked by running it), so the current directory was never at risk. A caller's own `SMATCHET_DB_PATH` was: `test-spawn-mcp-default-auth.sh` now unsets it. The job's limit stays at 45 minutes: on develop run 51616169494, the first green one with the new drivers, the job took 18 minutes, of which under 8 were drivers, so a second attempt of each of those drivers would end at about 26. The drivers that joined the job later (attachments, Lua run limits, `test-ui-description-composer`) are not in that figure.

# Ctrl+Enter right after a programmatic Comments reopen is not posted

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-17
- **Observed on**: plan `input-ux-w3-description-templates`, slice S5 (bucket-E case `People_CommentsPostBox`).
- **Status**: applied

## What happened

`People_CommentsPostBox` replaces the Comments viewer with another issue, reopens the first issue with `OpenCommentsModal(..., CommentsOpenFocus::Composer)`, waits for the caret to land in the post box (`ComposerActive`), then presses Ctrl+Enter. With no further frames between the caret landing and the key, nothing was posted: no "Posting comment" toast, no `AddIssueCommentPlain` call, the box kept its text. Three more frames before Ctrl+Enter and it posts. On the first open (no replace) Ctrl+Enter posted at once.

The existing `Comments_DraftSurvivesReplaceAndComesBack` (`tests/ui/field_viewer_modal.test.cpp`) also waits three frames after the reopen, so the behaviour probably predates S5; the S5 code review judged the composer's key claims an unlikely cause (it claims keys only while the people popup is open, and Ctrl+P). Not checked against `develop`.

## What to do

Reproduce on `develop` with a bucket-E case that reopens a replaced Comments viewer and presses Ctrl+Enter as soon as `ComposerActive` is true. If a user can lose the key the same way (the caret is shown in the box while the key does nothing), find where the reopen frames drop it (`OpenOrBringBackModalPopup` / the dialog scope's first frames) and fix it; if only the test engine's timing can hit it, close this as a test-timing note.

Resolution: test timing, not an app bug, and not about reopening: a first open does the same. Dear ImGui drops the key on the first two frames the caret is in the box: a text field reads no keys on the frame it becomes active, asks for its shortcuts on the next, and gets them on the one after. The text stays in the box, so a second press posts it. `DescriptionComposer/Comments_CtrlEnterPostsRightAfterTheCaretLands` checks that the key posts from the third frame on, on a first open and after a replace. Its driver, `test-ui-description-composer.sh`, now runs in the Jira fixture job.
Last-reviewed: 2026-12-25

- 2026-12-17 · shortcut-parity · [debt] · P3 — `issue.new_draft` ignores the tracker-error banner

Details:
`issue.new_draft` (`Ctrl+N`, **File → New Issue**, palette, CLI, MCP, Lua) checks only the Read-only preference. A
tracker-error banner hides the **+ New Issue** button, but the command still opens the draft row. Moved out of the shortcut-parity audit entry, which closed with `docs/plans/shipped/shortcut-fixed-keys-help.md`.

Concrete next action:
Decide whether the command should follow the button's gate (refuse with a message while the banner shows), then make
both read one predicate.

Resolution: The product decision is that a new issue can always be drafted; only Read-only refuses. The button, the draft row,
**File → New Issue** and `issue.new_draft` all ask `smatchet::ui::NewIssueDraftAllowed` (`Ui/ActionKeysPure.h`). The draft row
itself was hidden under the banner too, so the command used to open a row nobody could see. Covered by
`OfflineFirst/NewIssue_UnderTheErrorBannerIsQueued`.
Status: applied
Last-reviewed: 2026-12-25

- 2026-11-22 · input-ux-w2-tolerant-parsing · [debt] · P3 — Tolerant parsing leftover: a bare-number preference

Details:
`docs/plans/input-ux-w2-tolerant-parsing.md` (Wave 2 piece 4.5, PR #2441) left these out:

- **Bare-number unit preference (#38):** `BareNumberUnit` is a parser parameter, and every caller passes
  `Minutes`; a Preferences row would let a user pick hours.

Already tracked elsewhere: the inline line under the grid search box (#63) is in
`docs/plans/input-ux-w3-filter-without-jql.md`; the annotate checked-field UI cases are
in place (group `TolerantParse`, archived 2026-12-22).

Concrete next action:
Add the preference when a user asks for it.

Resolution: Preferences > Editing > Time estimates has "A number without a unit means": Minutes (default) or Hours
(`TrackerConfig::BareDurationIsHours`). The grid cell, Log work, paste and fill down, bulk edit and the offline conflict
resolver all pass it to the parser. Covered by `TolerantParse/DurationCell_BareNumberFollowsTheSetting` and unit tests.
Status: applied
Last-reviewed: 2026-12-25

# The Whisper banner's "Download + enable" button has no bucket-E case

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-23
- **Status**: applied (2026-12-25)

## What happened

`tests/ui/whisper_setup_banner.test.cpp` covers "No thanks", Zen mode and the answered state, but no test clicks "Download + enable". The consent check behind it is unit-tested (`tests/Plugins/Whisper/ModelDownloaderConsent.test.cpp`); what the click does to the config and the banner is not. Clicking it for real starts a model download.

## Concrete next action

Draw the banner through `WhisperPlugin::DrawMainWindowBanner` with an `IAppThreading` that keeps the background task instead of running it, click the button, and check the model, the enabled flag, the consent stamp and the progress state. The downloader is a process-wide static that then stays "running", so it also needs a way for a test to finish or reset it without the network.

Applied 2026-12-25. `WhisperSetupBanner/DownloadStampsConsentAndShowsProgress` draws the banner through the plugin host with an `IAppThreading` that keeps the task, clicks "Enable" and "Download + enable", and checks the model, the enabled flag, the consent stamp, the save request and the progress view. No reset was needed in the product code: the test puts a directory where the `.partial` file belongs, so the real worker, run at the end, stops before any request and the downloader is free again. The driver now also redirects the platform folder, where models are stored.

# No test checks that every field a tracker lets you edit can wait in the offline queue

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-24
- **Observed on**: the review of tracker parity slice S4 (#2885).
- **Status**: applied (2026-12-25)

## What happened

A catalog field without a `Family` keeps `TrackerFieldFamily::Unknown`, and `FieldEditPipelineService::FieldEditSupportsOfflineQueue` then refuses to queue its edits. Linear's new title and description had this fault until the review found it, and GitHub's built-in fields have always had it (#3299). The backend tests check field ids and options, and the queue tests build their own fields, so neither can see it.

## Concrete next action

- Add one test that takes the field catalog of each tracker client from the HTTP fixtures and checks `FieldEditSupportsOfflineQueue` for every field that is not read-only and that `FetchIssueEditMeta` marks editable.
- In the same test, check that `TryDescribeQueuedFieldValueReadable` finds the queued text in each `BuildFieldPayload` result, which is what the offline conflict dialog shows.
- Check too that the editor which commits each such field leaves a conflict base, rich or scalar. The long-text editor left none for a tracker without rich text, and only the review of the whole branch saw it.

Applied 2026-12-25. `tests/Core/EditableFieldsQueueOffline.test.cpp` takes the field catalog and the editable set of the four real clients from a loopback server and queues an edit of every editable field through `FieldEditPipelineService`. Jira names its editable fields per issue, so its case has one field of every kind the queue takes. It checks that the queue takes the field, that the row holds a conflict base from each of the two editor captures, and that the conflict dialog can read the queued value. GitHub's five built-in fields, refused until #3299 was fixed, are covered too.

# No UI test creates an issue on a GitHub or Linear pane

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-24
- **Observed on**: Issue #2882 (tracker parity, slice S1)
- **Status**: applied (2026-12-25)

## What happened

Creating an issue on GitHub or Linear was refused for lack of an issue type, and no test showed it. S1 fixes the create and pins it with HTTP and pipeline tests. The plan (`docs/plans/active/tracker-parity.md` § Verification) also promised a UI test, which needs the Windows UI-test build and was not written with S1.

## What would close it

A bucket-E case on the second-tracker pane (`tests/ui/two_tracker_panes.h`): fill the new-issue row with a title and no issue type, submit, and check that the create reaches that pane's tracker and the row appears.

Applied 2026-12-25. `GridPanes/SecondTracker_CreatesWithoutAnIssueType` opens a GitHub pane beside the Jira one, types a title into its new-issue row, leaves the issue type empty and presses Create. The create reaches the GitHub client only, and the row appears in that pane. It runs on Linux too.

- 2026-12-25 · code-review · [test] · P3 — Three layer suites report failures instead of skips when Python is missing, and some still delete a variable they never start empty
  Details: `teardown` in `coderabbit_triage.bats`, `capture_intent.bats` and `required_context_parity.bats`
  (`agent-layer/tests/bats/`) ends with `[ -n "$X" ] && rm -rf "$X"`. When `setup` skips, that test is false and bats
  reports the skip as a failure. Several other suites delete a variable that is set after a skip or only inside a test
  (for example `capture_intent` `PROJ_DIR`, `merge_watcher` `GTMP`), so an inherited value would be deleted. The names are
  unlikely in an environment; the likely ones were fixed in the-unwilling-agentic-bunch#70.
  Concrete next action: end those teardowns with `return 0`, start every variable a teardown deletes empty at file level,
  and add a lint over `agent-layer/tests/bats/*.bats` for both shapes: a `teardown()` whose last command is
  `[ … ] && rm …`, and a variable deleted in `teardown()` without an empty start at file level. Known bad cases: the three
  suites above for the first, `capture_intent` and `merge_watcher` for the second, all at layer commit 401e2df.
  Also reword the host's `.github/workflows/shell-lint.yml`, whose comment and step name still say "5-rule".
  Status: applied (2026-12-25)
  Last-reviewed: 2026-12-25

  Applied 2026-12-25. Fixed in two pull requests. The agent layer (the-unwilling-agentic-bunch#73) had 10 suites whose teardown failed after a skip, not three, and 10 that deleted a variable a skipped `setup` never sets; both are fixed there, and rule 11 of `test-shell-lint.sh` refuses both shapes in every bats suite. A `setup` that stops on an ordinary failing command was left to the next entry. That rule reads the suites of this repository too, so its 10 suites with either shape were fixed first, together with the wording of `shell-lint.yml`. With no working Python, the three named suites reported 68 failures before and 68 skips after.

- 2026-12-24 · input-ux-audit · [debt] · P2 — The Assistant message box does not grow with its text yet

  Details:
  Finding #102 of `docs/audits/INPUT_UX_AUDIT.md`: the box was always 4 lines tall, so most of a long prompt was out of sight. `AiComposerSizePure.h` held the height and counter rules, but nothing called them.
  Status: applied (2026-12-26)
  Last-reviewed: 2026-12-26

  Applied 2026-12-26. The box grows with its text from 4 to 10 lines, and to half of the room it shares with the conversation, so the buttons stay in a short panel. From 80 percent of the 8 KB limit a line above it says how full it is. Covered by `LongText_BoxGrowsToTenLines`, `LongText_ShortPanelKeepsItsButtons`, `LongText_PinsAndErrorKeepTheButtons` and `NearlyFullBox_ShowsItsSize` (`tests/ui/ai_composer.test.cpp`).

- 2026-12-24 · code-review · [debt] · P3 — text dictated into the Annotate ignore list is not saved
  Details: the Annotate settings page now draws through `SmatchetLocalizedImGui`, so its ignore list
  (`DrawAnnotateAnalysisFields`, `Source/Core/src/Ui/AnnotateAnalysisUi_Preferences.cpp`) accepts dictation. Dictated text
  reaches the buffer without marking the field as edited, so `IsItemDeactivatedAfterEdit` stays false and leaving the
  field saves nothing unless a key was typed too. Comparing the list on every exit is no fix by itself: the buffer holds
  4096 bytes, so a longer saved list would be cut short by a visit.
  Concrete next action: compare with the buffer's text from when the field was activated, and add a bucket-E case for
  dictated text saved, an unedited visit saving nothing, and an oversized list surviving.
  Status: applied 2026-12-25. The shared dictation hook (`HookDictationOnLastItem`) now marks the field edited, so
  leaving it saves; a visit without a change still saves nothing (`AnnotatePrefs/IgnoreListSavesDictatedText`).
  Last-reviewed: 2026-12-25

- 2026-12-25 · code-review · [debt] · P3 — Bulk Import does not say its preview is out of date after dictation into the source box

Details:
An edit in the Bulk Import source box shows "The text changed after this preview was made" (`DrawBulkImportRunControls` in
`Source/Core/src/Ui/SmatchetBulkTicketsUi.cpp`). Text dictated into the box goes into the buffer through the dictation
router, which has ImGui reload it, and a reload is not reported as an edit. The line stays away, and Run import sends the
rows of the old preview.

Concrete next action:
Compare the source with the text last parsed (or mark the preview out of date when the router reloads this field), with a
bucket-E case beside `BulkImport/Source_EditMarksThePreviewStale` in `tests/ui/bulk_import_source.test.cpp`.

Status: applied 2026-12-25. The dictated text did not arrive at all: the buffer was always exactly as long as its text,
and the router kept a pointer into it across a file load. The source is now a `std::string` drawn with
`SmatchetInput::Multiline`, which takes dictated text and reports it as an edit
(`BulkImport/Source_DictationMarksThePreviewStale`).
Last-reviewed: 2026-12-25

- 2026-12-23 · batch/app merge · [debt] · P3 — Dictation still appends in the long-text editor

Details:
Text fields take dictated text at the caret or over the selection, `std::string` fields included. One kind does not:
the long-text editor registers its buffer without a caret (`TicketFieldEditor_Modal.cpp`), so dictation there goes to
the end of the text.

Concrete next action:
Insert at the editor's caret or selection.

Status: applied 2026-12-26. The long-text editor registers as the owner of the keyboard and puts dictated text in at its
caret or over its selection, as one undo step (`tests/ui/field_viewer_modal.test.cpp`). The command palette search takes
it at the caret too (`tests/ui/command_palette_inline_typing.test.cpp`).
Last-reviewed: 2026-12-26

- 2026-12-25 · code-review · [test] · P3 — Bats teardowns delete an inherited path when setup fails on a command
  Details: rule 11 of `agent-layer/agents/scripts/core/test-shell-lint.sh` accepts a variable that `setup` sets before its first `skip`, `return` or `exit`. `setup` also stops on any failing command, such as `git rev-parse` in a repository with "dubious ownership", and bats still runs `teardown`. If the environment holds a variable of the same name, `rm -rf "$NAME"` then deletes that path. Reproduced on `git_janitor.bats` with a failing `git` and `WORKDIR` set; that suite is fixed. 51 more layer suites and 22 of this repository's have the shape. It needs a failing command and an inherited name at once, so it is rare.
  Concrete next action: add `NAME=""` at file level to the 22 suites here, then to the 51 in the layer, then let rule 11 accept only file-level values (and `setup_file`, whose variables an empty start would wipe). To list them, stop the scanner from counting assignments in `setup`.
  Status: applied (2026-12-26)
  Last-reviewed: 2026-12-26

  Applied 2026-12-26. Fixed in this pull request (22 suites) and in the-unwilling-agentic-bunch#74 (51 suites), where rule 11 of `test-shell-lint.sh` now accepts a value from `setup` only when nothing before it can fail. With a failing `git` and every such variable pointing at a marker folder, the old suites deleted 77 of 85 folders and the new ones none.

# Opening the cache while another process repairs it

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-29
- **Status**: applied (2026-12-29)
- **Last-reviewed**: 2026-12-29

## What happened

A review with random overlapping runs (Linux) found a window that is older than #3487: one process repairs the local cache while another one has just opened the same file and holds no lock yet. `RebuildFreshAfterCorruption` moves the file aside, and the second process goes on in the renamed file (`LocalCacheManager::OpenAt_`), but SQLite looks for the `-wal` by the old name, which now belongs to the fresh file. Queued changes were then sent twice in some runs. Windows was not tested; an open file cannot be renamed there.

## Proposed change

After the first lock of an open, check that the path still names the file that was opened (device and inode), and open again if not. Test it with a second process that is stopped between its open and its first lock.

## Resolution

`lcm_detail::OpenDatabaseFile` takes the shared lock on the file handle before SQLite looks for a WAL, asks whether the file has moved, and opens the path again if so. The check comes before the first statement, not after it as proposed, because the first statement already reads the WAL. A related window in the repair is closed too: it no longer moves a `-wal` or `-shm` that a process made between its renames. Tests: "a database that is moved aside while it is being opened is not used any more" and "a session that starts between the two moves of a repair keeps what it queues" in `tests/Core/LocalCacheQueueSurvival.test.cpp`.

# The test target does not define NOMINMAX

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: applied (2026-12-29)
- **Last-reviewed**: 2026-12-29

## What happened

The product targets define `NOMINMAX` (`Source/Core/CMakeLists.txt`), `SmatchetTests` does not (`tests/CMakeLists.txt`). `std::min(` in two cache files therefore compiled in the product and failed in the Windows test build of #3487. The define inside such a file does not help when a header above it has included `windows.h` already. Linux builds cannot show it.

## Proposed change

Define `NOMINMAX` and `WIN32_LEAN_AND_MEAN` for `SmatchetTests` on Windows, as the product targets do.

## Resolution

`tests/CMakeLists.txt` defines both for `SmatchetTests` on Windows.

# The "Take over unsent changes" row: no drawn test, no busy cue

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-28
- **Status**: applied (2026-12-29)
- **Last-reviewed**: 2026-12-28

## What happened

The review of the fix for #3454 and #3460 left two small points:

1. **No test draws the row.** `DrawOlderQueueRow` (`Source/Core/src/Ui/SmatchetPreferencesUi_General.cpp`) offers the changes an older version queued. `AppControllerStartupCacheOpen.posix.test.cpp` covers the status and the function the click calls, but a change that stops the row from being drawn would pass every test, and the user would not be told of the changes.
2. **The button stays enabled while a take-over runs.** A second click only gives the toast "The local cache is busy" (`takingOverOlderQueues_` refuses it, tested), and nothing on the row says that the first one is at work.

## Proposed change

A UI-engine (bucket-E) test that opens Preferences > General with an older file holding two queued changes, sees the row, clicks it and sees the row go. With it, disable the button and show a short text (English and French) while the take-over runs.

## Resolution

The button is off and "Taking over the changes..." stands beside it while `IAppSync::IsTakingOverOlderQueues()` holds. The UI test `LocalCacheNotice / OlderChangesRowTakesOverAndGoesAway` draws the row, clicks it with the older file in use and again when it is free, and sees it go. Its older file is empty, so that nothing gets into the test app's own queue; taking over real changes is covered by `AppControllerStartupCacheOpen.posix.test.cpp`.

# Nothing fails when the text table holds the same key twice

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-25
- **Status**: applied (2026-12-28)

## What happened

A second `views.delete` row was added to `kEntries` in `SmatchetLocalization.cpp` with a different English text. It compiled, and the lookup quietly used one of the two. `test-localization-drift.sh` compares a call with its row but does not look for a repeated key. A reader found it.

## Concrete next action

Add a unit test that walks the table and fails on a repeated key. The table has none today (checked 2026-12-25).

## Applied

`SmatchetLocalization::BuiltInKeys` returns the table's keys, and a case in `tests/Core/LocalizationCoverage.test.cpp` fails on one that is there twice. A planted duplicate fails it. The table has 1,672 keys and none repeats.

- 2026-12-26 · orchestrator · [test] · P2 — CI counts a skipped UI test as passed, so a broken one can hide behind its skip
  Details: the Bucket-E lane of PR #3372 reported "844/844 passed", 380 of them skipped. Most of those wait for a fixture that another lane sets up, but nothing checks that each test runs in at least one lane. Some do not. Two of them, `NotificationCenter/OpenViaToastClickRequest_RendersRowsAndClears` and `FuncSizeWindowRender/AuditWindow_RendersAndShowsRefreshButton`, returned early under software GL, with a comment that they pass on real GL. They failed there on every run, because the tests were out of date (a second click to confirm, an icon button's id); both are fixed and no longer skip. Two more tests still skip for the same stated reason and pass on a real display: `FuncSizeMainUi/BulkImportWindow_RendersAndShowsLoadFile` and `TrackerFirstRun/VerifiedPinClearsOnWindowClose`. No CI lane runs those two. Nor does one run the two cases in `linear_deterministic_backend.test.cpp`, `MobileDesktopLayout/RoundTrip_KeepsEveryWindowDocked`, `DockedTabFocus/DockedSibling_SelectDockedTabRaisesTab`, `AiAssistant/DockSwap_LiveHostProbe_PanelMigratesNode` or `ScenarioLuaProvider/WorkingDirectoryScriptIsIgnored`: found by comparing the skips in that log with what the other lanes select.
  Concrete next action: have the lanes write the names of the tests they really ran, and fail a check that compares the union with the registered tests, apart from a short list with a reason per name. Then find out why the two tests with a software-GL skip fail there, and drop `SmatchetUiTestIsHeadlessSoftwareGl`.
  Status: applied (2026-12-28)
  Applied 2026-12-28. `ui_test.run` writes the names of the tests that ran, skipped and failed to a file when `SMATCHET_UI_TEST_RECORD_DIR` is set, each bucket-E job uploads those files, and the CI job "Every UI test runs in a lane" (`scripts/ci/ui-test-coverage.py`) fails on a test that skipped in all of them. `tests/ui/not-run-in-ci.txt` lists the exceptions, each with a reason. The software-GL skips and `SmatchetUiTestIsHeadlessSoftwareGl` are gone: both tests pass under software GL, alone and inside the full run. The Linear pair, the grid header's fixture case and two hierarchy groups joined the fixture lane. The mobile round trip could run nowhere, because the test engine detaches the layout file while a test runs; the test now attaches one. The docked-tab case docked its windows before they existed, and one of its assertions (focus alone never raises a docked tab) was wrong.

# The release workflow does not capture the release's fixture set by itself

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-26
- **Status**: applied
- **Last-reviewed**: 2026-12-28

## What happened

Release gate R4 ([plan](../../plans/shipped/release-gate-r4-release-fixtures.md)) keeps the data each published build writes under `tests/fixtures/releases/<version>/` and opens every set with current code in `tests/Core/ReleaseFixturesCompat.test.cpp`. The sets for v0.6.9 and v0.7.0 were captured by dispatching `.github/workflows/release-fixtures-capture.yml`. Nothing makes the next release add its own set: the release workflow was being changed by another pull request (release gates R1 and R2) when R4 landed, so the capture was left as a manual dispatch described in `tests/fixtures/releases/README.md` § Adding the set for a new release. A release that skips it leaves that version's data format untested from then on, and nothing fails.

## Resolution

- `release.yml` captures the set from the zip it built (`capture-fixtures`, a gate: `publish` needs it) and, once the release is public, pushes it to the branch `release-fixtures/<tag>` (`store-fixtures`). A person opens the pull request from the link in the run summary: one opened with the run's own token would start no checks.
- `prove-commit` refuses a release while an earlier published one has no set in the tagged commit (`capture-release-fixtures.py published`).
- The same capture (`scripts/publish/capture-built-release.sh`) runs on every develop commit in `windows-x64-installer`. Trying it on a current build found that `config.set` had come to need a confirmation, which would have stopped the next release at the capture; the script now confirms when the build asks.
- Not needed yet: a reader for `smatchet_field_catalog_cache.json`. The Linear fixture backend still writes none, and `ReleaseFixturesCompat.test.cpp` fails on a file it has no reader for.

# The daily sweep for red checks on `develop` stops at the first failed read

- **Category**: infra
- **Priority**: P2
- **Date**: 2026-12-29
- **Observed on**: #3443 (see its entry in `postmortems.md`)
- **Status**: applied (2026-12-29): the sweep reads page by page with a time limit for each request, says why a read failed, and goes on without a commit it cannot read (agent-layer #82). The open question, how soon a compile error should get its Issue, has its own entry, `infra/2026-12-29-develop-red-sweep-runs-once-a-day.md`.

## What happened

`develop-red-sweep.yml` opens an Issue for a check that is red on `develop`. It is the only scheduled alarm for the jobs that run after a merge; the session-start note reads the newest commit only, and ignores jobs that still wait for a runner. Its runs of 2026-12-27 and 2026-12-28 failed with `cannot read develop's check runs` (runs 52125035337 and 52354613112), and nothing reported that either. The script asks for the check runs of up to 30 commits, and stops as a whole when one of these requests fails. The request's error text is thrown away (`2>/dev/null` in `_dt_api`), so the log does not say what failed. The likely cause is the time limit: `_dt_api` allows 10 seconds for all pages of a read together, and from this container the check runs of two of the last 30 commits took 10.4 s (`00cd9d84b`, 12 pages) and 16.1 s (`17054d52d`, 16 pages).

The sweep also looks once a day, and opens an Issue only after three red runs. When `Windows x64 installer smoke` failed on `develop` from 02:06 UTC on 2026-12-29, the next sweep was hours away.

## Concrete next action

In `agent-layer/agents/scripts/core/develop-tip-required-green.sh`: apply the time limit to each page, or raise it; log why a request failed, a timeout (exit code 124) included; and when a commit still cannot be read, go on without it and name it in the log. Test it with a `gh` stub that fails for one commit. Then decide whether a compile error in a post-merge job should wait for three runs and for the next morning.
- 2026-12-28 · orchestrator · [test] · P2 — A pull request that changes a contract snapshot can go stale while it waits, with every check green
  Details: #3478 added `tests/contracts/commands-app.snap`. While it waited for runners, #3456 landed on `develop` and gave two arguments that file records (`ai.send-once timeout-ms`, `whisper.transcribe-once seconds`) a range. There was no text conflict, and the checks of #3478 had run against the `develop` from before #3456, so both pull requests could be green and `develop` red after the second merge. It was noticed by reading; no gate would have. The opposite order has the same gap: a pull request that changes a surface and branched before a snapshot of it existed holds no snapshot in its diff. The same holds for any snapshot that waits: `commands.snap`, `mcp-tools.snap`, `config-keys.snap`, `lua-api*.snap`, the tracker request files and the `*-app.snap` files.
  Concrete next action: add a check that needs no build, before the merge and in the all-checks-green sweep. Take the `develop` commits between the one the pull request's tests ran against (first parent of the tested merge commit) and the tip. Block with "merge develop and run update-contract-snapshots.sh" in two cases: the pull request changes a `tests/contracts/*.snap` file and one of those commits touches a path the surfaces are built from; or the pull request touches such a path and one of those commits changes a `tests/contracts/*.snap` file. The enumerator is one list of paths kept in the check itself: `Source/Core/{include,src}/Commands/`, `Source/Core/{include,src}/Config/`, `Source/Core/{include,src}/Tracker/`, `Source/Core/src/AppController_LuaBindings*`, `Source/Core/include/Lua/`, `Source/Core/include/SmatchetDefaults.h`, `Source/Core/src/MarkdownToAdf.cpp`, `Source/Plugins/`, `tests/contracts/`, `tests/support/*Contract*`. Replay: for #3478 at `75d2dba0a`, `e70257e07` (#3456) touches `Source/Core/src/Commands/` and `Source/Plugins/Whisper/WhisperPlugin.cpp`, so the check blocks. Regenerating at the tip in the summary gate would be exact, but costs a build of both test binaries and, for the `*-app.snap` files, of the application. The path list is an approximation both ways: it also blocks on a commit that changes no surface (the cost is one merge of `develop`), and it misses a surface built from a path that is not on it.
  Status: applied (2026-12-29)
  Applied: `scripts/ci/stale-contract-snapshots.py`, started by `.github/workflows/stale-contract-snapshots.yml` when a push to `develop` touches a surface path or a snapshot. It publishes the status `Contract snapshots are current`, red on a stale head, which the merge gates block on like any other check. Two changes to the proposal. The tested `develop` commit is read from the creation time of the newest "Build and test" run, because GitHub does not keep the merge commit. The rule is narrower: a changed snapshot goes stale only when the same surface's snapshot changed on `develop`, and code only when `develop` got a NEW snapshot, since a pull request that changes a recorded surface is red in its own tests until it updates the file. A merge made before the workflow has run is still not stopped.
  Last-reviewed: 2026-12-28

# The release UI suite kills an app that is still shutting down, and its report with it

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: applied (2026-12-29)
- **Last-reviewed**: 2026-12-29

## What happened

`cmd ui_test.run --spawn` waits 10 s for the app to exit, then prints "still shutting down" and answers ok. `scripts/publish/run-release-ui-suite.sh` ends the app right after that and reads its log. A sanitizer report late in the shutdown, or an app that never exits, is then a pass. `sanitizer-nightly.yml` runs this script on both sanitizer builds.

`scripts/ci/ui-monkey-soak.sh` and `ui_test_capture` (with `UI_TEST_CAPTURE_DIR`) already wait, and count an app that stays as a failure.

## Proposed change

Wait for the app's exit in `run-release-ui-suite.sh` too, and move the wait and the sanitizer pattern into one shared file, so the three runners cannot differ. The rule for which CLI results may be tried again belongs there too. Cover it in `tests/bats/release_ui_suite.bats`.

## Resolution

`run-release-ui-suite.sh` waits up to 120 s for the app after the CLI returns (`wait_started_from_gone`, `scripts/publish/lib/own-processes.sh`). A report written meanwhile and an app that never exits are failures, and neither is tried again. The sanitizer pattern is one shared function there, used by this script and by `ui-fixture-suite.sh`. The rules for what is tried again were left apart on purpose: this script repeats an attempt that ran no test, the fixture suite a driver that failed. `ui-monkey-soak.sh` uses both too (point 9 of `2026-12-28-release-soak-gate-follow-ups.md`).

# The upgrade matrix cannot put a draft in the data it upgrades

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-26
- **Status**: applied
- **Last-reviewed**: 2026-12-28

## What happened

Release gate R3 ([plan](../../plans/shipped/release-gate-r3-upgrade-matrix.md)) installs each published release, has that build create data through its command endpoint, installs the new build over it and checks the data. The audit's data set names drafts. No published build (v0.6.9, v0.7.0) has a drafts store, and no build, the current one included, has a command that writes `smatchet_drafts.json`: a draft is written only from the create and edit windows. So the matrix creates settings, a view, a layout, cached tickets, queued ticket creations and an edited Lua hook, and no draft. A release that loses or corrupts drafts on upgrade is not caught by it.

The matrix does not write a drafts file by hand (that would test the test's idea of the format, not a build's). It reads each build's command list and fails a row when a build offers a `draft.*` command, with "this build can create drafts; add them to the data set", so the gap cannot stay open unnoticed once the command exists.

Queued comments and transitions have the same limit. A queued field edit may be reachable (`ticket.set_field` exists in 0.6.9 and 0.7.0, but there it sends the edit straight to the tracker (`app.SubmitFieldEdit`, `Commands/Builtin/BuiltinCommands_TicketMutations.cpp:60` at both tags) and fails when the tracker is out of reach. In those builds only the grid queues an edit (`SmatchetGridFieldEditPipeline.cpp:50`), so `ticket.set_field` cannot put one in an old build's queue. `debug.grid.edit-burst` (`BuiltinCommands_Perf.cpp`, registered at both tags) goes through the grid path and may queue one with `count=1` once the Jira stand-in serves a field catalog and edit metadata; read in the source, not tried.)

## Concrete next action

1. Add a command that saves a draft the way the create window does (for example `draft.save` with the draft's fields, and `draft.list`), in `Source/Core/src/Commands/`, with its unit test.
2. In `scripts/publish/upgrade-matrix.py`: replace the tripwire in `setup_session` with a step in `create_data` that saves a draft when the build has the command, read it back in `read_state`, and compare it in `check_intact` (present and equal after the upgrade; file untouched by the uninstaller). Add the matching fault to `tests/support/upgrade_matrix_stub.py` and a case to `tests/bats/release_upgrade_matrix.bats`.
3. The first release that has the command is the first row that carries a draft; older rows keep running without one.

## Resolution

`draft.save` keeps an unsent issue where the Create issue window keeps its own, and never replaces a kept draft. `draft.list` says which drafts are kept (box, subject, size, time) and never returns a text. The upgrade matrix saves a draft with a build that has the commands and compares the listed sizes and the texts in `smatchet_drafts.json` after the upgrade, the downgrade, each quit and the uninstall. A build with a `draft.*` command the matrix does not use still fails its row. Until the next release is published only the downgrade row carries a draft, because v0.6.9 and v0.7.0 cannot make one.

# A failed `ResizeBuffers` leaves the DX12 renderer without render targets

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-29
- **Status**: applied
- **Last-reviewed**: 2026-12-29

## What happened

`Dx12Bootstrap::Resize` (`Source/Standalone/Dx12Bootstrap.cpp`) releases the back buffers before `ResizeBuffers`. When that call fails, the render targets stay null and the next frame uses them.

Found in the review of #3504.

## Proposed change

On failure recreate the targets of the old size, or skip frames until a later resize succeeds, and log the result once. Put the decision in `Dx12GpuWaitPure.h` and test it there.

## Outcome

Done in the same PR as the random-walk change (refs #3508): after a failed `ResizeBuffers` the renderer asks for the back buffers again, draws nothing when there are none, and retries on the next frame. A real failed call was not produced in a test.

# No test covers the kept frame-latency signal in `Dx12Bootstrap::BeginFrame`

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: applied
- **Last-reviewed**: 2026-12-29

## What happened

After a failed `Present` the renderer keeps the latency signal and must not wait for a new one. Removing the `!HoldsPacingSignal` condition fails no test; drawing could then stop again after repeated `Present` failures.

Found in the review of #3504.

## Proposed change

Add `grep -q '!CheckDeviceLost() && !HoldsPacingSignal' <<<"$all"` to `tests/bats/dx12_bounded_waits.bats`, or move the condition into `DecideFrame` and test it there.

## Outcome

Done in the same PR as the random-walk change (refs #3508): the check is in `tests/bats/dx12_bounded_waits.bats`.

# Three paths of `QuitSpawnedChild` have no test

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: applied
- **Last-reviewed**: 2026-12-29

## What happened

`scripts/dev/test-spawn-outcome.sh` covers a refused `app.quit` after a good run and after a timeout. The retry after `rate-limited`, the poll that keeps the exit code of a child that ended by itself, and the calls from the two `catch` blocks in `CliDispatch.cpp` were checked by reading only.

Found in the review of #3504.

## Proposed change

Put the decision (refusal, child state → retry, leave or stop) in a pure function in `Source/Standalone/CliSpawnExit.cpp` and test it in `tests/Core/CliSpawnExit.test.cpp`.

## Outcome

Done in the same PR as the random-walk change (refs #3508): `NextSpawnQuitStep`, with tests. That the two `catch` blocks call the helper is still checked by reading only.

# The UI monkey soak gets no dump of an app that changed its MCP token and then hung

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: applied
- **Last-reviewed**: 2026-12-29

## What happened

When a walk times out, the CLI asks the app to quit. An app whose token changed refuses, and the CLI stops it before `scripts/ci/ui-monkey-soak.sh` can take the dump. The run still fails and keeps its seed, but the stacks are lost.

Found in the review of #3504.

## Proposed change

An environment switch, set only by the soak script, that makes the CLI leave a refusing app alone after a timeout; the script then takes the dump and ends the app, as it does for other hangs.

## Resolution

2026-12-29: `SMATCHET_SPAWN_KEEP_REFUSING_APP=1`, set by `scripts/ci/ui-monkey-soak.sh`, makes the CLI leave an app that refuses `app.quit` after a timeout running and print its process id; the script then dumps and ends it. Tested in `tests/bats/monkey_soak.bats` with stand-ins and in `scripts/dev/test-spawn-outcome.sh` with the real app.

# No release gate compares whether a build completes replayed issues without a sync being asked for

- **Category**: test
- **Priority**: P1
- **Date**: 2026-12-29
- **Status**: applied
- **Last-reviewed**: 2026-12-30

## What happened

The `replay` and `github-replay` sessions of the differential run (`scripts/publish/differential-run.py`, release gate R5) start a build with two creates in its offline queue, wait until the tracker has received both and the queue is empty, and then send `sync.incremental` before they list anything. The sync is asked for because the sync a build runs at its start may list the issues before the queue delivers them and store its answer after; which of the two wins is timing, in every build.

With that step the run no longer examines one thing a user sees: after queued creates are delivered, does the build itself bring the new issues to a complete row (status, assignee, priority, dates, description) in the same session, with no sync asked for? The published v0.6.9 and v0.7.0 had the status of every replayed issue 0.2 s after the queue was empty (job 162620594942 of the lane, measured by a wait this entry's change removed). In one draft run against a develop build (job 162506947857) the candidate held only the issue type and the summary of the two new issues until the next session. That is one run and not proven; by reading, the path is the create branch of `OfflineQueueService.cpp` near line 2518. A build that regressed here would pass R5.

## Proposed change

One of two:

1. A step in the replay sessions that lists the issues after the queue is empty and the build is quiet, before any sync is asked for, compared as a stream of its own and marked as timing-dependent in the old build only when the old build is seen to vary. The explicit sync and the present comparison follow it unchanged.
2. A bucket-E test that queues a create offline, reconnects and asserts the complete row without a sync command. It covers the candidate only, not the comparison with the previous release.

Until then `scripts/publish/INSTALLER_SMOKE_TEST.md` (limits of the differential run) states that this is not compared.

## Resolution

The suspicion was right: a sent issue kept only what the user had typed until the next sync or change check (#3511). #3515 fixes it: the replay reads the created issues back. The `Saved issue:` cases in `tests/Core/AppControllerSavedIssueInPane.posix.test.cpp` pin that the row gets its status with no sync asked for (proposal 2, without the window). The comparison with the previous release is still not made (proposal 1): v0.6.9 and v0.7.0 fill the row in or not depending on timing, so a stream for it would compare chance. `INSTALLER_SMOKE_TEST.md` keeps that limit.

# No release gate compares what view.save_active and view.save_as_new do when they save

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-29
- **Status**: applied
- **Last-reviewed**: 2026-12-30

## What happened

`view.save_active` and `view.save_as_new` save a query that was typed into the grid's search box and is not saved yet. The only code that puts a view into that state is the search box itself (`SmatchetUI::applyQueryToActiveView` in `Source/Core/src/Ui/SmatchetGridSearchUi.cpp`); no command does. The differential run of release gate R5 (`scripts/publish/differential-run.py`) drives a build through commands only, so it cannot give these two their precondition.

The script therefore sends both and holds them to the refusal they document ("The active view has no unsaved query change."). Every report prints them as `REFUSAL ONLY`. What a successful save writes to the views file, sends to the tracker or answers is compared by no release gate: a regression there passes R5.

## Proposed change

One of two, and the first is a product decision:

1. A command that sets the active view's query as the search box does (the unsaved state included). The script then types a query, saves it both ways and compares the views file. Needs the owner's yes, because it adds to the command surface.
2. A bucket-E step (the UI test engine types into the search box, then Ctrl+S and Ctrl+Shift+S) that pins the saved view. It covers the candidate only, not the comparison with the previous release.

Until then the `REFUSAL ONLY` lines of the report are the record of the gap.

## Resolution

Proposal 2 is in place. Two `GridPanes` tests in `tests/ui/grid_pane_windows.test.cpp` type a query into the search box and read the views file after the save: `UnsavedQuery_SaveWritesTheTypedQuery` (Ctrl+S) and `UnsavedQuery_SaveAsNewLeavesTheOldViewAsSaved` (Ctrl+Shift+S). A comparison with the previous release needs a command that types a query, which is the owner's decision (proposal 1); until then the report keeps its `REFUSAL ONLY` lines.

# The recording Jira stand-in does not check that a request came from the client under test

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: applied
- **Last-reviewed**: 2026-12-30

## What happened

The recording stand-in for Jira (`scripts/publish/lib/differential_jira.py`, used by the differential run of release gate R5 and by the request snapshots of gate R6) listens on a loopback port and records every request it receives. It does not check who sent one. Another process on the same machine that reaches the port during a run adds a request to the record. The effect is a false failure (a request one build "sent" and the other did not), or one more line in a snapshot that somebody regenerates locally. The review of #3468 named this; that pull request left it open, and no backlog entry was written then.

On a hosted CI runner nothing else talks to the port, so the gate's verdicts there are not affected. The control today is the review of a regenerated file's diff.

## Proposed change

A marker per run on every client request: the run generates a random value, the client under test is started with it (a request header the stand-in requires, set through the per-source base URL or a test-only setting), and the stand-in refuses and counts a request without it. A refused request fails the run as a harness problem and is never recorded. This needs a way to make the published builds send the marker, which the old build of a pair does not have, so the first step is to find out whether the path of the base URL can carry it.

## Resolution

Applied 2026-12-30. The credential every client request already carries is the marker, so no product change was needed and the published builds send it too: `scripts/publish/differential-run.py` makes a new token for each run. The stand-in answers 401 to a request without it; the run then fails with a message that names the request, and the request stays out of the record. Tests: "a request without the run's credential fails the run and is no difference between the builds" and "the stand-in's credential is a new one in every run" in `tests/bats/release_differential.bats`.

The request snapshots of gate R6 do not use this stand-in. They come from C++ tests with a recorder of their own (`tests/support/TrackerRequestRecorder.h`), where a stray request still shows as one failed local run.
