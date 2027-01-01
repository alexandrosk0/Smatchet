# Agent self-improvement — applied (archive partition 2026-10)

> Rotated slice of [`applied.md`](applied.md) (see its header for format /
> categories / workflow). Entries whose original surface date falls in
> 2026-10, sorted latest first. Append-only via
> `agents/scripts/core/rotate-applied-md.sh`; do not file new work here.
>
> **Deleted-runtime banner (2026-05-21)** — entries below that reference the
> agentic-flow C++ runtime (`AgenticHandoffController`, `AgenticTriageController`,
> `AgentProposalStore`, `ClaudeCodeLocalRunner`, `PrCommentWatcher`,
> `PrCheckRunWatcher`, `HarnessRunState`, `CoderabbitCommentClassifier`,
> `CiFailureClassifier`, the `dispatch_source` enum, the sentinel-file protocol,
> `agent/<proposalId>` worktrees, the `coderabbit-react-loop` design,
> `agents/handoff-implementer.md`, `agents/pr-iterator.md`) refer to code
> removed 2026-05-21 (v1 PR1 of `../../plans/shipped/github-tracker-backend.md`,
> merge sha `b1d241bc`). Preserved as historical record of what was tried.

<!-- Latest first. Appended by rotate-applied-md.sh only. -->

# `All checks green` fails fast on a concurrency-cancelled run before the newer run of that workflow has registered

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-10-23
- **Observed on**: PR #2364, head `1f0554a2`.
  - Adding `cr-out-of-band` and `cr-disposition:cr-auto-review-disabled` together (02:48 UTC) fired `perf-pr-fast.yml` twice.
  - Run 39891559599 (#4126) was cancelled by the workflow's concurrency group at 02:48:17; run 39891559948 (#4127) passed `Perf PR-fast (windows-2022)` at 02:48:29.
  - `All checks green` run 39891559984 read the head at 02:48:28, before #4127's check run was listed. It saw only the cancelled one and ended `RED Perf PR-fast (windows-2022) (cancelled)` at once.
  - A plain re-run of the aggregate was the whole recovery: the newest run was already green.
- **Status**: fixed: the layer fix merged as the-unwilling-agentic-bunch#11 (`43273a6`); the host pointer moves to it in the bump PR that carries this line

## Why

`agent-layer/agents/scripts/core/all-checks-green.sh` exits 1 on the first blocking red (header: "first blocking red -> exit 1 at once (fail fast)"), and `cancelled` counts as red. Only an all-green verdict gets the `ACG_SETTLE_SECONDS` re-poll.

A run cancelled by a `cancel-in-progress` concurrency group always has a newer run of the same workflow behind it, but that run's check runs can appear a few seconds later. In that window, the cancelled run is the newest one the aggregate can see, so its red is not yet GitHub's verdict.

This is the opposite shape from `2026-10-14-all-checks-green-cancelled-concurrency-twin-hides-green-run.md`. There, the cancelled run was the newer one and the red was correct. Here, the cancelled run is the older one and the red is premature.

## Proposed fix

In the layer script, treat a newest-per-name check that concluded `cancelled` as pending, not red, until it has stayed the newest for one settle interval (`ACG_SETTLE_SECONDS`). Then fail as today. Any other red stays fail-fast.

A bats case should pin both shapes:
- cancelled, then a newer green run appears within the grace: green;
- cancelled with no successor after the grace: red, still pointing to the re-run recovery.

The cost is at most one settle interval of extra wait on a truly cancelled check.

  Resolution (2026-12-22): fixed by the layer's #11.

# `All checks green` stays red on a cancelled concurrency twin in a newer suite (correctly), but its red line did not say how to clear it

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-10-14 (corrected 2026-10-18)
- **Observed on**:
  - PR #2296, head `f30fa442`. Adding two labels at once (`cr-out-of-band`, `cr-disposition:cr-auto-review-disabled`, 18:10 UTC 2026-10-13) fired `perf-pr-fast.yml` twice. Run 38444613130 went on to pass `Detect perf-relevant changes` and `Perf PR-fast (windows-2022)`. Run 38444613295, created a moment later, was cancelled within a second by the workflow's concurrency group.
  - `All checks green` (run 38444613478) failed at 18:10 and again on a manual re-run at 20:33, both times naming only those two checks as `RED … (cancelled)`. Every other check on the head was green.
  - It passed at 21:24 only after the cancelled run 38444613295 was itself re-run (`rerun_workflow_run`) and succeeded.
- **Status**: fixed: the layer fix merged as the-unwilling-agentic-bunch#9 (`b60c11c`); the host pointer moves to it in alexandrosk0/Smatchet#2367

## Correction

The first version of this entry (#2343) called the aggregate's red a false red and proposed skipping a cancelled run when a non-cancelled run of the same name exists. That was wrong, and the proposed rule is unsafe:

- `Perf PR-fast (windows-2022)` is a required context (`project.config.json` § `branch_protection.required_contexts`).
- GitHub's required-check evaluation reads the newest workflow run for a check name. That is what made PR #2071 unmergeable with `405 Required status check "Perf PR-fast (windows-2022)" is cancelled` while the poller read green (`applied-2026-08.md`, the entry the poller's suite-aware dedup came from).
- So on #2296 the cancelled twin blocked the merge on GitHub's side too, and the aggregate's red was correct. Skipping the cancelled run would have reported green on a PR GitHub refuses to merge, recreating #2071's false green in the aggregate.

The recovery used on #2296, re-running the workflow run that owns the cancelled check, is the documented one: `agent-layer/docs/agent-rules/merge-gates.md` § "The `405 ... is cancelled` recovery".

## What was actually missing

The aggregate's red line said only `(cancelled)`. Re-running the aggregate cannot clear that state, and nothing on the line pointed at the recovery, so the obvious next step (re-run the red aggregate) was wasted. The merge-gate poller already warns about this shape before a merge; the aggregate did not.

Two labels added at once produce the shape routinely: each `labeled` event starts every workflow that triggers on it, and a `cancel-in-progress` concurrency group may cancel the run in the newer suite. The CodeRabbit and plan-lock waivers each take two labels.

## Fix

In the layer (`agent-layer/agents/scripts/core/all-checks-green.sh`), when a check's newest run is cancelled and an older run of the same name in a different suite did not end cancelled, the verdict stays red, and the line reads `cancelled in a newer workflow run, which GitHub evaluates; re-run that run: <its URL>`, pointing to the documented recovery. The check-runs fetch now carries `details_url` for that. Two bats cases pin it (the hint, and the plain `(cancelled)` line for a lone cancelled run or one over an older cancelled twin), and `merge-gates.md` describes the aggregate's line and the two-label trigger.

Not changed: the per-name pick itself. It matches GitHub's evaluation and must stay that way.

  Resolution (2026-12-22): fixed by the layer's #9.

# `test-markdown-links.sh` crashes on Windows when a changed doc holds a character cp1252 cannot decode

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-07
- **Observed on**: pre-ship for alexandrosk0/Smatchet#2330 on Windows. A new backlog entry quoted the warning-sign emoji, whose UTF-8 encoding contains byte 0x8f. cp1252 has no character for 0x8f.
- **Status**: applied (2026-12-22; was: open)

## What happened

`_added_lines()` in `agent-layer/agents/scripts/core/test-markdown-links.sh` runs `git diff` through `subprocess.run(..., text=True)`. That decodes the output with the locale encoding, which is cp1252 on Windows. Byte 0x8f, or any other byte cp1252 leaves undefined, raises `UnicodeDecodeError` in the reader thread. `.stdout` comes back as `None`, and the next line dies with `AttributeError: 'NoneType' object has no attribute 'splitlines'`.

The check therefore fails, and pre-ship refuses the push. This is fail-closed, but it blocks a legitimate Windows push. CI on Linux (UTF-8) is not affected.

## Concrete next action

Decode git output as UTF-8 in every `subprocess.run` in the checker: `encoding="utf-8", errors="replace"` in place of `text=True`. Sweep the layer's other Python-in-bash checkers for the same `text=True` pattern on git output.

Bats coverage: a changed fixture doc containing U+26A0 U+FE0F runs clean with `PYTHONIOENCODING` unset and a cp1252 locale (or with the subprocess encoding forced).

  Resolution (2026-12-22): every `text=True` subprocess call in the layer's scripts now decodes as UTF-8, with a guard in `markdown_links.bats` (#58). The host's six are fixed in #2843.

# The merge-gate poller passes a CodeRabbit review whose findings are all "outside the diff"

- **Category**: tooling
- **Priority**: P1
- **Date**: 2026-10-07
- **Observed on**: alexandrosk0/the-unwilling-agentic-bunch#5. At head 6a2fb92, `merge-gates.sh` reported `GATES_PASSED` with `CodeRabbit: COMMENTED (no Actionable header)`. CodeRabbit's review at that head carried **four "Outside diff range" findings, two of them Major**:
  - `review-ack.sh` branch mode skipped untracked files;
  - `safe-admin-merge.sh` let a bare `cr-out-of-band` waive the CodeRabbit wait.
  All four were real and are fixed in that PR.
- **Status**: applied (2026-12-22; was: open)

## What happened

When a finding lands on lines outside the PR's diff, CodeRabbit cannot post it inline. It puts it in the review body under an `Outside diff range comments (N)` block (headed with a warning emoji), and omits the `**Actionable comments posted: N**` header.

The poller reads two signals:
- that header, for the actionable count;
- unresolved review threads (`cr_open`).

Outside-diff findings produce neither. The review reads as a clean `COMMENTED`, and the PR passes the CodeRabbit gate with open Major findings. Auto-merge (`governance.auto_merge: on`) would have merged it.

## Concrete next action

In the CodeRabbit arm of `merge-gates.d/10-gate-filter.sh` (agent layer), parse the current-head review body for `Outside diff range comments (N)` with N > 0. Treat it like `COMMENTED + N > 0`: block, with `cr-out-of-band` + `cr-disposition` as the only waiver.

Mirror this in the host CR finding gate (`.github/actions/cr-finding-gate/action.yml`), which derives the actionable count the same way.

Bats coverage, in `merge_gates.bats` and `cr_finding_gate.bats`, using a fixture review body that has only an outside-diff block:
- it blocks;
- the same body without the block passes;
- a body with both an `Actionable comments posted: 1` header and an outside-diff block counts both.

  Resolution (2026-12-22): the poller half is the layer's #49, the CR finding gate half is in #2843. Both count findings CodeRabbit posts only in a review body.

# `safe-admin-merge.sh` waives the CodeRabbit wait even when CodeRabbit never ran on the head

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-07
- **Observed on**: the code-review pass over alexandrosk0/the-unwilling-agentic-bunch#5. That PR made `evaluate_cr` require `cr-disposition` alongside `cr-out-of-band`.
- **Status**: applied (2026-12-22; was: open)

## What happened

The merge-gate poller refuses a `cr-out-of-band` downgrade when there is no evidence that CodeRabbit ran on the head (`merge-gates.md` § `cr-out-of-band`, the merge-pipeline-04 residual).

`safe-admin-merge.sh` does not call the poller. Its `evaluate_cr` passes on `cr-out-of-band` + `cr-disposition` even when the rollup has no CodeRabbit row at all. Selftest CASE10's fixture is exactly that shape. So the admin-merge path can skip a review that never happened, where the poller would wait for it.

## Concrete next action

Make `evaluate_cr` take the poller's rule. The waiver passes only when a CodeRabbit row is present on the head, in any state; with no CR row it falls through to the grace backstop or BLOCK. Alternatively, share one jq predicate between the poller and `safe-admin-merge.sh`.

Update CASE10 to carry a CR row. Add a case that the waiver with no CR row does not pass. Add matching cases in `safe_admin_merge.bats`.

  Resolution (2026-12-22): fixed by the layer's #49: the waiver needs a check named exactly `CodeRabbit` that ran.

# A bare `! cmd` or a `[ … ] && [ … ]` chain in the middle of a bats test cannot fail it

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-06
- **Observed on**: the historical-review Batch 26 PR and agent-layer PR alexandrosk0/the-unwilling-agentic-bunch#5. The code-review agent found three inert assertions; bats 1.13 confirms a mid-test `!` that should fail passes. All three are fixed in those PRs:
  - `tests/bats/cr_finding_gate.bats` had two `! printf … | grep` rejection checks;
  - the layer's `safe_admin_merge.bats` had `[ "$status" -eq 0 ] && [ -z "$output" ]`.
- **Status**: applied (2026-12-22; was: open)

## What happened

bats runs each test under `set -e`, but bash does not exit on a negated pipeline, or on a failure anywhere in an `&&` / `||` list except its last command. So:

- `! printf … | grep -q …` in the middle of a test never fails it. It only counts as the test's last command.
- In `[ "$status" -eq 0 ] && [ -z "$output" ]`, only the right-hand check is enforced.

Both look like assertions in review, so a test can pass while checking less than it claims. Two of the three cases here were the rejection half of a predicate test, which is the half that guards against a fail-open.

## Concrete next action

Add a rule to the shell-lint / bats lint lane, delta-gated on changed `.bats` files, that flags:

- a line inside a `@test` body that starts with `!` (after indentation) and is not the body's last command, unless it ends in `|| false` or is written `run ! …`;
- a `[ … ] && [ … ]` or `[[ … ]] && [[ … ]]` chain as a statement inside a `@test` body, as opposed to an `if` condition. Helpers and `setup` are out of scope, where `[ -f x ] && rm x` is normal.

The suggested fix in the message is `run ! …` (bats ≥ 1.5, with `bats_require_minimum_version 1.5.0`), `|| false`, or one check per line.

Then sweep the existing suites in both repos with the rule in report-only mode, and fix or grandfather each hit.

Bats coverage for the rule: a fixture `.bats` with each inert shape is flagged, and the `|| false`, `run !` and one-per-line forms are not.

  Resolution (2026-12-22): the layer has the gate (`test-bats-inert.sh`, #58), and the host's five inert assertions are fixed (#2843).

# `Plan-lock gate` reds on a path overlap that a clean merge of the two pushed heads already shows is harmless

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-06
- **Observed on**:
  - PR #2313: merged under `plan-lock-out-of-band` over lock `shutdown-cancel-all-pane-syncs`, which overlapped `AppController.h`, `AppController_LocalCacheDb.cpp` and `tests/support/FakeTrackerClient.h`. See its [postmortem](../postmortems.md#2026-10-06--pr-2313--override-plan-lock-out-of-band-over-a-live-lock-whose-three-overlapping-files-merged-clean-in-disjoint-hunks).
  - PR #2372: `fieldcatalog-snapshot`, four files, holder-agreed. See its [postmortem](../postmortems.md#2026-11-03--pr-2372--override-plan-lock-out-of-band-over-the-live-fieldcatalog-snapshot-lock-with-the-holders-agreement).
  - PR #2375, #2385, #2389: five lock crossings (`status-bar-row-count`, `build-dir-gitignore-guard`, `fieldcatalog-snapshot`, `require-all-checks-green` twice), each disjoint-hunk; replayed `git merge-tree` against every holder's PR head is clean. See their [postmortem](../postmortems.md#2026-11-10--pr-2375-2385-2389--override-plan-lock-out-of-band-over-path-only-overlaps-that-git-merge-tree-shows-clean-plus-a-moot-tests-out-of-band-on-2385-and-2389).
  - PR #2430, #2433: `bulk-edit-rows` crossings (#2434 open and pushed); replayed `git merge-tree` against #2434's head at each merge is clean, so #2433 would have needed no override. #2430's other crossing, `input-ux-wave1-palette`, is a real conflict and stays red, correctly. #2432 crossed `pane-picker-jira-sites` while its branch was not on origin. See their [postmortem](../postmortems.md#2026-11-19--pr-2430-2432-2433--override-plan-lock-out-of-band-over-four-lock-crossings-two-of-them-merge-clean-against-the-holders-open-pr-plus-cr-out-of-band-on-all-three).
  - PR #2481, #2528, #2537: path overlaps waived by name; `git merge-tree` was not replayed for these, and #2537's body says its lock holder's branch was not on origin. See the 2026-11-28 entry in [`postmortems.md`](../postmortems.md).
  - PR #2620: `input-ux-w3-filter-s5`, three files, user-approved; replayed `git merge-tree` against the holder's head (#2629, `db252cfaa`) is clean. See the 2026-12-08 PR #2620 entry in [`postmortems.md`](../postmortems.md).
  - PR #2695: `input-ux-w3-tpl-s1-mention`, two files (`MarkdownPreviewRender.cpp`, `MarkdownPreviewPlan.test.cpp`), user-approved with a merge-second agreement; the holder had no PR yet, so `git merge-tree` could not be replayed. The holder's #2722 opened later the same day with #2695 already merged in. See the 2026-12-11 entry in [`postmortems.md`](../postmortems.md).
  - PR #2730: `input-ux-w3-tpl-s2-mentions-flag`, one file (`AppController.h`), user-approved; replayed `git merge-tree` against the holder's head (#2762, `201b53da7`) is clean. See the 2026-12-16 entry in [`postmortems.md`](../postmortems.md).
- **Status**: applied (2026-12-22; was: open)

## What happened

Plan locks claim whole files, and `plan-lock-gate.sh` compares paths only. A lock that lists a widely shared file therefore reds every other PR that touches it while the lock lives, however far apart the two edits are. `Source/Core/include/AppController.h` (include fan-in baseline 70) and `tests/support/FakeTrackerClient.h` are such files.

#2313 added members and private methods to `AppController.h`, one line to the cache-recreate path in `AppController_LocalCacheDb.cpp` (reread the queue view from the new file), and scripted-fetch helpers to `FakeTrackerClient.h`. The lock holder, alexandrosk0/Smatchet#2291, changed other lines of the same three files. Both branches were on origin, and `git merge-tree --write-tree` of the two heads was clean in either order. That check had to be run by hand and recorded as a `plan-lock-disposition:`, and the merge still spent an override, while #2291 sat idle and red.

## Concrete next action

In `plan-lock-gate.sh`, after the path overlap is found and only for a lock whose `branch` is on origin:

- fetch that branch's head;
- run `git merge-tree --write-tree <PR head> <lock branch head>`;
- when the merge is clean, report the overlap as a WARN naming the slug, the files and both heads, and do not fail the job.

It stays red when the merge conflicts, when the lock's branch is not on origin (its edits are unseen, so the claim has to stand in for them), and when the lock is not attributable. The comparison basis stays the declared write set: the merge only relaxes an overlap the write set already found, so the gate does not start reacting to other open PRs.

Bats coverage:

- a disjoint edit to a claimed file merges clean and passes with a WARN;
- an overlapping hunk in the same file stays red;
- a claim whose branch is absent from origin stays red.

Replayed on #2313, the gate gives three WARNs and no red.

Separately, `lock-claim.sh` should drop write-set entries under `.claude/worktrees/<id>/`. `shutdown-cancel-all-pane-syncs` lists every path twice, once with that prefix, and those entries can never match a repo path.

  Resolution (2026-12-22): fixed by the layer's #47: an overlap that merges cleanly is a warning. Effective with the agent-layer bump.

- 2026-10-06 · agent-surface flip review · [debt] · P3 — two command help strings still name `agents/scripts/core/dump-triage.sh` at the host root

Details:
After the flip the dump triage script lives in the `agent-layer/` mount, so it is at
`agent-layer/agents/scripts/core/dump-triage.sh` from the host root. Two help strings in
`Source/Core/src/Commands/Builtin/BuiltinCommands_Debug.cpp` (`debug.thread_dump`'s note and
`debug.dump_self`'s description) still give the old path, and so does a comment in
`Source/Core/include/Diagnostics/SelfDump.h`. `docs/guides/cli.md` already names the new one. The flip
PR kept product C++ out of its diff, because any `Source/Core/` change trips the test-delta gate.

Concrete next action:
- Change both strings and the `SelfDump.h` comment to `agent-layer/agents/scripts/core/dump-triage.sh`.
  In `tests/Commands/BuiltinCommandsDispatch.test.cpp`, the `debug.dump_self` case already looks the
  command up; add a check that its `Description` names the new path. That test satisfies the test-delta
  gate, so no override label is needed.

Resolution: both help strings and the `SelfDump.h` comment name `agent-layer/agents/scripts/core/dump-triage.sh`;
`tests/Commands/BuiltinCommandsDispatch.test.cpp` pins the path in both.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-10-06 · orchestrator · [test] · P3 — Field-catalog race tests never run under TSan, and the failure handler's lock re-checks have no injection seam

  `tests/Core/AppControllerFieldCatalog.posix.test.cpp` drives the real `AppController` catalog paths
  (refresh supersede, the grid's latched catalog apply, pane kind and site matching). It links only into
  `SmatchetCommandsTests`, because only the posix-core-check archive provides a headless `AppController`.
  `SmatchetTsanTests` runs other catalog cases, but none of these, so the TSan lane never exercises
  `RefreshFieldCatalog` racing `SetFieldCatalog`.

  Separately, `HandleFieldCatalogErrorInto` (`Source/Core/src/AppController_CatalogAndFieldEdit.cpp`) loads
  the offline snapshot unlocked, then re-checks under the catalog mutex:
  - the write guard;
  - whether the catalog is still empty;
  - the banner decision on the live catalog.

  No test can land a write inside that window. The "superseded failure" case is caught earlier by the
  caller's own pre-check, so reverting the in-handler checks leaves every test green (adversarial review
  of the backlog sweep, round 4).

  The grid's own catalog apply now runs through `AppController::ApplyGridFieldCatalogResult` (#2359), which
  the posix test drives directly: the latched pane, the fetch's configuration and project, and an offline
  failure after a clear restoring that project's snapshot. Only the UI glue around it (`SmatchetUI.cpp`'s
  `fieldCatalogFuture` handling and `StartFieldCatalogFetchAsync`'s worker) stays unlinked. The old two-call
  path (`SetCurrentCatalogProject` then `SetFieldCatalog`) is gone.

  Concrete next actions:
  1. Give the TSan rig a headless `AppController` (link the posix-core-check archive, or a reduced one) and
     add `AppControllerFieldCatalog.posix.test.cpp` to it.
  2. Done (#2359): the grid's result apply is `AppController::ApplyGridFieldCatalogResult`, and
     `AppControllerFieldCatalog.posix.test.cpp` tests clear, then a failed result for FOO, then FOO's
     snapshot restored.
  3. Done 2026-12-22, no seam needed: the snapshot read runs on a queue now, so `AppControllerFieldCatalog.posix.test.cpp`
     applies a live catalog after the failure queued its restore and before the restore lands. The live catalog stays
     and the banner is decided on it; dropping the "still empty" check in `FinishCatalogError` makes the test fail.

  Left: action 1, the TSan rig.

  Status: applied (2026-12-22)
  Last-reviewed: 2026-12-22

  Applied 2026-12-22. Action 1: `cmake --preset posix-core-check -DSMATCHET_BUILD_TESTS=ON -DSMATCHET_SANITIZER=tsan` now builds `SmatchetCommandsTests` with ThreadSanitizer, and the nightly TSan workflow runs its field-catalog cases in a job of their own. On Linux the 74 cases ran with no race reported; with the catalog mutex removed from the apply, the same run reports data races and use-after-free.

# `pre-ship.sh` still registers untracked files from a line listing, which C-quotes non-ASCII names

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-10-06
- **Observed on**: the code-review pass over agent-layer PR alexandrosk0/the-unwilling-agentic-bunch#5.
- **Status**: open. Blocked on the agent-layer bump that brings in the layer's NUL-safe `ra_ita_untracked`.

## What happened

The layer's `ra_ita_untracked` (`agent-layer/agents/scripts/core/lib/review-ack.sh`) now:

- lists untracked files NUL-delimited;
- returns an error when the listing or `git add --intent-to-add` fails, so nothing fingerprints a tree view with new files missing.

The host `scripts/dev/pre-ship.sh` keeps its own copy, `preship_ita_untracked`, which still reads `git ls-files --others --exclude-standard` line by line. With the default `core.quotePath`, a non-ASCII untracked name reaches `git add` C-quoted. pre-ship then stops under `set -e`. That is a loud failure, not a wrong fingerprint, but it blocks a push for a legitimate file name.

The two copies must also list the same files, or pre-ship and `record-review-verdict.sh` fingerprint different tree views.

## Concrete next action

Once the agent-layer pointer includes the NUL-safe `ra_ita_untracked`:

- in `scripts/dev/pre-ship.sh`, replace `preship_ita_untracked` with a call to `ra_ita_untracked` from the sourced library, and stop if it returns an error;
- delete the host copy.

Bats coverage: an untracked file with a non-ASCII name is registered and fingerprinted, and the run stays green.

Resolution (2026-12-22): `scripts/dev/pre-ship.sh` calls the layer's `ra_ita_untracked` and stops when it fails; the host copy is gone. Pinned by `tests/bats/preship_untracked.bats` (a non-ASCII untracked name is fingerprinted and left untracked).

# The review fingerprint and the pre-ship clang-format pass skip `Source/Mobile/` and `Source/UnrealPlugins/`

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-06
- **Observed on**: the historical-review Batch 26 PR. Its `Source/Mobile/Android/android_main.cpp` change (the host `EndFrame()` call) is not in the review fingerprint, so a later edit there would not re-arm the review gate. Reported by the code-review agent's self-improvement note.
- **Status**: open (partly fixed 2026-12-07: the review fingerprint now covers the Unreal plugin; `Source/Mobile/` and the pre-ship format pass remain)

## What happened

`RA_CPP_GLOBS` in `agent-layer/agents/scripts/core/lib/review-ack.sh` decides which diff content the `.review-ack` / `.review-findings.json` fingerprint covers:

- `Source/Core`
- `Source/Plugins`
- `Source/Standalone`
- `tests`

The clang-format target globs in `scripts/dev/pre-ship.sh` have the same list; the two are kept in sync by comment. First-party C++ under `Source/Mobile/` and `Source/UnrealPlugins/` was in neither (as of 2026-10-06; see Progress). An acked review therefore stays valid after an unreviewed edit to those trees, and pre-ship never formats them.

## Progress

the-unwilling-agentic-bunch#32 (layer 9364ee5, pinned in Smatchet by the agent-layer bump to 9364ee5) added `Source/UnrealPlugins/*/Source/*.cpp` and `*.h` to `RA_CPP_GLOBS`, so the review fingerprint now covers the Unreal plugin's first-party C++. Still open:

- `Source/Mobile/` is still outside the fingerprint.
- The C++ path list in `scripts/dev/pre-ship.sh` (around lines 507-517) still lists only the original four trees, so pre-ship formats neither `Source/Mobile/` nor `Source/UnrealPlugins/`. The fingerprint and the format pass now cover different trees; the layer's comment says to keep the two in sync until pre-ship reuses `RA_CPP_GLOBS`.

## Concrete next action

Add `Source/Mobile/` to `RA_CPP_GLOBS` (excluding any `ThirdParty/` beneath it, using positive pathspecs as the Unreal entries do), and have `scripts/dev/pre-ship.sh` reuse `RA_CPP_GLOBS` for its format targets instead of its own list, which picks up `Source/UnrealPlugins/` and `Source/Mobile/` together. That is one layer PR plus the host `pre-ship.sh` change. Longer term the layer should not hard-code host paths: read the list from `project.config.json`.

Every open branch's fingerprint changes when this lands, so land it between batches and re-record acks on in-flight branches.

Bats coverage: an edit to `Source/Mobile/**.cpp` after a recorded ack re-arms the gate, and an edit under a `ThirdParty/` directory does not.

Resolution (2026-12-22): `scripts/dev/pre-ship.sh` formats the trees in `RA_CPP_GLOBS` (its own list is gone), so the two cannot differ. `Source/Mobile/` joins the array in the layer repository (branch `claude/review-fingerprint-mobile`) and takes effect here with the next agent-layer bump. There is no `ThirdParty/` under `Source/Mobile/`, so the entry covers the whole tree.

# `postmortem-owed.sh`'s batched GraphQL fetch times out at the default window, and the failure reads as "last 20 merges clean"

- **Category**: tooling
- **Priority**: P1
- **Date**: 2026-10-04
- **Observed on**: PR #2286 (merged 2026-10-04T01:59:46Z past a red `Bucket-E UI tests (Mesa headless GL)`). PR #2280 (merged with `Plan-lock gate` red under `plan-lock-out-of-band`) was hidden by the same blind spot. Reproduced from worktree `gracious-kilby-73a454` at `c9479274d`, which is the `origin/develop` tip on 2026-10-04.
- **Status**: open

## What happened

At SessionStart, `postmortem-owed.sh --list` printed `postmortem-owed: no gate escapes owed a postmortem (last 20 merges clean).` and the `--nudge` hook stayed silent. Both were wrong: #2286 had merged past a red check earlier the same day.

Trigger 1+2 reads every merged PR's checks in a single batched call (the `gh pr list --state merged --limit "$FETCH_N" --json …statusCheckRollup` read into `ROWS` in `agent-layer/agents/scripts/core/postmortem-owed.sh`):

```bash
done < <(gh pr list --repo "$REPO" --base develop --state merged --limit "$FETCH_N" \
            --json number,labels,mergedAt,mergeCommit,statusCheckRollup --jq "$JQ_ROWS" 2>/dev/null \
            | tr -d '\r' || true)
```

`FETCH_N` defaults to `SCAN_N * 3` = 60 (the `FETCH_N=` assignment). Each develop PR now carries about 52 check runs, and at `--limit 60` the GraphQL query returns `HTTP 504: 504 Gateway Timeout (https://api.github.com/graphql)`. That reproduced 3 times out of 3 on 2026-10-04. `--limit 20`, `30` and `40` all succeed.

`2>/dev/null` drops the error and `|| true` drops the exit code, so `ROWS` stays empty. With no rows, every trigger-1/2 check is skipped. The script then reaches the success branch (the `merges clean` echo) and reports the 20-merge window as clean, even though it read 0 merges.

With the fetch inside the timeout, the same script on the same tree reports both owed escapes:

```text
$ POSTMORTEM_FETCH_N=30 bash agent-layer/agents/scripts/core/postmortem-owed.sh --list
postmortem owed: PR #2280 — red-check: Plan-lock gate; override: plan-lock-out-of-band
postmortem owed: PR #2286 — red-check: Bucket-E UI tests (Mesa headless GL)
```

## Why it matters

This script is the post-merge safety net for every merge path that skips the poller (see the companion entry, [`2026-10-04-native-auto-merge-merges-past-a-red-non-required-check.md`](applied.md)). When it fails, it says "clean", which is the one output that tells the reader nothing needs doing. Its header calls the default modes advisory and fail-open when `gh` is missing. But a missing `gh` prints a "skipped (advisory)" notice (the two `skipped (advisory)` echoes near the top of the script). A failed fetch prints a clean bill of health instead. The silence grows as rollups grow, so every new check context added to develop moves the detector further past the timeout. Nothing in the window was ever going to be caught.

## Concrete next action

1. **Fail loud, not clean.** Keep the fetch's exit status and stderr. If the fetch fails, or returns zero rows when the window should contain merges, print `postmortem-owed: merged-PR fetch failed (<first stderr line>) — window NOT scanned`. Print it on stderr in `--list` and `--nudge`, and exit non-zero in `--blocking`. Never fall through to the "merges clean" line. The `merges clean` echo should only be reachable when `${#ROWS[@]} -gt 0`.
2. **Fit the fetch under the timeout.** Page the window in chunks of at most 20, either with `gh api graphql --paginate` and `first: 20`, or with a loop of 20-PR `gh pr list --search "merged:<…"` calls. Alternatively, drop `statusCheckRollup` from the batch and read check runs per PR over REST (`commits/{sha}/check-runs`) only for the `SCAN_N` merges kept. Either way the cost scales with checks per PR, not the window size.
3. **Bats regression.** Run with a stub `gh` on `PATH` that exits 1 with `HTTP 504` for `pr list`. Assert the output does **not** contain `merges clean` and does contain `NOT scanned`. Also assert `--blocking` exits non-zero.

**Enumerator + replay**: the enumerator is the `gh pr list --state merged --limit $FETCH_N` row set (`ROWS`). Replayed on 2026-10-04 at the default `FETCH_N=60`, the call 504s and `ROWS` is empty, so action 1 prints `window NOT scanned` instead of `clean`. With action 2's 20-row chunks, the first chunk contains #2286 with `Bucket-E UI tests (Mesa headless GL)` as its curated red check, and it is flagged. That is the `POSTMORTEM_FETCH_N=30` output above.

Triggered-follow-up: when=pr-count:base=develop;since=2026-10-04;n=10; action=re-run postmortem-owed.sh --list at the default window and confirm it either scans or says NOT scanned, never a false clean; baseline=HTTP 504 at --limit 60 (3/3) and a false "last 20 merges clean" hiding #2280 + #2286, 2026-10-04; fired=2026-10-18
Follow-up check (2026-10-18): verified in code, live run not possible here. The 8 `fetch:` cases in the layer's `tests/bats/postmortem_owed.bats` pass: a 504 on every attempt, a non-transient failure and zero rows all print NOT scanned and never the clean line, and `--blocking` exits non-zero. A live `--list` in a cloud session had no gh auth and printed its advisory skip.
  Resolution: applied 2026-10-05 (backlog-sweep-2026-10, PR #2296) — postmortem-owed.sh keeps the fetch's rc + first stderr line, retries a 5xx/timeout at a halved --limit (60→30→15), prints 'merged-PR fetch failed (…) — window NOT scanned' and exits 3 under --blocking; the clean line is reachable only when rows were read and reports the real count. Not done (optional): ≤20-per-page chunking, so a degraded retry scans fewer merges.
  Status: applied (2026-10-04)

- 2026-10-04 · orchestrator (backlog-sweep-2026-10) · [debt] · P2 — a non-focused grid pane resolves display values through the FOCUSED pane's backend reader
  Details: residue split out of the archived 2026-06-08 "per-pane catalog VALUE-read routing" entry (now in applied.md). Per-pane catalog population and value routing shipped (`ChoosePaneCatalogSource` + `resolvePaneCatalog`, `populatePaneCatalogAfterSync_` in `Source/Core/src/AppController_PaneCatalog.cpp`), but backend `Reader().ResolveDisplayValue` stays focused-backend-routed — the only tracking is the comment at `Source/Core/src/Ui/SmatchetGridPaneWindows_detail.cpp:203-206` ("remains focused-backend-routed (separate follow-up)"). With two panes on different trackers, a value the catalog cannot render (user / option ids resolved by the reader) would be looked up against the wrong backend.
  Concrete next action: confirm whether it is user-observable (two panes, different backends, a reader-resolved field visible in the unfocused pane). If it is, file a GitHub Issue per ADR-0014 and delete this entry; if not, route the reader per pane alongside the catalog.
  Resolution: Fixed: a grid cell asks the tracker of the pane that draws it for the text of a value
  (`ResolveDrawingPaneDisplayValue`), so an unfocused Plane pane beside a Jira one shows names, not ids. Pinned by
  the bucket-E case `DurationInlineEdit/DisplayValueFollowsTheDrawingPane`.
  Status: applied (2026-12-22; was: open)
  Last-reviewed: 2026-12-22

# Native auto-merge waits only on required contexts, so every arm path except `safe-merge.sh` merges past a red non-required check

- **Category**: infra
- **Priority**: P0 (raised from P1 on 2026-11-03: three escapes, see Recurrence below)
- **Date**: 2026-10-04
- **Observed on**: PR #2286 (merged `b4e71bec` 2026-10-04T01:59:46Z; `Bucket-E UI tests (Mesa headless GL)` had been **failure** since 01:56:45Z). Same class as PRs #1406, #1414, #1415, #1438 and #1566 (`postmortems.md` 2026-06-19, 2026-06-20 and 2026-06-27 entries).
- **Status**: applied 2026-11-03: `All checks green (block-on-any-red)` is a live required context on develop (23 contexts, checked with `gh api …/protection/required_status_checks`); the config side landed in #2387 (`project.config.json` § `branch_protection.required_contexts` lists it, re-read 2026-12-22)

## What happened

Timeline on head `dfa2e0ce`, from `gh api repos/alexandrosk0/Smatchet/issues/2286/timeline` and `.../commits/dfa2e0ce…/check-runs`:

| UTC | event |
|---|---|
| 01:17:42 | PR opened |
| 01:43:54 | `auto_squash_enabled`: native GitHub auto-merge armed through the desktop app's `set_auto_merge` PR tool. Six checks were still running: ASAN, Bucket-E Jira, **Bucket-E UI**, UBSan, Mobile texture-guard (advisory) and CodeQL analyze |
| 01:56:45 | `Bucket-E UI tests (Mesa headless GL)` → **failure** (`TrackerFirstRun/TestConnectionClickKeepsDisabledStackBalanced`: "Unable to locate item: 'Preferences/**/Test connection'") |
| 01:59:29 | `Sanitizer (UBSan via Clang)` → success. This was the last of the 22 branch-protection required contexts |
| 01:59:46 | GitHub merged the PR as `b4e71bec`, 17 s after the last required check and 3 min after the red |
| 02:00:25 | the `Build and test` workflow run (which hosts Bucket-E) completed `failure` |

`Bucket-E UI tests (Mesa headless GL)` is not in `project.config.json` § `branch_protection.required_contexts`. GitHub auto-merge only waits on that set. Block-on-any-red is enforced only by `merge-gates.sh`, and that poller only runs when the merge goes through `safe-merge.sh`, `git-janitor`, or the merge-watcher. `CodeQL analyze (c-cpp)` was also still **pending** at the merge, so the merge crossed a non-advisory check that had not finished, as well as the red one.

Before arming, the session wrote that GitHub auto-merge only waits for the checks marked required, and that auto-merge should be turned off if a non-required check went red. Nothing acted on that, and the arming session's transcript shows no activity after 01:44:25Z. Develop's own `Bucket-E UI tests` run on `b4e71bec` failed at 02:30:51Z. Develop stayed red until `385f3833` (#2280, merged 04:47:49Z) fixed the test, about 2 h 48 min later.

## Why it matters

This is the fourth `postmortems.md` incident of the class, and the sixth PR. The earlier ones were #1406/#1414/#1415, #1438 and #1566. #1566's remedy was to promote one lane to required. The others were fixed on the **arming side**:

- the `merge-gates.md` rule that forbids a bare `gh pr merge --auto` and a direct REST `PUT`;
- the `safe-merge.sh` wrapper;
- the out-of-band `## Intent` authoring rule.

Each fix covered the arm path, or the lane, that had just been seen. This one used an arm path that no rule names: the harness's own auto-merge tool. Others are in reach of an agent today: a GitHub MCP auto-merge tool, the GitHub web UI's "Enable auto-merge" button, and `gh` itself. Each one creates the same server-side `autoMergeRequest`, and that request only waits on required contexts. A rule per arm path can never be complete. The only place that sees every arm path is the merge condition GitHub itself evaluates.

A red required check is inherited by every open PR's merge ref under block-on-any-red. That happened here: the repo was blocked until #2280 landed.

## Concrete next action

1. **Primary — one required aggregate context that GitHub's auto-merge must wait on.** Add a workflow, for example `.github/workflows/all-checks-green.yml`, on `pull_request` (`opened`, `synchronize`, `reopened`, `labeled`, `unlabeled`, `ready_for_review`). It runs a single job, `All checks green (block-on-any-red)`, which:
   - polls `GET repos/{repo}/commits/{head_sha}/check-runs` and `.../status` until every other check is terminal;
   - fails fast on the first non-advisory red;
   - succeeds only when everything is terminal and green.

   Add that job name to `branch_protection.required_contexts`. Then re-run `bash agent-layer/agents/scripts/core/setup-branch-protection.sh` and confirm the aggregate is live with `gh api repos/alexandrosk0/Smatchet/branches/develop/protection/required_status_checks --jq '.contexts'`: editing the config is inert until that script re-runs, because no workflow re-applies it ([`ci-required-check-pattern.md`](../../../agent-layer/docs/agent-rules/ci-required-check-pattern.md) § Config↔live drift; the #1227 Coverage escape). Mark this entry applied only after that live check passes. Reuse the poller's semantics so the aggregate and `merge-gates.sh` agree on what "red" means. That means sourcing or porting the CI half of `merge-gates.d/10-gate-filter.sh`:
   - newest-suite duplicate collapse;
   - the `advisory` name exemption;
   - the `*-out-of-band` downgrades, re-evaluated on a `labeled` event.

   The job excludes itself by name. Runtime is about the length of the slowest lane (~40 min), mostly asleep in one `ubuntu-latest` job. Actions minutes are free on a public repo, but the job occupies a concurrency slot. Use `timeout-minutes` with fail-closed behaviour: a timeout is red and blocks, and a rerun clears it.
2. **Rejected alternative, kept so it is not re-proposed — a `workflow_run`-triggered disarm** (`gh pr merge --disable-auto` when a run concludes `failure`, modelled on `automated-pr-guard.yml`). Replayed against #2286 it fires **too late**: `workflow_run` fires once per *workflow*. `Build and test` completed at 02:00:25Z, 39 s after the merge, because UBSan and Mobile texture-guard share its run. It also cannot see a check that is still pending, which is the `CodeQL analyze` shape above.
3. **Cheaper partial step, only if (1) is deferred:** add an `alls-green` style job to `build-and-test.yml` itself. It would `needs:` every job with `if: always()`, fail if any needed non-advisory job failed, and be added to the required contexts. That covers #2286 exactly, since Bucket-E sits in `Build and test`. It does not cover checks in other workflows: `CodeQL analyze`, `TSan Linux subset`, `Intent section`, `Plan-lock gate` and others.
4. **Arming-side companion:** name harness-native auto-merge tools in `docs/agent-rules/merge-gates.md` § Sanctioned non-admin merge path, as equivalent to a bare `--auto`. Add a Claude Code `PreToolUse` hook that denies the desktop `set_auto_merge` tool (enable) and GitHub-MCP auto-merge tools, and points to `safe-merge.sh`. This is defence in depth only. It covers one harness, so it cannot replace (1).

Preconditions for (1):
- The new context must always report. A required check that never reports deadlocks every PR (`docs/agent-rules/ci-required-check-pattern.md`), so the workflow takes no `paths:` filter.
- Land it only on a green develop tip. Adding a required context while any lane is red blocks every open PR.
- Bind it live: re-run `setup-branch-protection.sh` after the config edit and check the live contexts (above).

**Enumerator + replay** (per `AGENT_SELF_IMPROVEMENT.md`): the enumerator is the head commit's check-run list, `GET repos/alexandrosk0/Smatchet/commits/dfa2e0ce6c52711d0825e5aa772818785050887f/check-runs` (52 runs), deduplicated by name to the newest suite. Replayed on that list:

- **01:43:54Z (arm):** six runs are non-terminal, so the aggregate is still running and the required context is pending.
- **01:56:45Z:** `Bucket-E UI tests (Mesa headless GL)` concludes `failure`. Its name contains no `advisory`, so the aggregate fails and the required context goes red.
- **01:59:29Z:** UBSan turns green, but auto-merge stays held on the red aggregate, and #2286 does not merge.

The bats companion is a `tests/bats/` case that feeds the aggregate's filter a fixture of that list. It asserts `failure` with Bucket-E red, `pending` with CodeQL in progress, and `success` with only the advisory texture-guard lane non-green.

Related: [`postmortems.md`](../postmortems.md) (2026-06-19 #1406/#1414/#1415, 2026-06-20 #1438, 2026-06-27 #1566 entries: the same class, each closed on the arming side), [`docs/agent-rules/merge-gates.md`](../../../agent-layer/docs/agent-rules/merge-gates.md) § Sanctioned non-admin merge path.

Triggered-follow-up: when=pr-count:base=develop;since=2026-10-04;n=20; action=check whether a required aggregate context landed, and whether any PR has merged with a non-advisory check red or pending since; baseline=1 escape (#2286, red Bucket-E UI tests + pending CodeQL analyze at merge) armed through a harness auto-merge tool, 2026-10-04; fired=2026-10-18
Follow-up check (2026-10-18): partly. The aggregate `All checks green (block-on-any-red)` shipped in #2296 and runs on every PR, but it is not in `project.config.json` § `branch_protection.required_contexts`, so GitHub does not wait for it (#2342 merged 33s before its aggregate finished). Sampled merges #2342 and #2349 had no non-advisory check red or pending at the merge head; no new escape found. Still to do: make it a required context (a branch-protection change, the maintainer's call).

Re-scoped 2026-10-04 (backlog-sweep-2026-10): the aggregate workflow 'All checks green (block-on-any-red)' and the PreToolUse arm guard landed (backlog-sweep PR #2296; the poller skips the aggregate so a stale red never wedges it). Remaining (admin): add the context to project.config.json branch_protection.required_contexts and re-apply with setup-branch-protection.sh on a green develop tip (add merge_group handling first if a merge queue is ever enabled). Until then the aggregate is informational.

## Recurrence (2026-11-03)

The escape this entry predicted happened three times in five minutes, through a direct `gh pr merge N --squash` that does not arm auto-merge and so is outside the arm guard. #2380 (00:17:34Z), #2368 (00:21:56Z) and #2371 (00:22:37Z) merged with `All checks green (block-on-any-red)` red and `CR findings (0 actionable)` pending or failed. There was no override label and no merge-snapshot row. GitHub allowed each because all 22 required contexts were green.

A required aggregate refuses all three: it was red on each head before its merge. Applied the same day with the maintainer's OK: `setup-branch-protection.sh` re-run on a green develop tip (`158060025`), the live list confirmed at 23 contexts, and the config edit in #2387. Ledger: `postmortems.md` 2026-11-03 "#2380, #2368, #2371".

# Plan-lock release-on-close keys only on a `lock-slug:` PR-body line, so a merged PR that omits it orphans its lock and forces an override on the next PR

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-04
- **Observed on**:
  - PR #2286 orphaned lock `crash-retire-terminate-prefs-enddisabled` when it merged 2026-10-04T01:59:46Z.
  - PR #2280 then merged at 04:47:49Z with `Plan-lock gate` red under `plan-lock-out-of-band`. The orphan was one of the two overlaps that label waived.
  - PR #2164 is a second instance. It merged 2026-09-13T21:24:01Z with no `lock-slug:` line and orphaned `gate-selftest-msys-execbit`, which is still on origin on 2026-10-04 with stale-lock Issue #2215 open. See [`2026-10-04-stale-plan-lock-red-overridden-instead-of-rerun.md`](applied-2026-10.md).
- **Status**: applied (2026-12-22; was: open)

## What happened

`.github/workflows/lock-cleanup.yml` deletes `refs/locks/<slug>` on PR close only when the PR body contains a `lock-slug: <slug>` line. Otherwise it is a no-op, by design (header, `:3-10`). #2286's body had no such line. Its close-time run (`Release refs/locks/<slug> on PR close`, 01:59:52Z) logged `No 'lock-slug: <slug>' line found in PR body; no release.`

The lock stayed held by `fix/retire-pane-terminate-and-prefs-enddisabled`, a branch that had already merged and been deleted. Its write set included `tests/ui/tracker_first_run_setup.test.cpp`, the test #2286 added. That test was red on `develop`. The fix landed in #2280 (`f12f4bc2`, 03:25:40Z), and #2280's next `Plan-lock gate` run (03:29:58Z) failed on the orphan:

```text
plan-lock-gate: 'tests/ui/tracker_first_run_setup.test.cpp' overlaps the write set of plan-lock
'crash-retire-terminate-prefs-enddisabled', held by a different branch.
```

The only way through was the whole-gate `plan-lock-out-of-band` label (applied 03:29:33Z). That label also waived a second, unrelated overlap on the same run. `tests/CMakeLists.txt` was in the write set of the live lock `sanitizer-nightly-run-tests`, and no disposition mentioned it. See the follow-up on [`2026-09-12-plan-lock-out-of-band-waives-the-whole-gate-with-no-disposition-trail.md`](applied-2026-09.md).

The `lock-slug:` line is required by prose only. [`ship-loops.md`](../../../agent-layer/docs/agent-rules/ship-loops.md) § Release wiring says the `open PR` step "MUST write a `lock-slug: <slug>` line". It also says that without it "the merged PR orphans its lock and Layers B/C false-block later overlapping PRs". This is that failure, and no gate stops a PR from opening, or merging, without the line. The only backstop is `lock-staleness-sweep.sh`, which has a 14-day cutoff and opens an Issue. It does not delete anything.

## Why it matters

An orphaned lock is a false gate. It blocks the PR that touches the file next, which is usually the one fixing a problem the lock's own PR shipped. That PR's only exit is a hatch that clears every overlap at once (#2160's open entry). So each orphan lowers the cost of waiving the gate, including for overlaps that are real.

The data needed to release the lock correctly is already in the lock itself. Every `refs/locks/<slug>` commit carries a `claim.json` with a `branch` field (`lock-claim.sh`, `LOCK_BRANCH`). The cleanup workflow ignores it.

## Concrete next action

1. **Release by branch match as well as by body line.** In `lock-cleanup.yml`, after the existing `lock-slug:` step, add a fallback step that runs on every close:
   - enumerate `GET repos/{repo}/git/matching-refs/locks/`;
   - read each ref's `claim.json` (`GET repos/{repo}/contents/claim.json?ref=<ref sha>`);
   - delete every lock whose `branch` equals `github.event.pull_request.head.ref`.

   Guards:
   - only when `pull_request.head.repo.full_name == github.repository` (a fork's branch name can collide);
   - never when the body carries `holds-lock:` (stacked intermediates must keep the shared lock);
   - a lock whose `branch` is `develop` or `main` is never matched. No PR head is an integration branch, and those locks are the edit-hook shims a worktree session has to claim under `develop`, because `.claude/hooks/guard-plan-lock.sh` takes the branch from the main checkout.
2. **Make the missing line visible before merge.** In `check-pr-intent.sh` and the `Intent section` job, WARN (not fail) when a live lock's `branch` equals the PR head and the body has no `lock-slug:` or `holds-lock:` line. Action (1) makes this cosmetic for the release, but the line remains the documented contract.

**Enumerator + replay**: the enumerator is `refs/locks/*` on origin, matched on `claim.json` `.branch` against the closed PR's `head.ref`.

- **#2286 closes (01:59:46Z).** Its head ref is `fix/retire-pane-terminate-and-prefs-enddisabled`. Lock `crash-retire-terminate-prefs-enddisabled` is held by that branch (#2280's 03:22:20Z comment names it). So action (1) deletes the lock at about 01:59:52Z, in the same run that logged the no-op.
- **#2280's 03:29Z `Plan-lock gate` run** then flags only `tests/CMakeLists.txt` against `sanitizer-nightly-run-tests`.

The bats companion lives in `tests/bats/` (or the lock primitives suite). Given a sandbox remote with two locks, branches `feat/x` and `feat/y`, closing a no-`lock-slug:` PR whose head is `feat/x` deletes only `feat/x`'s lock. Adding `holds-lock:` to the body deletes neither.

Triggered-follow-up: when=pr-count:base=develop;since=2026-10-04;n=20; action=check whether lock-cleanup.yml releases by claim.json branch, and count locks held by a branch whose PR is already closed; baseline=1 orphan (crash-retire-terminate-prefs-enddisabled, #2286) that forced a plan-lock-out-of-band override on #2280, 2026-10-04; fired=2026-10-05 (lock-cleanup.yml now releases by claim.json branch — lock-release-on-close.sh)

Follow-up check (2026-10-25): `lock-cleanup.yml` releases by the `claim.json` branch (`lock-release-on-close.sh`), and no lock is held by a branch whose PR is closed. One lock is orphaned another way: `bucket-e-grid-tests-ci` (claimed 2026-10-16 by `fix/bucket-e-gridsearch-gridpanes-ci`) names a branch that was deleted without a PR ever being opened, so no `pull_request: closed` event can release it. It blocked a `.gitignore` push (alexandrosk0/Smatchet#2367 dropped that line). `lock-staleness.yml` flags it as an Issue once it is 14 days old (2026-10-30); the lock owner decides rescue, abandon or extend. A branch-deleted release path (`on: delete`) would close the gap sooner.

Re-scoped 2026-10-04 (backlog-sweep-2026-10): action 1 landed (backlog-sweep PR #2296: lock-cleanup.yml runs agent-layer/agents/scripts/core/lock-release-on-close.sh --branch, releasing every lock whose claim.json branch is the closed PR's head; skips forks, protected branches and holds-lock: bodies). Remaining: action 2, a pre-merge WARN in check-pr-intent.sh / the Intent section job when a live lock's branch equals the PR head and the body has no lock-slug:/holds-lock: line — now only a contract nudge, since action 1 releases such locks at close.

  Resolution (2026-12-22): fixed by the layer's #47: a lock whose branch is gone no longer blocks, and a PR that closes without its `lock-slug:` line gets a warning.

# Plan-lock edit hook resolves every worktree session against the main tree's branch

- **Category**: tooling
- **Priority**: P1
- **Date**: 2026-10-04
- **Observed on**: the shutdown-cancel-all-pane-syncs branch, writing `.review-findings.json` in
  the worktree `.claude/worktrees/pensive-stonebraker-d3db80`
- **Status**: applied (2026-12-22; was: open)

## What happened

`.claude/hooks/guard-plan-lock.sh` (the PreToolUse `Write`/`Edit` guard) takes its project root
from `CLAUDE_PROJECT_DIR`. For a session running in a worktree under `.claude/worktrees/<id>/`, that
variable is the main tree (`C:/Dev/Smatchet`, on `develop`). The hook therefore:

- reads `mybr` as `develop` instead of the worktree's branch, and
- computes the path as `.claude/worktrees/<id>/<file>` instead of `<file>`.

It allows a write only when a lock whose `branch` equals `mybr` covers `rel`, so a worktree session
can never satisfy it. Even after `lock-claim.sh` claimed `refs/locks/shutdown-cancel-all-pane-syncs`
for the worktree's branch with both path forms in the write set, the `Write` was refused, naming
branch `develop`. The read-only code-review agent hit the same refusal on the same file, so review
step 7 (`agents/core/code-review.md`) could not complete. The artifact was finally written with a
Bash heredoc, which this hook does not guard.

A related quirk: `lock-release.sh` deletes the ref with a push, and the pre-push plan-lock check
judges the current branch's diff against the very lock being released, so releasing a stale lock
that overlaps your diff needs `SMATCHET_ALLOW_UNLOCKED_PUSH=1`.

## Why it matters

The worktree-per-session rule (AGENTS.md § Concurrent sessions) is the sanctioned way to work, and
in it this guard cannot be satisfied by doing the right thing (claiming a lock). It can only be
routed around, which teaches agents to bypass it and leaves the guard protecting nothing. It also
blocks gitignored review artifacts (`.review-findings.json`, `.review-ack`) that no other session
can collide on.

## Concrete next action

In `guard-plan-lock.sh`, resolve the root from the edited file's own worktree
(`git -C "$(dirname "$FP")" rev-parse --show-toplevel`), not `CLAUDE_PROJECT_DIR`, and take `mybr`
from that same worktree. Exempt gitignored paths (`git check-ignore -q`). Add a bats case: a
worktree on branch B holding a lock for path P may write P. In `lock-release.sh`, skip the pre-push
collision stage for a pure `refs/locks/*` delete.

  Resolution (2026-12-22): fixed. The hook resolves the edited file's own worktree and branch and exempts the review artifact and ack (`.review-findings.json`, `.review-ack`), with cases in the layer's `guard_plan_lock.bats`.

# A `Plan-lock gate` red is frozen at push time while the lock table it judged moves on, so a 12-day-old red got overridden instead of re-run

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-04
- **Observed on**: PR #2213. It merged 2026-09-24T13:48:26Z under `plan-lock-out-of-band`, crossing a `Plan-lock gate` red from 2026-09-12T00:46:43Z. A re-run at any time after 2026-09-12T17:22:38Z would have passed.
- **Status**: applied (2026-12-26)

## What happened

`.github/workflows/plan-lock-gate.yml` runs on `pull_request: [opened, synchronize, reopened]` only. Its verdict depends on two inputs: the PR's diff, which is frozen between pushes, and the live `refs/locks/*` table, which is not. Locks get claimed and released, and `plan-lock-gate.sh:33` skips any lock older than its 14-day cutoff. Nothing re-runs the gate when the lock table changes, or when time alone ages a lock out.

#2213 (`chore: archive multi-jira plan and record #2212 merge snapshot`, branch `cursor/archive-multi-jira-plan-2eef`) had exactly one `Plan-lock gate` run, job `103468437213` at 2026-09-12T00:46:43Z:

```text
plan-lock-gate: 'docs/plans/INDEX.md' overlaps the write set of plan-lock
'gate-selftest-msys-execbit', held by a different branch.
```

That lock was **live** when the gate ran. Its branch `claude/stoic-mccarthy-082155` was the head of #2164, which was still open, and its write set lists `docs/plans/INDEX.md`. The red was correct when it was written. Then the inputs changed while the PR sat for 12 days:

| UTC | change |
|---|---|
| 2026-09-12 17:22:38 | the lock's `updated` (2026-08-29T17:22:38Z) passed the 14-day cutoff. From here on the gate would skip it |
| 2026-09-13 08:19:55 | `lock-staleness.yml` opened Issue #2215 "Stale plan-lock: gate-selftest-msys-execbit". It is still open, with 0 comments |
| 2026-09-13 21:24:01 | #2164 merged. Its body has no `lock-slug:` line, so the lock was orphaned, not released |
| 2026-09-24 11:36:31 | `plan-lock-out-of-band` applied to #2213. No disposition was recorded in the body or in a comment |
| 2026-09-24 13:48:26 | #2213 merged directly (no auto-merge request, no `merge-snapshots.jsonl` row) |

At the merge, the red was 12 days stale and its cause had expired twice over: the lock had aged past the cutoff, and its owner PR had merged. A re-run would have come back green, as `Plan-lock gate` did for #2243 (2026-09-24T17:12:44Z) and #2273 (2026-10-01), both of which edited `docs/plans/INDEX.md` while the same lock was still on origin. The override was load-bearing only because nobody re-ran the gate.

## Why it matters

- **A frozen red makes the hatch the path of least resistance.** The poller sees a terminal `failure` and lists the label as the way out, so the label gets used. A stale red and a real one look identical, and the waiver leaves no trace of which this was. This is the bare-boolean hatch from the #2160 entry, here used with no disposition at all.
- **It also hides the opposite case.** A `Plan-lock gate` green from an old push is equally stale if a conflicting lock was claimed after it. Today that green is trusted at merge.
- **The orphan is still there.** `refs/locks/gate-selftest-msys-execbit` is still on origin 21 days after #2164 merged. Past the cutoff it no longer blocks, but #2215 keeps being refreshed with no owner action. The staleness sweep has detected the orphan every day and done nothing about it, by design (Issue-only, never deletes).

## Concrete next action

1. **Re-evaluate a red `Plan-lock gate` at merge time, before honouring its override.** In `merge-gates.sh`, when the head's newest `Plan-lock gate` run is red:
   - get the PR's changed files (`gh pr diff <n> --name-only`);
   - `git fetch origin '+refs/locks/*:refs/locks/*'`;
   - pipe the file list through `plan_lock_gate_decide "<head ref>"`, sourced from `plan-lock-gate.sh`, against the live table.

   If it now comes back **clean**, the red is stale: refuse the `plan-lock-out-of-band` downgrade and print `gh run rerun <run id>`, the same way the duplicate-collapse WARN already prints its run lookup. If it is **still red**, the label applies, under the #2160 per-slug disposition rule.
2. **Mirror it for a stale green.** In the same block, a green `Plan-lock gate` whose completion predates the newest `refs/locks/*` update covering a changed file is re-checked the same way. A new collision blocks with the slug named.
3. **Re-run on lock changes (cheaper, partial).** Add `workflow_dispatch` plus a `schedule` (daily, after `lock-staleness.yml`) to `plan-lock-gate.yml` that re-runs the gate for every open PR whose latest run is red. This fixes the display but not the merge-time race, so (1) stays primary.
4. **Clear the live orphan** (operator action, needs approval): `bash agents/scripts/core/lock-release.sh gate-selftest-msys-execbit`, then close #2215 with a pointer to this entry. The structural fix for the orphaning is filed in [`2026-10-04-lock-release-on-close-keys-only-on-a-body-line.md`](applied-2026-10.md), which covers #2164 as well as #2286.

**Enumerator + replay**: the enumerator has two parts:
- the newest `Plan-lock gate` check run on the PR head (`commits/{head}/check-runs?check_name=Plan-lock%20gate`), and the `overlaps the write set of plan-lock '<slug>'` lines it logged;
- `refs/locks/*` on origin at evaluation time.

Replayed on #2213 at 2026-09-24T13:48:26Z: the cutoff is 2026-09-10T13:48:26Z, and `gate-selftest-msys-execbit`'s epoch is 2026-08-29T17:22:38Z, which is older. `ltc_covering_slug docs/plans/INDEX.md other cursor/archive-multi-jira-plan-2eef <cutoff>` returns 1 (no covering lock), so the decision is clean. Action (1) refuses the label and prints the re-run for job `103468437213`. The re-run passes, and #2213 merges with no override.

The bats case goes in `tests/bats/merge_gates.bats`: a red `Plan-lock gate` fixture plus `plan-lock-out-of-band`, with a lock fixture older than the cutoff, must report `stale red — re-run` and must **not** downgrade.

Triggered-follow-up: when=pr-count:base=develop;since=2026-10-04;n=20; action=check whether merge-gates re-evaluates a red Plan-lock gate against the live lock table before honouring plan-lock-out-of-band, and whether refs/locks/gate-selftest-msys-execbit and Issue #2215 are gone; baseline=1 override of a 12-day-stale red (#2213) and 1 orphan lock 21 days past its PR's merge, 2026-10-04; fired=2026-10-18
Follow-up check (2026-10-18): partly. merge-gates now re-checks a red Plan-lock gate against the live lock table before honouring `plan-lock-out-of-band` (#2296, layer #6), `refs/locks/gate-selftest-msys-execbit` is gone and Issue #2215 is closed. Items 2 (re-check a stale green) and 3 (scheduled re-run in plan-lock-gate.yml) are still open.

Re-scoped 2026-10-04 (backlog-sweep-2026-10): item 1 landed (backlog-sweep PR #2296: when plan-lock-out-of-band is in force the poller re-runs plan_lock_gate_decide against the current lock table; a clean result refuses the override as 'stale red — re-run'); item 4 is moot (the orphan lock is gone, #2215 closed). Remaining: item 2 (re-check a stale GREEN Plan-lock gate against locks claimed after it ran — needs a design decision: a diff + refs/locks fetch on every pass decision, and a new block on a green check with no escape) and item 3 (a scheduled/dispatch re-run in plan-lock-gate.yml).

Progress (2026-12-22): item 3 landed. `.github/workflows/plan-lock-gate-recheck.yml` runs `scripts/dev/plan-lock-gate-recheck.sh` daily and on dispatch; it re-runs a red `Plan-lock gate` on every open PR, then a red `All checks green` (`tests/bats/plan_lock_gate_recheck.bats`).

Last-reviewed: 2026-12-22 — only item 2 is open (re-check a stale green against locks claimed after it ran). It needs a user decision: it adds a new block on a green check, and what clears that block has to be chosen first.

Applied 2026-12-26. Item 2 landed as the user decided: a warning, not a block. When everything else passes, `merge-gates.sh` and `safe-admin-merge.sh` name each lock that another branch claimed or updated after the green `Plan-lock gate` ran, on a file the PR changes (layer #72, `tests/bats/merge_gates.bats`). Items 1, 3 and 4 were done before.

- 2026-10-04 · orchestrator (backlog-sweep-2026-10) · [debt] · P2 — a non-focused grid pane resolves display values through the FOCUSED pane's backend reader
  Details: residue split out of the archived 2026-06-08 "per-pane catalog VALUE-read routing" entry (now in applied.md). Per-pane catalog population and value routing shipped (`ChoosePaneCatalogSource` + `resolvePaneCatalog`, `populatePaneCatalogAfterSync_` in `Source/Core/src/AppController_PaneCatalog.cpp`), but backend `Reader().ResolveDisplayValue` stays focused-backend-routed — the only tracking is the comment at `Source/Core/src/Ui/SmatchetGridPaneWindows_detail.cpp:203-206` ("remains focused-backend-routed (separate follow-up)"). With two panes on different trackers, a value the catalog cannot render (user / option ids resolved by the reader) would be looked up against the wrong backend.
  Concrete next action: confirm whether it is user-observable (two panes, different backends, a reader-resolved field visible in the unfocused pane). If it is, file a GitHub Issue per ADR-0014 and delete this entry; if not, route the reader per pane alongside the catalog.
  Status: applied (2026-12-24; was: open): user-observable by reading the code (GitHub's reader returns every value as it is, so a visible Plane pane next to a focused GitHub pane shows any id its own caches would resolve); not reproduced in the running app. Every grid cell now asks the drawing pane's tracker (`ResolveDrawingPaneDisplayValue`).
  Last-reviewed: 2026-12-24

- 2026-10-03 · deviation renewal (markers expiring 2026-12-31) · [debt] · P3 — the HTML and ADF Markdown engines each keep their own copy of the image-span and text-skip logic

Details:
md4c reports an image's alt text as ordinary text events between the image span's enter and leave
callbacks, so both engines collect it instead of emitting it. `MarkdownToHtml.cpp` and
`MarkdownToAdf.cpp` each repeat that logic:
- the `MD_SPAN_IMG` enter (push the src, raise the depth, clear the alt buffer);
- the leave tail (pop the src, clear the alt, lower the depth);
- the text-callback preamble (skip NUL chars, skip and log once on raw HTML under `MD_FLAG_NOHTML`,
  route text inside an image span into the alt buffer).

`dup_audit.py` reports these as clones, exempted by three markers in `MarkdownToHtml.cpp`. The markers
used to say that folding would couple two independent engines. It would not: both engines already
share `MarkdownConvert_Internal.h`, which holds their builder structs and `MdAttrToString`.

Concrete next action:
In `MarkdownConvert_Internal.h`:
- Add a `MdImageSpan` struct (depth, alt, src stack) and give both builders one in place of
  `imgSpanDepth` / `imgAltBuf` / `imgAltAccum` / `imgSrcStack`.
- Add inline helpers to enter an image span, pop its src, leave it, and absorb alt text, plus one for
  the NUL/raw-HTML skip that takes the engine name for its debug log.

Then move both engines onto the helpers and run the MarkdownConvert tests. Delete the three exemptions
(`revisit=2027-08-31`).

Applied 2026-10-03:
- Both builders now derive from `MdEngineState` (code-block depth, `MdImageSpan`, raw-HTML log flag).
- The engines call `EnterImageSpan` / `PopImageSrc` / `LeaveImageSpan`, `MdLinkHref` and
  `ConsumeNonEmittedMdText`, all in `MarkdownConvert_Internal.h`. Text events also build their string
  only after the line-break early returns.
- The three dated exemptions are gone. One `revisit=never` marker remains for the md4c callback
  skeleton (the end of the span switch and the start of the text callback), which both engines
  implement in the same order.
- A differential run of 16 image cases gives byte-identical HTML and ADF before and after. New
  `MarkdownToHtml: images` goldens pin the correct cases.
- The run also exposed three pre-existing alt-text bugs, filed as alexandrosk0/Smatchet#2284: empty
  `<em></em>` before an image, double-escaped entities, and nested images.

Status: applied
Last-reviewed: 2026-10-03

- 2026-10-03 · deviation renewal (markers expiring 2026-12-31) · [debt] · P3 — the AI provider clients each keep their own copy of the URL helpers and the chat messages build

Details:
`AnthropicClient.cpp`, `OllamaClient.cpp` and `OpenAiClient.cpp` each define the same anonymous-namespace
`JoinUrl` and a `ResolveBaseUrl` that differs only in its default base URL; OpenAI's also trims a
trailing `/v1`. Ollama and OpenAI also build the chat `messages` array the same way: an optional leading
`{role: system}` entry, then one entry per `History` item. `dup_audit.py` reports these as clones,
exempted by two markers in `OllamaClient.cpp` (`revisit=2027-05-31`). The same three files carry further
grandfathered, unmarked clones in their reachability probes and streaming loops.

The markers used to say that sharing these would couple independent provider adapters. It would not:
the three clients already share `AiErrorRedact.h` (`smatchet::ai::pure`) and `AiWireIntrospect.h`, and
the helpers are pure string and JSON work with no provider policy in them.

The per-provider wire-introspection wrappers (`<Provider>BuildChatBodyJson` / `<Provider>ResolveChatUrl`)
are not part of this. Each has to live in its own TU to reach that TU's anonymous-namespace builders, so
their markers are `revisit=never`.

Concrete next action:
- Add a pure header next to `AiErrorRedact.h` with `JoinUrl(base, path)`,
  `ResolveBaseUrlOr(cfg, defaultBase)` and `AppendChatMessages(json& messages, systemPrompt, history)`.
- Move the three clients onto it, keeping OpenAI's `/v1` trim at its call site.
- Cover the helpers with a bucket-A test, and keep the existing `ai.dump-request` wire tests green.
- Delete the two `OllamaClient.cpp` exemptions.

Resolution: applied 2026-10-06 (backlog-sweep-2026-10, PR #2296) — header-only Source/Core/include/AiWirePure.h (smatchet::ai::pure) holds JoinUrl (exactly one '/' between base and path), ResolveBaseUrlOr (trailing '/' trimmed; a configured malformed base never falls back to the default host), BuildChatMessages (system + history: Ollama, OpenAI) and BuildHistoryMessages (Anthropic); the three clients use it, OpenAI's /v1 trim stays at its call site, both OllamaClient duplication markers are gone. Request URLs are identical before/after across 55 base×endpoint cases except bases ending in '//', which now join correctly; wire bodies byte-identical. Covered by tests/Core/AiWirePure.test.cpp.
Status: applied (2026-10-06; was: open)
Last-reviewed: 2026-10-06

# `applied.md` rotation: the head duplicates its partitions, and per-entry blocks rotate under the wrong month

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-03
- **Observed on**: archiving the include-prologue tooling entry with
  `agent-layer/agents/scripts/core/archive-backlog-entry.sh` (the `dup_audit.py` prologue-filter PR)
- **Status**: applied (2026-12-22; was: open)

## What happened

`archive-backlog-entry.sh` runs `rotate-applied-md.sh` after every append. On 2026-10-03 that
rotation turned a one-entry archival into a diff of about +3,600 / −6,300 lines across six files.
The diff looks like lost content but is not, for two reasons.

**The head duplicates its partitions.** `docs/self-improvement/categories/applied.md` still holds
248 of its 249 entries dated 2026-05 and all 268 dated 2026-06, and every one of them is already
present verbatim in `applied-2026-05.md` / `applied-2026-06.md`. The rotation's duplicate-drop
removes them from the head, which accounts for the line drop. Some earlier rotation wrote the
partitions without trimming the head, or a merge put the entries back.

**Per-entry blocks rotate under the wrong month.** The script splits entries with
`entry_re = ^- (\d{4})-(\d{2})-\d{2} `, which matches only the old monolith format. An entry
archived from a per-entry file starts with `# <title>` and carries its date as
`- **Date**: YYYY-MM-DD`, so it is glued onto the dated block above it and rotates with that one.
9 such blocks were in the head that day. The entry being archived, dated 2026-08-16, landed in
`applied-2026-07.md`.

A smaller follow-on: `archive-backlog-entry.sh` repoints inbound links at `applied.md`, and the
rotation then moves the entry into a partition. The link still resolves, but to a file that no
longer holds the entry.

## Why it matters

Every archival now drags a multi-thousand-line diff of unrelated history into whatever PR it lands
in. That burns review quota and makes a real loss impossible to spot by eye. The month partitions
are also unreliable to search, because per-entry blocks sit under whichever month preceded them.

The prologue-filter PR worked around it by archiving with a copy of the script outside
`agent-layer/agents/scripts/core/`: `ROTATE` is resolved next to the script, so the copy skips rotation. It
then ran `test-markdown-links.sh --all` itself.

## Concrete next action

1. Teach `rotate-applied-md.sh` both entry formats. A block starting `# ` begins an entry, and its
   date comes from its `- **Date**:` line.
2. Run the rotation once in a dedicated PR. Its description should give entry counts per month
   across all `applied*.md` before and after, showing that only duplicates disappeared.
3. Make inbound links follow the entry into its partition, or repoint them after rotating.
4. Add bats cases next to the existing archive/rotate tests: a per-entry block rotates by its own
   date, and the duplicate-drop never removes an entry whose only copy is in the head.

Re-scoped 2026-10-04 (backlog-sweep-2026-10): the format fix landed (backlog-sweep PR #2296: rotate-applied-md.sh and sort-applied-md.sh share agent-layer/agents/scripts/core/applied_md_lib.py, which splits both entry shapes, files every block by its own date, re-homes misfiled blocks and drops only byte-identical copies; a scratch-copy simulation lost 0 of 602 entries). Remaining: (2) the one-time rotation of the real applied*.md in its own PR with per-month counts (the sweep archived with ARCHIVE_SKIP_ROTATE=1 to keep it separate); (3) archive-backlog-entry.sh's inbound links following an entry into its month partition.
Last-reviewed: 2026-10-04

  Resolution (2026-12-22): item 3 landed in the layer (#58): `archive-backlog-entry.sh` points inbound links at the month file an entry is rotated into. Item 2 needed no separate rotation: later archivals ran it, and no entry title is in both `applied.md` and a month file any more (checked 2026-12-25).

- 2026-10-03 · deviation renewal (markers expiring 2026-12-31) · [debt] · P3 — Jira and Plane collect streamed batches with the same three lambdas

Details:
The non-streaming entry points in `JiraIssueSearch.cpp` and `PlaneIssueSearch.cpp` (`FetchIssues` and the
change probe behind `FetchIssuesChangedSince`) all turn the streamed fetch back into one vector the same
way. Each declares a `results` vector, an `onBatch` lambda that move-appends each batch into it, and a
`shouldCancel` lambda that never cancels. It then calls the backend's streamed fetch and fills the same
out-params from the summary. `dup_audit.py` reports these as clones, exempted at
`JiraIssueSearch.cpp` (`FetchIssues`, the change probe) and `PlaneIssueSearch.cpp` (the change probe).

Concrete next action:
Add one `Tracker/` helper that runs a streamed fetch to completion and returns the tickets with its
summary. Take the fetch as a callable, so each backend still passes its own streamed implementation.
Move the three call sites onto it with their HTTP-fixture tests, then delete the three exemptions
(`revisit=2027-07-31`).

Resolution: `Tracker/StreamedFetchCollect.h` has `CollectStreamedTickets` and the `StreamedIssueReader` base, which
implements `FetchIssues` over `FetchIssuesStreamed`. `JiraClient` and `PlaneClient` derive from it, and their
changed-since probes use the collector. The role interface is unchanged.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-10-03 · deviation renewal (wrapped-marker sweep) · [debt] · P3 — two UI translation units sit well past the 1,200-line advisory ceiling

Details:
`Source/Core/src/Ui/SmatchetUI.cpp` (1,628 lines) and `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp`
(1,351 lines) are the only first-party TUs that silence `tu-line-ceiling` with a marker. Both markers used
to be wrapped across lines and carried slug revisits ("next dedicated SmatchetUI.cpp file-split pass",
"next touch of this file") that nothing enforced. The Views file has been touched by several PRs since
its marker said "next touch", and has grown from about 15 lines over the ceiling to 151. Both markers
are now one line with dated revisits (`SmatchetViewsDashboardUi.cpp` 2027-04-30, `SmatchetUI.cpp`
2027-06-30), so `deviation-overdue` brings them back.

Concrete next action:
- `SmatchetViewsDashboardUi.cpp`: move the view actions (`viewsApplyAndSync`, `viewsDiscardChanges`,
  `viewsActivateView`, `viewsRequestActivate`, `viewsCreateNewView`, `applyPendingViewCreate`,
  `applyPendingViewDelete`, `handleViewsDashboardShortcuts`) into a companion
  `SmatchetViewsDashboardUi_actions.cpp`. Keep the draw functions where they are, next to the existing
  `_widgets.cpp` / `_detail.h` split. Delete the marker.
- `SmatchetUI.cpp`: move the app-update check and modal (`StartAppUpdateCheck`, `DrainAppUpdateCheck`,
  `DrawAppUpdateModal`) and the keybinding block (`rebuildKeybindingCache`, `dispatchKeybindings`,
  `drawQuickBindPopup`) into companion TUs beside `SmatchetUI_Layout.cpp` / `SmatchetUI_MainMenu.cpp`.
  Delete the marker once the TU is under 1,200 lines.
- Both are moves only: no behaviour change, verified by the bucket-E UI lanes and the bucket-C captures.

Resolution: Fixed: both files are under 1,200 lines and their markers are gone. `SmatchetUI.cpp` gave its
app-update, keybinding and field-catalog blocks to `SmatchetUI_AppUpdate.cpp`, `SmatchetUI_Keybindings.cpp` and
`SmatchetUI_Catalog.cpp`; `SmatchetViewsDashboardUi.cpp` gave its view actions and its mobile hosts to
`_actions.cpp` and `_mobile.cpp`. Two settings saves in the moved code also went to the background save worker.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-10-03 · deviation renewal (markers expiring 2026-12-31) · [debt] · P3 — GitHub and Linear clients repeat the same fetch and edit plumbing

Details:
`GitHubClient.cpp` and `LinearClient.cpp` carry several token-identical stretches that `dup_audit.py`
reports as clones. The exemptions sit in `GitHubClient.cpp`:
- the constructor's auth logging;
- the degrade-to-warning tail of the field-catalog fetch;
- the streamed-page emit lambda in `FetchIssuesStreamed` and the summary fill around it;
- the `UpdateField` routing (build the single-field payload, then `UpdateIssueFields`), which Jira repeats too.

They are not interface boilerplate: each is logic that both backends run the same way, and a fix to one
copy has to be made in the other by hand. All of it lives in `Tracker/` beside the shared `TrackerHttpUtils`,
so a shared helper couples no independent subsystems.

Concrete next action:
1. Extract the streamed-page emitter and summary fill into a small `Tracker/` helper used by both
   `FetchIssuesStreamed` implementations.
2. Give `ITrackerIssueMutations::UpdateField` a default body that builds the payload and calls
   `UpdateIssueFields`, and drop the per-client copies that match it.

Cover both with the existing GitHub and Linear HTTP-fixture tests, then delete the five exemptions
(`revisit=2027-06-30`).

Re-scoped 2026-10-06 (backlog-sweep-2026-10): part (2) is done: ITrackerIssueMutations::UpdateField has a default body that routes through UpdateIssueFields, and the GitHub/Linear/Jira/Plane copies are gone (PR #2296). Remaining part (1): extract the streamed-page emitter and summary fill shared by the GitHub and Linear FetchIssuesStreamed, plus the constructor auth-logging and degrade-to-warning twins; four plumbing-twins markers remain in GitHubClient.cpp.
Resolution: the page emit and summary code both clients repeated is `StreamedPageEmitter` in
`Tracker/StreamedFetchCollect.h`; the duplication markers that named this entry are gone.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-10-03 · claude-code · [infra] · P1 — The Windows "Clang ASan+UBSan" lanes apply ASan only, crash on C++ rethrow with today's flags, and the per-PR UBSan check runs the doctest rig uninstrumented
  Details: Found while making `sanitizer-nightly.yml` run tests (it had been registering none: `ctest` printed "No tests were found!!!" and exited 0 every night). That change moved the instrumented rig run to the MSVC ASan preset; three gaps in the clang-cl lanes remain and were NOT fixed by it.
  (1) **No UBSan on Windows.** `ninja-clang-asan` compiles with `clang-cl`, for which CMake sets `MSVC`, so `smatchet_apply_sanitizers()` in `cmake/Sanitizers.cmake` takes its MSVC branch and emits `/fsanitize=address` alone; `-fsanitize=undefined` is reached only on the non-MSVC (Linux) Clang branch. Evidence: a local `build/ninja-clang-asan/compile_commands.json` carries `/fsanitize=address` on 473 commands and `-fsanitize=undefined` on none. So neither the nightly's clang job ("Sanitizer nightly (Clang ASan+UBSan)") nor the REQUIRED per-PR check "Sanitizer (UBSan via Clang)" in `build-and-test.yml` runs UBSan, while that job's own comment ("Per-PR UBSan using ninja-clang-asan (Clang -fsanitize=address,undefined)"), the preset description and both job names say they do. UBSan today covers only what the Linux lanes build (`posix-core-check` under `monkey-nightly.yml`, and the fuzz targets).
  (2) **Per-PR rig uninstrumented.** `SmatchetTests` compiles the `Source/Core` TUs it covers into its own exe and is sanitized only under `SMATCHET_SANITIZE_TESTS=ON` (`tests/CMakeLists.txt`). `ninja-msvc-asan` sets that knob; `ninja-clang-asan` and the per-PR Clang job's configure line do not. That job's "100% tests passed" is therefore a plain test run that says nothing about sanitizer cleanliness — the same vacuous-claim class the knob's own comment describes for the MSVC preset.
  (3) **With the flags `Sanitizers.cmake` passes today, a clang-cl-instrumented exe crashes in C++ exception dispatch, so (2) cannot be closed by flipping the knob alone.** With `-DSMATCHET_SANITIZE_TESTS=ON` on the clang preset the rig built, linked and imported the ASan runtime, then died 3.7 s in on the runner (LLVM 20.1.8, MSVC 14.44): `AddressSanitizer: access-violation`, an execute fault inside `MSVCP140.dll` with the C++ EH magic number in the registers (Actions run 37174534647). A 90-line probe reproduces the class locally on LLVM 22.1.6: built `/fsanitize=address /MD /EHsc`, a plain throw/catch passes and the next step — a rethrow caught by an enclosing `try` in the same function, `try { try { throw std::logic_error("x"); } catch (...) { throw; } } catch (...) {}` — aborts with a null read inside `VCRUNTIME140.dll`. The same source uninstrumented passes every path (rethrow, `exception_ptr`, promise/future, `std::async`, `packaged_task`), and the instrumented one fails the same way whether clang-cl drives the link or `link.exe` is handed the two runtime libs as `Sanitizers.cmake` does. **Adding `/clang:-fsanitize-address-use-after-return=never` to the compile makes the same probe pass all eleven steps** (verified on LLVM 22.1.6; not yet tried on the whole rig or on the runner's LLVM 20.1.8, whose crash signature differs from the local one). This also bites outside CI: `ninja-clang-asan` and `ninja-ui-test-asan-clang` are local debug presets, and a clang-instrumented app dying in exception dispatch reads like a product bug. cl.exe's ASan has no such problem — the nightly's rig job and the per-PR MSVC job run the instrumented rig clean. One more thing a clang-instrumented rig would need: the tests widen their wall-clock budgets on `__SANITIZE_ADDRESS__`, which clang-cl defines only from LLVM 22 (19.1.5 leaves it undefined under `/fsanitize=address`), so those nine guards need a compiler-independent signal.
  Concrete next action: a build fix per `BUILD.md` § Troubleshooting. (a) In the clang-cl branch of `smatchet_apply_sanitizers()` add `/clang:-fsanitize-address-use-after-return=never` to the compile flags — the `/clang:` spelling, and on sanitized targets only, since unsanitized it is an unused argument that `-Werror` makes fatal — then build the rig with `-DSMATCHET_SANITIZE_TESTS=ON` on `ninja-clang-asan` and run it on the runner. If it runs clean, the clang lanes can carry an instrumented rig after all and (2) closes by adding the knob to the per-PR job. (b) For UBSan, add `-fsanitize=undefined -fno-sanitize-recover=all` to the same branch (with ASan already linked this should need no extra runtime library — clang serves UBSan from the ASan runtime, and linking `clang_rt.ubsan_standalone` beside it would add a second copy; confirm on the first build), or move the UBSan lane to a Linux Clang preset. Either way expect real findings and triage them before the lane blocks. (c) Until (a) and (b) land, stop every surface claiming coverage that does not exist: the two job names and the step name "Build (Clang ASan+UBSan)", the per-PR job's comments in `build-and-test.yml`, `agents/_shared/skills/debug-instrument/SKILL.md`, `docs/guides/testing-surface.md`, the "ASan/UBSan" lane detail in `tools/repo-health/facts.json`, and — functional, not just prose — `_select_sanitizer_preset` in `agents/scripts/core/merge-watcher.py`, which hands UBSan failures to `ninja-clang-asan` as the preset that reproduces them (pinned by `tests/bats/merge_watcher.bats`, which also uses the nightly's job name as a sample). (d) Sweep the `ctest` invocations under `.github/workflows/`: none passes `--no-tests=error`, so each can go green on an empty test list the way the nightly did.
  Status: applied — (1)–(3) by `docs/plans/shipped/clang-cl-ubsan-lanes.md` (#2400) and the pinned LLVM 22 of #2415. (c) the wording now says clang-cl is ASan + UBSan in `BUILD.md` and `docs/guides/testing-surface.md`; the layer's `debug-instrument` reference and the `merge-watcher.py` comment follow in the layer repository (the preset it hands out, `ninja-clang-asan`, was already right). (d) every workflow `ctest` call carries `--no-tests=error`, held by `tests/bats/workflow_test_commands.bats`.
  Last-reviewed: 2026-12-22

- 2026-10-01 · deviation renewal (markers expiring 2026-11-30 / 12-01) · [debt] · P3 — Three window-layout repair helpers duplicate one dock-repair shape

Details:
`SmatchetUI::repairTopLevelWindow` (`Source/Core/src/Ui/SmatchetUI_Layout.cpp`),
`RepairMcpWindowLayout` (`Source/Core/src/Ui/SmatchetMcpServerUi.cpp`) and `RepairLuaWindowLayout`
(`Source/Plugins/LuaConsole/LuaConsolePlugin.cpp`) all do the same thing after `Begin`:

- return early when the window is docked or expanded;
- arm the re-dock latch (`pendingReDockWindows`) unless the mouse is down or just released;
- snap a too-small or off-screen floating window back to a default rect.

They differ in data: the layout key, the minimum size, the size they grow to, and the fallback
position. `repairTopLevelWindow` also differs in control flow: it arms the latch only when
`EnsureDockSlotAlive(DefaultDockSlotForLayoutKey(key))` finds a live slot, and then returns without
snapping the rect (it snaps only when no live slot exists). The MCP and Lua helpers arm with no
slot check and still snap in the same frame. `PrepareMcpWindowLayout` and `PrepareLuaWindowLayout`
repeat the same pairing before `Begin`. Three duplication markers exempt the clone today:
`LuaConsolePlugin.cpp` inside `RepairLuaWindowLayout`, and `SmatchetMcpServerUi.cpp` above
`ClampMcpWindowPos` and in `PrepareMcpWindowLayout` (all revisit 2027-03-31).

Merging them is not a mechanical refactor. The MCP repair also fires during a layout reset
(`layoutForceDefaultsFrames`) while the Lua one does not, and each window grows to a different
size. A shared helper changes window geometry unless those differences become parameters. The Lua
console is a plugin TU, but it already includes Core's `SmatchetWindowExpand.h`,
`SmatchetDockNodeIds.h` and `SmatchetUiSession.h`, so a shared helper adds no new layer edge.

Concrete next action:
Add one helper next to `repairTopLevelWindow` that takes a small spec (layout key, minimum size,
grow-to size, fallback rect, whether layout reset forces the rect, and whether the arm is gated on a
live dock slot and returns without snapping) and use it from the three call sites, keeping each
window's current numbers and control flow. Cover it with the bucket-E window-layout tests
(`tests/ui/window_expand.test.cpp`, the dock-slot tests) and check the MCP and Lua windows in the
bucket-C captures. Then remove all three duplication markers.

Resolution: `SmatchetToolWindowLayout::Prepare` / `Repair` (`Ui/SmatchetToolWindowLayout.h`) take a small spec and
serve the MCP and Lua windows, each with its own numbers; the three duplication markers are gone.
`repairTopLevelWindow` stays separate: its rect rule comes from a table of windows and it returns without snapping,
so sharing it would couple two different rules. Covered by `WindowExpand/FloatedToolWindowReturnsToBottomPanel`
(written against the old code first) and `ToolWindowLayout_FloatingRect`.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22
