# Gate-escape postmortems

> Append-only ledger of **gate escapes** — something that shipped to `develop`
> that a gate should have caught. Per the "gate, don't trust" philosophy, the
> response to an escape is a **new gate**, not a one-off fix.
>
> Filed via the [`gate-escape-postmortem`](../../agent-layer/agents/_shared/skills/gate-escape-postmortem/SKILL.md)
> skill; surfaced by [`postmortem-owed.sh`](../../agent-layer/agents/scripts/core/postmortem-owed.sh)
> (SessionStart nudge). Blameless by construction — entries name the gate hole,
> never an agent/person.
>
> **Entry shape (the `### Preventing gate` and `### Eval case` fields are both
> mandatory — an entry cannot close without them):**
>
> ```
> ## <date> · PR #N[, #M …] · <trigger>
> ### What escaped
> <the gate that didn't catch it>
> ### Root cause
> <blameless RCA>
> ### Preventing gate
> <the concrete new gate/rule/test/lint that catches the class — or
>  "none — override legitimate (reason)" for a deliberate, correct override>
> ### Eval case
> <a subagent-eval candidate case when the miss was agent-reviewable (a code
>  smell / logic bug / policy violation a review agent scores) — the RCA is the
>  spec: missed defect = input, "a competent reviewer flags X" = reference
>  outcome; suggestion-only, promoted by a human. Or "none — not
>  agent-reviewable (reason)" for a pure CI-config / infra / required-context gap.
>  Closes the postmortem→eval flywheel (docs/plans/deferred/subagent-eval-flywheel.md)>
> ### Filed as
> <link to the spawned docs/self-improvement/categories/<cat>.md entry>
> ```

<!-- Latest first. Append new entries at the top. -->

## 2027-01-01 · PR #3578 · red-check: both Windows-on-ARM jobs stop at an object file with too many sections

### What escaped
`Windows-on-ARM native build + ctest` and `Windows-on-ARM ARM64 installer smoke` went red on develop with #3578 (`3e33d31e6`, run 53086962159). Both stop at `tests/Core/OfflineQueueServiceRuntime.test.cpp` with C1128, "number of sections exceeded object file format limit: compile with /bigobj". Both jobs were green on the commit before (`f5dfdbf90`). So was the ARM64 installer build of the next merge, #3601 (`df5a12263`, job 164509225221), with the same file and toolset: its flags brought the file back under the limit as a side effect, probably `/Zc:inline`. Nothing says by how much.

### Root cause
An object file holds 65,279 sections unless cl.exe gets `/bigobj`, and a template-heavy test file makes several for every function. That test file had grown with every offline-queue change, and #3578 took it over the limit. No pull request could see it: the x64 test builds (RelWithDebInfo and Debug) stay below the limit, the ARM64 job of a pull request builds the app without the tests, and the two jobs that build the tests for ARM64 run after the merge only. Nothing measured how close a file was.

### Preventing gate
`SmatchetTests` compiles with `/bigobj`, which moves the limit to about four billion, so that build no longer depends on the margin #3601 happened to leave. `scripts/dev/check-warning-flags.py`, which the Windows build of every pull request that changes code runs, fails when cl.exe compiles that target without it (`tests/bats/build_warnings_gate.bats`). Other targets have no check: a pull request compiles the product sources for ARM64 and the UI tests for x64, and by a MinGW count of the largest of them none has more than 56% of the sections of the file that failed.

### Eval case
none — not agent-reviewable (the section count of an object file is not visible in a diff).

### Filed as
This entry, the flag and the check in the same pull request.

## 2026-12-29 · PR #3467 · post-merge break: the upgrade matrix fails for every candidate with a new setting

### What escaped
`Windows x64 installer smoke`, step "Upgrade from the published releases". #3467 added the setting `bareDurationIsHours` to `config.get`. The row "downgrade to v0.7.0" compared every setting the candidate lists with what v0.7.0 lists, and v0.7.0 cannot list a setting it never had. The release job runs the same matrix, so no release could have been published. No user data was at risk: v0.7.0 saves on top of the whole settings file and keeps keys it does not know.

### Root cause
The matrix was first tried between two published releases that list the same settings, so its rule "every setting keeps its value" had never met a new one. The job runs only after a merge. For #3467 (`99a6f6e88`, run 52447056318) it stopped at the installer build, which was broken on `develop` from #3443 to #3490 (see the entry below), so the matrix did not run. It was found by a manual run on the branch of #3487 (run 52494048070), the first one with a working build.

### Preventing gate
The matrix takes the settings of an older release from that release: what it listed itself on its own data in its upgrade row. A setting it has must keep its value; a newer one is noted. In place of the old rule for newer settings, every setting the candidate saved must still be in the settings file after the older release ran, and the data set gives the new setting a value that is not its default, so that a loss shows once the candidate is back. The bats suite, which runs on pull requests, now has a stand-in candidate with a setting the older release lacks.

### Eval case
none — not agent-reviewable (the diff of #3467 does not show that a release script compares the settings of two versions).

### Second finding of the same kind
With the matrix green, the next step of the job failed, the draft differential run of #3475. Its six steps for the grid column and save-view commands had never been sent to a build that has these commands: v0.7.0, the newest release it was tried with, has none of them (run 52521548866). The steps named the columns `status` and `summary` instead of `field:status` and `field:summary`, and expected a save to succeed with nothing to save. The stand-in app of the bats suite now answers these commands as the app does.

### Filed as
Fixed in the PR that adds this entry (#3487).

## 2026-12-28 · PR #3443 · post-merge break: `develop` does not compile for the DX12 host

### What escaped
Every pull-request build. #3443 made `SmatchetImGuiHost.cpp` read `g_ui` without including the header that declares it. The Windows installer and the Unreal package could not be built from `develop` (`5b0d5a862`, merged 22:42 UTC) until this fix. The installer job on `develop` failed with this error at 02:06 UTC (run 52401404137), 02:28 and 02:53; it was noticed only when a manual run on an unrelated branch failed the same way at 02:55.

### Root cause
Only `SmatchetImGuiHost_DX12` compiles that file, and no default build reaches that target. The one pull-request job for it, `Packaging graph smoke`, was a Ninja dry run: it checks that the graph resolves and compiles nothing, and it was green. The job that does compile it, `Windows x64 installer smoke`, runs only after the merge. It waited two hours for a runner. When it failed, no alarm followed: the daily sweep for red checks on `develop` opens an Issue only after three red runs, had not run since, and had itself failed on the two days before.

### Preventing gate
`Packaging graph smoke` now also compiles, without linking, what no other pull-request job compiles: the DX12 host and the DX12 plugin libraries (`scripts/ci/compile-dx12-only-objects.sh`). It takes the list from the build graph and fails if the host is not in it. Without the include it fails with the same error.

### Eval case
none — not agent-reviewable (a missing include is for the compiler to find; the diff does not show which jobs compile the file).

### Filed as
The missing compile: fixed in the PR that adds this entry. The failing sweep: [`categories/infra/2026-12-29-develop-red-sweep-stops-at-the-first-failed-read.md`](categories/applied.md)

## 2026-12-28 · PR #3371 · merged with three unanswered CodeRabbit findings

### What escaped
`CR findings (0 actionable)`. CodeRabbit's review of the merged head `ca72d67af` (2026-12-26T11:14Z) holds three architecture findings, one of them Major. The gate posted "0 actionable findings on current head", and the PR merged at 15:30Z. The findings of the three reviews before it had been answered in PR comments; these three were not. The Major one still holds on `develop`: see the entry below. The same false verdict was posted on three older heads of #3251, which merged later on a newer head without a comment that answers them, and on three older heads of #3417, which is open.

### Root cause
CodeRabbit added architecture findings to its review body. They have no review thread and their own marker, `actionable-architecture-row`. It also changed the badge text from `1` to `· 1`. The gate counted inline markers and badges in the old form only, so a review with architecture findings alone declared nothing, and "nothing declared" was the clean verdict. The guard against an unreadable layout looked for the old heading, `## Actionable comments`, and the new one is `## Review comments`.

### Preventing gate
`.github/actions/cr-finding-gate/action.yml` counts architecture rows and both badge forms, wants a written answer for each row, and does not settle on an unknown marker or heading. It reads the reviews of the head only, so a push still drops an unanswered architecture finding. `tests/bats/cr_finding_gate.bats` runs it on the real body from #3371.

### Eval case
none — not agent-reviewable (an outside service changed its output format; no diff shows it).

### Filed as
Fixed in the PR that adds this entry. The findings themselves: [`categories/security/2026-12-28-release-rehearsal-runs-selected-code-with-actions-write.md`](categories/security/2026-12-28-release-rehearsal-runs-selected-code-with-actions-write.md)

## 2026-12-24 · PR #2923 · post-merge break: two unit tests red on `develop`

### What escaped
The CI gate on #2923. It merged at 00:29 UTC on 12-24 with every check green, and `develop` (`545306720`) then failed the two `(#2871)` cases in `tests/Core/OfflineQueueBackendSwap.test.cpp`. The failure was a real defect: a site switch between the pause check and the latch could send a site's queued writes while its token was withheld (refused, then archived), or skip a pass. Fixed by #3163 (`38e716219`).

### Root cause
#2880 merged first and added a pause check, which read the key on its own, to both replay ticks. #2923's head did not contain it, so its checks ran on a tree without that read. The two changes merged textually clean.

### Preventing gate
`safe-merge.sh` refuses when a `develop` commit missing from the PR head touches a file the PR changes.

### Eval case
none — not agent-reviewable (the defect exists only in the merged tree; neither diff shows it).

### Filed as
[`categories/infra/2026-12-24-merge-on-checks-from-a-stale-base.md`](categories/infra/2026-12-24-merge-on-checks-from-a-stale-base.md)

## 2026-12-16 · PR #2730 · red check: `Plan-lock gate`; override: `plan-lock-out-of-band`

### What escaped
#2730 (Lua script approvals trusted by content; quiet first-run consent notice) merged to `develop` at 2026-12-16T22:49:10Z as `4c7255f2e`, head `fba75f744`, with `Plan-lock gate` red on the merged head. `All checks green (block-on-any-red)` passed with the plan-lock failure downgraded by the label.

The gate failed on one path, `Source/Core/include/AppController.h`, in the write set of lock `input-ux-w3-tpl-s2-mentions-flag` (branch `feat/w3-tpl-s2`, claimed 2026-12-14T22:41:00Z). #2730's edits to that file were committed on 2026-12-12 (UTC), before the claim. The user approved one push past the local lock guard and then the label, added at 12:58:28Z; the body's `plan-lock-disposition:` line names the lock.

The holder's PR #2762 is open. Its edits to the file add people-search and mention members, away from the Lua consent members. Replayed `git merge-tree` of #2762's head `201b53da7` is clean against both #2730's head and the merged `develop`.

### Root cause
Locks claim whole files, and `AppController.h` is widely shared. The gate compares paths only, so it reds on a crossing that merges clean. The claim was also made over a file that an earlier branch had already changed, and `lock-claim.sh` does not say so.

Provenance: the `Plan-lock gate` job log (job `153441479215`), label timeline, merge metadata and lock `claim.json` were read on 2026-12-16; `git merge-tree` replayed at `develop` `4c7255f2e`.

### Preventing gate
None — override legitimate (user-approved, recorded on the PR, and the replayed merge against the holder's head is clean). The path-only overlap class is the existing merge-tree proposal (P2). Naming open PRs at claim time is the existing P3 entry.

### Eval case
None — not agent-reviewable (lock ownership is not something a code reviewer scores, and no defect is known to have shipped).

### Filed as
- [`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md) (existing, P2; **Observed on** updated)

## 2026-12-11 · PR #2642, #2659, #2693, #2695 · override: `cr-out-of-band` on all four (with a `cr-disposition:` label); red check: `Plan-lock gate` on #2695, overridden by `plan-lock-out-of-band`

### What escaped
Four PRs merged to `develop` between 2026-12-07 and 2026-12-11 with the CodeRabbit gate waived and had no postmortem entry. CodeRabbit did not review any of them. Its check reads `skipped` on every merged head.

| PR | change | merged (UTC) | head | files / C++, lines | `cr-out-of-band` added | `cr-disposition:` | merge row | CodeRabbit |
|---|---|---|---|---|---|---|---|---|
| #2642 | toast for one-row bulk columns skipped after the confirm dialog (#2604) | 12-07 00:53:04 | `3d07026e6` | 2 / 2, +93/-16 | 12-06 21:27:01 | `cr-rate-limited` | none (a hole, per ADR-0017) | `skipped`; no trigger comment |
| #2659 | every pane on the old Jira site re-synced after a site switch (#2446) | 12-07 03:30:12 | `20fe1dc85` | 9 / 8, +242/-2 | 12-06 21:21:44 | `cr-rate-limited` | `GATES_PASSED`, `crState` rate-limit pause | `skipped`; one trigger 12-06 20:56:40, answered `Review rate limited` |
| #2693 | a quit keeps grid edits not yet sent in the offline queue (#2448) | 12-11 04:18:23 | `c40bb6943` | 13 / 11, +442/-41 | 12-11 02:34:25 | `cr-auto-review-disabled` | `REST_GATES_PASSED`, `crState` `CR_OUT_OF_BAND` | `skipped`; no trigger comment |
| #2695 | ticket and Markdown links gated behind one http/https/mailto policy | 12-11 04:42:40 | `5cca13f9b` | 14 / 11, +925/-179 | 12-11 02:56:18 | `cr-auto-review-disabled` | `REST_GATES_PASSED`, red `Plan-lock gate` | `skipped`; no trigger comment |

Years are 2026. Every PR carries an `adversarial-code-review:` line pinned to the merged head: #2642 0 findings; #2659 8 findings, 3 fixed and 5 accepted; #2693 9 findings, 6 fixed, 2 deferred with a plan record and 1 low waived; #2695 1 finding accepted, with a security review that passed. Cursor posted `Bugbot couldn't run - usage limit reached` on all four, and the merge gates passed it under their usage-limit no-wedge rule. On every merged head the last `All checks green (block-on-any-red)` run passed. Earlier attempts on those heads were cancelled or failed and were re-run green: failures on #2642 at 12-06 20:55:33 (before the labels) and 21:44:50 (after them), on #2659 at 12-07 01:51:25, and on #2693 at 12-11 02:41:10, which #2693's own comment explains as a superseded `Perf PR-fast` job. The default check-run listing shows only the latest attempt; these come from `check-runs?filter=all`.

#2695 also merged with `Plan-lock gate` red on the merged head (run completed 12-11 03:05:36), under `plan-lock-out-of-band` and `plan-lock-disposition:input-ux-w3-tpl-s1-mention`, added 12-11 02:56:18. The overlap was two files held by lock `input-ux-w3-tpl-s1-mention`: `MarkdownPreviewRender.cpp`, where #2695's edit was limited to one click branch and its includes, and `tests/Core/MarkdownPreviewPlan.test.cpp`, which gained an `ExternalUrlOpen::Open` stub. #2695's body and the coordinator's comment record and an agreement with the coordinator that whoever merges second merges `develop` in. The lock is still held. Its holder opened #2722 on 2026-12-11 from `feat/w3-templates-s1`; that branch already contains #2695's merge commit `3d6644d2e`, so the merge-second agreement was kept. The body also records that #2695's own lock claim push was refused with HTTP 403, so it held no lock.

### Root cause
The repository has fewer than 10 stars, so CodeRabbit reviews only on a manual trigger. #2659's one trigger came back rate-limited. #2642, #2693 and #2695 were never triggered.

The plan-lock red on #2695 is the known path-only overlap shape: the gate reds on any file the holder's lock claims, whatever the hunks.

`postmortem-owed.sh --list` named only #2693 and #2695 when run on 2026-12-11. Its merged-PR fetch hit a GitHub 504 and fell back to the last 30 merges, which no longer reached #2642 or #2659. Those two were found by the coordinator session's own count of its `cr-out-of-band` merges.

#2642 has no merge row because it merged outside every merge actor that writes one, and the 6-hour git-janitor backfill window had passed by the time it was noticed. Per ADR-0017 the hole stays a hole (a post-hoc row this stale is worse than none); this entry is the record.

Provenance: merge metadata, labels, comments, reviews, check runs and PR bodies read from the GitHub API on 2026-12-11; merge rows from `develop`; lock refs from `git ls-remote origin 'refs/locks/*'`; `postmortem-owed.sh` run at `agent-layer` `9364ee5`.

### Preventing gate
None new. The missing CodeRabbit review is the known no-automatic-review shape, covered by the existing P1 entry. The path-only plan-lock red is the existing merge-tree proposal (P2). The two PRs the detector missed are the existing P2 detector entry.

### Eval case
None. Review availability and lock ownership are not something a code reviewer scores, and no defect is known to have shipped under these labels.

### Filed as
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)
- [`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md) (existing, P2; **Observed on** updated)
- [`categories/tooling/2026-11-29-postmortem-owed-drops-a-waiver-that-greened-its-own-gate.md`](categories/applied.md) (existing, P2; **Observed on** updated)

## 2026-12-08 · PR #2631, #2640, #2655, #2657, #2672, #2674, #2675 · override: `cr-out-of-band` on all seven (with a `cr-disposition:` label); red check: `CodeRabbit` on #2631, #2640, #2655, #2674

### What escaped
Seven PRs merged to `develop` between 2026-12-06 and 2026-12-08 with the CodeRabbit gate waived and had no postmortem entry. CodeRabbit reviewed two of them, each on an earlier commit than the one merged. No review by it is recorded on the other five.

| PR | change | merged (UTC) | head | files / C++, lines | `cr-out-of-band` added | `cr-disposition:` | merge row | CodeRabbit reviews |
|---|---|---|---|---|---|---|---|---|
| #2640 | plan-lock mirror regeneration (bot) | 12-06 18:23:41 | `d36db6e76` | 1 / 0, +3/-2 | 12-06 14:38:05 | `cr-auto-review-disabled` | `GATES_PASSED`, red `CodeRabbit` | none |
| #2657 | conflict resolver keeps typed text on focus loss | 12-07 00:37:28 | `d4c4a85f0` | 6 / 2, +230/-12 | 12-06 21:26:58 | `cr-rate-limited` | `GATES_PASSED` | none; one trigger 12-06 19:35:37 |
| #2655 | config-save `Stop()` keeps a queued write; chord collisions repaired | 12-07 00:42:10 | `5faf8bbff` | 13 / 13, +953/-79 | 12-06 21:26:53 | `cr-rate-limited` | `GATES_PASSED`, red `CodeRabbit` | 2, on `87e152445` and `3776a8b80`; 2 threads, both resolved |
| #2631 | two Batch 29 Issues (truncated seed, durable write) | 12-07 00:42:51 | `50e138e17` | 6 / 6, +313/-26 | 12-06 21:27:06 | `cr-rate-limited` | `GATES_PASSED`, red `CodeRabbit` | 5, on `b27d7b41d`, `e510b409c` and `715af56b9`; 2 threads, both resolved |
| #2674 | `agent-layer` pin bump to `9364ee5` | 12-08 01:23:02 | `3414c8060` | 4 / 0, +31/-21 | 12-08 01:18:32 | `cr-auto-review-disabled` | `GATES_PASSED`, red `CodeRabbit` | none |
| #2672 | failed settings write kept and retried (#2641) | 12-08 02:32:14 | `94f678548` | 13 / 13, +800/-55 | 12-07 15:20:29 | `cr-auto-review-disabled` | `BACKFILLED` | none |
| #2675 | local-database opening cue timed per open (#2607) | 12-08 14:10:54 | `c605d1bbd` | 2 / 2, +71/-1 | 12-08 12:16:52 | `cr-auto-review-disabled` | `BACKFILLED` | none |

Years are 2026. Every PR carries an `adversarial-code-review:` line pinned to the merged head; #2657 and #2674 also carry an `independent-review:` line. Cursor posted `Bugbot couldn't run - usage limit reached` on all seven, and the merge gates passed it under their usage-limit no-wedge rule.

The labels on #2631, #2655, #2657, #2672 and #2675 went on with the user's OK, given per PR in the coordinator session's chat. #2640's went on under the user's standing OK for bot lock-mirror PRs. #2674's were added by the session that opened it; how that was approved was not read.

### Root cause
The repository has fewer than 10 stars, so CodeRabbit reviews only on a manual trigger. #2657 was triggered once with no review recorded. #2631 and #2655 were reviewed, then later commits left the review behind the merged head. #2640, #2672, #2674 and #2675 were never triggered: the sessions that drove them could not post `@coderabbitai review`, because the permission check blocked a comment posted on the user's account.

`postmortem-owed.sh --list` named all seven this time. Its merged-PR fetch hit a GitHub 502 and fell back to the last 30 merges.

Provenance: merge metadata, labels, comments, reviews, review threads and PR bodies were read from the GitHub API on 2026-12-08; merge rows from `develop` at `eb1027e66`; `postmortem-owed.sh` run at `agent-layer` `9364ee5`.

### Preventing gate
None new: these are the known no-automatic-review shape, which the existing P1 entry covers.

### Eval case
None. Review availability is not something a code reviewer scores, and no defect is known to have shipped under these labels.

### Filed as
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)

## 2026-12-08 · PR #2620 · red check: `Plan-lock gate`; override: `plan-lock-out-of-band`, `cr-out-of-band` (with `cr-disposition:rate-limited-operator-waived`)

### What escaped
#2620 (View menu split into View and Windows; 40 files, 30 of them C++, +201/-108) merged to `develop` at 2026-12-05T21:10:14Z as `e18b530b3`, head `7c1694a7a`, with `Plan-lock gate` red on the merged head. Its merge row records `GATES_PASSED`, actor `orchestrator-automerge`, red `Plan-lock gate`, overrides `cr-out-of-band` and `plan-lock-out-of-band`.

The gate failed on three paths in the write set of lock `input-ux-w3-filter-s5`, held by another branch: `Source/Core/include/Ui/SmatchetUiSession.h`, `Source/Core/src/SmatchetLocalization.cpp` and `docs/guides/keyboard-shortcuts.md`. `plan-lock-out-of-band` went on at 16:11:20Z. The body's `plan-lock-disposition:` line records the user's approval and says the lock holder had no PR yet and would merge `develop`.

The holder shipped as #2629 (`claude/w3-filter-without-jql-s5-3c71a0`), merged 26 minutes later at 21:36:53Z. Its head `db252cfaa` does not contain #2620's merge. Replayed `git merge-tree` of #2620's head against `db252cfaa` is clean.

The CodeRabbit waiver went on at 20:40:55Z. CodeRabbit had reviewed the merged head twice (16:09 and 16:12), and its one thread is resolved.

### Root cause
Locks claim whole files, and the three overlaps are widely shared ones. The gate reds on a path overlap whatever the hunks, so a crossing that merges clean still needs the waiver.

`postmortem-owed.sh --list` did not name #2620 when run on 2026-12-08: its merged-PR fetch fell back to the last 30 merges after a GitHub 502, which no longer reached it.

Provenance: the `Plan-lock gate` job log (run `47539498094`), labels, comments, reviews and the PR body were read from the GitHub API on 2026-12-08; `git merge-tree` replayed at `develop` `eb1027e66`.

### Preventing gate
None — override legitimate (user-approved, recorded on the PR, and the replayed merge against the holder's head is clean). The path-only overlap class is the existing merge-tree proposal (P2). The missed listing is the existing P2 detector entry.

### Eval case
None. Lock ownership is not something a code reviewer scores, and no defect is known to have shipped.

### Filed as
- [`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md) (existing, P2; **Observed on** updated)
- [`categories/tooling/2026-11-29-postmortem-owed-drops-a-waiver-that-greened-its-own-gate.md`](categories/applied.md) (existing, P2; **Observed on** updated)

## 2026-12-05 · PR #2569, #2575, #2576, #2578, #2581, #2582, #2583, #2584, #2586, #2587, #2588, #2593, #2594, #2599, #2610, #2612, #2613, #2616, #2618, #2619, #2621 · override: `cr-out-of-band` on all twenty-one (with `cr-disposition:cr-auto-review-disabled`), plus `bugbot-out-of-band` on seven and `tests-out-of-band` on #2569

### What escaped
Twenty-one PRs merged to `develop` between 2026-11-29 and 2026-12-05 with the CodeRabbit gate waived and had no postmortem entry. CodeRabbit reviewed five of them, each on an earlier commit than the one merged. No review by it is recorded on the other sixteen.

| PR | change | merged (UTC) | head | files / C++, lines | `cr-out-of-band` added | CodeRabbit's first comment | trigger comments | `adversarial-code-review:` line |
|---|---|---|---|---|---|---|---|---|
| #2581 | plan answers recorded | 11-29 15:53:39 | `e3e8ee7d6` | 1 / 0, +5/-5 | 11-29 15:37:50 | 11-29 15:37:56 | none | `n/a`, docs only |
| #2569 | six cache-service files moved to `src/Persistence/` | 11-29 16:07:44 | `18e91558a` | 13 / 6, +52/-47 | 11-29 15:34:30 | 11-28 23:54:56 | 11-28 23:54:54, 11-29 14:06:47 | 2 findings: 1 Medium fixed, 1 Low skipped; pinned to `13c98e7`, not the merged head |
| #2578 | Whisper plan stress-test notes | 11-29 16:29:45 | `bc57e43af` | 7 / 0, +56/-20 | 11-29 15:34:28 | 11-29 14:22:25 | 11-29 14:22:23, 11-29 15:14:53 | `n/a`, docs only |
| #2576 | `agent-layer` pin bump and `develop` merge | 11-29 17:43:52 | `dc19c380b` | 6 / 2, +29/-28 | 11-29 15:34:27 | 11-29 12:01:19 | 11-29 12:01:16, 12:08:37, 13:04:41, 15:23:21 | `n/a`, merge of `develop` and a pin bump |
| #2582 | dead stores and unused declarations removed | 11-30 03:26:24 | `1a76ed221` | 7 / 7, +58/-10 | 11-29 18:03:19 | 11-29 18:03:25 | none | 2 Medium, fixed; re-review 0 findings |
| #2583 | cache-hardening follow-ups 1 | 11-30 05:41:29 | `3264ddf5e` | 47 / 21, +2785/-1168 | 11-30 04:49:03 | 11-30 04:49:10 | none | 1 Low, accepted |
| #2584 | cache-hardening follow-ups 2 | 11-30 07:42:57 | `e8959786e` | 43 / 36, +1323/-45 | 11-30 06:34:20 | 11-30 06:34:26 | none | 2 Low, accepted |
| #2588 | Whisper download consent reads the live config | 12-02 13:39:44 | `ff2fca977` | 9 / 6, +334/-25 | 12-02 12:52:36 | 12-02 02:16:57 | 12-02 03:44:38 | `n/a` for the docs-only follow-up commit; the C++ was reviewed at an earlier head |
| #2586 | fan-in plan line reworded | 12-03 13:16:54 | `28a411026` | 2 / 0, +3/-3 | 12-02 02:27:19 | 12-02 02:04:13 | 12-02 02:07:17 | `n/a`, docs only |
| #2594 | Jira sync cache-write failure reported as a local error | 12-03 16:26:58 | `1ac89d8ae` | 2 / 2, +82/-20 | 12-02 15:53:12 | 12-02 15:41:42 | none | 3 Low, waived |
| #2587 | `IAppFields.h` dispatch comment corrected | 12-03 16:27:02 | `58ecc8186` | 4 / 1, +158/-137 | 12-03 13:35:56 | 12-02 02:06:46 | none | `n/a`, comment-only C++ and docs |
| #2593 | recovery record cleared on Recreate | 12-03 16:27:11 | `e31980ef2` | 5 / 4, +151/-14 | 12-02 15:53:15 | 12-02 15:26:50 | none | 4 Low: 1 applied, 3 deferred |
| #2575 | plan-lock mirror regeneration | 12-04 17:25:24 | `562b76430` | 1 / 0, +23/-56 | 12-04 16:40:58 | 11-29 08:09:12 | none | `n/a`, generated file |
| #2610 | cold-start added to the PR-fast scenario set | 12-04 17:42:40 | `b7674e636` | 4 / 0, +7/-6 | 12-04 16:48:34 | 12-04 16:48:39 | none | `n/a`, no C++ |
| #2612 | icon-resolve launch claim and related backlog | 12-04 19:12:55 | `fe2318ab3` | 14 / 8, +815/-151 | 12-04 18:14:13 | 12-04 18:14:19 | none | 3 Low accepted; 1 Medium and 1 Low fixed |
| #2599 | per-pane session stats name their view | 12-05 06:27:34 | `e4d87eec7` | 8 / 7, +200/-9 | 12-04 17:04:34 | 12-04 05:29:12 | none | 5 findings: 2 Medium fixed, 1 Low open |
| #2613 | standalone log level pinned before `Initialize` | 12-05 09:39:10 | `1f33f9ec7` | 12 / 8, +281/-120 | 12-04 19:49:42 | 12-04 19:49:46 | none | 2 Low, kept |
| #2618 | grid search box explains its query | 12-05 15:49:26 | `7e0219108` | 12 / 9, +749/-35 | 12-05 09:40:15 | 12-05 09:34:17 | none | 6 findings: 2 Medium and 1 Low fixed, 3 Low left or noted |
| #2616 | bucket-E UI drivers fail closed on a bad `ui_test.r` | 12-05 16:24:10 | `8160f3ef3` | 41 / 0, +417/-28 | 12-05 12:02:16 | 12-05 06:46:05 | 12-05 08:06:21, 09:12:46 | 0 findings, no fresh review on the merged head |
| #2619 | dialog-scope options documented | 12-05 16:24:37 | `0043944c4` | 5 / 0, +6/-10 | 12-05 15:53:13 | 12-05 15:53:13 | none | `n/a`, docs only |
| #2621 | seed-flag backlink and a new backlog entry | 12-05 16:41:34 | `ef4082826` | 2 / 0, +35/-1 | 12-05 16:03:47 | 12-05 16:01:19 | none | `n/a`, docs only |

Years are 2026. Unless the last column says otherwise, the verdict line is pinned to the merged head. #2569, #2576, #2584, #2587, #2610 and #2616 also carry an `independent-review:` line. `Plan-lock gate` is `success` on all twenty-one.

CodeRabbit reviewed #2576, #2578, #2586, #2588 and #2616 after a manual trigger. Four of those reviews left one Minor inline finding each; all four threads were answered and resolved, two with a fix. Every review was on an earlier commit than the merged head. On #2569 two triggers produced no review.

`bugbot-out-of-band` went on #2581, #2582, #2583, #2584, #2610, #2612 and #2613 in the same second as `cr-out-of-band`. Cursor posted `Bugbot couldn't run - usage limit reached` on twenty of the twenty-one; it posted nothing on #2619.

On #2569 the `Test-delta gate` failed at 14:06:59 with `moves a file between what the build compiles`: the six files moved by `git mv` with no line changed, and `tests/CMakeLists.txt` names them, so the gate refuses its test-light exemption by design. `tests-out-of-band` went on at 14:07:24 and the gate re-ran green. The PR body records 1770 TSan cases passing, including the 56 for the moved files.

This change also adds merge-snapshot rows that `develop` lacked: the `GATES_PASSED` / `orchestrator-automerge` rows the merge actor saved for #2575, #2589 and #2609; a `GATES_PASSED` / `orchestrator` row for #2618, the verdict its poller merged on; and `BACKFILLED` / `git-janitor` rows for #2615, #2616, #2619, #2621, #2622, #2623 and #2626, each written within ADR-0017's 6-hour backfill cap. The other merges without a row (#2569, #2576, #2578, #2579, #2581, #2582, #2583, #2584, #2586, #2587, #2588, #2593, #2594, #2596, #2597, #2598, #2599, #2610, #2611, #2612, #2613, #2617) are older than that cap and stay holes. The backfills shipped in #2564, #2570 and #2579 included rows older than that cap.

### Root cause
The repository has fewer than 10 stars, so CodeRabbit reviews only on a manual trigger. On fifteen of the twenty-one no trigger was posted. On eight of them the waiver label went on within seven seconds before CodeRabbit's first comment. Where CodeRabbit did review, later commits left the review behind the merged head. How the labels were approved was not read.

`postmortem-owed.sh --list` listed only #2618 for this window. Its merged-PR fetch hit GitHub 502 and 504 errors and fell back to the last 15 merges, and it reads the waiver-greened `CR findings` status as proof the label waived nothing.

Provenance: merge metadata, labels, comments, reviews, review threads, check results and PR bodies were read from the GitHub API on 2026-12-05; the scripts were read and run at `agent-layer` `09e552f`.

### Preventing gate
None new for the CodeRabbit waivers: they are the known no-automatic-review shape, which the existing P1 entry covers. For the detector, the P2 entry filed on 2026-11-29 covers it. #2569's `tests-out-of-band`: none — override legitimate (a pure move the gate deliberately leaves to a human, with the moved files' tests passing).

### Eval case
None. Review availability, a pure file move and ledger bookkeeping are not something a code reviewer scores, and no defect is known to have shipped under these labels.

### Filed as
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)
- [`categories/tooling/2026-11-29-postmortem-owed-drops-a-waiver-that-greened-its-own-gate.md`](categories/applied.md) (existing, P2; **Observed on** updated)
- [`categories/tooling/2026-11-26-merge-snapshot-rows-stay-uncommitted-in-the-merging-worktree.md`](categories/applied.md) (existing, P2; **Observed on** updated)

## 2026-11-29 · PR #2561, #2563, #2566, #2567, #2571, #2572, #2574 · override: `cr-out-of-band` on all seven (with a `cr-disposition:` label), plus `bugbot-out-of-band` on #2572 and #2574

### What escaped
Seven PRs merged to `develop` with the CodeRabbit gate waived and had no postmortem entry. CodeRabbit reviewed one of them, #2567. No review by it is recorded on the other six.

| PR | change | merged (UTC) | head | files / C++, lines | `cr-out-of-band` added | CodeRabbit's first comment | trigger comments | `adversarial-code-review:` line |
|---|---|---|---|---|---|---|---|---|
| #2563 | plan-lock mirror regeneration | 11-28 23:58:11 | `456cbffdd` | 1 / 0, +9/-16 | 11-28 23:22:07 | 11-28 19:07:57 | none | `n/a`, generated file |
| #2567 | plan close-out docs | 11-29 00:37:48 | `6f9a45899` | 4 / 0, +57/-26 | 11-29 00:06:21 | 11-28 23:02:33 | 11-28 23:02:29, 11-29 00:10:19 | `n/a`, docs only |
| #2561 | coverage tool install in CI | 11-29 00:46:06 | `67811ff51` | 4 / 0, +143/-13 | 11-29 00:08:18 | 11-28 19:01:08 (rate limited) | 11-28 23:57:03 | 8 findings: 6 fixed, 2 Low skipped |
| #2571 | plan-lock mirror regeneration | 11-29 02:29:33 | `fac78b2d3` | 1 / 0, +50/-1 | 11-29 00:54:45 | 11-29 00:43:32 | none | no line in the body |
| #2572 | pane ticket ids restored after restart | 11-29 05:08:12 | `8b2dafda2` | 23 / 19, +1959/-27 | 11-29 04:16:17 | 11-29 04:16:23 | none | 2 findings accepted as Low, after 2 fixed |
| #2566 | cache corruption latch and Repair | 11-29 05:26:12 | `27ea0bf14` | 22 / 20, +1026/-70 | 11-28 22:32:28 | 11-28 22:32:31 | none | 0 findings, none open |
| #2574 | cache-hardening plan close-out | 11-29 06:40:55 | `d130c81ff` | 7 / 3, +172/-29 | 11-29 05:30:49 | 11-29 05:30:55 | none | `n/a`, docs and 3 comment lines |

Years are 2026. The verdict lines that exist are pinned to the merged head. #2561 also carries an `independent-review:` line. The `cr-disposition:` label is `cr-rate-limited` on #2561 and `cr-auto-review-disabled` on the other six. `Plan-lock gate` is `success` on all seven.

On #2561 the manual trigger came back as not completed. On #2567 CodeRabbit posted an actionable comment on `1c74380` and another on `61c1f26`; both Minor findings were answered, the second with the fix in the merged head, where CodeRabbit replied in the thread at 00:20:50. The `CR findings (0 actionable)` status on that head reads as overridden.

Cursor posted `Bugbot couldn't run - usage limit reached` on all seven. `Cursor Bugbot` ended `neutral` on each merged head.

This change also adds merge-snapshot rows for these seven and for #2568, #2570 and #2573, which took no override label. `develop` lacked all ten. The rows for #2563 and #2567 are the `GATES_PASSED` / `orchestrator-automerge` rows their merge actor wrote; the other eight are `BACKFILLED` / `git-janitor`.

### Root cause
The repository has fewer than 10 stars, so CodeRabbit reviews only on a manual trigger. On five of the seven no trigger was posted. On #2561 the one trigger met the rate limit. On #2567 the label went on between the two triggers and stayed through the merge. How the labels were approved was not read.

Two bookkeeping gaps came with them:
- `postmortem-owed.sh` did not list all seven. With the new rows in place it listed #2566, #2567, #2572 and #2574. With an empty snapshot ledger it reported the window clean. The waiver label itself turns `CR findings` green, and the script reads that green as proof that the label waived nothing.
- The label list the row writer resolved does not name `bugbot-out-of-band`. The rows for #2572 and #2574 were corrected by hand to match the labels on GitHub.

Provenance: merge metadata, labels, comments, reviews, statuses, check results and PR bodies were read from the GitHub API on 2026-11-29; the scripts were read and run at `agent-layer` `4b71217`.

### Preventing gate
None new for the waivers: they are the known no-automatic-review shape, which the existing P1 entry covers. For the detector, a waiver that greened its own gate stays listed, filed below.

### Eval case
None. Review availability and ledger bookkeeping are not something a code reviewer scores, and no defect is known to have shipped under these labels.

### Filed as
- [`categories/tooling/2026-11-29-postmortem-owed-drops-a-waiver-that-greened-its-own-gate.md`](categories/applied.md) (new, P2)
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)
- [`categories/tooling/2026-11-26-merge-snapshot-rows-stay-uncommitted-in-the-merging-worktree.md`](categories/applied.md) (existing, P2; **Observed on** updated)
- [`categories/tooling/2026-11-28-ledger-label-projection-drops-bugbot-override.md`](categories/applied.md) (existing, P2; **Observed on** updated)

## 2026-11-28 · PR #2547, #2552, #2555, #2556, #2557, #2559, #2562, #2565 · override: `cr-out-of-band` on all eight (with `cr-disposition:cr-auto-review-disabled`), plus `bugbot-out-of-band` on #2559 and #2562

### What escaped
Eight PRs merged to `develop` with the CodeRabbit gate waived and had no postmortem entry. The `CodeRabbit` check is `skipped` on each merged head, and no review, inline comment or `@coderabbitai review` comment is recorded on any of them.

| PR | merged (UTC) | head | files / C++, lines | `cr-out-of-band` added | CodeRabbit's first comment | `adversarial-code-review:` line, pinned to that head |
|---|---|---|---|---|---|---|
| #2547 | 21:35:51 | `df3c2579e` | 68 / 61, +6290/-1230 | 13:23:31 | 13:23:34 | 0 findings |
| #2552 | 20:44:06 | `b727f47b1` | 22 / 18, +812/-112 | 17:28:58 | 17:28:43 | 1 Low, refuted and listed under known limits |
| #2555 | 19:59:44 | `1371e9e4e` | 8 / 7, +170/-7 | 17:40:30 | 17:40:33 | 0 findings |
| #2556 | 20:33:59 | `ae6d15df9` | 7 / 5, +118/-19 | 17:47:00 | 17:47:03 | 0 findings; 3 found in staged passes and fixed |
| #2557 | 22:43:25 | `91971584e` | 13 / 8, +539/-33 | 17:54:31 | 17:54:33 | 3 Low |
| #2559 | 20:59:08 | `9746af75e` | 4 / 4, +99/-8 | 18:14:55 | 18:15:01 | 0 findings; 1 Medium fixed in-branch |
| #2562 | 22:29:25 | `cf5b47c66` | 4 / 4, +246/-54 | 19:07:02 | 19:07:03 | 0 findings; 3 earlier ones fixed |
| #2565 | 23:38:49 | `60041a302` | 34 / 31, +2158/-117 | 22:00:43 | 22:00:46 | 3 Low, none open |

All times are 2026-11-28. #2547 and #2565 also carry an `independent-review:` line. `Plan-lock gate` is `success` on all eight.

Cursor posted `Bugbot couldn't run - usage limit reached` on all eight. `bugbot-out-of-band` went on #2559 at 18:16:41 and on #2562 at 19:27:41, after that notice. `Cursor Bugbot` ended `neutral` on both merged heads, and no Bugbot inline comment is recorded on either.

#2559 and #2562 change which URLs the priority-icon fetch may reach. Neither body carries a security-review verdict line, and whether one ran was not established. #2562 closes #2560, whose gaps the issue says a code review found during the #2559 work. The origin check it tightens is older than both (`5276f7954`, 2026-07-02).

This change also adds merge-snapshot rows for these eight and for #2554 and #2564, which took no override label. `develop` lacked all ten. The #2564 row is `GATES_PASSED` / `orchestrator`, the verdict its poller acted on; the other nine are `BACKFILLED` / `git-janitor`.

### Root cause
The repository has fewer than 10 stars, so CodeRabbit reviews only on a manual trigger. On seven of the eight the waiver label went on seconds before CodeRabbit's first comment, and no trigger was posted afterwards. How the labels were approved was not read. Why `bugbot-out-of-band` was needed when the gate already passes a usage-capped Bugbot was not established.

The row writer dropped `bugbot-out-of-band` from the rows for #2559 and #2562: the label list it resolved does not name it. Both rows were corrected to match GitHub.

Provenance: merge metadata, labels, comments, reviews, check results, PR bodies and #2560 were read from the GitHub API on 2026-11-28; the scripts were read and run at `agent-layer` `4b71217`.

### Preventing gate
None new for the waivers: they are the known no-automatic-review shape, which the existing P1 entry covers. For the dropped label, the projection keeps every label the gate honours, filed below.

### Eval case
None. Review availability and ledger bookkeeping are not something a code reviewer scores, and no defect is known to have shipped under these labels.

### Filed as
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)
- [`categories/tooling/2026-11-26-merge-snapshot-rows-stay-uncommitted-in-the-merging-worktree.md`](categories/applied.md) (existing, P2; **Observed on** updated)
- [`categories/tooling/2026-11-28-ledger-label-projection-drops-bugbot-override.md`](categories/applied.md) (new, P2)

## 2026-11-28 · PR #2538 · override: `cr-out-of-band` on an `agent-layer` pointer bump, where no override label is sanctioned

### What escaped
#2538 (`chore(agent-layer): bump to 4b71217`, the gitlink only) merged at 2026-11-28T15:58:34Z with `cr-out-of-band` and `cr-disposition:cr-auto-review-disabled`. [`merge-gates.md`](../../agent-layer/docs/agent-rules/merge-gates.md) § Bump-PR gate profile says no `*-out-of-band` label is sanctioned on a bump PR. The `CR findings (0 actionable)` status on the head ended `success`.

| UTC, 2026-11-28 | event |
|---|---|
| 04:48:17 | a comment on the PR says the label waiver is not available on a bump, and that the way through is a human-authored `@coderabbitai review` comment |
| 14:08:19 | both labels added |
| 14:31:22 | auto-merge (squash) enabled |
| 15:58:34 | merged |

No CodeRabbit review and no inline comment by it is recorded. The body carries `adversarial-code-review: n/a` and an `independent-review:` line (a separate review agent on the pinned layer diff, 0 findings), both pinned to the merged head. #2378 and #2495 are earlier merges of a gitlink-only change under `cr-out-of-band`.

### Root cause
The rule exists as prose. `merge-gates.sh` and `merge-gates.d/` mention the gitlink only around the pure-docs allow-list, and nothing found in them refuses an override label on a gitlink-only diff. All actors share one login, so who added the labels, and whether the rule was weighed then, was not established.

Provenance: the labels, comments, body, auto-merge request and check results were read from the GitHub API on 2026-11-28; the scripts were read at `agent-layer` `4b71217`. The earlier gitlink-only merges were found by `git diff-tree` over the merge commits of the ledger rows that carry an override label.

### Preventing gate
On a diff that is only the `agent-layer` gitlink, the merge gates ignore every `*-out-of-band` label and print why, filed below.

### Eval case
None. A label rule on a one-line gitlink diff is not something a code reviewer scores, and no defect is known to have shipped.

### Filed as
[`categories/tooling/2026-11-28-merge-gates-honour-override-labels-on-a-pointer-bump.md`](categories/tooling/2026-11-28-merge-gates-honour-override-labels-on-a-pointer-bump.md) (new, P2).

## 2026-11-28 · PR #2481, #2528, #2537 · red check: `Plan-lock gate`; override: `plan-lock-out-of-band` on all three, `tests-out-of-band` on #2537

### What escaped
All three merged with `Plan-lock gate` red on the merged head.

| PR | merged (UTC) | locks crossed, per the body's `plan-lock-disposition:` lines | `plan-lock-out-of-band` added (UTC) |
|---|---|---|---|
| #2481 | 2026-11-27 04:28:09 | `input-ux-w3-grid-s2`, `input-ux-w3-grid-s4` | 2026-11-23 20:07:19 |
| #2528 | 2026-11-28 15:49:52 | `input-ux-w3-grid-s4`, `catalog-field-handle-2501`, `dispatcher-drain-flake`, `batch28-grid-drafts` | 2026-11-27 14:39:20 |
| #2537 | 2026-11-28 06:03:20 | `batch28-grid-drafts` | 2026-11-28 04:48:40 |

Each body records the user's approval for crossing its locks.

#2537 also merged under `tests-out-of-band` (added 2026-11-28T04:56:05Z). It adds a call to `PruneLiveToActiveTickets` inside `AppController::PruneEditMetaCacheToActiveTickets`. Its body says no test reaches the call site, because that needs an `AppController` posix test that could not be built on the authoring host. The callee has its own tests; at `a7c39640f` no file under `tests/` calls the `AppController` method.

### Root cause
Locks claim whole files, and the overlaps include widely shared ones (`AppController.h`, `tests/CMakeLists.txt`, `SmatchetLocalization.cpp`). Each lock the bodies name was waived by slug. Whether `git merge-tree` of each head against each holder's branch was clean was not replayed. #2537's body says the holder's branch was not on origin then.

#2528 opened on 2026-11-27. Its body dates the `dispatcher-drain-flake` claim to 2026-11-28T14:10Z and a `batch28-grid-drafts` claim to 14:21Z (#2537 had crossed a claim of that slug earlier the same day). `lock-claim.sh` makes no `gh` call, so a claim does not name open PRs that already edit the claimed files.

Provenance: merge metadata, labels and PR bodies were read from the GitHub API on 2026-11-28; `lock-claim.sh` at `agent-layer` `4b71217`. The `Plan-lock gate` job logs were not read.

### Preventing gate
- Path-only overlaps: the existing merge-tree proposal (P2) covers them. It would keep a lock red while its holder's branch is not on origin.
- A claim over an open PR: the claim step names the open PRs that edit its files, filed below.
- `tests-out-of-band` on #2537: none — override legitimate (the reason is recorded on the PR and the callee is tested). The owed call-site test is filed below.

### Eval case
None. Lock ownership and a recorded test-delta waiver are not something a code reviewer scores, and no defect is known to have shipped.

### Filed as
- [`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md) (existing, P2; **Observed on** updated)
- [`categories/tooling/2026-11-28-lock-claim-does-not-name-open-prs-editing-the-claimed-files.md`](categories/applied.md) (new, P3)
- [`categories/test/2026-11-28-transitions-prune-hook-has-no-call-site-test.md`](categories/applied.md) (new, P3)

## 2026-11-28 · PR #2516, #2517, #2520, #2523, #2525, #2526, #2527, #2530, #2531, #2532, #2534, #2536, #2537, #2539, #2540, #2541, #2542, #2543, #2544, #2545, #2546, #2548, #2550, #2551 · override: `cr-out-of-band` on all 24 (with `cr-disposition:cr-auto-review-disabled`)

### What escaped
24 PRs merged to `develop` with the CodeRabbit gate waived and had no entry for that waiver. No review and no inline comment by CodeRabbit is recorded on 23 of them. #2541 differs: CodeRabbit posted a walkthrough with no actionable comments up to its head `a0fc1`, last updated 2026-11-28T14:03:14Z, 27 minutes before the merge. The label had been added at 05:29:20Z, before that.

| PR | merged (UTC) | head | files / C++, lines | `CodeRabbit` check | `adversarial-code-review:` line, pinned to that head |
|---|---|---|---|---|---|
| #2516 | 2026-11-27 14:12:12 | `752553c2d` | 1 / 0, +33/-27 | `skipped` | `n/a`: generated plan-lock mirror |
| #2517 | 2026-11-28 05:41:49 | `c40d67a74` | 6 / 0, +89/-44 | `skipped` | 4 findings, all fixed |
| #2520 | 2026-11-27 13:42:02 | `acd15e697` | 4 / 3, +163/-160 | `skipped` | 4 Low; 2 fixed, the rest deferred |
| #2523 | 2026-11-27 14:53:13 | `03fee5710` | 22 / 20, +318/-38 | `skipped` | 1 Low, deferred |
| #2525 | 2026-11-27 18:46:44 | `7f44c9ce5` | 31 / 22, +1991/-115 | `skipped` | 12 findings; High and 2 Medium fixed, the rest done or recorded as debt |
| #2526 | 2026-11-27 19:24:03 | `b78aab790` | 1 / 0, +3/-2 | `skipped` | `n/a`: docs only |
| #2527 | 2026-11-27 19:24:06 | `ebef4aaa7` | 13 / 10, +317/-81 | `skipped` | 2 Low, fixed |
| #2530 | 2026-11-28 15:13:29 | `677c3df41` | 1 / 0, +16/-69 | `skipped` | `n/a`: generated plan-lock mirror |
| #2531 | 2026-11-28 01:26:57 | `d7eaeeaf4` | 18 / 6, +481/-111 | `skipped` | 4 findings, all fixed |
| #2532 | 2026-11-27 22:46:14 | `486e14b39` | 1 / 0, +7/-1 | `skipped` | `n/a`: docs only |
| #2534 | 2026-11-28 02:43:47 | `c7d11b2e4` | 1 / 0, +585/-0 | `skipped` | `n/a`: docs-only plan |
| #2536 | 2026-11-28 02:44:30 | `3d263f85c` | 17 / 17, +1322/-78 | `skipped` | 0 findings in the branch review; per-slice reviews 0 Critical/High |
| #2537 | 2026-11-28 06:03:20 | `08f69084e` | 1 / 1, +7/-1 | `skipped` | `n/a` on a C++ change: the callee's review is cited |
| #2539 | 2026-11-28 07:08:00 | `4c3206345` | 24 / 22, +1946/-208 | `skipped` | 1 Low, deferred |
| #2540 | 2026-11-28 07:08:32 | `09b7459c2` | 9 / 7, +70/-108 | `skipped` | 0 findings |
| #2541 | 2026-11-28 14:30:15 | `a0fc1ef5d` | 5 / 3, +78/-14 | `success` | 1 Low, follow-up |
| #2542 | 2026-11-28 13:14:38 | `5df948398` | 1 / 0, +6/-6 | `skipped` | `n/a`: docs only |
| #2543 | 2026-11-28 07:58:22 | `ffbde4858` | 10 / 7, +1304/-7 | `skipped` | 9 findings; High and 3 Medium fixed, 5 Low open |
| #2544 | 2026-11-28 17:05:52 | `74a7067ba` | 9 / 6, +353/-34 | `skipped` | 3 Low, open |
| #2545 | 2026-11-28 14:59:57 | `5d4bef45b` | 11 / 11, +291/-87 | `skipped` | 8 findings; 4 Medium fixed, 3 Low open |
| #2546 | 2026-11-28 16:08:38 | `48077b88b` | 71 / 64, +4196/-703 | `skipped` | 4 findings; 1 Medium and 2 Low backlogged, 1 Low fixed |
| #2548 | 2026-11-28 15:28:59 | `747975382` | 15 / 13, +582/-185 | `skipped` | 1 Medium deferred, 3 Low fixed |
| #2550 | 2026-11-28 17:24:41 | `af0e9e7ea` | 1 / 0, +5/-5 | `skipped` | `n/a`: docs only |
| #2551 | 2026-11-28 18:03:01 | `add7674f5` | 6 / 5, +69/-21 | `skipped` | 6 findings; 5 fixed, 1 deferred |

#2517, #2525 and #2531 also carry an `independent-review:` line.

This change also adds the merge-snapshot rows that `develop` lacked for 32 merges:
- Four are copied as written from other worktrees' working copies: #2480, #2516, #2528 and #2530.
- Seven are `GATES_PASSED` / `orchestrator`: #2525, #2526, #2527, #2543, #2544, #2545 and #2551, merged by one session's poller, which writes no row. The verdict is the one the poller acted on. Their `redChecks` and `overrideLabels` were read from the live rollup and labels after the merge, not at the decision instant.
- The other 21 are `BACKFILLED` / `git-janitor`.

### Root cause
The repository has fewer than 10 stars, so CodeRabbit reviews only on a manual trigger. #2525 was triggered at 2026-11-27T13:36:37Z and answered `Review rate limited`. No other trigger comment was found on the 23 without a review (a comment on #2517 quotes the command while explaining the options). The author of this entry holds a record of the user's approval for the labels on #2525, #2527, #2543, #2544, #2545 and #2551; how the others were approved was not read.

Provenance: merge metadata, labels, comments, reviews, check results and PR bodies were read from the GitHub API on 2026-11-28. `redChecks` on the `BACKFILLED` rows is the `safe-admin-merge.sh` `downgraded_red_checks` projection of the live rollup, sourced from a worktree at `origin/develop` `a7c39640f` (`agent-layer` `4b71217`).

### Preventing gate
None for the waivers: they are the known no-automatic-review shape, which the existing P1 entry covers. The missing rows are the existing P2 entry's class.

### Eval case
None. Review availability and ledger bookkeeping are not something a code reviewer scores, and no defect is known to have shipped.

### Filed as
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)
- [`categories/tooling/2026-11-26-merge-snapshot-rows-stay-uncommitted-in-the-merging-worktree.md`](categories/applied.md) (existing, P2; **Observed on** updated)

## 2026-11-26 · PR #2367, #2373, #2377, #2383, #2388, #2393, #2399, #2519 · override: `cr-out-of-band` on all eight (with `cr-disposition:cr-auto-review-disabled`)

### What escaped
Eight PRs merged to `develop` with the CodeRabbit gate waived and had no postmortem entry. CodeRabbit reported `Review skipped` on each merged head and no review by it is recorded on any of them.

| PR | merged (UTC) | head | diff | verdict line in the PR body, pinned to that head |
|---|---|---|---|---|
| #2367 | 2026-10-25 21:21:59 | `edc791725` | layer bump, docs and data; no C++ | `n/a` |
| #2373 | 2026-11-01 14:58:49 | `a2ce4c719` | layer bump and one backlog line | `n/a` |
| #2377 | 2026-11-01 20:00:29 | `b975d6766` | docs only | `n/a` |
| #2383 | 2026-11-03 01:17:15 | `3a50e99e6` | one data file | `n/a` |
| #2388 | 2026-11-04 06:05:15 | `73fbe09ed` | review-gate workflow, PR template, layer pin; no C++ | 0 findings, plus a separate review agent with 0 |
| #2393 | 2026-11-04 23:39:34 | `57f809983` | review docs and layer pin; no C++ | 12 findings fixed or kept by design, plus a separate review agent |
| #2399 | 2026-11-09 21:32:04 | `02ad4277b` | one nightly workflow | 2 findings fixed, plus a separate review agent |
| #2519 | 2026-11-27 03:20:58 | `9d582b189` | 35 files, 34 of them C++, +1348/-149 | 3 Low, deferred; no `independent-review` line |

This change also adds the merge-snapshot rows that were missing for 23 merges: 21 from 2026-10-25 to 2026-11-09, plus #2518 and #2519.
- Two are copied as written at merge time from other worktrees' working copies: #2382 and #2519.
- One is `GATES_PASSED` / `orchestrator`: #2518, merged by this session's poller.
- The other twenty are `BACKFILLED` / `git-janitor`.

### Root cause
The repository has fewer than 10 stars, so CodeRabbit reviews only on a manual trigger. No manual trigger comment was found on these eight. How each label was approved was not read for this entry.

The SessionStart nudge reports snapshot holes for a 6 h window only. Why no row was written for each older merge was not established.

Provenance: merge metadata, labels, check runs, commit statuses and PR bodies were read from the GitHub API on 2026-11-27. `redChecks` on the `BACKFILLED` rows is the `safe-admin-merge.sh` `downgraded_red_checks` projection of the live rollup, sourced from a worktree at `origin/develop` `3dd0270a0`, not a read of the decision instant.

### Preventing gate
None for the waivers: they are the known no-automatic-review shape, which the existing P1 entry covers. The stranded and missing rows are the existing P2 entry's class.

### Eval case
None. Review availability and ledger bookkeeping are not something a code reviewer scores, and no defect is known to have shipped.

### Filed as
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)
- [`categories/tooling/2026-11-26-merge-snapshot-rows-stay-uncommitted-in-the-merging-worktree.md`](categories/applied.md) (existing, P2; **Observed on** updated)

## 2026-11-26 · PR #2490, #2494, #2496, #2515 · merged on gate scripts run from a stale checkout (plan CI-proof gate not evaluated)

### What escaped
Four PRs were merged by a coordinator session's in-session poller after `develop` had gained the plan CI-proof gate (#2492, 2026-11-25T15:09:39Z, pin `4334c2b`), but the poller ran `merge-gates.sh` from that session's worktree, whose `agent-layer` was still at `75e1728`. Their snapshot rows read `GATES_PASSED` / `orchestrator`; that verdict does not include the plan CI-proof gate.

| PR | merged (UTC) | plan CI-proof gate, replayed |
|---|---|---|
| #2490 | 2026-11-25 17:03:20 | nothing skipped (rc 0) |
| #2494 | 2026-11-25 20:27:03 | nothing skipped (rc 0) |
| #2496 | 2026-11-26 17:59:33 | nothing skipped (rc 0) |
| #2515 | 2026-11-26 18:53:33 | not applicable, no plan doc changed |

No merge is known to have passed that the current gate would have blocked.

### Root cause
The poller script changed into the coordinator's long-lived worktree before running the gates. `merge-gates.sh` can detect that its files differ from the layer's `develop`, but the default `MERGE_GATES_FRESHNESS=warn` does not block, and the poller kept only the `Poll` summary line on a pass.

Provenance: the replay ran `_mg_plan_proof_verdict` on 2026-11-26 against each head, with `merge-gates.sh` sourced from a worktree at `origin/develop` `97dd196cd` (layer `5bf96d5`). It reads the check runs as they are now. The stale checkout's `stale` verdict was produced the same day.

### Preventing gate
A stale `merge-gates.sh` refuses `GATES_PASSED` unless the caller opts into `warn`, filed below. This change's own PR is polled from a fresh worktree with `MERGE_GATES_FRESHNESS=block`.

### Eval case
None — not agent-reviewable. This is which copy of a script ran, not a diff a reviewer scores.

### Filed as
[`categories/tooling/2026-11-26-stale-merge-gates-only-warns-and-an-in-session-poller-merges-anyway.md`](categories/applied.md) (new, P1).

## 2026-11-26 · PR #2437, #2438, #2485, #2490, #2492, #2493, #2495, #2496, #2497 · override: `cr-out-of-band` on all nine (with `cr-disposition:cr-auto-review-disabled`)

### What escaped
Nine PRs merged to `develop` with the CodeRabbit gate waived. No CodeRabbit review covers any of the nine merged heads. #2493 was reviewed at an earlier head; for the other eight no review is recorded.

| PR | merged (UTC) | head | CodeRabbit check on the merged head | verdict line in the PR body, pinned to that head | snapshot row |
|---|---|---|---|---|---|
| #2437 | 2026-11-16 17:32:20 | `feb857c32` | `skipped` | 6 findings (2 High, 1 Medium, 3 Low); Highs and Medium fixed | `BACKFILLED` |
| #2438 | 2026-11-17 04:23:55 | `02094d5d3` | `skipped` | 20 findings over seven rounds, none Critical or High | `BACKFILLED` |
| #2492 | 2026-11-25 15:09:39 | `f4e650d7b` | `skipped` | 0 from the adversarial pass; 4 from a code-review agent, the Medium fixed | `GATES_PASSED`, `CodeRabbit` red |
| #2490 | 2026-11-25 17:03:20 | `57acf77c6` | `skipped` | 4 Low, fixed | `GATES_PASSED` |
| #2485 | 2026-11-25 19:55:03 | `6b4026337` | `neutral`, `Review rate limited` (two manual triggers) | 1 finding, fixed | `GATES_PASSED`, `CodeRabbit` red |
| #2493 | 2026-11-25 20:02:20 | `26486f0a2` | `neutral`, `Review rate limited`; one `COMMENTED` review on `5b5ab1751` | 5 Low, carried in the body | `BACKFILLED` |
| #2495 | 2026-11-26 14:28:54 | `f8c2e7b4d` | `skipped` | `n/a`, gitlink-only bump; layer diff reviewed in the layer repository | `BACKFILLED` |
| #2497 | 2026-11-26 16:02:04 | `b6c2dbaf2` | `skipped` | `n/a`, generated plan-lock mirror | `GATES_PASSED`, `CodeRabbit` red |
| #2496 | 2026-11-26 17:59:33 | `7e94c0275` | `skipped` | 7 findings (1 Critical, 1 High, 5 Low), 6 fixed, 1 needed no change | `GATES_PASSED` |

#2493 gained commits after the reviewed head `5b5ab1751`, among them `63e0e4236` (architecture-map accessibility) and `26486f0a2` (a marker on a domain-to-Ui include). #2495's body says it carries no `*-out-of-band` label; `cr-out-of-band` was added at 2026-11-25T18:02:19Z.

This change also closes a snapshot gap. 21 PRs merged between 2026-11-13 and 2026-11-26 had no row on `develop`:
- Nine rows are copied as written at merge time from other worktrees' working copies: #2423, #2431, #2436, #2447, #2485, #2488, #2492, #2497, #2498.
- Five are `GATES_PASSED` / `orchestrator` for PRs this session's in-session poller merged with `--match-head-commit`: #2490, #2491, #2494, #2496, #2515.
- Seven are `BACKFILLED` / `git-janitor`: #2433, #2437, #2438, #2479, #2487, #2493, #2495.

21 older merges, from 2026-10-25 to 2026-11-09, also have no row and are not added here.

### Root cause
The repository has fewer than 10 stars, so CodeRabbit reviews only on a manual trigger, and the triggers are rate-limited. The user's chat approvals for the Wave 2 leftovers and Wave 3 slices cover #2490 and #2496. How the other seven labels were approved was not read for this entry.

The snapshot gap has two causes: the in-session poller writes no row, and rows that other merge actors did write stayed uncommitted.

Provenance: merge metadata, labels, check runs, review states and PR bodies were read from the GitHub API on 2026-11-26. `redChecks` on the `BACKFILLED` rows is the `safe-admin-merge.sh` `downgraded_red_checks` projection of the live rollup, sourced from a worktree at `origin/develop` `97dd196cd`, not a read of the decision instant. #2496 also needed a third `Coverage` attempt (a config-save test failure, then a package-feed 504), recorded from this session's run of that merge.

### Preventing gate
None for the CodeRabbit waivers: no review was obtainable without a manual, rate-limited trigger, and the class is the existing P1 entry's. For the stranded rows: report uncommitted ledger rows across worktrees, filed below.

### Eval case
None. Review availability and ledger bookkeeping are not something a code reviewer scores, and no defect is known to have shipped.

### Filed as
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)
- [`categories/tooling/2026-11-26-merge-snapshot-rows-stay-uncommitted-in-the-merging-worktree.md`](categories/applied.md) (new, P2)

## 2026-11-26 · PR #2488, #2494 · override: `plan-lock-out-of-band` on both; red check: `Plan-lock gate` on #2488; `cr-out-of-band` on #2494

### What escaped
Two PRs from parallel sessions carried `plan-lock-out-of-band`. #2488 merged past a red `Plan-lock gate`. #2494's gate was green again by the time it merged.

| PR | merged (UTC) | head | lock crossed (holder) | files | gate on the merged head |
|---|---|---|---|---|---|
| #2488 | 2026-11-25 16:46:27 | `6c5534303` | `grid-search-focus-keeps-popups` (#2485, open) | `tests/ui/bulk_field_edit.test.cpp` | red (jobs 139259549114, 139335301911) |
| #2494 | 2026-11-25 20:27:03 | `5960a6d57` | `bulk-status-allowed-transitions` (#2488, open at push) | `SmatchetUiSession.h`, `SmatchetLocalization.cpp`, `TicketFieldEditor.cpp` | green (job 139424419975, 18:32:47Z) |

- **#2488**: the label went on at 14:13:40Z. The body's `plan-lock-disposition` line says the user approved merging #2488 first, with #2485 rebasing afterwards and resolving that one test file. The line also says a dry-run merge showed only that file conflicting. #2485 merged at 19:55:03Z. The body separately records a one-time push-lock override against `input-ux-w3-grid-s2`.
- **#2494**: the lock claim was refused at push, and the push used `SMATCHET_ALLOW_UNLOCKED_PUSH=1` with the user's OK for that push. The gate was red on that head at 16:34:02Z (job 139350051685). The label went on at 16:39:30Z with the user's OK. #2488 merged seven minutes later, and the re-run at 18:32:47Z logged `no cross-branch plan-lock collision`. The PR body carries no `plan-lock-disposition` line. #2494 has one commit and merged on top of #2488 without a rebase. Its `cr-out-of-band` label is the known CodeRabbit shape (check `skipped`, never reviewed; adversarial review of 10 findings pinned to the head, covered by the user's Wave 3 approval).

#2494 then sat `BLOCKED` with all 22 checks passing until cancelled workflow runs left on the head were re-run, as #2496 did later.

### Root cause
Two sessions worked in overlapping files at the same time. On #2488 the lock did its job: the overlap was a real conflict, and the override records the chosen order. On #2494 the label was added while the holder was minutes from merging; by merge time it waived nothing.

Provenance: gate verdicts come from the CI job logs named above, and labels, merge times and PR bodies from the GitHub API on 2026-11-26. The #2494 approvals and the re-runs that cleared `BLOCKED` are from this session's own record of that merge.

### Preventing gate
None — the #2488 override was legitimate, with a disposition line naming the holder and the order. The #2494 label that outlived its collision is the existing P3 detector entry's class, and the phantom `BLOCKED` is the existing P2 cancelled-suite entry's class; both lists are updated.

### Eval case
None — not agent-reviewable. These are lock-ordering decisions, and no defect is known to have shipped on the overlaps.

### Filed as
- [`categories/tooling/2026-11-20-postmortem-owed-flags-an-override-whose-gate-passed-on-the-merged-head.md`](categories/applied.md) (existing, P3; **Observed on** updated)
- [`categories/tooling/2026-11-25-merge-gates-name-the-cancelled-suite-behind-a-phantom-blocked.md`](categories/applied.md) (existing, P2; **Observed on** updated)

## 2026-11-26 · PR #2484 · override: `tests-out-of-band` on a behaviour-preserving file split

### What escaped
#2484 (head `5b58de967`, merged 2026-11-24T20:43:24Z) moved the pane-catalog code from `AppController_PaneContexts.cpp` into `AppController_PaneCatalog.cpp` and changed no test. The label went on at 13:01:28Z, and `Test-delta gate` logged that it was dismissed (job 138503258651).

### Root cause
`Test-delta gate` asks for a test change whenever production files change, and a pure move has none to make. The PR body states the reason and names `AppControllerFieldCatalog.posix.test.cpp` as covering the moved functions (87 of 87 cases passing, as the body reports). It records no user approval for the label.

Provenance: read from the GitHub API on 2026-11-26. A line-set comparison of the merge commit `628e329c9` found all but two of the 500 non-blank lines removed from the old file present in the new one; the two are comment lines. The comparison ignores line order.

### Preventing gate
None — override legitimate (a file split covered by existing tests).

### Eval case
None — not agent-reviewable. The gate fired on a diff shape it cannot tell from an untested change, and no defect is known to have shipped.

### Filed as
No new category entry.

## 2026-11-25 · PR #2473, #2474, #2475, #2477, #2482, #2483, #2486 · override: `cr-out-of-band` on all seven (with `cr-disposition:cr-auto-review-disabled`); #2483 also blocked a day on a phantom BLOCKED state

### What escaped
Seven PRs of the Wave 2 leftovers, the Wave 3 grid slices and their plan/doc PRs merged to `develop` between 2026-11-23 and 2026-11-25 with `cr-out-of-band` and a `cr-disposition:` label. CodeRabbit's check run is `skipped` on their heads, the known shape from the entries below. The labels were added under the user's chat approvals for the Wave 2/3 slices ("Yes, all four", "Yes, all 4.1 leftovers"). #2475's merge was not re-read here beyond its labels and metadata.

| PR | merged (UTC) | head |
|---|---|---|
| #2474 | 2026-11-23 15:13:55 | `b9ff3c526` |
| #2473 | 2026-11-23 17:15:10 | `ded241e06` |
| #2475 | 2026-11-23 18:10:54 | `978d65717` |
| #2477 | 2026-11-23 18:37:52 | `7995e4f0d` |
| #2482 | 2026-11-24 14:20:14 | `dde2101ba` |
| #2486 | 2026-11-25 13:45:23 | `6bfe12180` |
| #2483 | 2026-11-25 13:58:03 | `c1b80e7df` |

#2483 (grid S2) also stayed `BLOCKED` for about a day with every required context green, and #2468 and #2482 had shown the same state earlier.

### Root cause
The waivers: the repository is under 10 stars, so CodeRabbit does not run on its own, and the user approved each waiver in chat.

The phantom BLOCKED state: overlapping label and body events started duplicate workflow runs, and workflow concurrency cancelled two attempt-1 runs on #2483's head (`Perf PR-fast` 45394384422, `All checks green` 45394384325). Later attempts passed, but the cancelled check suites stayed on the commit and kept the merge state BLOCKED. The PR's check list collapses runs by name, so it showed all green, and `merge-gates.sh` could only report `mergeStateStatus=BLOCKED`. The cancelled suites were found through `GET /commits/<sha>/check-suites`; re-running the two runs one at a time cleared it with no rebase.

Provenance: merge metadata and labels were read from the GitHub API on 2026-11-25; the check-suite evidence from the same API on the head `c1b80e7df`. The snapshot rows for #2473-#2475 and #2483 are `BACKFILLED`, so their `redChecks` is empty by construction, not read from the decision instant. Their live rollups still carry superseded cancelled contexts (the lossy rollup, ADR-0017).

### Preventing gate
The `cr-out-of-band` waivers: none, each is a deliberate override the user approved in chat. The phantom BLOCKED state: when the poll ends BLOCKED on an all-green rollup, `merge-gates.sh` lists the head's cancelled check suites and the rerun command, filed below.

### Eval case
None. A cancelled check suite hidden behind a passing attempt is not something a code reviewer scores, so the miss is not agent-reviewable.

### Filed as
[`tooling/2026-11-25-merge-gates-name-the-cancelled-suite-behind-a-phantom-blocked.md`](categories/applied.md).

## 2026-11-21 · PR #2468 (develop red on its merge commit), #2470 (the fix) · red check: `Bucket-E UI tests (Mesa headless GL)` on develop run 44917896468; override: `cr-out-of-band` on #2452, #2469, #2470

### What escaped
`develop` went red on the #2468 merge commit `859685b18`: Bucket-E failed on every attempt of run 44917896468 (job 136894582785) at 15:11Z, after a green run on `c7dd16e4e` at 13:31Z. Every open PR inherited the red, because the PR runs test the merge with develop. #2468's own head had passed Bucket-E (338/338 in 205 s) and every gate before the merge.

Also merged under the user-approved `cr-out-of-band` waiver in this stretch: #2452 (the cloud session's catalog-scope fix, `a9dbeb971`, merged 19:50:51Z, `BACKFILLED`), #2470 (`018b66afd`, 18:08:36Z) and #2469 (`c486ef965`, 20:25:50Z). CodeRabbit is `skipped` on all three, the known shape from the entries below. #2471, the previous ledger PR, is added without an override.

### Root cause
The suite ran out of its wall-clock budget; it was not a #2468 regression and not merge skew (root cause from the 4.1 session, which read the develop run's logs). Every attempt of 44917896468 ended `{"code":"timeout"}` at about 233 s against `--timeout=230000`, killing whatever test was running (AiPrefs, then AiChat). The `SplitterDragAfterMinimizeKeepsDocking` `anyMoved` errors appear only on retries 2 and 3, which boot on the killed attempt's profile ([`infra/2026-11-18-bucket-e-retry-reuses-profile.md`](categories/applied.md)). The suite was already at 206 to 224 s of 230 s before #2468 (333 tests; runs 44908939219 and 44909491355); #2468 added 5 tests and the develop push run landed on a slower runner that needs about 245 s. Between #2468's head and `859685b18`, develop changed only CI, scripts and docs.

The gate hole: a green Bucket-E run reports pass or fail, not how close to the deadline it was, so the shrinking headroom was invisible until a slow runner crossed it. This is the third raise of the same setting (160, 230, then 300 s, in #2470), each after a red.

Provenance: the failure evidence is quoted from the 4.1 session's investigation of the run logs, not re-read here; the merge metadata and labels were read from the GitHub API on 2026-11-21 after 20:25Z, and the rows' projections came from `safe-admin-merge.sh`'s `downgraded_red_checks` / `override_labels_csv` on a worktree based on `origin/develop`.

### Preventing gate
Warn when a green Bucket-E run used more than 85% of its `--timeout`, so a raise happens before the red rather than after it. This is item (a) of [`tooling/2026-11-17-bucket-e-lane-retry-and-headroom.md`](categories/applied.md), which #2470 already updated with this recurrence. The `cr-out-of-band` waivers on #2452, #2469 and #2470: none, each is a deliberate override the user approved in chat.

### Eval case
None. A suite sitting at its CI deadline is not something a code reviewer scores, so the miss is not agent-reviewable.

### Filed as
The headroom warning is item (a) of the existing tooling entry above; the retry/profile hazard is the infra entry above. No new category entry.

## 2026-11-21 · PR #2439, #2442, #2450, #2461, #2464, #2465, #2466, #2467, #2468 · override: `cr-out-of-band` on all nine (+ `plan-lock-out-of-band` on #2439); red check: `Perf PR-fast (windows-2022)` on #2450

### What escaped
Nine PRs merged to `develop` between 2026-11-20 and 2026-11-21 with `cr-out-of-band` and a `cr-disposition:` label, each added with the user's OK (per-PR, in chat). CodeRabbit never reviewed their final heads: the repository is under 10 stars, so its check run is `skipped`, `neutral` or `cancelled` and it reviews only on a rate-limited manual trigger. #2439 also carried `plan-lock-out-of-band`. #2442 is a CI-only change from a cloud session, merged by the watcher after the user approved it in the coordinator's chat.

| PR | merged (UTC) | head | note |
|---|---|---|---|
| #2450 | 2026-11-20 21:41:34 | `dbd2e073e` | grid bulk edit; `Perf PR-fast (windows-2022)` has a re-run started 21:40:32 that failed 22:02:38, after the merge |
| #2439 | 2026-11-21 03:38:30 | `4ed2dc347` | drafts and undo; a code-review agent verdict pinned to the head |
| #2442 | 2026-11-21 14:54:42 | `2d37e008e` | sanitizer-lane trigger set (CI only) |
| #2461, #2464 | 2026-11-21 12:38 | `a8d735988`, `c507f3b78` | Wave 3 plan PRs (docs) |
| #2465 | 2026-11-21 13:31:44 | `77e295dc0` | Wave 3 plan PR (docs) |
| #2468 | 2026-11-21 15:11:54 | `15e012b13` | dialog contract slice 3; see below |
| #2466, #2467 | 2026-11-21 16:31, 16:45 | `fbc7adba9`, `9f6f0e78c` | attachments plan (docs); deferrals fix |

No merge-snapshot row existed for any of the nine (the `merge-snapshot holes` nudge listed #2461 and #2464; the older ones were outside its 6 h window). They are added in this change: `GATES_PASSED` / `orchestrator` for the PRs the in-session poller merged (#2439, #2461, #2464, #2466, #2467, #2468, plus #2462), `BACKFILLED` / `git-janitor` for the four it did not merge or could not prove (#2442, #2450, #2463, #2465).

#2468 then turned `develop` red: Bucket-E `SplitterDragAfterMinimizeKeepsDocking` failed on the merge commit (run 44917896468) while its own PR checks were green. The 4.1 session is root-causing it; that escape gets its own entry once the cause is known.

### Root cause
- **CodeRabbit waivers:** the known shape from the 2026-11-20 entry below. No obtainable automatic review; a separate-context code-review agent stood in, its verdict pinned to the merged head in each PR body.
- **#2465:** merged under a waiver the user approved in chat ("Waive all three"); the PR's own authoring session did not apply the label and reported that CodeRabbit never reviewed the final head, so the provenance lives in chat, not on the PR.
- **#2450:** a `Perf PR-fast` re-run was in flight one minute before the merge and failed 21 minutes after it. Whether the merge path saw it as pending is not determinable from a `BACKFILLED` row. Cause of the failure not established (see Filed as).
- **Snapshot holes:** the in-session poller calls `merge-gates.sh` and `gh pr merge` directly and writes no row, as in the 2026-11-20 entry.

Provenance: check-run conclusions and labels were read from the GitHub API on 2026-11-21 after 16:45Z. Row projections came from `safe-admin-merge.sh`'s `downgraded_red_checks` / `override_labels_csv`, sourced from a worktree based on `origin/develop` (`cd0e5102f`).

### Preventing gate
None for the CodeRabbit waivers: each was a deliberate, user-approved override. For #2450, open: the gate would be a re-read of the rollup at merge time, if the re-run turns out to have raced the poller. Filed below; it closes when that is answered.

### Eval case
None. The waivers are decisions, and the #2450 gap is a CI re-run race, so neither is agent-reviewable.

### Filed as
[`categories/process/2026-11-21-perf-rerun-in-flight-at-merge-and-failed-after-2450.md`](categories/applied.md); the `cr-out-of-band` / label-only trigger noise is already in [`categories/tooling/2026-11-20-postmortem-owed-flags-an-override-whose-gate-passed-on-the-merged-head.md`](categories/applied.md).

## 2026-11-20 · PR #2440, #2441 · override: `cr-out-of-band` + `plan-lock-out-of-band` on both (CodeRabbit `skipped` on both merged heads; `Plan-lock gate` green on both)

### What escaped
Two input-UX Wave 2 PRs merged with `cr-out-of-band`, `plan-lock-out-of-band` and `cr-disposition:cr-auto-review-disabled`, all three labels added on 2026-11-16 with the user's OK. CodeRabbit's check run on each merged head is `skipped` (`Review skipped: manual review required for this OSS repository`), which `postmortem-owed.sh` reads as a red check. The newest run of every other check on each merged head was green, `Plan-lock gate` included.

| PR | merged (UTC) | head | diff | CodeRabbit on the PR | other review |
|---|---|---|---|---|---|
| #2441 | 2026-11-20 04:45:35 | `7dc782aab` | Wave 2 piece 4.5, tolerant parsing with inline errors, 47 files | never reviewed; the under-10-stars notice only | code-review agent over the staged diff, the branch and each of two develop merges: 4 High and 3 Medium on the staged diff, merge damage on the branch, 1 High and 2 Medium on the first merge, all fixed; 1 Low accepted as documented TitleSearch bias; the second merge clean. Verdict line pinned to the merged head. Bugbot reviewed and its findings were followed up |
| #2440 | 2026-11-20 15:30:36 | `ccc653a1f` | Wave 2 piece 4.6, keyboard equivalents for pointer gestures, 47 files | never reviewed; the under-10-stars notice only | independent code-review agent over the full branch diff after five develop merges: 1 Low accepted and carried. Verdict and `independent-review` lines pinned to the merged head |

The `plan-lock-out-of-band` label waived lock crossings that existed while the Wave 2 branches overlapped each other's write sets. By merge the crossings were gone: `Plan-lock gate` passed on both merged heads (jobs 136054443680 and 136338805726), so the label waived nothing at merge. This is the shape the existing P3 entry describes.

Neither PR had a `merge-snapshots.jsonl` row; the SessionStart `merge-snapshot holes` nudge listed #2440. Both are added in this change as `GATES_PASSED` / `orchestrator`, because the in-session poller passed `merge-gates.sh` on the merged head and merged with `--match-head-commit`. #2456 (`BACKFILLED` / `git-janitor`, merged by another session) and #2457 (`GATES_PASSED` / `orchestrator`) are added too; neither carried an override.

### Root cause
Neither PR shipped a known defect. Both are the known shapes:

- **No obtainable automatic review.** The repository has fewer than 10 stars, so CodeRabbit reviews only on a rate-limited manual trigger. A separate-context code-review agent stood in for it, with its verdict pinned to the merged head.
- **A label that outlived its collision.** `postmortem-owed.sh` judges by the override label alone, so it flags a `plan-lock-out-of-band` whose gate was green at merge.

The snapshot holes have the cause the 2026-11-20 entry below names: the in-session poller calls `merge-gates.sh` and `gh pr merge` directly and writes no row.

Provenance: check-run conclusions, review states and label timelines were read from the GitHub API on 2026-11-20 after 15:30Z. The snapshot projections came from `safe-admin-merge.sh`'s `downgraded_red_checks` / `override_labels_csv`, sourced from a worktree at `origin/develop` `79baaa7a4`.

### Preventing gate
None — the override was legitimate for both. Each had the user's OK and a code-review agent verdict pinned to the merged head, and CodeRabbit could not be had without a manual, rate-limited trigger. The class is the existing P1 entry's, and both PRs are added to its **Observed on** list. The inert `plan-lock-out-of-band` is the existing P3 entry's class; both PRs are added to its **Observed on** list. Both are snapshot rows the merge actor did not write, so that entry's fix would still need a sanctioned merge actor to settle them.

### Eval case
None — not agent-reviewable. These are review-availability and detector-precision decisions, and no defect is known to have shipped.

### Filed as
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)
- [`categories/tooling/2026-11-20-postmortem-owed-flags-an-override-whose-gate-passed-on-the-merged-head.md`](categories/applied.md) (existing, P3; **Observed on** updated)

## 2026-11-20 · PR #2443, #2451, #2454 · override: `cr-out-of-band` on all three (CodeRabbit `skipped` on every merged head), plus a `plan-lock-out-of-band` label on #2443 that its merged head never needed

### What escaped
Three PRs merged with `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled`. CodeRabbit's check run on each merged head is `skipped` (`Review skipped: manual review required for this OSS repository`), which `postmortem-owed.sh` reads as a red check. #2443 also carried `plan-lock-out-of-band`. The newest run of every other check on each merged head was green.

| PR | merged (UTC) | head | diff | CodeRabbit on the PR | other review |
|---|---|---|---|---|---|
| #2454 | 2026-11-19 21:32:32 | `cb99195bd` | CI runner-label pin on four workflows + one backlog entry; 0 C++ lines | never reviewed; the under-10-stars notice only | code-review agent: 1 Medium (the `monkey-nightly` sibling lane) fixed, Lows addressed; `adversarial-code-review: n/a` line pinned to the merged head |
| #2451 | 2026-11-19 23:10:34 | `28c313ba6` | pane-picker Jira-site rows (#2444), 16 files | one `COMMENTED` review on `2fa0a82e5f` (4 actionable, all 4 threads resolved); `7e63ae5849` (Jira site rows when the live site has no token) came later and was not seen; after it, a docs commit and a develop merge-in | code-review agent: 8 findings (1 High waived by the user and tracked in #2446, 1 fixed, rest deferred to `debt/2026-11-18-pane-picker-jira-sites-deferred.md`); Bugbot reviewed `602eebd46f`, its one Medium resolved |
| #2443 | 2026-11-20 00:43:43 | `6cf8ae608` | input-UX Wave 2 piece 4.4 (a key for every primary action), 50 files | never reviewed; the under-10-stars notice only | 13 rounds of code-review agent; the last whole-branch round 0 findings, earlier rounds 2 Highs and 3 Mediums fixed, 1 Medium accepted and recorded in the plan; Bugbot reviewed `c46972ab85` |

`plan-lock-out-of-band` went on #2443 at 2026-11-19T13:19:28Z, with the user's OK in the authoring session. The red it waived was `Plan-lock gate` run 44536629642 on `6fde446a55`: `.github/workflows/build-and-test.yml` and `mobile-emulator-smoke.yml` overlapped `ci-mobile-ubuntu-24-04-pin`, the lock #2454 held for the same runner pin. #2443 then reverted its own copy of the pin in favour of #2454, and #2454 merged and released the lock. `Plan-lock gate` on the merged head passed (job 135947572166), so the label waived nothing at merge.

None of the four PRs (#2443, #2451, #2454 and #2455) had a `merge-snapshots.jsonl` row. They are added in this change: #2455 as `GATES_PASSED` / `orchestrator`, because the in-session poller passed `merge-gates.sh` and merged it with `--match-head-commit`; the other three as `BACKFILLED` / `git-janitor`, because no merge actor wrote one.

### Root cause
None of the three shipped a known defect. The shapes are the known ones:

- **No obtainable automatic review** (#2443, #2454). The repository has fewer than 10 stars, so CodeRabbit reviews only on a manual trigger, and the triggers here are rate-limited. A separate-context code-review agent stood in for it, with its verdict pinned to the merged head.
- **Reviewed at an earlier head** (#2451). CodeRabbit reviewed the first code commit plus a develop merge-in; the one later code commit was reviewed by the code-review agent and Bugbot, not by CodeRabbit.
- **A label that outlived its collision** (#2443 × `ci-mobile-ubuntu-24-04-pin`). The crossing was real while #2443 carried the duplicate pin; the revert ended it, and the gate on the merged head was green. `postmortem-owed.sh` judges by the override label alone, so it flags an override the merge never used. #2443's backfilled snapshot row records `redChecks: []`, but a backfilled row is read from the live rollup after the merge, so only a row the merge actor wrote could settle it.

The snapshot holes come from how the merges were run. The in-session poller called `merge-gates.sh` and `gh pr merge` directly and wrote no row; it is not a sanctioned merge actor (`safe-merge.sh`, the merge-watcher). The other merges were made outside this session.

Provenance: the check-run conclusions, review states, label timelines and the `Plan-lock gate` log were read from the GitHub API on 2026-11-20 around 01:10Z. The snapshot projections came from `safe-admin-merge.sh`'s `downgraded_red_checks` / `override_labels_csv`, sourced from a worktree at `origin/develop` `8cf3bb91a`.

### Preventing gate
None — the override was legitimate for all three. Each had the user's OK and a code-review agent verdict pinned to the merged head, and CodeRabbit could not be had without a manual, rate-limited trigger. The class is the existing P1 entry's, and the three PRs are added to its **Observed on** list.

The inert `plan-lock-out-of-band` is new. It is filed as [`categories/tooling/2026-11-20-postmortem-owed-flags-an-override-whose-gate-passed-on-the-merged-head.md`](categories/applied.md) (P3): when a snapshot row exists, `postmortem-owed.sh` should count an override label only if the check it names is in `redChecks`.

The snapshot holes need no new gate. The SessionStart `merge-snapshot holes` nudge caught them inside the backfill window, and the fix is to merge through a sanctioned actor.

### Eval case
None — not agent-reviewable. These are review-availability and detector-precision decisions, and no defect is known to have shipped.

### Filed as
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)
- [`categories/tooling/2026-11-20-postmortem-owed-flags-an-override-whose-gate-passed-on-the-merged-head.md`](categories/applied.md) (new, P3)

## 2026-11-19 · PR #2430, #2432, #2433 · override: `plan-lock-out-of-band` over four lock crossings, two of them merge-clean against the holder's open PR (plus `cr-out-of-band` on all three)

### What escaped
Three input-UX and picker PRs merged past a red `Plan-lock gate`, each waived by `plan-lock-out-of-band` with one `plan-lock-disposition:` body line per lock. All three also carried `cr-out-of-band`. The newest run of every other check on each merged head was green.

| PR | merged (UTC) | head | locks red on the merged head (holder at merge time) | overlap |
|---|---|---|---|---|
| #2430 | 2026-11-16 00:36:37 | `3e52e1cb8` | `input-ux-wave1-palette` (#2433, open) | `CommandPaletteUi.cpp` |
| | | | `bulk-edit-rows` (#2434, open) | `tests/ui/CMakeLists.txt`, `tests/ui/ui_tests_registry.cpp` |
| #2432 | 2026-11-17 10:22:10 | `9e03b4a0b` | `pane-picker-jira-sites` (branch not on origin until 2026-11-18; later #2451) | `GridPane.h`, `SmatchetGridHeaderUi.cpp`, `SmatchetGridPaneWindows.cpp`, `tests/CMakeLists.txt` |
| #2433 | 2026-11-16 13:24:50 | `b12bdb424` | `bulk-edit-rows` (#2434, open) | `SmatchetGridUiSupport.h/.cpp`, `SmatchetActiveProjectGridTable.cpp`, `SmatchetLocalization.cpp`, `tests/ui/CMakeLists.txt`, `tests/ui/ui_tests_registry.cpp` |

The locks are the ones the `Plan-lock gate` job logs on each merged head name (jobs 132981205588, 133875743961 and 133046270965). The user approved each override in the authoring session.

CodeRabbit on the merged heads:
- **#2430**: never reviewed.
  - Two `@coderabbitai review` requests, on 2026-11-13 and 2026-11-15, came back rate-limited.
  - The snapshot row reads `crState: NONE+rate-limit CODE-PR-pause`.
  - Disposition label: `cr-disposition:rate-limited-operator-waived`.
- **#2432**: reviewed through `dc588ba99` (three `COMMENTED` reviews).
  - Three later code commits were not seen:
    - `6228bee67`: Enter in a tick-box list inside a modal.
    - `3bc0f6115`: a test seam.
    - `7a23ad227`: bucket-E time budget.
  - Two develop merge-ins also came after the last review.
  - The snapshot row reads `STALE_UNKNOWN`.
  - Disposition label: `cr-disposition:cr-auto-review-disabled`.
- **#2433**: a summary comment only, no review.
  - Disposition label: `cr-disposition:cr-auto-review-disabled`.

Each PR body carries an `adversarial-code-review:` line pinned to the merged head. #2430 and #2432 have `merge-snapshots.jsonl` rows (`GATES_PASSED`, `orchestrator-automerge`). #2433 has none, so it is left for the `git-janitor` backfill along with #2431 and #2438.

### Root cause
There are three shapes, and none of them shipped a defect.

- **Merge-clean overlap with a pushed holder** (#2430 × `bulk-edit-rows`, #2433 × `bulk-edit-rows`).
  - This is the path-only class of the entries below.
  - #2434's branch was on origin with an open PR.
  - `git merge-tree --write-tree` of each PR's merged head against #2434's head at that moment is clean. Those heads are `475cb544b` and `1fdc0127e`, the latest #2434 commit at or before each merge.
- **A real conflict with an open holder** (#2430 × `input-ux-wave1-palette`).
  - Replayed against #2433's head at the time #2430 merged (`8e51e3be9`), the merge conflicts in `CommandPaletteUi.cpp` and in both UI test registries.
  - The user picked the order. #2433 then merged develop and resolved the conflict (`e70a5b1a3`), as its disposition line said it would.
  - The lock did its job: it forced the decision, and the override records it.
- **A holder with nothing pushed** (#2432 × `pane-picker-jira-sites`).
  - The lock's branch first reached origin on 2026-11-18, the day after the merge. Its edits could not be checked, so the claim had to stand in for them.
  - The user directed the PR in.
  - Replayed now against that branch's commit as of the merge (`d128d5793`), the merge is clean.

The CodeRabbit side is the known one. CodeRabbit reviews only on request here, the requests are rate-limited, and `merge-gates.sh` cannot read a clean incremental review (#2432's `STALE_UNKNOWN`).

Provenance: the gate verdicts come from the CI job logs above. The merge-tree replays ran on 2026-11-19 from a worktree at `origin/develop` `40ab6e84e`.

### Preventing gate
None — the override was legitimate for all four crossings. Each has a per-slug disposition and the user's OK, and the holder sequenced and resolved the one real conflict.

The class gate for the two merge-clean crossings is already filed: [`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md), which settles a pushed lock's overlap with `git merge-tree`.
- Replayed here, it WARNs on both. #2433 would have needed no override at all.
- #2430 would still have been red on `input-ux-wave1-palette`, which is correct.
- That brings the overrides it would have removed to six.

These PRs are added to that entry's **Observed on** list. Its priority (P2) is left for the next triage.

The CodeRabbit waivers belong to the existing P1 entry's class, and the three PRs are added to its **Observed on** list.

### Eval case
None — not agent-reviewable. These are lock-granularity and review-availability gate decisions, and no defect is known to have shipped on the overlaps.

### Filed as
- [`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md) (existing, P2; **Observed on** updated)
- [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)

## 2026-11-13 · PR #2410 · override: `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled` after CodeRabbit reviewed the last code commit and only develop merge-ins followed

### What escaped
`fix(tracker): list each Jira status name once` (#2410, head `b85365824ad6`) merged 2026-11-13T14:50:39Z as `41c1b3cc6`. It went through the gate poller: its `merge-snapshots.jsonl` row reads `GATES_PASSED`, `orchestrator-automerge`, `redChecks: ["CodeRabbit"]`, `overrideLabels: ["cr-out-of-band"]`, `crState: STALE_UNKNOWN`.

The diff is strict-zone C++ plus tests, 33 files (+640/−163): status-option merging in `Source/Core/{include,src}/Tracker/` (16 files, including a new `StatusOptionMergePure.h`), the status combo and field-option helpers, and 13 doctest units under `tests/Core/`. On the head:
- CodeRabbit reviewed the code: `dcb99bdbd0` and twice on `6c6f028770`, the last commit that changes the PR's diff. Its one minor finding was fixed. The three later commits (`e19751f0db`, `64a65ceb6b`, `b85365824a`) are develop merge-ins; the PR's own patch-id is `71c9abda6594` at both `64a65ceb6b` and the merged head.
- `Cursor Bugbot` hit its usage limit on every run.
- The PR body carries `adversarial-code-review: 8 findings: 7 low (4 fixed, 3 deferred and listed) + 1 CR minor fixed; re-review 0 new`, re-pinned to the merged head with the note that the delta is develop merge-ins only.

Both labels went on at 2026-11-12T18:03:22Z with the maintainer's OK in chat. Every other check's newest run on the merged head was green.

### Root cause
The external review existed for every line of the PR's diff; the gate could not credit it. CodeRabbit's clean follow-up review has no `Actionable comments posted` header, so `merge-gates.sh` read the state as `STALE_UNKNOWN` and blocked by its safe default — the #2401 shape. Each develop merge-in reset the review state while the re-review quota was spent.

The merge then took a day for reasons that are not about review:
- On head `e19751f0db`, a `claude` app check suite sat `queued` with zero runs, and GitHub held `mergeStateStatus` at `BLOCKED` with all 22 contexts green. `gh pr update-branch` cleared it, as for #2401 and #2408.
- On head `64a65ceb6b`, `Cursor Bugbot` posted `Bugbot couldn't run - usage limit reached` but left its check run `queued`. `All checks green (block-on-any-red)` counted it as pending and failed after 10200s (`still pending after 10200s — a timeout is red`). `merge-gates.sh` already passes a usage-capped Bugbot by its no-wedge rule; the CI roll-up does not. Another `gh pr update-branch` gave Bugbot a fresh attempt.
- On the merged head, the `All checks green` run was cancelled at 2026-11-13T14:00:18Z mid-wait, with no new event on the PR to explain it; a re-run of that job passed and the poll merged the PR.

### Preventing gate
None — override legitimate. CodeRabbit reviewed the full diff and its finding was fixed; the waiver bridged a gate that could not read the clean follow-up review. The wedges are not escapes, but the Bugbot one is a gate hole of its own: it is added as a third shape to the existing tooling entry below, with the next action to make `All checks green` treat a `queued` Bugbot check run plus a usage-limit comment as terminal, as `merge-gates.sh` does. This PR is added to the P1 entry's **Observed on** list.

### Eval case
None — not agent-reviewable. No defect is known to have shipped; the review that ran fixed its findings and the three deferred lows are listed in the PR body. The gap is gate parsing and CI wedges, not a missed defect.

### Filed as
[`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated) and [`categories/tooling/2026-11-11-merge-gates-blind-to-zero-job-cancelled-run.md`](categories/applied.md) (existing, P2; third shape added)

## 2026-11-12 · PR #2409 · override: `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled` on a grid-header change CodeRabbit never reviewed

### What escaped
`feat(grid): remove a column from the header right-click menu` (#2409, head `a7a03525a2eb`) merged 2026-11-12T18:25:37Z as `7d6e8dd91`. It went through the gate poller: its `merge-snapshots.jsonl` row reads `GATES_PASSED`, `orchestrator-automerge`, `redChecks: ["CodeRabbit"]`, `overrideLabels: ["cr-out-of-band"]`, `crState: NONE+rate-limit CODE-PR-pause`.

The diff is UI-layer C++ plus tests, 10 files (+582/−9): the header context-menu entry in `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp` (+65/−1), a pure helper `Source/Core/include/ViewColumnsPure.h` (+31) with `tests/Core/ViewColumnsPure.test.cpp` (+97), two localization strings, and a bucket-E test in `tests/ui/grid_header_drag.test.cpp` (+370/−3). No strict-zone code. On the head:
- CodeRabbit never posted a review on any commit; the snapshot's `crState` is the rate-limit pause on a code PR.
- `Cursor Bugbot` was terminal (`couldn't run / usage limit`), which the gate passes by its no-wedge rule.
- The PR body carries `adversarial-code-review: 8 findings over 3 rounds (3 medium, 5 low), all fixed; final round 0`, re-pinned to the merged head with the note that the delta is a develop merge-in only.

Both labels went on at 2026-11-12T18:03:19Z with the maintainer's OK in chat. Every other check's newest run on the head was green.

### Root cause
CodeRabbit reviews this repository only on request (under 10 stars), and the review quota was spent across the day's PRs. `merge-gates.sh` correctly held the PR and named the `cr-out-of-band` + `cr-disposition:` pair as the escape; this PR took that documented waiver. The merge was also held for a day by the #2400 UBSan crash, which failed this PR's sanitizer lane until #2415 fixed it.

### Preventing gate
None — override legitimate. It is the documented waiver for a rate-limited CodeRabbit on a code PR, applied with the maintainer's OK, on a UI-layer diff with a three-round code review recorded on the head and every finding fixed. The upstream cause (on-request-only CodeRabbit with a quota) is already filed at P1 below; this PR is added to that entry's **Observed on** list.

### Eval case
None — not agent-reviewable. No defect is known to have shipped; the review that ran fixed all eight findings. The gap is review availability, not a missed defect.

### Filed as
[`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)

## 2026-11-12 · PR #2407 · override: `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled` after CodeRabbit reviewed an earlier head and a CI-wiring commit followed

### What escaped
`feat(ui): grid of issues that left a view, newest first, with a reason` (#2407, head `34a153d01fc3`) merged 2026-11-12T18:25:22Z as `fcafc4be2`. It was merged under the shared maintainer account by a path other than the waiting `safe-merge.sh` poll (no auto-merge was armed on it), so no snapshot row was written at merge; the row was backfilled as `BACKFILLED`, `git-janitor`, `overrideLabels: ["cr-out-of-band"]`. The poll log for that head shows the CR block (`STALE_UNKNOWN`) downgraded to WARN by the label pair.

The diff is large: 64 files (+3779/−46) across `Source/Core` sync, persistence, tracker and UI, a new `LeftViewHistoryService`, and a CI step in `.github/workflows/build-and-test.yml` (+9/−7). On the head:
- CodeRabbit reviewed `60387087ca` (three reviews on 2026-11-11). After that came a develop merge-in (`0fcfd5c40a`) and one real change, `34a153d01f`, which wires the left-view bucket-E test into the CI fixture loop. CodeRabbit did not review that commit.
- The PR body carries `adversarial-code-review: 20 findings, 1 critical + 4 medium + 5 low fixed, 10 low deferred` and `independent-review: code-review agent (separate context, saw only the diff); 20 findings, 10 fixed, 10 deferred`, both pinned to the merged head. The ten deferred lows are listed by name in the body.

Both labels went on at 2026-11-12T18:03:15Z with the maintainer's OK in chat. Every other check's newest run on the head was green.

### Root cause
The external review existed for the product code, but not for the last commit, and the gate could not credit what it had. CodeRabbit's later reviews carry no `Actionable comments posted` header, so `merge-gates.sh` read the state as `STALE_UNKNOWN` and blocked by its safe default — the same parsing gap as #2401. A re-review of the CI-wiring commit would have needed a manual trigger against a spent quota. The merge was also held for a day by the #2400 UBSan crash.

### Preventing gate
None — override legitimate. CodeRabbit reviewed the product diff, the one unreviewed commit is a CI step reviewed by the separate-context code-review agent, and ten deferred lows are named in the open. The causes are already known: the gate's `STALE_UNKNOWN` reading and on-request-only review (P1, below), and the missing snapshot row from an out-of-band merge was caught by the SessionStart merge-snapshot-holes nudge that caught it. This PR is added to the P1 entry's **Observed on** list.

### Eval case
None — not agent-reviewable. No defect is known to have shipped; the deferred lows are known and listed. The gap is review availability and gate parsing, not a missed defect.

### Filed as
[`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)

## 2026-11-12 · PR #2401 · override: `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled` after CodeRabbit reviewed the code but the gate read its clean incremental review as stale

### What escaped
`refactor(ui): move the stale-index row count into the pure header` (#2401, head `ffb8a503428a`) merged 2026-11-12T15:12:47Z as `eb0312d6c`. It went through the gate poller: its `merge-snapshots.jsonl` row reads `GATES_PASSED`, `orchestrator-automerge`, `redChecks: ["CodeRabbit"]`, `overrideLabels: ["cr-out-of-band"]`, `crState: STALE_UNKNOWN`.

The diff is small UI-layer C++: `Source/Core/include/Ui/StatusBarRowCountPure.h` (+16/−1), `Source/Core/src/Ui/SmatchetStatusBarUi.cpp` (+1/−9) and `tests/Core/StatusBarRowCountPure.test.cpp` (+15). On the head:
- CodeRabbit did review the code. Its review of `7478dc9cac` posted 1 actionable comment and 2 nitpicks; the fix landed in `979a7f8ab`, and CodeRabbit's incremental review of `979a7f8ab` posted nothing. The two later commits (`b4af5e023`, `ffb8a5034`) are develop merge-ins that do not touch the reviewed files, and a manual re-review request was refused as `Review rate limited`.
- The PR body carries `adversarial-code-review: 1 finding, 1 fixed in 979a7f8ab`, re-pinned to the merged head with the note that it is a develop merge with no change to the reviewed files.

Both labels went on at 2026-11-11T20:34:42Z with the maintainer's OK in chat. A PR comment recorded the waiver and why. Every other check's newest run on the merged head was green.

### Root cause
The external review existed; the gate could not credit it. CodeRabbit's clean incremental review has no `Actionable comments posted` header, so `merge-gates.sh` read the latest review as `STALE_UNKNOWN` and blocked by its safe default. That is the shape #2414 taught the `CR finding gate` workflow to pass. The waiver was applied before #2414 merged, and each develop merge-in afterwards reset the review state while the re-review quota was spent.

The merge was further delayed by the same ghost queued check suites as #2408 (eight suites from the 20:34Z `labeled` events, `queued` with zero runs, uncancellable). An admin merge was refused with `3 of 23 required status checks are expected`; `gh pr update-branch` gave the PR a fresh head, and the normal gate poll merged it.

### Preventing gate
None — override legitimate. CodeRabbit reviewed the code and its one finding was fixed; the waiver bridged a gate that could not read the clean follow-up review and a re-review quota that was exhausted. The CR finding gate's half of the parsing gap is fixed by #2414. Whether `merge-gates.sh` reads the same shape is not verified here; the snapshot's `STALE_UNKNOWN` says it did not at merge time, and that belongs on the existing P1 entry below rather than a new one.

### Eval case
None — not agent-reviewable. No defect is known to have shipped; the review that ran found one issue and it was fixed. The gap is gate parsing and review quota, not a missed defect.

### Filed as
[`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)

## 2026-11-12 · PR #2408 · override: `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled` on a test-tooling diff CodeRabbit never reviewed

### What escaped
`test(agent-eval): case packets request the code-review heading format` (#2408, head `dd5c0ae9c93e`) merged 2026-11-12T14:25:55Z as `96f0858bf`. It went through the gate poller: its `merge-snapshots.jsonl` row reads `GATES_PASSED`, `orchestrator-automerge`, `redChecks: ["CodeRabbit"]`, `overrideLabels: ["cr-out-of-band"]`.

The diff is test tooling: `scripts/dev/agent-eval-run.sh` (+4/−2), four `tests/agent-eval/code-review/*.json` case packets (one line each) and `tests/bats/agent_eval_run.bats` (+26). No C++ and no gate script. On the head:
- CodeRabbit never reviewed the PR. Its only comment (2026-11-11T03:24:48Z) was the notice that repositories under 10 stars get no automatic review.
- `Cursor Bugbot` could not run (usage limit), which the gate treats as a no-wedge pass.
- The PR body carries `adversarial-code-review: 3 findings, 2 fixed, 1 deferred to user` and `independent-review: code-review agent, separate subagent context, 2 rounds; 3 findings, 2 fixed, 1 deferred to user`. Both were re-pinned to the merged head, whose patch is identical to the reviewed `93d0bbd` (the delta is a develop merge-in).

Both labels went on at 2026-11-11T20:34:46Z with the maintainer's OK in chat. A PR comment recorded the waiver and why. Every other check's newest run on the merged head was green.

### Root cause
CodeRabbit reviews this repository only on request (under 10 stars), and no request was spent on this PR while its quota was being rationed. `merge-gates.sh` held the PR on the missing review and named the `cr-out-of-band` + `cr-disposition:` pair as the escape; this PR took that documented waiver.

The merge was delayed, not driven, by two unrelated blockers: the UBSan lane crash fixed by #2415, and eight check suites created by the 20:34Z `labeled` events that stayed `queued` with zero runs. GitHub would not cancel or re-run them and kept the PR `BLOCKED` with every required check green. `gh pr update-branch` gave the PR a fresh head, and the normal gate poll merged it.

### Preventing gate
None — override legitimate. It is the documented waiver for an unreviewed CodeRabbit on a code PR, applied with the maintainer's OK, on a test-tooling diff with a separate-context review recorded on the head.

The upstream cause (CodeRabbit reviews only on request, Bugbot hits its usage cap) is already filed at P1: [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md). This PR is added to that entry's **Observed on** list. The ghost queued suites are recorded on [`categories/tooling/2026-11-11-merge-gates-blind-to-zero-job-cancelled-run.md`](categories/applied.md).

### Eval case
None — not agent-reviewable. No defect is known to have shipped; the independent review's deferred item (a layer doc outside this repository) was surfaced to the maintainer in the PR body. The gap is review availability, not a missed defect.

### Filed as
[`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)

## 2026-11-12 · PR #2400 · post-merge break: a required lane's new config merged with that lane `skipped`, then crashed on #2407, #2409 and #2410

### What escaped
`fix(sanitizers): UBSan + instrumented rig on the clang-cl lanes` (#2400, head `866c18161`) merged 2026-11-09T21:32:19Z as `2e1f9a0de`. It changed how the required `Sanitizer (UBSan via Clang)` check builds and runs:
- UBSan and `/clang:-fsanitize-address-use-after-return=never` in the clang-cl arm of `cmake/Sanitizers.cmake`;
- the doctest rig built instrumented in that job;
- matching `CMakePresets.json`, workflow and test edits.

On #2400's head that check concluded `skipped`, as did `Sanitizer (ASAN via MSVC)`. The PR merged with `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled`; no other override was involved.

The lane then stayed `skipped` on the develop push of `2e1f9a0de` and on the next two merges (#2392, #2414). `sanitizer-nightly.yml` went green on `2e1f9a0de` (run 42811948214), because its clang job is build-only.

The first execution of the new config was on three unrelated PRs, on 2026-11-11: #2407 (run 42945983692), #2409 (42954758927) and #2410 (42965923809). Each crashed in `LaunchIntoSlot` (`Source/Core/include/Ui/AsyncLoadGatePure.h:86`) with an ASan access violation at `0x41b58abb`, inside `ex.what()` of a `catch (const std::exception&)`. All three stayed blocked until #2415.

### Root cause
Toolchain cause: the code has no UB. clang-cl 19 and 20 miscompile the ASan stack frame of a function holding a C++ catch funclet, so the funclet reads the caught exception from the wrong slot. The fault address is the ASan frame magic `0x41B58AB3` + 8. Evidence:
- A standalone copy of the test crashes identically on clang-cl 19.1.5 with ASan alone.
- It passes on 22.1.6.
- The runner's image ships 20.1.8.

#2400 was validated on local LLVM 22.1.6 only. Its plan says so and names the gap: "The runner's LLVM 20.1.8 may behave differently from local LLVM 22.1.6; CI on this PR is the proof."

Gate holes, blameless:
1. **The lane's trigger set omitted the lane's own config.** The `changes` job in `build-and-test.yml` sets `source_core_cpp` only for `Source/Core` and `Source/Plugins` C++. #2400 changed none, so the lane skipped on the PR that reconfigured it.
2. **A skipped required check is a pass.** Branch protection and `merge-gates.sh` both accept `skipped`. No gate compared it with the plan's § Verification, which named this check green on this PR as the proof.
3. **Nothing else executes clang-cl ASan code.** The nightly clang job builds and runs nothing. So once the PR-time lane skipped, the first run of the new config was on whichever Core PR came next.

A fourth contributor: the toolchain was unpinned. The lane took whatever LLVM the runner image carried, so "verified locally on 22" said nothing about CI.

Gate-tool provenance: check conclusions are from `gh api …/commits/<sha>/check-runs` against GitHub, 2026-11-12. The `changes`-job reading is from `build-and-test.yml` at `2e1f9a0de` and at `origin/develop` `2a22aabf1`.

### Preventing gate
Shipped in #2415:
- The `changes` job now flips `source_core_cpp` on `cmake/Sanitizers.cmake` and `.github/actions/setup-pinned-llvm/*`. Replayed on #2400's file list, the lane runs on #2400 itself.
- Both clang-cl lanes run a pinned LLVM 22.1.6 from `.github/actions/setup-pinned-llvm`. Its install is SHA-256-checked, and a `clang-cl --version` check fails setup on any other version.
- `cmake/Sanitizers.cmake` refuses clang-cl < 22 under `SMATCHET_SANITIZER=asan`, so image drift fails at configure, not inside a catch block.

#2415's own `Sanitizer (UBSan via Clang)` run on 22.1.6 is green, with `smatchet_tests` passed.

Open, filed below (suggestion-only):
- Add the rest of #2400's inputs to the trigger set: `CMakePresets.json`, the lane's job definition, `tests/**`.
- A bats case pinning that set.
- Run the instrumented rig in the nightly clang job.
- Have `pre-ship.sh` / the plan-doc lint refuse when a check that a plan's § Verification names as the proof is `skipped` on the PR.

### Eval case
**Yes — agent-reviewable.** Input: the #2400 diff, including its plan's § Risks line "CI on this PR is the proof", together with the `changes` job's `source_core_cpp` `case` in `build-and-test.yml` as context.

Reference outcome: a competent reviewer notes that the diff touches no `Source/Core` or `Source/Plugins` C++. So the `Sanitizer (UBSan via Clang)` job it reconfigures will be skipped on this PR, and the LLVM-20 proof the plan relies on never runs. The reviewer asks for the trigger set to cover `cmake/Sanitizers.cmake` before merge.

No execution required: the skip is readable from the diff and the workflow. Candidate for `tests/agent-eval/code-review/_candidates/`, promoted by a human.

### Filed as
[`categories/infra/2026-11-12-delta-gated-lane-skips-the-pr-that-reconfigures-it.md`](categories/applied.md) (new, P1). Fix and first half of the gate: #2415.

## 2026-11-11 · PR #2392 · override: `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled` after a manual CodeRabbit trigger was rate-limited

### What escaped
`fix(agent-eval): parse real-mode findings from code-review severity headings` (#2392, head `ae8256ae2451`) merged 2026-11-11T03:20:47Z as `671aa9c8e`. It went through the gate poller: its `merge-snapshots.jsonl` row reads `GATES_PASSED`, `orchestrator-automerge`, `redChecks: ["CodeRabbit"]`, `overrideLabels: ["cr-out-of-band"]`, `crState: NONE+rate-limit CODE-PR-pause`.

The diff is test tooling: `scripts/dev/agent-eval-run.sh` (+188/−6), `tests/bats/agent_eval_run.bats` (+286/−1) and `docs/agent-eval/result-schema.json` (+6/−1). No C++ and no gate script. On the head:
- CodeRabbit never reviewed the PR. Its first auto-generated comment (2026-11-04) was a rate-limit notice. A human-credentialed `@coderabbitai review` from `scripts/dev/trigger-coderabbit-review.sh` at 2026-11-11T02:26:59Z got a `Review rate limited` check run (`neutral`).
- `Cursor Bugbot` was `neutral` (`Error`).
- The PR body carries `adversarial-code-review: 11 findings, 10 fixed, 1 deferred to user` and `independent-review: code-review agent, separate subagent context, 6 rounds; 11 findings, 10 fixed, 1 deferred to user`. Both were pinned to the merged head.

Both labels went on at 2026-11-11T02:52:57Z, after the rate-limited trigger, with the maintainer's OK in chat. A PR comment recorded the waiver and why. Every other check's newest run on the head was green.

### Root cause
CodeRabbit reviews this repository only on request (under 10 stars), and the on-request review was refused by its quota. `merge-gates.sh` correctly held the PR (`NONE+rate-limit CODE-PR-pause`) and named the `cr-out-of-band` + `cr-disposition:` pair as the escape. This PR took that documented waiver.

The disposition names the standing cause (auto-review off) rather than the proximate one (the manual trigger was rate-limited); `cr-disposition:cr-rate-limited` would have matched the snapshot's `crState` more exactly. Either waives the same block.

Unlike #2395, the merge did not ship unreviewed: a separate-context code-review agent ran six rounds on the diff and its findings were fixed or deferred in the open. What is missing is the *external* reviewer, which is the gap the review-assurance entry tracks.

### Preventing gate
None — override legitimate. It is the documented waiver for a rate-limited CodeRabbit on a code PR, applied with the maintainer's OK, on a test-tooling diff with an independent multi-round review recorded on the head.

The upstream cause (CodeRabbit reviews only on request and runs out of quota, Bugbot errors or is capped) is already filed at P1: [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md). Enabling CodeRabbit auto-review is a human account action, not a gate (2026-08-19 #2127 entry). This PR is added to that entry's **Observed on** list.

### Eval case
None — not agent-reviewable. No defect is known to have shipped; the independent review's one open item (eval packets don't ask for the heading format) was surfaced and deferred to the maintainer in the PR body. The gap is review availability, not a missed defect.

### Filed as
[`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)

## 2026-11-10 · PR #2395 · override: `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled` on a one-line relay config change CodeRabbit skipped

### What escaped
`fix(relay): send crash minidumps to the private dumps repo` (#2395, head `776c65811`) merged 2026-11-05T03:05:19Z as `06d3f4628`. It went through the gate poller: its `merge-snapshots.jsonl` row reads `GATES_PASSED`, `orchestrator-automerge`, `redChecks: ["CodeRabbit"]`, `overrideLabels: ["cr-out-of-band"]`.

The diff is one line in `tools/bug-report-relay/wrangler.toml`: it sets `DUMPS_REPO`, which was empty before. On the head:
- the `CodeRabbit` check run concluded `skipped` (auto-review is off for repositories under 10 stars), and no review was posted;
- `Cursor Bugbot` was `neutral` (usage cap);
- the PR body's verdict line is `adversarial-code-review: n/a — one-line config value; …`.

Both labels went on at 2026-11-04T23:20:06Z, before CodeRabbit's first run. No `@coderabbitai review` comment was posted. Every other check's newest run on the head was green.

### Root cause
CodeRabbit reviews this repository only on request. `merge-gates.sh` blocks a CR-skipped head and names two ways forward: a human-triggered review (`scripts/dev/trigger-coderabbit-review.sh`), or the `cr-out-of-band` + `cr-disposition:cr-auto-review-disabled` pair. This PR took the second, the documented waiver.

The change carried little risk:
- The relay's Worker already refuses to upload a minidump unless the destination repo is private (`isDumpRepoPrivate` in `src/index.js`).
- `test/index.test.mjs` covers the private-repo and `DUMPS_REPO`-precedence paths.
- The PR set a value that guard checks; it did not touch the guard.

So the merge shipped with no independent review of any kind. That is the open state the review-assurance ladder entry describes, accepted here on purpose for a config value.

### Preventing gate
None — override legitimate. It is the documented waiver for a CR-skipped head, on a one-line config value whose safety property is enforced and tested in code the PR did not change.

The upstream cause (CodeRabbit reviews only on request, Bugbot is capped, and the self-review verdict line is a presence check) is already filed at P1: [`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md), actions 1 and 2 open. Enabling CodeRabbit auto-review is a human account action, not a gate (2026-08-19 #2127 entry). This PR is added to that entry's **Observed on** list.

### Eval case
None — not agent-reviewable. The diff is one correct config value, so a reviewer would rightly find nothing. The gap is review availability, not a missed defect.

### Filed as
[`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md) (existing, P1; **Observed on** updated)

## 2026-11-10 · PR #2375, #2385, #2389 · override: `plan-lock-out-of-band` over path-only overlaps that `git merge-tree` shows clean (plus a moot `tests-out-of-band` on #2385 and #2389)

### What escaped
Three PRs merged on 2026-11-04, each past a red `Plan-lock gate` waived by `plan-lock-out-of-band`. The newest run of every other check on each merged head was green, apart from `Cursor Bugbot`, which was neutral because of its usage cap.

| PR | merged (UTC) | head | locks crossed (holder) | overlap |
|---|---|---|---|---|
| #2375 | 05:16:26 | `8a1fcb335` | `status-bar-row-count` (#2390) | `tests/CMakeLists.txt` |
| #2385 | 02:51:41 | `10fef8298` | `build-dir-gitignore-guard` (#2384), `fieldcatalog-snapshot` (#2375), `require-all-checks-green` (#2387) | `.gitignore`; five comment-only lines in the `fieldcatalog-snapshot` write set; `project.config.json` |
| #2389 | 14:15:33 | `00284ee6b` | `require-all-checks-green` (#2387) | one `_doc` string in `project.config.json` |

Each PR body carries one `plan-lock-disposition:` line per lock crossed. Each line names the holder, says the hunks are disjoint and reports a clean `git merge-tree`. #2375's line also records that the user approved the override in that session.

#2385 and #2389 also carry `tests-out-of-band`. None of the three has a `merge-snapshots.jsonl` row.

### Root cause
This is the path-only overlap class of the #2313 and #2372 entries above, for the sixth, seventh and eighth time. A plan lock claims whole files, and `plan-lock-gate.sh` compares paths only. So a disjoint edit to a shared file (`.gitignore`, `project.config.json`, `tests/CMakeLists.txt`) reads as contention.

Every holder's branch had an open PR, so the evidence that settles the overlap was on origin. Each session ran the merge by hand, recorded it and spent an override. Reproduced 2026-11-10 from this lead worktree, branched from `origin/develop` at `99b7ed8ff`: `git merge-tree --write-tree` of each PR head against each holder's PR head is clean for all five pairs:

- #2375 × #2390
- #2385 × #2384
- #2385 × #2375
- #2385 × #2387
- #2389 × #2387

These are the holders' final heads, not their heads at merge time. Every red has a recorded per-slug disposition.

The `tests-out-of-band` labels were not load-bearing. `scripts/dev/coverage-delta-gate.sh`, run without the label on each head against its squash parent, reports `PASS — production + test files both changed`:
- #2385: 19 production changes, 3 test changes.
- #2389: 6 production changes, 5 test changes.

### Preventing gate
None — override legitimate. Each crossing is a disjoint-hunk overlap, recorded per slug in the PR body, and the merge is clean when replayed.

The class gate is already filed, [`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md): settle a pushed lock's overlap with `git merge-tree`, not by path. Replayed on these three, it reports WARNs and no red, because every holder's branch was on origin. With #2313 and #2372 that makes five overrides it would have removed.

These three are added to that entry's **Observed on** list. Its priority (P2) is left for the next triage.

### Eval case
None — not agent-reviewable. These are lock-granularity gate decisions, and the code on the overlaps holds no defect.

### Filed as
[`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md) (existing, P2; **Observed on** updated)

## 2026-11-03 · PR #2380, #2368, #2371 · direct merges past a red `All checks green (block-on-any-red)` and a never-green `CR findings (0 actionable)`, because neither is a required context

### What escaped
Three PRs were merged directly within five minutes on 2026-11-03, by the shared `alexandrosk0` login. None had an override label, an auto-merge request or a merge-snapshot row (`safe-merge.sh` always writes one), so none went through the merge-gate poller.

| PR | merged (UTC) | head | `All checks green` at merge | `CR findings (0 actionable)` at merge |
|---|---|---|---|---|
| #2380 | 00:17:34 | `c52ceeb58` | failure (2026-11-02 22:44: "still pending after 10200s — a timeout is red") | pending since 2026-11-02 19:57 ("awaiting CodeRabbit on current head") |
| #2368 | 00:21:56 | `0aa2d7310` | failure (2026-10-26 02:34: `RED CR findings (0 actionable) (failure)`) | failure since 2026-10-26 ("OSS <10 stars: comment '@coderabbitai review' OR labels cr-out-of-band") |
| #2371 | 00:22:37 | `772a5b854` | failure (2026-11-02 08:45, the same 10200 s timeout) | pending since 2026-11-02 19:59 |

On #2380 and #2371 the `CodeRabbit` check run was `neutral` and no review existed. On all three, the CodeRabbit review gate never reached a verdict on the merged head, so the code shipped without the review the gate exists to require. No product defect has been traced to these merges so far.

### Root cause
GitHub allowed each merge because every one of the 22 `branch_protection.required_contexts` was green (`enforce_admins` is on, so an admin bypass was not involved). Two names that carried the red are not in that set:

- **`All checks green (block-on-any-red)`.** The aggregate was built as the arm-path-independent backstop for exactly this case: a merge that does not go through `safe-merge.sh` (`merge-gates.md` § Sanctioned non-admin merge path). It only binds once it is a required context. The open P1 entry that added it ([`infra/2026-10-04-native-auto-merge-merges-past-a-red-non-required-check.md`](categories/applied.md)) shipped the workflow in #2296, and left its last step, adding the context to branch protection, for the maintainer. Its 2026-10-18 follow-up found no escape yet; these are the first three.
- **`CR findings (0 actionable)`.** The required check run is `CR finding gate`, which concludes green while the status context it posts stays pending or failure. That is hole (b) of the 2026-08-19 #2127 entry ("close the name gap"), which was never applied.

Direct `gh pr merge N --squash` (no `--auto`) is outside `guard-auto-merge-arm.sh` by design, so only branch protection can stop this path.

### Preventing gate
**Make `All checks green (block-on-any-red)` a required context, live.**
1. Add it to `project.config.json` § `branch_protection.required_contexts`.
2. Land that on a green develop tip.
3. Re-run `bash agent-layer/agents/scripts/core/setup-branch-protection.sh`.
4. Confirm it with `gh api repos/alexandrosk0/Smatchet/branches/develop/protection/required_status_checks --jq '.contexts'`.

It is a superset of the `CR findings` name gap, because the aggregate already reds on a red or still-pending `CR findings` context and applies the `*-out-of-band` downgrades. Replayed on these three heads, the required aggregate is red at each merge time, so GitHub refuses all three.

Its preconditions were met: the workflow has no `paths:` filter and reports on every PR, including `docs/self-improvement/**`-only ones. Applied 2026-11-03 with the maintainer's OK, on a green develop tip (`158060025`): live protection now lists 23 contexts including the aggregate, and #2387 carries the config edit. Filed by updating the existing entry, not as a new one.

### Eval case
None — not agent-reviewable. The gap is a required-context set in branch protection; no reviewable diff contains it.

### Filed as
[`categories/infra/2026-10-04-native-auto-merge-merges-past-a-red-non-required-check.md`](categories/applied.md) (raised P1 → P0, then applied the same day; config in #2387)

## 2026-11-03 · PR #2370, #2376, #2378, #2379, #2372 · override: `cr-out-of-band` because CodeRabbit does not auto-review this repository

### What escaped
Five PRs merged through the gate poller (`GATES_PASSED` merge-snapshot rows) with `cr-out-of-band` and a `cr-disposition:` label:

| PR | merged (UTC) | disposition | CodeRabbit on the head |
|---|---|---|---|
| #2370 | 2026-11-01 14:43:38 | `cr-disposition:rate-limit-acked` | check run `neutral`, no review |
| #2376 | 2026-11-02 00:57:38 | `cr-disposition:cr-statuscontext-moved-to-checkrun` | check run `success`, no review |
| #2378 | 2026-11-02 20:24:40 | `cr-disposition:incremental-no-review-emitted` | check run `success`, no review |
| #2379 | 2026-11-02 19:32:59 | `cr-disposition:incremental-no-review-emitted` | check run `success`, no review |
| #2372 | 2026-11-02 23:11:58 | `cr-disposition:incremental-no-review-emitted` (with `plan-lock-out-of-band`, next entry) | check run `success`, no review |

The detector also reported #2370 and #2376 as `cr-context-not-green: PENDING` when it ran from a checkout without #2374's snapshot rows. Those lines were wrong, and the shape is a detector bug (below).

### Root cause
- **The gate cannot get a verdict.** The repository has fewer than 10 stars, so CodeRabbit does not review on its own, and on four heads it concluded its check run `success` without posting a review. `merge-gates.sh` read that as `STALE_UNKNOWN` and blocked, so each merge needed a waiver. The waivers were correct: a `success` CodeRabbit check run on the head means it found nothing to say. The poller simply could not read that signal.
- **A post-merge relabel re-ran the CR gate.** On #2370 and #2376 the labels came off 27 s and 25 s after the merge (`unlabeled` events at 14:44:05 and 00:58:03). Each removal re-ran `CR finding gate`, which posted a new `pending` `CR findings` context on the merged head at 14:47:47 and 01:01:13. `postmortem-owed.sh` field 9 reads the latest `CR findings` context with no `mergedAt` filter, unlike field 7, which keeps only runs that existed at the merge. A checkout that lacks the snapshot row then reports a pending context that did not exist at the merge.

### Preventing gate
**For the four clean-check-run waivers:** the-unwilling-agentic-bunch#16, already open (`fix(merge-gates): a clean CodeRabbit check run on the head passes the CR gate`). It makes `merge-gates.sh` pass the CR gate on a completed `success` `CodeRabbit` check run on the head, at least 60 s old. That is the #2376, #2378, #2379 and #2372 shape, which then needs no label. It also sets the default stale re-review nudge to 0.

**For #2370 (rate-limited, `neutral`):** none — override legitimate (CodeRabbit is rate-limited and does not auto-review here; the only remedy is enabling auto-review on the account, a human action named in the 2026-08-19 #2127 entry).

**Detector companion:** `postmortem-owed.sh` field 9 keeps only `CR findings` contexts created at or before `mergedAt`, the same as field 7. It also gets a bats case: a merged head whose only post-merge context is `pending`, after a `success` at the merge, is not flagged.

### Eval case
None — not agent-reviewable. These are a review-bot integration gap and a detector query bug; no reviewed diff contains them.

### Filed as
- the-unwilling-agentic-bunch#16 (gate; open, user-gated merge)
- [`categories/tooling/2026-11-03-postmortem-owed-reads-cr-context-after-the-merge.md`](categories/applied.md) (P3, detector)

## 2026-11-03 · PR #2372 · override: `plan-lock-out-of-band` over the live `fieldcatalog-snapshot` lock, with the holder's agreement

### What escaped
`fix: historical review Batch 27` (#2372) merged 2026-11-02T23:11:58Z as `95c01777c` (head `815fc273c`), crossing a red `Plan-lock gate`. It overlapped four files in `fieldcatalog-snapshot`, held by `claude/peaceful-babbage-8bbbcf` (PR #2375): `AppController.h`, `SmatchetGridUiSupport.cpp`, `SmatchetUI.cpp` and `docs/plans/active/delta-sync.md`.

The PR body carries `plan-lock-disposition: fieldcatalog-snapshot — …`. It records three things:
- the maintainer approved the crossing on 2026-11-01;
- the lock holder agreed to #2372 landing first;
- #2372's edits there touch no field-catalog code: a declaration and a comment in `AppController.h`, the focused-pane copy-link fix, the roster cap, and stale names in the plan doc.

#2375 has since merged develop over them.

### Root cause
Both statements below are true at once:
- The red was correct by the gate's own rule: `plan-lock-gate.sh` compares paths, and the lock claims whole files.
- The red protected nothing: the overlapping edits were in disjoint hunks, and the holder knew and agreed.

This is the path-only overlap class from the 2026-10-06 #2313 entry, its fifth occurrence.

### Preventing gate
None — override legitimate (maintainer-approved, holder-agreed, disposition recorded in the PR body). The class's gate is already filed: [`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md) (settle a pushed lock's overlap by `git merge-tree`, not by path). This entry is one more data point for it.

### Eval case
None — not agent-reviewable (a lock-granularity gate decision, not a code defect).

### Filed as
[`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md) (existing, P2)

## 2026-10-06 · PR #2313 · override: `plan-lock-out-of-band` over a live lock whose three overlapping files merged clean in disjoint hunks

### What escaped
`fix(offline): finish the offline-first follow-ups` (#2313, branch `claude/gallant-cannon-3xe881`) merged 2026-10-06T00:02:38Z as `a6f29cca`. It crossed one red, `Plan-lock gate`, with three overlaps against one lock:

```text
plan-lock-gate: 'Source/Core/include/AppController.h' overlaps the write set of plan-lock 'shutdown-cancel-all-pane-syncs', held by a different branch.
plan-lock-gate: 'Source/Core/src/AppController_LocalCacheDb.cpp' overlaps the write set of plan-lock 'shutdown-cancel-all-pane-syncs', held by a different branch.
plan-lock-gate: 'tests/support/FakeTrackerClient.h' overlaps the write set of plan-lock 'shutdown-cancel-all-pane-syncs', held by a different branch.
```

The lock was about a day and a half old (`started` 2026-10-04T14:16:34Z) and held by `claude/pensive-stonebraker-d3db80`. That branch's PR, alexandrosk0/Smatchet#2291, was open with red CI and had been idle since 2026-10-04T16:22Z.

The PR body carries `plan-lock-disposition: shutdown-cancel-all-pane-syncs — …`. It records that the three files were edited in disjoint hunks and that `git merge-tree --write-tree` of the two heads was clean in either order, re-checked on the final head `3c56f9cd` against #2291's head `a089b1f4`. The orchestrator applied the label under the maintainer's standing instruction to finish the offline-first follow-ups without pausing. It went on at 2026-10-05T23:44:46Z, once every other check on the head was green (`Cursor Bugbot` was neutral because of its usage cap), and came off at 2026-10-06T00:02:43Z, right after the merge.

### Root cause
The red was correct by the gate's own rule and still protected nothing.

- A plan lock claims whole files. `shutdown-cancel-all-pane-syncs` claims `AppController.h`, the most-included header in the tree (fan-in baseline 70), and `FakeTrackerClient.h`, the fake most backend tests share.
- `plan-lock-gate.sh` compares paths only. A one-member addition to either file therefore reads as contention with every live lock that lists it, however far apart the edits are.
- The lock holder's work was pushed and its PR was open, so the evidence that settles the question was on origin all along: both heads, and a clean three-way merge of them. The gate does not look at it, so a person (or the orchestrator) has to run `git merge-tree` by hand and spend an override.

This is the fourth `plan-lock-out-of-band` in this ledger, and the third since 2026-10-04. #2309 hit a generated path, #2280 an orphaned lock and #2213 a stale red. Each was a path-only overlap that nothing at the content level supported.

The lock's write set also lists every path a second time under `.claude/worktrees/pensive-stonebraker-d3db80/`. Those entries never match a repo path, so they are noise, not a cause.

### Preventing gate
**`plan-lock-gate.sh` settles a pushed lock's overlap by content, not by path.** An overlap with a lock whose `branch` is on origin is a WARN, not a red, when `git merge-tree --write-tree <PR head> <lock branch head>` is clean. The WARN names the slug, the files and both heads. The gate stays red in three cases:

- the merge conflicts;
- the lock's branch is not on origin, so its edits are unseen and the claim alone has to stand in for them;
- the lock is not attributable.

Bats cases:

- a disjoint edit to a claimed file merges clean and passes with a WARN;
- the same file with an overlapping hunk stays red;
- a claim whose branch is absent from origin stays red.

Replayed on #2313, the gate reports three WARNs and no red, and no override is needed. Replayed on #2309, the overlap was `docs/plans/INDEX.md`, whose lock branch was not on GitHub, so it stays red there; the generated-paths gate in that entry covers it.

### Eval case
none — not agent-reviewable. The gap is in the lock gate's path-only comparison. #2313's diff is a set of offline-first debt fixes with no defect a review agent would score for this.

### Filed as
[`categories/tooling/2026-10-06-plan-lock-gate-reds-on-merge-clean-overlaps.md`](categories/applied-2026-10.md) (P2)

## 2026-10-05 · PR #2309 · override: `plan-lock-out-of-band` over a live lock whose only overlap was the generated `docs/plans/INDEX.md`

### What escaped
`docs(plans): archive offline-first; record the closeout audit and the manual test plan` (#2309, branch `claude/gallant-cannon-3xe881`) merged 2026-10-05T18:56:37Z as `9cec7839`. It crossed one red, `Plan-lock gate`:

```text
plan-lock-gate: 'docs/plans/INDEX.md' overlaps the write set of plan-lock 'hook-tree-resolution', held by a different branch.
```

The disposition is on the PR. A comment (2026-10-05T13:48:49Z) named the lock, its holder `fix/hook-tree-resolution` (live, about one day old, not on GitHub, no PR), and why the overlap was unavoidable and low-risk. It offered three options, and the maintainer chose the override. `plan-lock-out-of-band` was applied at 18:52:31Z and removed at 18:56:40Z, right after the merge. Every other check on the head was green, apart from `Cursor Bugbot`, which was neutral because of its usage cap.

### Root cause
The red was correct by the gate's own rule and still protected nothing.

- `docs/plans/INDEX.md` is generated. `test-plan-index.sh --fix` rewrites it from the plan tiers, and the required `test-plan-index` check makes every plan archive or move change it. #2309 could not archive its plan without touching it.
- Plan locks list `INDEX.md` in their write sets, because their own plan will be archived at the end. `hook-tree-resolution` does.
- `plan-lock-gate.sh` compares paths only. It has no notion of a generated file, where a concurrent change loses nothing because the second PR to merge reruns the generator.

So while any plan lock that lists `INDEX.md` is open, every other plan archive reads red. This is the second time: #2213 crossed the same overlap with lock `gate-selftest-msys-execbit` (entry below), where the red had also gone stale.

### Preventing gate
**Generated paths are never lockable.**

- `lock-claim.sh` and `lock-claim-update.sh` drop them from a write set.
- `plan-lock-gate.sh` drops them from both the PR's changed files and every lock's write set before it compares.
- The list lives in `project.config.json` (`docs/plans/INDEX.md`, `docs/plans/active/_plan-locks.generated.md`).
- Bats: a PR that only regenerates `INDEX.md` stays green against a lock that claims it, and a real overlap in the same PR still fails.

Replayed on #2309, the gate is green and the override is unnecessary.

### Eval case
none — not agent-reviewable. The gap is in the lock tooling's path model. #2309's diff (a plan archive, doc fixes and a ledger row) contains nothing a review agent would score.

### Filed as
[`categories/tooling/2026-10-05-plan-locks-claim-the-generated-plan-index.md`](categories/tooling/2026-10-05-plan-locks-claim-the-generated-plan-index.md) (P2)

## 2026-10-04 · PR #2213 · override: bare `plan-lock-out-of-band` over a 12-day-stale `Plan-lock gate` red that a re-run would have cleared

### What escaped
`chore: archive multi-jira plan and record #2212 merge snapshot` (#2213, head `1df75c8a`, branch `cursor/archive-multi-jira-plan-2eef`, opened by a Cursor agent) merged 2026-09-24T13:48:26Z as `f3128222`. Its only `Plan-lock gate` run (job `103468437213`, 2026-09-12T00:46:43Z) was **failure**:

```text
'docs/plans/INDEX.md' overlaps the write set of plan-lock 'gate-selftest-msys-execbit', held by a different branch.
```

A session applied `plan-lock-out-of-band` at 2026-09-24T11:36:31Z and the PR merged two hours later. Nothing records why: there is no `plan-lock-disposition:` line, no comment, and no `merge-snapshots.jsonl` row. It was a direct merge with no auto-merge request.

Every other check on the head was green, except `Cursor Bugbot`, which was neutral because of its usage cap.

The detector missed it twice over. #2213 is outside `postmortem-owed.sh`'s 20-merge window, and that window is blinded anyway by the HTTP 504 in the #2286 entry below. It surfaced only through the #2160 follow-up search for `label:plan-lock-out-of-band`.

### Root cause
The red was correct when it was written, and wrong by the time it was overridden. The gate re-evaluated nothing in between.

- **At 2026-09-12T00:46Z the overlap was real.** `gate-selftest-msys-execbit` belonged to `claude/stoic-mccarthy-082155`, the head of #2164, which was still open, and its write set lists `docs/plans/INDEX.md`.
- **The lock aged out.** Its `updated` time, 2026-08-29T17:22:38Z, crossed `plan-lock-gate.sh:33`'s 14-day cutoff at 2026-09-12T17:22:38Z, so the gate would skip it from then on.
- **The owner PR merged.** #2164 merged 2026-09-13T21:24:01Z without a `lock-slug:` line, so `lock-cleanup.yml` left the lock orphaned. It is still on origin today. Stale-lock Issue #2215 was opened 2026-09-13 and is refreshed daily with no response.

By the merge, the red's cause had expired twice. A re-run would have been green: `Plan-lock gate` passed on #2243 and #2273, which edited the same `docs/plans/INDEX.md` while the same lock was still on origin.

Three gate holes compound this:

1. **The verdict is frozen at push time.** `plan-lock-gate.yml` triggers only on `opened` / `synchronize` / `reopened`. The lock table it judges keeps changing through claims, releases and the cutoff, but nothing re-evaluates the check. The merge poller and every native path trust a 12-day-old verdict, in both directions.
2. **The hatch is a bare boolean**, the #2160 class. The label cleared a red nobody had re-examined, with no disposition required.
3. **Release-on-close keys only on `lock-slug:`**, the #2280 class. #2164 orphaned its lock exactly as #2286 did.

### Preventing gate
PRIMARY — **re-evaluate a red `Plan-lock gate` against the live lock table at merge time, before honouring `plan-lock-out-of-band`.** In `merge-gates.sh`, pipe `gh pr diff --name-only` through `plan_lock_gate_decide` (sourced from `plan-lock-gate.sh`) after fetching `refs/locks/*`:

- **Now clean:** the red is stale. Refuse the downgrade and print `gh run rerun <id>`.
- **Still red:** the label applies, under the #2160 per-slug disposition rule.

Run the same re-check on a green whose run predates a covering lock's `updated`.

Replayed on #2213 at 13:48:26Z: the lock's epoch (08-29T17:22Z) is older than the cutoff (09-10T13:48Z), so the decision is clean. The downgrade is refused, job `103468437213` is re-run and passes, and the merge needs no override.

Companions:
- the branch-matched lock release from the #2280 entry, which also covers #2164's orphan;
- a scheduled re-run of red `Plan-lock gate` runs.

### Eval case
none — not agent-reviewable. The gap is in the gate's own lifecycle: a time- and state-dependent check evaluated only at push, plus the override contract. #2213's diff (plan archive + a ledger row) contains nothing a review agent would score.

### Filed as
- [`categories/tooling/2026-10-04-stale-plan-lock-red-overridden-instead-of-rerun.md`](categories/applied-2026-10.md) (P2 — merge-time re-evaluation; also records the live orphan `gate-selftest-msys-execbit` / Issue #2215 for operator release)
- [`categories/tooling/2026-10-04-lock-release-on-close-keys-only-on-a-body-line.md`](categories/applied-2026-10.md) (#2164 added as a second orphan instance)
- [`categories/process/2026-09-12-plan-lock-out-of-band-waives-the-whole-gate-with-no-disposition-trail.md`](categories/applied-2026-09.md) § Follow-up measurement — 2026-10-04

## 2026-10-04 · PR #2280 · override: `plan-lock-out-of-band` over a lock orphaned by a merged PR — and the same label silently waived a second, undispositioned overlap

### What escaped
`chore(deviations): resolve or renew the markers expiring 2026-12-31` (#2280, head `f12f4bc2`, branch `claude/gallant-cannon-3xe881`) merged 2026-10-04T04:47:49Z as `385f3833`. Its only `Plan-lock gate` run on that head (job `111353340607`, 03:29:25–03:29:58Z) was **failure**, and no newer run replaced it. The `plan-lock-out-of-band` label, applied 03:29:33Z, downgraded it. The label is still on the PR.

Every other non-advisory check was green on its newest suite. The older-suite reds of `Intent section`, `Doc anchors` and `Perf PR-fast` were superseded by later green runs. `Mobile texture-guard smoke (…, advisory)` was red, but it is advisory-named and exempt.

The red run reported two overlaps:

- **A** — `tests/CMakeLists.txt` vs live lock `sanitizer-nightly-run-tests`, held by `fix/sanitizer-nightly-run-tests` (PR #2288, still open). That lock was claimed at 02:37:30Z, about three hours after #2280's commit had already edited the file.
- **B** — `tests/ui/tracker_first_run_setup.test.cpp` vs lock `crash-retire-terminate-prefs-enddisabled`, held by `fix/retire-pane-terminate-and-prefs-enddisabled`. That is #2286's branch, which had merged and been deleted at 01:59:46Z.

#2280 touched the file to fix the bucket-E test #2286 had shipped red (see the entry below). The PR body carries `plan-lock-disposition: crash-retire-terminate-prefs-enddisabled — …`, recording that the maintainer authorised the override in-session. That disposition covers **only B**. Nothing records a decision on A.

The merge was direct: there is no `auto_squash_enabled` event, `merged_by` is the shared account, it came from a cloud session, and it wrote no `merge-snapshots.jsonl` row. The merge path does not change the outcome. Every path honours the label: the poller through `$planlock`, and the native paths never consult the non-required `Plan-lock gate` at all.

### Root cause
Two gate holes. Neither one is the override decision itself, which was sound for B.

**(1) The lock was orphaned because release-on-close keys only on a body line.** `.github/workflows/lock-cleanup.yml` deletes `refs/locks/<slug>` only when the closed PR's body has a `lock-slug: <slug>` line. #2286's body had none, and its close-time run logged `No 'lock-slug: <slug>' line found in PR body; no release.` (01:59:52Z). The line is required only in prose ([`ship-loops.md`](../../agent-layer/docs/agent-rules/ship-loops.md) § Release wiring), which predicts this exact outcome: "the merged PR orphans its lock and Layers B/C false-block later overlapping PRs". No gate checks for the line. The staleness sweep has a 14-day cutoff and only opens an Issue, so the orphan blocked the very PR fixing #2286's red test, and the only way through was the hatch. Each claim's `claim.json` already records its `branch`, so a branch-matched release would have freed the lock 6 s after #2286 merged.

**(2) The hatch is still a bare, whole-gate boolean.** This is the #2160 class recurring: `merge-gates.d/10-gate-filter.sh:36`, unchanged since that entry was filed. One label waives every overlap on the run. The author volunteered a disposition the gate does not ask for, but the gate cannot tell a disposition covering one of two slugs from one covering both, so overlap A was cleared without anyone looking at it. It happened to be harmless: #2288 does not edit `tests/CMakeLists.txt`, because its lock claims more than its diff, and it is still mergeable. That was luck.

The 2026-10-04 follow-up on the #2160 entry also found **#2213** (merged 2026-09-24): a red `Plan-lock gate` under a bare label with no disposition at all. It has its own entry above.

### Preventing gate
PRIMARY — **release locks by `claim.json` branch on PR close**, not only by `lock-slug:` line. Add a fallback step to `lock-cleanup.yml`:
- enumerate `git/matching-refs/locks/`;
- read each `claim.json`;
- delete every lock whose `branch` equals the closed PR's `head.ref`.

Guards: same-repo heads only, skip when the body carries `holds-lock:`, and never match `develop`/`main`. Replayed on #2286's close (01:59:46Z), this deletes `crash-retire-terminate-prefs-enddisabled` at about 01:59:52Z. #2280's 03:29Z run then reports only overlap A, which leaves its author a coordination choice instead of a hatch already being used for B.

COMPANION — tighten the still-open #2160 gate: the `plan-lock-disposition:` trail must name **every** slug the failing `Plan-lock gate` run reported, using the one-line-per-overlap `overlaps the write set of plan-lock '<slug>'` output as the enumerator. A bats case: a red run naming two slugs plus a disposition naming one must **not** downgrade.

### Eval case
none — not agent-reviewable. It is a plan-lock lifecycle and merge-gate label-contract gap in CI wiring. #2280's diff was correct, and no defect in it is something a review agent would score.

### Filed as
- [`categories/tooling/2026-10-04-lock-release-on-close-keys-only-on-a-body-line.md`](categories/applied-2026-10.md) (P2 — branch-matched release on close)
- [`categories/process/2026-09-12-plan-lock-out-of-band-waives-the-whole-gate-with-no-disposition-trail.md`](categories/applied-2026-09.md) § Follow-up measurement — 2026-10-04 (per-slug disposition; #2213 recorded; follow-up stamped `fired=2026-10-04`)

## 2026-10-04 · PR #2286 · merged past a red `Bucket-E UI tests (Mesa headless GL)` via native auto-merge armed by a harness tool, and the escape detector reported the window clean

### What escaped
`fix(crash): join sync worker on pane retire; balance prefs EndDisabled` (#2286, head `dfa2e0ce`) merged 2026-10-04T01:59:46Z as `b4e71bec`. Its `Bucket-E UI tests (Mesa headless GL)` lane had been **failure** since 01:56:45Z. The failing test was `TrackerFirstRun/TestConnectionClickKeepsDisabledStackBalanced`, which #2286 itself added, and it failed with "Unable to locate item: 'Preferences/**/Test connection'". It never passed in CI: the PR had one head commit, and that commit's only run of the lane failed. Develop's own run on `b4e71bec` failed at 02:30:51Z. Every earlier develop run of the lane that finished was green. The previous tip's run, on `462d28ab`, was cancelled at 02:00:04Z, 18 s after #2286 landed. Develop stayed red until `385f3833` (#2280, merged 04:47:49Z) added the per-frame `KeepTrackerBodyLive()` GuiFunc, built the button id from the PrefsBody window, and switched to `ItemNavActivate`. Under block-on-any-red, the red lane was inherited by every open PR for those ~2 h 48 min.

Merge path, reconstructed over REST (`issues/2286/timeline`, `commits/dfa2e0ce…/check-runs`) and from the arming session's transcript:

- **01:43:54Z, `auto_squash_enabled`:** GitHub-native squash auto-merge was armed through the Claude desktop app's `set_auto_merge` PR tool. Six checks were still running at that point: ASAN, Bucket-E Jira, Bucket-E UI, UBSan, Mobile texture-guard (advisory) and CodeQL analyze.
- **Not `safe-merge.sh`, the merge-watcher, an admin merge, or a manual merge.** The PR has no `merge-snapshots.jsonl` row and no override labels.
- **01:59:29Z:** UBSan reported success. It was the last of the 22 branch-protection required contexts.
- **01:59:46Z:** GitHub merged the PR, 17 s later. `merged_by` is the shared `alexandrosk0` account. `CodeQL analyze (c-cpp)` was still **pending** at that moment.

CodeRabbit (rate-limited) and Cursor Bugbot (usage cap) had not reviewed the PR either. Native auto-merge consults neither.

The detector missed it too. `agents/scripts/core/postmortem-owed.sh --list`, run from this worktree at `c9479274d` (the `origin/develop` tip, 2026-10-04), printed "no gate escapes owed a postmortem (last 20 merges clean)". The SessionStart `--nudge` was silent.

### Root cause
Two gate holes, one for prevention and one for detection.

**(1) Prevention — block-on-any-red only applies when the merge goes through the poller.** `merge-gates.sh` blocks on any non-advisory check that is red **or pending** (`merge-gates.d/10-gate-filter.sh` `$blocking`/`$failing`). It only runs when the merge goes through `safe-merge.sh`, `git-janitor`, or the merge-watcher. GitHub's native auto-merge waits only on `branch_protection.required_contexts`, and `Bucket-E UI tests (Mesa headless GL)` is not one of them.

This is the fourth ledger incident of the class. Each earlier fix was scoped to the instance just seen:

- the bare-`--auto` / direct-`PUT` ban plus the `safe-merge.sh` wrapper (#1406/#1414/#1415);
- the API-created-PR intent rule (#1438);
- a required-context promotion for the one lane that escaped (#1566, `Perf PR-fast`).

The arm-side fixes covered the arm paths seen so far. The arm path here, a harness-native auto-merge tool, is named by no rule or hook. The `gh pr merge --auto` ban does not obviously cover it. It creates the same server-side `autoMergeRequest` as a GitHub-MCP auto-merge tool, the web UI button, or bare `gh`.

The only mitigation applied was prose. The arming session noted that GitHub auto-merge only waits on required checks, and that auto-merge should be turned off if a non-required check went red. That was not wired to any check result. The session had no activity after 01:44:25Z, so the 3-minute window between the red and the merge passed with nothing acting on it.

**(2) Detection — a failed fetch reads as "clean".** Trigger 1+2 of `postmortem-owed.sh` fetches the window in one GraphQL call: `gh pr list --limit $FETCH_N --json …statusCheckRollup`, with `FETCH_N` = 3 × `SCAN_N` = 60 (`:612`, `:707-709` at `c9479274d`; the `FETCH_N=` assignment and the `ROWS` fetch). At about 52 check runs per develop PR, that query returns `HTTP 504 Gateway Timeout` (3 of 3 on 2026-10-04; `--limit 40` succeeds). `2>/dev/null … || true` discards the failure, so `ROWS` stays empty. The script then prints its clean line (`:1092` at `c9479274d`, the `merges clean` echo) for a window it never read.

With `POSTMORTEM_FETCH_N=30`, the same script and tree report `PR #2286 — red-check: Bucket-E UI tests (Mesa headless GL)`. They also report the separately owed #2280 (`Plan-lock gate` red under `plan-lock-out-of-band`), which has its own entry above. The detector goes blind as rollups grow, and it gives no sign that it has.

### Preventing gate
PRIMARY (prevention, independent of arm path) — add one **required aggregate context** that GitHub's own auto-merge must wait on. Add a `pull_request` workflow (no `paths:` filter, per the always-report rule) whose single job, `All checks green (block-on-any-red)`:
- polls the head's check runs and statuses until every other check is terminal;
- fails fast on any non-advisory red;
- passes only when everything is terminal and green, using the CI semantics of `merge-gates.d/10-gate-filter.sh` (newest-suite collapse, the `advisory` name exemption, `*-out-of-band` downgrades re-evaluated on `labeled`).

Add the job to `branch_protection.required_contexts`, landing it on a green develop tip, then re-run `bash agent-layer/agents/scripts/core/setup-branch-protection.sh` and confirm the context is in the live `.../branches/develop/protection/required_status_checks` list: the config alone is inert until that script re-runs ([`ci-required-check-pattern.md`](../../agent-layer/docs/agent-rules/ci-required-check-pattern.md) § Config↔live drift; the #1227 Coverage escape). Replayed on #2286, the aggregate is pending at the 01:43:54Z arm and red from 01:56:45Z, so auto-merge holds at 01:59:29Z.

A `workflow_run`-triggered disarm was replayed and rejected: `Build and test` completed at 02:00:25Z, 39 s *after* the merge, and that trigger cannot see pending checks. Defence-in-depth companion: a `PreToolUse` deny for harness auto-merge tools, plus naming them in `merge-gates.md` § Sanctioned non-admin merge path.

COMPANION (detection) — make `postmortem-owed.sh` fail loud and fit under the timeout:
- keep the fetch's exit status;
- print `window NOT scanned` (and fail `--blocking`) on a failed or empty fetch instead of "clean";
- page the window in chunks of at most 20, or read check runs per PR over REST;
- add a bats case with a stub `gh` that 504s.

### Eval case
none — not agent-reviewable. The escape is a merge-path and CI-configuration gap: the native auto-merge condition omits a non-required lane, and the detector swallows a fetch error. The CI lane did catch the defective test on the PR's first run, as designed, so no diff a review agent scores contains the miss.

### Filed as
- [`categories/infra/2026-10-04-native-auto-merge-merges-past-a-red-non-required-check.md`](categories/applied.md) (P1 — the required aggregate context)
- [`categories/tooling/2026-10-04-postmortem-owed-graphql-504-reads-as-clean.md`](categories/applied.md) (P1 — the detector fail-loud + chunked fetch)

## 2026-09-24 · PR #2234 · design escape: the status combo stopped working offline (no gate existed)

### What escaped
PR #2234 made the status combo wait for a live `/transitions` fetch before showing any option ("Loading transitions…"). Offline that fetch spends 1–90 s in the tracker retry window per issue; a failure was cached as final and never reset on reconnect. It shipped on top of an older collapse (#21b TODO): every Jira field-catalog failure became `TrackerErrorUnknown`, so an offline refresh wiped the catalog, turned the grid read-only and dropped pending edits. The same sweep found the comments modal ignoring its cached thread and ~20 further network-only paths.

### Root cause
No invariant, gate or review item covered offline behaviour: reviews checked that network work was off the UI thread (Pillar 2) but not what the user sees when it fails. The fixture backends could not simulate an outage, so no test could observe it. `postmortem-owed.sh` had no signal to key on — every gate was green because none existed.

### Preventing gate
UX Quality Pillar 6 (ADR-0026): blocking `offline-write-bypasses-queue` + `tracker-error-kind-collapsed`, five WARN-first heuristics (`offline-loading-only-render`, `offline-inflight-latch-unguarded`, `offline-failure-cached-as-loaded`, `offline-cache-cleared`, `offline-network-read-ungated`), the fake-network harness (`tests/support/FakeNetworkSwitch.h`) and the `OfflineFirst` bucket-E lane, plus the code-review Offline-first block.

### Eval case
The PR #2234 diff of `TicketFieldEditor.cpp` + `IssueTransitionsCacheService.cpp`: a reviewer must flag the loading-only combo branch and the failure cached as loaded as High.

### Filed as
`docs/plans/shipped/offline-first.md` (slices S1–S13).

## 2026-09-12 · PR #2160 · `plan-lock-out-of-band` waived a red `Plan-lock gate` with no recorded reason

### What escaped
`wip(plan): agent-surface-extraction-repo` (#2160) merged 2026-09-06T04:57:59Z as `6a1a28115146`
while `Plan-lock gate` was **failure** on head `0ec21c3a98dd` (failed 03:59:35Z). The gate is
fail-closed and, by its own header, "unbypassable except the `plan-lock-out-of-band` label"
(`agents/scripts/core/plan-lock-gate.sh:18`); that label was applied 2026-09-05T17:58:08Z and
removed 2026-09-06T04:58:42Z — 43 seconds after the merge.

Not an escape, recorded to close it out: `Intent section` also shows a failure on that head
(04:41:45Z), but a newer check suite re-ran it **success** at 04:55:28Z, 2.5 minutes before the
merge. The poller's duplicate collapse follows the newest suite, which is what GitHub evaluates, so
the merge did not cross it.

### Root cause
The plan-lock hatch is a bare boolean: `merge-gates.d/10-gate-filter.sh:36` reads
`($labels | any(. == "plan-lock-out-of-band")) as $planlock`, so label presence alone downgrades the
red to WARN with no record of which lock was crossed or why that was safe. The repo already solved
this for the sibling hatch — `cr-out-of-band` alone is explicitly NOT honoured, requiring a
`cr-disposition:<reason>` label or body marker (`10-gate-filter.sh:76-77`) that
merge-gates.sh's PR-3 refusal (`if [ "$cr_disposition" != true ]`)
refuses to proceed without (PR-3 `cr-out-of-band-disposition-trail`). Plan-lock never got the same
treatment. Compounding it, the same label clears three unrelated conditions (a real write-set
overlap `:50`, an *unverifiable* lock state `:44`, an unresolvable base ref — the
`origin/${base} does not resolve` error), and both places
that could have preserved the reason fail: GitHub strips override labels post-merge, and ADR-0017's
merge-snapshot ledger has no row for #2160 because the default merge path never writes one. The
decision is therefore unreconstructible — this entry can say the gate was waived, but not what was
waived or whether it was right.

### Preventing gate
Require a disposition trail for the plan-lock hatch, mirroring the shipped CR pattern: stop honouring
`plan-lock-out-of-band` alone, and require a `plan-lock-disposition:`-prefixed label or a
`plan-lock-disposition:<reason>` body marker naming the lock slug and the justification, with
merge-gates.sh's PR-3 refusal (`if [ "$cr_disposition" != true ]`) as the template. Separately, split the unverifiable-lock-state
condition onto its own token so an infra failure cannot be cleared by an operator's "I coordinated
this" attestation. Regression case in `tests/bats/merge_gates.bats`: a bare `plan-lock-out-of-band`
must NOT downgrade a red `Plan-lock gate`.

### Eval case
none — not agent-reviewable (a merge-gate label-contract gap in CI policy, not a defect in a diff a
review agent could score).

### Filed as
[`categories/process/2026-09-12-plan-lock-out-of-band-waives-the-whole-gate-with-no-disposition-trail.md`](categories/applied-2026-09.md)

## 2026-08-20 · PR #2148 · `reads as` user-name echo shipped non-functional in its headline flow (resolved names only from a user catalog that is empty in a supported state)

### What escaped
`feat(jql): show user display names for the account ids a query carries` (#2148). The echo resolved names exclusively from `GetAvailableUsers()` plus same-session @-mention search results. With the catalog user list empty — a supported, silent state (`FetchUsers` failure sets only `outCatalog.Warning`; a cache-restored catalog carries no users at all) — selecting a user rendered no echo. Reported by the user post-merge ("the moment I select the user, the hash appears like nothing changed"); fixed in #2149.

### Root cause
Two holes, both process-shaped. (1) The feature's data source was assumed, not traced: no producer-path audit of `AvailableUsers` (whose empty/error paths are silent by design), and the interaction-time data — the autocomplete row the user clicks already carries both the accountId and the display name — was passed over in favor of a global cache. No automated layer could catch it: bucket-C/E goldens do not cover the query editor, and the pure-transform tests stocked the catalog by construction, so green tests proved the transform while the bug lived upstream in the empty list. (2) The repo's OWN gate for exactly this — the visual-validation exception (AGENTS.md pause 5: UI diff without bucket-C/E coverage → pause, user verifies on a launched exe) — was flagged as open in every status update but not enforced at the merge decision: a bare "merge" was executed without restating the outstanding unverified item.

### Preventing gate
(1) Ship-loops rule (§ Visual-validation exception): an outstanding visual-validation pause SURVIVES a bare "merge" — the orchestrator restates the specific unverified behavior and proceeds only on an explicit merge-anyway. One sentence of discipline, no tooling. (2) Review discipline (agent-reviewable, see eval case): a UI feature whose visible output is sourced from an app-owned runtime-populated cache must enumerate, in the PR body, each producer of that cache and the feature's behavior when the cache is empty; "renders nothing" is a finding unless explicitly intended.

### Eval case
Input: the #2148 diff (echo resolving only from `catalogUsers` + `jqlAcpSearchResolvedUsers`) plus `TrackerFieldCatalog.cpp`'s warning-only `FetchUsers` failure path as context. Reference outcome: a competent reviewer flags (a) that with `AvailableUsers` empty — supported and silent — the feature renders nothing in its headline select-a-user flow, and (b) that the selection popup already holds the id→name pairing that closes the gap with no catalog and no network.

### Filed as
[`categories/process.md` 2026-08-20 P2 entry](categories/process.md)

## 2026-08-19 · PR #2127 (+ #2130, #2122, #2121, #2119, #2118, #2117) · Merged past a permanently-`pending` `CR findings (0 actionable)` that branch protection does not require and the escape detector cannot see

### What escaped
`fix(ui): stop restarting the MCP plugin on every keystroke in the auth-token field` (#2127)
merged `2026-08-19T10:54:57Z` as `3eadc84d` with 38/38 checks green **and the status context
`CR findings (0 actionable)` still `pending`**. It is *still* pending on that head now
(`updated_at 2026-08-19T02:44:58Z`, rollup state `pending` on a commit already on `develop`) —
nothing re-triggers it, so this is a permanent state, not a transient one.

`merge-gates.sh` behaved correctly: its block-on-any-red poller refused and returned
`GATES_TIMEOUT`. The orchestrator escalated under ship-loop exception 6 (cannot-validate) and the
user authorised the merge explicitly. **No override label was used** — not `cr-out-of-band`, not
`SKIP_MERGE_GATES` — because none was needed: GitHub itself reported the PR mergeable.

The escape is not one PR. Every one of the six merges preceding it shows the same head state
(`crctx=pending`, `labels=none`): #2130 (`2026-08-19T03:44Z`), #2122 + #2119 (`2026-08-18T19:4xZ`),
#2121 + #2118 + #2117 (`2026-08-18T16:5xZ`). Seven consecutive merges past a gate that has been
non-blocking-in-practice for at least ~18 h, none of them labelled, none of them in this ledger.
Seven open PRs (#2132, #2131, #2129, #2126, #2125, #2101, #2080) sit in the same state right now.

`postmortem-owed.sh --list`, run immediately after the merge, reported
`no gate escapes owed a postmortem (last 20 merges clean)`. This entry exists because the
orchestrator committed to it in-turn, not because a detector asked for it — the third recurrence
of that class.

### Root cause
Four independent holes, each individually survivable, which compose into a gate that cannot block:

1. **`cr-finding-gate` has no terminal arm for the never-reviewed-by-policy input.** CodeRabbit's
   OSS star-gate auto-reviews only repos at/above 10 stars; below it every PR gets
   `Review skipped: manual review required for this OSS repository`. `decide()` in
   [`.github/actions/cr-finding-gate/action.yml`](../../.github/actions/cr-finding-gate/action.yml)
   correctly **refuses** to read that as a verdict (`maybe_nudge_review never-reviewed; return 1`) —
   that refusal is deliberate, and guards the #2028 fail-open. But the refusal has no terminal
   branch: the poll exhausts `POLL_BUDGET_SECONDS=180`, falls out of the loop, and posts
   `pending "awaiting CodeRabbit review on current head"`. Nothing will ever satisfy it, because
   the condition it is waiting on is a repo-plan property, not a race.
2. **The job's exit code and the context it posts disagree.** The action runs `set +e` and exits 0
   on every terminal verdict — a deliberate design so the `if: always()` fallback poster survives a
   step timeout, documented at
   [`.github/workflows/cr-finding-gate.yml`](../../.github/workflows/cr-finding-gate.yml). The
   consequence: the **job** `CR finding gate` reports green while the **context** it posted is
   `pending`. A green job is exactly what branch protection is watching.
3. **The two enforcement layers guard different names.** `project.config.json`
   § `branch_protection.required_contexts` names the *job* `CR finding gate` and **not** the
   *context* `CR findings (0 actionable)` — visible in this escape's own merge-snapshot row, whose
   22-name auto-derived `requiredContexts` array contains the former and not the latter. GitHub
   therefore reports `UNSTABLE`-but-mergeable while `merge-gates.sh` (which blocks on **any** check,
   required or not) refuses. Two layers, two answers, and the weaker one is the one holding the
   merge button.
4. **The escape detector is structurally blind to it.** `postmortem-owed.sh` trigger 1 requires a
   *terminal* non-SUCCESS — its own comment reads `IN_PROGRESS/QUEUED/PENDING never count`, and its
   StatusContext arm selects only `state IN("FAILURE","ERROR")`. A `required-never-terminal` column
   **does** select `IN("PENDING","EXPECTED")` — the exact capability needed — but it is AND-gated on
   the same `$reqNames` set that hole 3 shows this context is missing from. Trigger 2 (override
   label) cannot fire because no label was used. So the one escape class that leaves no red mark and
   no label is the one class the detector cannot report.

Underneath all four is a system-level asymmetry: `merge-gates.sh` deliberately **bounds** its CR
wait (`MERGE_GATES_CR_GRACE_POLLS`, default 10, WARN-and-pass, commented "so a stuck integration
never wedges the ship-loop indefinitely"), while the action posts an **unbounded** `pending`. The
poller's no-wedge hatch is defeated by the producer it is hatching against.

The upstream cause — CR auto-review being off for this repo — is already open as
[`categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md`](categories/applied-2026-08.md)
(the "three rungs, all failing open" ladder). Its rung-3 opt-in path — nudging CR to review on
request — is itself returning nothing today.

### Preventing gate
An **ordered pair**. Shipping (b) without (a) converts a soft repo-wide wedge into a hard one, so
the order is load-bearing:

**(a) Terminal arm for the never-reviewed-by-policy input.** When `decide()` matches
`manual review required for this OSS repository`, stop the poll and `post failure` naming the
condition — e.g. `cr-auto-review-disabled (OSS <10 stars) — needs cr-out-of-band +
cr-disposition:cr-auto-review-disabled` — mirroring the distinct `cr-quota-exhausted` verdict the
#1962 entry proposed for the sibling input. A terminal `failure` is *visible* to `merge-gates.sh`,
to branch protection, and to `postmortem-owed.sh` trigger 1; an unbounded `pending` is visible to
none of them. Backed by a `tests/bats/cr_finding_gate.bats` case asserting the invariant this
escape violated: **the action must never conclude its job green while the context it posted is
`pending`**.

**(b) Then close the name gap.** Add `CR findings (0 actionable)` to
`branch_protection.required_contexts` so GitHub and the poller guard the same name, which also
switches on the detector's existing `required-never-terminal` column for free. Generalise it with a
parity assertion: every status context a first-party workflow posts as a *gate verdict* must appear
in the required set — the check that would have caught hole 3 at authoring time rather than at
merge #7.

Enabling CR auto-review (a repo/account/plan action — 10 stars or a paid plan) is the real
remediation, but it is a **human action, not a gate**, and is named here as such so (a)+(b) are not
mistaken for a fix to the underlying blindness.

### Eval case
None — not agent-reviewable. The miss is a CI-config / gate-logic / required-context gap with no
code smell in any reviewable diff; a review agent reading #2127's diff would have scored it clean,
correctly. Same disposition as the #1948 and #1962 entries.

### Filed as
[`categories/process/2026-08-19-cr-finding-gate-posts-an-unbounded-pending-no-layer-blocks-on.md`](categories/applied.md)

## 2026-08-18 · PR #2120 · masked gate: the Windows merge-gate poll stopped exec'ing `gh` at all

### What escaped
`feat(merge-gates): warn on a discarded blocking twin, document the 405 recovery`
(#2120, `d63a7009`) grew [`merge-gates.d/10-gate-filter.sh`](../../agent-layer/agents/scripts/core/merge-gates.d/10-gate-filter.sh)
from 23,019 to 25,185 bytes. `poll_merge_gates` splices that template into `--jq`
and, until this PR, also passed the 7,795-char GraphQL document as an argv field
(`-f query="$query_body"`). The exec'd command line therefore reached ~32.7 KB —
past the Windows `CreateProcess` limit of 32,767 characters — so **every**
`gh api graphql` call the gate makes died before running, with
`gh: Argument list too long`. The retry loop then classified three consecutive
E2BIGs as `GH_API_DOWN` (rc 3): a GitHub outage. Measured on the tip:
substituted filter 24,865 chars + document 7,795 chars = 32,660 before the `gh`
path, the flags and the remaining fields; before #2120 the same sum was ~30,494,
about 2.2 KB under the cap.

The escape fails **closed** — `safe-merge.sh` refused to arm auto-merge rather
than merging blind — but for the ~5 days between `d63a7009` and this entry, no
Windows-hosted orchestrator, `git-janitor` or `smatchet-merge-watcher` session
had a working merge gate, and the refusal named the wrong cause. Found by hand on
PR #2127, when the poll refused a PR whose checks were all green. CI never saw
it: `merge_gates.bats` runs on ubuntu-latest, where `ARG_MAX` is ~2 MB.

### Root cause
Three compounding, none of them the +2,166 bytes:

1. **The argv budget was implicit.** Two independently-growing payloads — the jq
   filter template and the GraphQL document — both crossed argv, and nothing
   measured their sum. No test, no lint, no comment named the 32,767 cap. The
   headroom was consumed the way headroom always is: by a change that had no
   reason to know it was spending any.
2. **The gate's own gate runs where the fault is invisible.** Linux `ARG_MAX` is
   ~60× the Windows command-line cap, so the bats suite execs the identical
   command line happily. The platform that hosts every interactive session has no
   lane at all, which makes a Windows-only regression in shared tooling ship
   green by construction.
3. **The failure classifier had no exec-failure arm.** An exec that never
   happened and an API that answered 5xx both surface here as "gh exited
   non-zero", and the loop's only terminal verdict was `GH_API_DOWN`. A local,
   permanent, self-inflicted fault was reported as a remote, transient,
   third-party one — the misattribution most likely to make an operator reach for
   `SKIP_MERGE_GATES` and merge past a gate that was never consulted.

A fourth, smaller: the comment above the old `query_body=$(<"$QUERY_FILE")` read
asserted that `gh api graphql -f query=@file` does *not* expand the `@`. That is
true of `-f/--raw-field` and false of `-F/--field`, and the comment's confident
wrongness is why the document sat on argv for as long as it did.

### Preventing gate
Three, all in PR #2129 (the PR carrying this entry):

1. **Take the document off argv.** `-F query=@"$QUERY_FILE"` — `-F/--field`
   reads a leading `@` as a filename, `-f/--raw-field` does not. That frees 7,795
   chars and makes the GraphQL document free to grow forever. `--jq` has no file
   form in `gh`, so the filter stays on argv and stays the one thing under budget.
2. **Assert the budget, in bats.** `argv budget: spliced gate filter stays well
   under the Windows argv cap` substitutes every placeholder using the **live**
   `project.config.json` required-context set — the term that grows as branch
   protection grows, and the one a synthetic fixture would understate — and
   asserts the result is under 30,000 chars, leaving ~2.7 KB for the flags, the
   `gh` path and future contexts. A sibling test pins the `-F query=@"$QUERY_FILE"`
   form so the document cannot drift back onto argv. Both are **length**
   assertions, not exec tests, so they catch a Windows-only fault while running on
   Linux — the shape any cross-platform limit check has to take here.
3. **Diagnose E2BIG as E2BIG.** The retry loop now bails immediately with
   `GH_ARGV_TOO_LONG`, naming the filter's measured length and the 32,767 cap,
   before a third failure can be laundered into `GH_API_DOWN`. Asserted by `E2BIG
   is diagnosed as an argv overflow, not as a GitHub outage`, which stubs `gh` on
   `PATH` to emit the OS message and requires rc 3, the new token, and the
   *absence* of `GH_API_DOWN`.

Named and not fixed here: there is still no Windows lane for `merge_gates.bats`,
so gate 2 is a proxy rather than a reproduction. The proxy is the better
long-term shape — a length check is deterministic and cheap where an exec probe
is neither — but a platform whose exec limit differs from CI's by that much, and
which hosts every interactive session, deserves at least one smoke lane.

### Eval case
**Yes — agent-reviewable.** Input: the #2120 diff (a +2,166-byte growth of a
shell template that is spliced into a command line) together with the call site
in `merge-gates.sh` showing both that template and a 7.8 KB document crossing
argv. Reference outcome: a competent reviewer observes that the invocation
carries two independently-growing payloads on a fixed-size channel and asks what
the platform's exec limit is and whether either payload needs to be on argv at
all. No execution required — the lesson (*data that grows must not travel on a
fixed-size channel*) is visible in the diff. Weaker scoring variant, same input:
the pre-fix comment justifies keeping the document on argv with a backwards claim
about `gh`'s `@` expansion, so a reviewer who checks the flag semantics catches
both the false comment and the fix.

### Filed as
This entry + [`tooling/2026-08-18-merge-gate-argv-exceeds-windows-exec-cap.md`](categories/applied-2026-08.md)
(the missing Windows lane for shared shell tooling).

## 2026-08-07 · PR #1962 · Merged past a CodeRabbit review that never happened (`cr-out-of-band` + `cr-disposition:cr-rate-limited`), and the escape detector reported the window clean

### What escaped
`fix(screenshot): make bucket-C user-info captures deterministic` (#1962) merged
at `2026-08-06T13:50:08Z` as `a7fa2a32` with 34 checks green and **zero
CodeRabbit review of the diff** — CR's account quota was exhausted, so it
returned a status-only SUCCESS with no inline findings. The merge-gate poller
correctly refused (`BLOCK: CodeRabbit rate-limited on a CODE PR — pausing for CR
to re-review on quota recovery`), the block was escalated to the user, and the
user authorised the documented escape hatch: `cr-out-of-band` +
`cr-disposition:cr-rate-limited`. Gate behaviour was exactly as designed.

The escape is the **second** gate: an override label on a merged PR is trigger 2
of `postmortem-owed.sh`, which exists to nudge for this postmortem. It reported
`no gate escapes owed a postmortem (last 20 merges clean)`. Four consecutive
invocations agree — a deterministic miss, not a flake. Had the user not asked,
the escape would have gone unrecorded and the CR-quota class would have shipped
again with no ledger trace.

### Root cause
Two independent holes, only the second of which is a gate defect.

**1. CR quota exhaustion has no lane.** The poller's rate-limit pause assumes
quota recovers and CR re-reviews. When the account budget is spent for the
period, "wait for CR" is unbounded, so the only terminal moves are *block
indefinitely* or *override*. The override is the right call under
`AI_POLICY.md` § Escalate, don't assume, and it was made with explicit user
attestation — but it means a CODE diff reached `develop` with no bot review, and
nothing downstream distinguishes that from a reviewed one.

**2. The detector false-dedups on prose.** `has_entry()`
([`postmortem-owed.sh:240-251`](../../agent-layer/agents/scripts/core/postmortem-owed.sh))
runs two probes. Probe 2 is deliberately scoped to a heading line, its comment
stating the intent — *"scoped to `^#+ …` so a #N mention in prose body can't
false-suppress a real owe"*. Probe 1 is unscoped and scans the whole file:

```
grep -cE "PR #1962([^0-9]|$)"        → 2     # prose, inside an unrelated entry
grep -cE "^#+ .*PR #1962([^0-9]|$)"  → 0     # no entry is actually filed
```

Both hits are body prose in the 2026-08-05 `#1937` entry (lines 2171, 2184),
which cites #1962 as the determinism work its instance ratchet rests on. Citing
a sibling PR is how these entries are normally written, so the failure mode is
general: **any PR named in an existing entry's prose is permanently and silently
exempted from ever being nudged.** The output is indistinguishable from a clean
window — the same "mask discards the verdict rather than downgrading it" shape
as the bucket-C golden mask. Because this is the detector *for* escapes, the
hole doesn't leak one defect; it suppresses the mechanism that turns escapes
into gates, and the exempted set grows as entries accumulate cross-references.

### Preventing gate
Scope probe 1 to entry headings exactly as probe 2 already is
(`^#+ .*PR #N([^0-9]|$)`, matching the documented `## <date> · PR #N …` shape),
splitting the `commit <sha>` alternation out to stay whole-file — `has_sha_entry`
documents bare-sha matching as deliberate for triggers 3+4. Back it with a
`tests/bats/` case asserting that a ledger containing only a *prose* `PR #N`
mention still reports #N as owed while a real heading dedupes it — the property
both probes are trying to express and neither tests. Optionally add an explicit
`### Escaped PRs: #A, #B` field per entry and dedup on that, so heading prose
style can drift without re-opening the hole.

For hole 1 the override was legitimate — no gate is owed for the merge decision
itself, but the CR-quota state deserves a distinct poller verdict
(`cr-quota-exhausted`) separate from the recoverable rate-limit pause, so the
attestation path is reached deliberately instead of by waiting out a timeout.

### Eval case
None — not agent-reviewable. Both holes are shell-level detector logic and
CI-config gaps; there is no code smell or policy violation in a diff for a
review agent to score. The regression is expressible as a bats case (above),
which is the stronger form here.

### Filed as
[`categories/applied-2026-08.md`](categories/applied-2026-08.md), entry 2026-08-07 tooling P1 (`postmortem-owed.sh`'s first dedup probe matches `PR #N` anywhere in the ledger)
## 2026-08-06 · PR #1948 · override: `cr-out-of-band` used to unwedge a required CR gate that could not reach a verdict

### What escaped
`fix(build): resolve font assets from the main worktree when a linked worktree lacks them` (#1948)
merged to `develop` 2026-08-05 (`2602340e`) carrying `cr-out-of-band`. The label was strictly
**load-bearing**: the required StatusContext `CR findings (0 actionable)` sat PENDING with every other
check green (22/22), `mergeStateStatus=BLOCKED`, and re-running the workflow re-posted PENDING. No
CodeRabbit review of the merged diff ever completed — the override, not a verdict, cleared the gate.
Two gates missed it: the CR finding gate (no terminal state for this input) and `postmortem-owed.sh`,
whose `--list` reports "no gate escapes owed" for this PR.

### Root cause
Blameless — two independent holes on the same CR path.

**(1) The gate cannot terminate.** `.github/actions/cr-finding-gate/action.yml` `decide()` takes the
`n_reviews > 0` branch as soon as any CR review node exists on the head, which skips the
`n_reviews == 0` disambiguation via CR's own `CodeRabbit` StatusContext (which *was* SUCCESS). It then
greps the review body for `Actionable comments posted:[[:space:]]*[0-9]+`. CR's last on-head review was
its post-resolve acknowledgement — an **empty body** — so `n` is empty and `decide()` returns
non-terminal (correctly fail-closed since #524, where a preamble line above the header produced a
fail-*open*). After 12×15 s the action posts `pending — awaiting CodeRabbit review on current head`.
No path leads from "CR's final word on this head is body-less" to a terminal verdict, and the state is
not self-healing: only a new push or a fresh CR review clears it, and neither is guaranteed to arrive.
The fail-closed instinct is right; the missing piece is a terminal arm for the one input where
fail-closed can never resolve.

**(2) The nudge that should have flagged the override is scope-gated, not evidence-gated.**
`postmortem-owed.sh:156-163` drops the trigger `override: cr-out-of-band` whenever
`pr_touches_core_cpp()` is false, on the rationale (:149-155) that the label "only waives the
(advisory) CodeRabbit review", making a non-Core diff a false positive. #1948 touched CMake, a bats
file, a wrapper script and a README — zero `Source/Core/src/*.cpp` — so it was dropped. That rationale
holds for an advisory-verdict waiver but not for a **wedged required gate**, where diff scope says
nothing about whether the override mattered. The script already owns the right test
(`override_is_moot()` / `gate_conclusion()`, applied to `tests-out-of-band` / `perf-out-of-band` /
`coverage-out-of-band` / `intent-out-of-band`); `cr-out-of-band` is the one override routed to the
scope heuristic instead.

### Preventing gate
Two, one per hole.

**(a) Terminal arm in the CR finding gate** — in the `n_reviews > 0` / empty-`n` path, disambiguate the
way the `n_reviews == 0` path already does, but only for a **body-less** review: if the latest on-head
CR review body is empty/whitespace **and** CR's `CodeRabbit` StatusContext on that head is SUCCESS,
post success ("CR settled with nothing actionable"); keep the non-terminal retry for a **non-empty**
body that merely lacks the header, so the #524 fail-open (a preamble line *above* a real header, i.e. a
non-empty body) stays closed. An empty body cannot hide a finding count. Pin the empty-body +
StatusContext-SUCCESS combination in the harness covering the action's decision table.

**(b) Evidence-gate the nudge's `cr-out-of-band` drop** — replace the `pr_touches_core_cpp()` scope
heuristic with `gate_conclusion "$pr" 'CR findings'`: SUCCESS on its own → moot, drop; PENDING /
non-SUCCESS / absent → load-bearing, keep and owe a postmortem, whatever the diff touches. This folds
`cr-out-of-band` into the `override_is_moot()` machinery the other four labels already use and deletes
the special case. Without (b), future regressions of (a) would ship equally invisibly.

### Eval case
none — not agent-reviewable. Both holes are CI-config / gate-logic gaps (a GitHub Action's decision
table and a nudge script's trigger filter), not a code smell or logic bug in a reviewable diff. No
reviewer reading #1948's diff — CMake, a bats file and a README — could have surfaced either; the
defect lives in the gate machinery, not the change under review.

### Filed as
(a) [`categories/process/2026-08-05-cr-finding-gate-empty-body-review-wedge.md`](categories/applied.md)
(P1, process — shipped in PR #1953, `ec41fe86`) ·
(b) [`categories/process/2026-08-06-postmortem-owed-cr-override-denoise-hides-wedged-gate.md`](categories/applied.md)
(P2, process).

Sibling hole found while auditing this one — a poller **false-block**, opposite sign, **not** an escape
(no unsafe merge; masked on current `develop` by the 2026-06-20 self-improvement auto-exemption), so no
postmortem is owed for it. Filed as
[`categories/tooling/2026-08-06-merge-gates-cr-path-filter-skip-false-block.md`](categories/applied.md)
(P2, tooling) plus the stale-checkout hazard that made it visible,
`2026-08-06 · [process] · P1 — gate tooling run from a long-lived session branch`,
since archived as applied in [`categories/applied.md`](categories/applied.md).

## 2026-08-06 · PR #1941 · squash-merged with `--admin` past 22 required checks that never ran (repo-wide Actions queue jam) — and no detector reads that state

### What escaped
`docs(plan): preferences IA re-segmentation + global search` (#1941) merged at
`2026-08-06T19:25:12Z` as `c7fb2236` via `gh pr merge --squash --admin`, with **all 22
branch-protection-required contexts absent from the head rollup**. The head `4617a034` was
never built at all — `gh api repos/<o>/<r>/actions/runs?head_sha=4617a034…` returned
`total_count: 0`. The feature (a ~4-slice rewrite of the Preferences window) landed on
`develop` with zero CI validation. `postmortem-owed.sh --list` run immediately afterwards
reported "no gate escapes owed a postmortem (last 20 merges clean)".

### Root cause
Two independent holes, plus a diagnostic one.

**(a) The ship-loop has no defined move for "CI is structurally unavailable."** Actions was
jammed repo-wide: 75 runs stuck `queued` since 18:13 UTC, no new run created repo-wide after
19:16 UTC, and a `gh pr close && gh pr reopen` (to re-fire the `pull_request` event) produced
0 runs. There was no reachable green head. The loop's only defined behaviour is to keep
polling, so the available options collapse to "wait indefinitely" or "override" — the second
being precisely what the gates exist to prevent. The escape is the missing third option, not
the choice made between the two that existed.

**(b) The class is invisible to the detector.** `postmortem-owed.sh` keys on a non-SUCCESS
check at merge, an override label, a `Revert` commit, or an overdue deviation. An `--admin`
merge past *absent* checks emits none of those: no red check (there is no check), no label,
no revert. This is the **third** recurrence of the same detector hole — `2026-07-10 · PR
#1698` and `2026-08-05 · PR #1937` both reached it from the other direction (green on the PR
head, red on develop) and both proposed a develop-tip required-green assertion that never
landed.

**(c) Diagnostic misdirection, lower severity but it cost the most wall-clock.** An earlier
poll on the pre-merge head reported 22 `required-missing` checks with the generic hint
"never ran; e.g. a GITHUB_TOKEN bot push that did not re-trigger CI". The real state was
`mergeStateStatus: DIRTY` / `mergeable: CONFLICTING` — GitHub will not build a conflicted
head — from one conflict in `docs/plans/INDEX.md`. `merge-gates.sh` already fetches both
fields in its existing GraphQL response and does not branch on them, so the actionable cause
was available on poll 1 and surfaced only after a full 90-poll timeout and manual digging.

### Preventing gate
1. **`postmortem-owed.sh` fifth signal (primary).** For each merge commit on `develop` in
   the scanned window, resolve the merged PR's head sha and flag the merge when
   `actions/runs?head_sha=<sha>` yields `total_count == 0`, or when the head rollup carries
   fewer contexts than the branch-protection required set. Catches admin merges, zero-rollup
   merges, and the "CI never triggered" class in one check — and unlike the label-keyed
   signals it needs no cooperation from whoever performed the merge. Testable in
   `tests/bats/`.
2. **`merge-gates.sh` names the real cause.** Branch on `mergeStateStatus == DIRTY` /
   `mergeable == CONFLICTING` before reporting `required-missing`, emitting a distinct
   blocked reason ("head is conflicted — CI will not build it; merge origin/develop
   first"). Same for `BLOCKED` with a zero-length rollup.
3. **Escalate on an Actions outage.** When the poller observes zero runs created repo-wide
   inside the poll window, stop polling and escalate with that diagnosis instead of timing
   out at 90 polls with a per-check message — per [`AI_POLICY.md`](../../AI_POLICY.md)
   § Escalate, don't assume, an unvalidatable state is an escalation.

Compensating verification actually performed on the merged head, for the record: dual-target
build (`SmatchetStandalone` + `SmatchetCore_DX12`) EXIT=0 and `test-lint-rules.sh --diff
origin/develop` EXIT=0 (advisory WARNs only). That is not CI and does not substitute for it;
the next `develop` post-merge run, once Actions drains, is the backstop to watch.

### Eval case
none — not agent-reviewable. This is a CI-availability + detector-coverage gap, not a defect
in a diff that a review agent would score.

### Filed as
[`2026-08-06-admin-merge-past-absent-checks-undetected` (archived in `categories/applied.md`)](categories/applied.md)

## 2026-08-05 · PR #1937 · `Doc anchors + agent contract` was GREEN on the PR head and RED on `develop` the instant the squash landed — `test-plan-index` derives row dates from git history the merge itself rewrites

### What escaped
`feat(about): About Smatchet dialog under Help, with generated build provenance` (#1937) merged at `2026-08-05T11:33:25Z` as `fce0951c` with every check terminal-green, including the required `Doc anchors + agent contract`. The develop tip went **RED on that same check** immediately after, with `test-plan-index: DRIFT — shipped-plan index out of sync (182 plans in archive)`. The PR archived `docs/plans/shipped/about-dialog-help-menu.md` and committed the matching `docs/plans/INDEX.md` row dated `2026-08-04`; after the squash the generator wanted `2026-08-05`. No override label, no admin merge, no flake — the merge was correct against every signal available at merge time. There was **no state of the PR branch that could have passed both pre- and post-merge**, because the value being checked did not exist until the merge created it.

### Root cause
Blameless — **a gate whose expected value is a function of git metadata that squash-merge rewrites.** `agents/scripts/core/test-plan-index.sh:122-143` derives each row's date from `git log --follow --format=%ad --date=short -- <path>`, i.e. the file's *first-commit* date. `--follow` is what makes this normally stable: a plan created in `plans/active/` months ago keeps its original date when it moves to `plans/shipped/`. But a squash-merge collapses the entire branch into one commit, and the pre-merge per-file history is not reachable from `develop` — so `--follow` finds exactly one commit and returns the **squash date**:

```
$ git log --follow --format='%ad %h %s' --date=short -- docs/plans/shipped/about-dialog-help-menu.md
2026-08-05 fce0951c feat(about): About Smatchet dialog under Help, ... (#1937)
```

The failure therefore needs three conditions, all of which held: (1) the PR both *creates or moves* a plan file into `shipped/` and *commits the index row* for it; (2) the repo squash-merges; (3) the branch work and the merge fall on different calendar days. #1937's plan was authored `2026-08-04` and merged `2026-08-05` — one midnight boundary.

Three defences did not fire, and none of them could have: **(a) pre-merge CI** computed the date from branch history where `2026-08-04` was correct; **(b) local `pre-ship.sh`** does the same and also passed; **(c) `postmortem-owed.sh`** keys on merge signals — non-SUCCESS checks at merge, override labels, `Revert`, overdue deviations — and this escape emits **none** of them (it reports "no gate escapes owed" for #1937 today), so the class is structurally invisible to the nudge. That blindness is the same one named in the `2026-07-10 · PR #1698` entry, and this is its **second instance**: a required check goes red on the develop tip, nothing announces it, and the next author inherits the block.

Note the two workarounds already sitting in this script for the *same underlying fragility* — a shallow-clone guard (`:45`, `:105`) and a staged-rename sibling-tier fallback (`:135-143`, citing the #1061 / #1092 archive date-drift "twice"). Each patched one way git metadata can move under the generator. Squash-merge is the third. The recurring shape is the defect, not any one of the three.

### Preventing gate
**Stop deriving the value from mutable git metadata.** `test-plan-index.sh --fix` should write the resolved date **into the plan file itself** (an explicit `<!-- plan-date: YYYY-MM-DD -->` marker, authored once when a plan is archived) and have the generator prefer that marker, falling back to `git log --follow` only for legacy plans with no marker. The marker travels through squash, shallow clone, and staged rename identically, because it is content rather than history — so it does not add a fourth special case, it **retires the existing two** (`:45` shallow guard, `:135-143` sibling tier) whose whole job is to paper over a history lookup that should not be load-bearing. Enforcement: `test-plan-index.sh --selftest` gains a case asserting that a `shipped/` plan whose only commit is the current HEAD still resolves a stable date, and that a marker date disagreeing with the index row FAILs.

**Second, close the detection hole:** the develop-tip required-green assertion proposed in the `2026-07-10 · PR #1698` entry and never landed. It is now two-for-two — extend `agents/scripts/core/postmortem-owed.sh` (or add `develop-tip-required-green.sh`) to query the develop tip's required-check conclusions at SessionStart and raise a loud nudge naming the introducing PR. A gate that can only go red *after* the merge needs a detector that looks *after* the merge; merge-instant signals cannot see this class by construction.

### Eval case
None — not agent-reviewable. The miss is a determinism property of a CI generator's input (git history vs file content), not a defect visible in #1937's diff; a reviewer reading that PR would have seen a correct index row, because it *was* correct until the merge rewrote its basis.

### Filed as
This entry + the one-line index resync in PR #1944 (instance) + [`categories/applied-2026-08.md`](categories/applied-2026-08.md), entry 2026-08-05 tooling P1 (`test-plan-index.sh` derives shipped-plan index dates from `git log --follow`; the marker-based fix and the develop-tip assertion).

## 2026-08-03 · PR #495 · a shipped plan's § Deviations closed a planned file-row by asserting a delivery that was never made

### What escaped
`docs/plans/shipped/msvc-build-onboarding-hardening.md:85` (§ Deviations from plan) states: "`build_standalone.ps1` (plan file 1) already had the MSVC bootstrap from slice 1." That bootstrap **does not exist and never did** — `git log -S 'vcvars' -- scripts/dev/local/build_standalone.ps1 scripts/dev/build_standalone.ps1` is **empty across all history**. The file's only `vswhere` use is `Get-VsWherePath` (:71-83), which locates `MSBuild.exe`; there is no `vcvars64.bat` import anywhere in it. PR #493 (`a9058b96`) planned the capability, PR #495 (`da36b45f`, 2026-05-28) closed the row as already-done, and the plan was archived `shipped` on 2026-06-06. **No gate reads a plan's post-ship prose against the tree**, so a false record of delivered capability sat load-bearing for ~2 months and seeded a false § Context premise into a downstream plan (`dev-onboarding-first-run-quickstart`).

### Root cause
Blameless — a **name conflation with no verification surface**. `build_standalone.ps1` did contain an env-bootstrap call at the time: `Use-Msys2Ucrt64Environment` (an **MSYS2 UCRT64** environment setup), which #495 replaced with the msys2-retirement `throw`. That pre-existing call was read as "the bootstrap", so the planned **MSVC/vcvars** row was closed as already-satisfied rather than deferred. Three things that should have caught it did not: (1) the plan's own § Verification (actual) records `test-build-wrapper.ps1` 3/3 green, but its three cases cover the msys2-retirement throw, the `Exe :`/`Time:` print, and the stale-sibling table — **none exercises an MSVC env bootstrap**, so a passing verification block is fully consistent with the capability being absent; (2) the plan-doc gates (`test-plan-index.sh`, `test-plan-ref-integrity.sh`, `test-markdown-links.sh`) validate structure, index state, and link resolution — never claim truthfulness; (3) `postmortem-owed.sh --list` reports "no gate escapes owed" because the nudge keys on merge signals (non-SUCCESS checks, override labels, `Revert`, overdue deviations) — an untrue prose claim in a doc emits no merge signal and is structurally invisible to it. AGENTS.md § Process rules already requires deferred § Files-to-modify rows to carry a § Deviations entry; the hole is that a § Deviations entry claiming **"already done elsewhere"** needs no evidence, so the cheapest way to close a row is an unverified assertion.

### Preventing gate
New delta-gated rule **`plan-claim-anchor`** — `agents/scripts/core/test-plan-claim-anchors.sh`, joining the existing plan-doc gate family in the "Doc anchors + agent contract" doc-validation job. Scoped to a plan's **§ Deviations** / **§ Implementation log** sections only: a line asserting pre-existing delivery (`already had|has|have|exists|existed|implemented|landed|shipped`, `was already`) must carry a verifiable citation — a link or backticked ref with a `:<line>` suffix, or a `#<PR>` / commit-sha reference. Delta-gated vs `origin/develop` and baseline-grandfathered (measured 2026-08-03, claim pattern above + anchor pattern `:<line>` / `#<2+ digits>` / 7-40-char hex sha, over `## Deviations` / `## Implementation log` sections in `plans/{shipped,active}`: **38** claims across 30 files, **25 unanchored** — all grandfathered; only NEW claims must anchor. The gate's `--selftest` re-derives this baseline rather than hardcoding it), with `SMATCHET_DEVIATION(rule=plan-claim-anchor; …)` for claims about state outside the repo (e.g. GitHub branch-protection API state, which has no `file:line`). The gate cannot prove a claim true; it forces the author to point at the code — and **there is no line to point at for a vcvars import that does not exist**, which is precisely where #495 would have stopped. Deliberately **not** an extension of `postmortem-owed.sh`: this class carries no merge signal, so detection belongs at doc-gate time.

### Filed as
[`categories/applied-2026-08.md`](categories/applied-2026-08.md), entry 2026-08-03 tooling P1 (a shipped plan's § Deviations / § Implementation log can assert a delivery that never landed)

## 2026-06-28 · PR #1574 (introducer), #1576, #1577 (rode past) · red non-required, OFF-meant-to-block-allow-list `Bucket-E Jira fixture-backend (Mesa GL, hard)` merged on 3 PRs

### What escaped
`Bucket-E Jira fixture-backend (Mesa GL, hard)` went red on `develop` at #1574 (`ea9134e7`, `2026-06-27T17:18:40Z`) and stayed red through #1576 (`870702de`, `2026-06-28T07:57:13Z`) and #1577 (`14b77f4f`, `2026-06-28T11:44:47Z`) — all three squash-merged past it. The lane is a **deterministic** fixture-backend `ui_test.run --spawn` check (its driver declares failures "a fixture-backend regression, not a render flake"), but it sits OFF the poller's meant-to-block allow-list, so `merge-gates.sh` treated its terminal `failure` as advisory and emitted `GATES_PASSED`. `postmortem-owed --list` read "clean" — an off-allow-list non-required red is never recorded as an escape, so the post-merge net was blind too. The underlying product break: #1566's `PathConfinement` hardening (`32392e32`) makes the spawned child reject the parent-absolutized `--outLog` (the same parent-absolutizes / child-confines collision class as the perf-harness `--outPath` break in the 2026-06-27 sibling entry below) — child exits with `handler-error / "outLog rejected: absolute paths are not allowed"` ~0.4 s in, before MCP. Product fix tracked as GitHub Issue #1579 (fix PR in flight). NOT a Mesa/GL boot failure (every other Mesa bucket passes on the same runner), NOT the #1566 loopback-token 401 (child dies before MCP auth).

### Root cause
Blameless — **over-broad allow-list pruning**. The broad `Bucket-` token was deliberately removed from `MERGE_GATES_BLOCK_ALLOWLIST_RE` on 2026-06-15 to stop the poller-jam from the *flaky* Mesa lanes (`Bucket-C screenshot diff`, `Bucket-E UI tests`) whose software-GL exe can't boot (`bucket-mesa-exe-boot` P1; remedy for those = the `bucket-out-of-band` downgrade label, #1218 below). The pruning was correct for the flaky lanes but **collateral** for `Bucket-E Jira fixture-backend (Mesa GL, hard)`, which shares the `Bucket-E` prefix yet is the opposite kind of lane — deterministic and boot-capable. The allow-list re-added exactly one bucket lane afterward (`Bucket launch-smoke (Mesa GL)`, #1370) but not the fixture-backend lane, so a deterministic, regression-catching check was left advisory. Compounding: #1574 fixed the *sibling* `--outPath` confinement collision (perf harness) but not this `--outLog` one, so the same class of break survived in a lane that could no longer block.

### Preventing gate
PRIMARY (prevention) — add the literal `Bucket-E Jira fixture-backend (Mesa GL, hard)` job name to `MERGE_GATES_BLOCK_ALLOWLIST_RE` (`merge-gates.sh:163`), beside the already-blocking `Bucket launch-smoke (Mesa GL)`. This lane is deterministic + boot-capable (unlike the genuinely-advisory `Bucket-E UI tests` / `Bucket-C screenshot diff` lanes kept advisory by #1218's `bucket-out-of-band` remedy), so blocking it does NOT re-introduce the stochastic-flake jam the 2026-06-15 removal protected against. **Sequencing precondition: land only AFTER the #1579 product fix makes the lane green** — adding it while red blocks every PR. COMPANION (test) — a `merge_gates.bats` case asserting the deterministic fixture-backend lane IS allow-listed while the flaky bucket-C/E render lanes are NOT, so a future blanket `Bucket-` edit can't silently re-advisory it.

### Filed as
`bucket-e-fixture-lane-advisory-by-prefix` — archived to [`categories/applied.md`](categories/applied.md) (superseded by the all-gates-blocking flip: `MERGE_GATES_BLOCK_ALLOWLIST_RE="."` blocks every non-advisory check, retiring the curated allow-list)

## 2026-06-27 · PR #1566 (escape) · PR #1571, #1572, #1574 (collateral) · CANCELLED `Perf PR-fast` (meant-to-block, not GH-required) merged via a human native-merge

### What escaped
`fix(security): C++ security hardening — remediate SECURITY_AUDIT.md (6 slices)` (#1566, merge `32392e32378128a4b5341750ee19713fb2d680a9`, `2026-06-27T09:47:29Z`, `mergedBy:alexandrosk0`) merged to `develop` while its `Perf PR-fast (windows-2022)` check was terminal **CANCELLED** — a single rollup entry with no SUCCESS twin (the token-401 idle-to-`timeout-minutes` cancel signature, not a concurrency supersede). `Perf PR-fast` is on the custom poller's **meant-to-block** allow-list but is **not** a `branch_protection.required_contexts` entry. #1566 shipped two breaking changes to the `--spawn` perf harness (a) `McpRequireTokenOnLoopback` default `false→true` → tokenless `WaitForMcpReady` probe gets HTTP 401 → 30 s poll → job idle-cancelled; (b) `PathConfinement` rejects the perf harness's absolute `--outPath` → `kExitValidation`. Because CI builds the `pull_request` merge ref, the break landed on every open PR's `--spawn` gates the instant #1566 hit develop — #1571/#1572 wedged 250+ `merge-watcher` cycles.

### Root cause
Blameless — two compounding gate holes, one at prevention and one at detection. **(1) Prevention:** a native GitHub merge (human direct-merge here; also native auto-merge) does **not** consult the custom `merge-gates.sh` poller, so only GitHub's ~5 *required* contexts gate it. `Perf PR-fast` is meant-to-block in the poller but is not a required context, so its terminal CANCELLED never blocked the native merge. This is the same poller-bypass class as #1438/#1428 below, but for the perf gate rather than the intent gate. **(2) Detection:** the post-merge net was structurally blind too — `postmortem-owed.sh` trigger-1 deliberately excludes CANCELLED as a "supersede" (lines 314-326, to drop concurrency twins), and a human native-merge writes no `merge-snapshots.jsonl` line (the lossless authority at line 388), so the escape was invisible on BOTH the snapshot and the CANCELLED-excluding live path — `postmortem-owed --list` self-reported "clean." The CANCELLED-supersede heuristic is correct for a twin (a later SUCCESS for the same context wins the latest-run dedup), but wrong when the *latest and only* run for a meant-to-block context is CANCELLED.

### Preventing gate
PRIMARY (prevention) — promote `Perf PR-fast (windows-2022)` to a `branch_protection.required_contexts` entry on develop so native merges (human + auto) cannot bypass it; **precondition** (must land first or it wedges every non-perf PR): the check is gated by the `Detect perf-relevant changes` path filter, so it must emit a terminal neutral/success status on non-perf diffs before it can be required (the conditional-skip-wedge trap flagged in postmortem-owed.sh lines 314-318). COMPANION (detection, no precondition) — refine `postmortem-owed.sh` trigger-1 so a meant-to-block context whose collapsed latest-run conclusion is CANCELLED *with no later SUCCESS run for the same context* counts as an escape (the existing group_by-name/max-startedAt dedup already drops the concurrency twin, so this stays false-positive-safe). PR A (#1574) is the immediate unblock (env override + PathConfinement-safe harness capture); PR B carries the secure-by-default product fix.

### Filed as
This entry (the intended standalone backlog file `categories/infra/2026-06-27-perf-pr-fast-not-required-cancelled-escape.md` was never created — the RCA lives here; de-linked so the delta-gated `test-markdown-links` stops tripping on the dangling reference).

## 2026-06-20 · PR #1438 · red `Intent section` (block-allowlisted) merged — PR opened out-of-band via the GitHub API with no `## Intent` section

### What escaped
`docs(plan): command-input hardening (CLI · MCP · Palette · Lua)` (#1438, head `a6888573`) merged to `develop` while the **block-allowlisted** `Intent section` doc-validation check was terminal `failure`, with no `intent-out-of-band` override label. The PR was opened via the GitHub MCP `create_pull_request` API (Claude Code on the web) and its body never contained a `## Intent` section, so the check correctly red-flagged a missing intent — and the merge proceeded anyway (native GitHub auto-merge, squash; `Intent section` is deliberately NOT a branch-protection required context per [ADR-0022](../adr/0022-intent-gate-promotion.md), so native auto-merge does not consult the custom poller's block-allowlist).

### Root cause
Blameless — a **PR-creation path with no intent-capture step**, compounded by native auto-merge bypassing the custom poller. The ship-loop's intent capture (`capture-intent.sh` → `.session-intent/<branch>.log` → templated `## Intent`) runs only for PRs opened through the local ship-loop. A PR opened **out-of-band via the GitHub API** — the only path on a web session with no local git push to the live branch — has no mechanism to inject `## Intent`, so the body ships without it and `Intent section` reds. Native GitHub auto-merge then merged past the red because `Intent section` is intentionally non-required (ADR-0022, to avoid a merge_group deadlock); the custom `merge-gates.sh` block-allowlist that *would* treat it as blocking is not consulted by GitHub-native auto-merge. Distinct from #1428 below — there a stale daemon ran an out-of-date allow-list; here the body was simply never populated.

### Preventing gate
Make the out-of-band PR-creation contract require a hand-authored `## Intent`: a rule in [`ship-loops.md`](../../agent-layer/docs/agent-rules/ship-loops.md) § Intent capture that any agent calling the GitHub API/MCP `create_pull_request` (i.e. with no local ship-loop) MUST include a filled `## Intent` section in the PR `body`. This catches the *class* (API-created PRs lacking intent) at authoring time — the only point an agent controls when there is no local hook. Promoting `Intent section` to a branch-protection required context is explicitly NOT the fix — ADR-0022 keeps it off to avoid a merge_group deadlock.

### Filed as
[`process/2026-06-20-intent-section-api-created-pr` (archived → applied.md)](categories/applied.md)

## 2026-06-19 · PR #1428 · red `Intent section` (block-allowlisted) merged by the `merge-watcher` daemon running STALE gate logic — the poller *was* consulted, but its allow-list predated `Intent section`

### What escaped
`docs(skill): surface squash-sha ancestry as signal (c) in stale-branch cherry-trap` (#1428, merge
`092b23480c5f429eb42c1349984976e5e81fffa7`, `2026-06-19T17:47:52Z`, head `4f6d6624`) merged to `develop`
while the **block-allowlisted** `Intent section` doc-validation check was terminal `failure` (completed
`17:46:44Z`, ~68 s before the merge) with **no** `intent-out-of-band` override label. Crucially — unlike the
sibling #1406/#1414/#1415 escape below — this PR did **not** bypass the poller: `mergeActor:merge-watcher`,
the sanctioned `smatchet-merge-watcher` daemon ran `merge-gates.sh`, which returned `GATES_PASSED` and armed
the merge. The daemon's own audit row self-reported clean:
`{"pr":1428,…,"gates":"GATES_PASSED","redChecks":[],"overrideLabels":[],"mergeActor":"merge-watcher"}`
([`merge-snapshots.jsonl`](merge-snapshots.jsonl) line 105).

### Root cause
Blameless — a **long-running daemon enforcing out-of-date gate logic**, not a poller bypass and not a defect
in the gate's *current* source. The watcher ([`merge-watcher.py`](../../agent-layer/agents/scripts/core/merge-watcher.py),
Scheduled Task `SmatchetMergeWatcher`) runs `merge-gates.sh` from **its own host checkout** — the integration
tree `C:/Dev/Smatchet`, parked on `feat/tsan-subset-sync-layer`, a branch predating #1391. `Intent section`
was added to `MERGE_GATES_BLOCK_ALLOWLIST_RE` on **2026-06-18** (#1391, [ADR-0022](../adr/0022-intent-gate-promotion.md));
the daemon's blob of `merge-gates.sh` predated that, so its allow-list regex did **not** match `Intent
section`. A non-required RED check that is not on the allow-list is treated as advisory → not flagged →
`GATES_PASSED`. The daemon had run continuously since 2026-06-15 and never re-synced, so it silently executed
rules two days stale. This is **distinct** from the #1406/#1414/#1415 escape (the poller was *never*
consulted; remedy = a poll-gated merge wrapper) — here the poller **was** consulted, so that wrapper would
**not** have caught it: it would invoke the *same stale poller*. Compounding blind spot: the
`merge-snapshots.jsonl` audit row is written *by the stale poller itself*, so it reports `redChecks:[]` — the
audit trail cannot detect its own staleness.

### Preventing gate
A **gate-logic self-freshness guard** in [`merge-gates.sh`](../../agent-layer/agents/scripts/core/merge-gates.sh) (this
PR): before emitting `GATES_PASSED` it compares the git blob of its own running file against
`origin/develop`'s blob for the same path and, on divergence (or when unverifiable), **refuses
`GATES_PASSED`, fail-closed**. Gated by `MERGE_GATES_FRESHNESS` ∈ `{off (default) | warn | block}`;
`merge-watcher.py` sets `block`. Default `off` leaves every existing caller + local-dev run unaffected.
Backed by 5 bats cases (off-inert, block+stale→refuse, block+fresh→pass, warn→warn-only,
block+unverifiable→fail-closed). A self-guard **cannot** retro-protect a daemon *already running* the
pre-guard file, so the operational complement is mandatory and was applied: the stale daemon was **stopped +
its Scheduled Task disabled** (fail-safe), to be **restarted only from an up-to-date `develop` checkout**
(deferred — cannot safely move the shared integration tree's HEAD this session; the daemon stays
stopped+disabled until a develop-current checkout is available).

### Filed as
New tooling per-entry backlog file
[`tooling/2026-06-19-merge-watcher-runs-stale-gate-logic` (archived → applied.md)](categories/applied.md)
(P1) — carries the freshness self-guard (shipped here) plus the residual *restart-from-fresh-checkout* +
*periodic daemon self-resync* operational gate, cross-ref'd to #1428 and distinguished from the
PRs #1406/#1414/#1415 poller-bypass entry.

## 2026-06-19 · PR #1406, #1414, #1415 · red `Intent section` (block-allowlisted) merged via non-poller paths — bare `gh pr merge --auto` / direct REST bypass the poller-only gate

### What escaped
Three PRs merged to `develop` in one `07:55–07:58Z` batch while the **block-allowlisted** `Intent section`
doc-validation check was non-green, **none** carrying the `intent-out-of-band` override label:
- `docs(self-improvement): postmortem for #1390/#1409 tests-out-of-band escapes` (#1414, merge `96e79412`,
  `2026-06-19T07:55:15Z`) — PR body has **no** `## Intent` section; armed via native `gh pr merge --auto`.
- `docs(self-improvement): reconcile perf-gate-absolute-p99 entry …` (#1415, merge `f6bb3972`,
  `2026-06-19T07:57:58Z`) — PR body has **no** `## Intent` section; merged by a **direct REST merge**
  (`autoMergeRequest` was null — no `--auto` involved at all).
- `feat(tooling): archive-plan.sh one-shot plan-archival helper` (#1406, merge `7bb77daa`,
  `2026-06-19T07:55:33Z`) — body carries a **filled** `## Intent` now, but the failed `Intent section`
  run executed against an earlier body revision lacking it (PR `updatedAt` `07:57:47Z` is **after**
  `mergedAt` `07:55:33Z`), so its red is **stale**, not a content gap. Included because it merged on the
  same non-green-block-allowlist-check-via-`--auto` path and `postmortem-owed.sh` nags it under the same
  `red-check: Intent section` trigger — a ledger reference discharges it.

`Intent section` is on the [`merge-gates.sh`](../../agent-layer/agents/scripts/core/merge-gates.sh)
`MERGE_GATES_BLOCK_ALLOWLIST_RE` *meant-to-block* allow-list (added 2026-06-18, ADR-0022) yet is
deliberately **not** a `develop` branch-protection required context — so only the merge-gates poller /
watcher enforces it. The `intent-out-of-band` label is its override hatch; none was applied to any of the
three. (This is **not** the `postmortem-owed` non-blocking/cancelled-twin over-report class — the failed
runs are single `fail` conclusions on a genuinely block-allowlisted check, not advisory or cancelled.)

### Root cause
Blameless — a **merge-path hole**, not a defect in the gate or the PRs. The block-allowlist is enforced
**only** by `merge-gates.sh`: the sanctioned watcher polls it and arms `--auto` *only on PASS*
([`merge-gates.md`](../../agent-layer/docs/agent-rules/merge-gates.md):84). Any merge path that does **not** consult
the poller honors only the branch-protection required contexts (`Test-delta gate`, `Windows + MSVC` ×2,
`Shell lint`, `Doc anchors`, `Perf PR-fast`, `Coverage`, `Sanitizer` ×2 — `Intent section` is **not**
among them), so it merges the instant those green, ignoring a red `Intent section`:
- bare native `gh pr merge --auto` (#1414, #1406) — GitHub auto-merge waits only on *required* contexts;
- direct REST `PUT …/merge` (#1415) — no gate poll at all.

This is the documented sharp edge — `merge-gates.md`:84 and the 2026-06-11 `process.md` entry "authorized
auto-merge armed via raw `gh pr merge --auto` … `--auto` only waits on the required status checks" (filed
then for **CodeRabbit**, the other poller-only block-allowlist gate) — now recurring **3×** for the
`Intent section` gate in a single batch. That 2026-06-11 entry's remedy was **advisory** ("DEFAULT to the
merge-gates poller path rather than a bare `--auto`"); the triple recurrence is the signal that advisory is
insufficient and the discipline must be **enforced**, not recommended.

### Preventing gate
A **non-admin poll-gated merge wrapper** made the *only* sanctioned agent merge entry-point — a sibling of
the existing [`safe-admin-merge.sh`](../../agent-layer/agents/scripts/core/safe-admin-merge.sh) on the non-admin path:
it runs `merge-gates.sh` (which blocks on the full block-allowlist **incl. `Intent section`**) and arms
`gh pr merge --auto` **only after** a PASS; bare `gh pr merge --auto` and direct REST merge are forbidden
in the ship-loop. Backed by a bats test asserting the wrapper **refuses** when a block-allowlist gate is
red without its override label. ADR-0022 deliberately kept `Intent section` off branch-protection
required-contexts (merge-queue-deadlock reversibility), so the enforcement must live on the **merge-actor**
side, not branch-protection — this promotes the 2026-06-11 advisory "use the poller" into an enforced gate.

### Filed as
New process per-entry backlog file
[`process/2026-06-19-intent-gate-bypassed-via-non-poller-merge` (archived → applied.md)](categories/applied.md)
(P2) — carries the non-admin poll-gated merge wrapper above as its `Concrete next action`, cross-ref'd to
#1406 / #1414 / #1415 and the 2026-06-11 raw-`--auto` advisory entry it supersedes.

## 2026-06-19 · PR #1390, #1409 · override: tests-out-of-band (load-bearing) — behaviour-changing concurrency-correctness fix with no headless test home

### What escaped
Two PRs merged to `develop` with a `tests-out-of-band` label waving a `Test-delta gate` that passed
**only because the label told it to**:
- `fix(commands): marshal debug.window.* g_ui writes onto the UI thread (audit target 3)` (#1390, merge
  `b546e125`, `2026-06-18T19:57:58Z`) — touched `Source/Core/src/Commands/Builtin/BuiltinCommands_Debug.cpp`
  + `docs/self-improvement/categories/security.md`.
- `ci(arm64): Windows-on-ARM native test leg + std::atomic audit (Phase 3)` (#1409, merge `ad0b34a1`,
  `2026-06-19T01:15:40Z`) — touched `AnthropicClient.cpp` / `OllamaClient.cpp` / `OpenAiClient.cpp` (the
  `std::atomic` audit), `.github/workflows/build-and-test.yml` (the new native leg), and docs.

Both carried **zero** `tests/Core/*.test.cpp` delta. The deterministic load-bearing test in
[`postmortem-owed.sh`](../../agent-layer/agents/scripts/core/postmortem-owed.sh) `override_is_moot` —
`tests-out-of-band` is moot iff `Test-delta gate == SUCCESS` **AND** the diff touched a `.test.cpp` — is
FALSE for both (gate green, no test file), so the override dismissed a real coverage requirement, not a
no-op. (Distinct from #1317 / #1308 below, which also touched no test but were behaviour-**preserving**
body relocations → "none — override legitimate". These two change behaviour.)

### Root cause
Not a defect in either fix — both are correct, genuinely behaviour-changing **concurrency-correctness**
changes whose invariant is a *threading* property the headless pure-logic doctest rig cannot express:
- #1390 wraps the `debug.window.resize` / `debug.window.screenshot` handlers' `g_ui` request-flag writes
  (`requestWindowResize/Width/Height`, `requestScreenshot`, `requestScreenshotPath`) in
  `RunOnUiThreadAsCommandResult(app, …)`. Pre-fix, an MCP/Lua **worker thread** dispatching the command
  wrote those fields directly, racing the standalone main-loop poll (non-atomic `int`/`bool`; the
  `std::string requestScreenshotPath` was genuine UB on a concurrent realloc). The invariant is "the write
  lands on the **UI thread**, not the dispatching thread."
- #1409's atomic audit converts racy plain reads/writes of shared cross-thread flags in the AI clients to
  `std::atomic`. The invariant is "the shared flag is accessed **atomically**."

Neither is assertable in the doctest TUs: the rig is headless and single-threaded — no UI thread, no
`g_ui`, no second thread, no `AppController` command-queue marshalling — so a pure-logic test cannot
observe "this write marshalled" or "this access is atomic." A behaviour-changing concurrency fix has **no
in-rig test home** and is routed through `tests-out-of-band` by necessity. That the gate keeps firing on
this exact class is the signal: the class needs a gate the pure-logic rig structurally cannot be.

### Preventing gate
Two concrete gates that catch the class **without** depending on the rig that can't host it:
1. **#1390 class — a static strict-zone lint** (extend `test-lint-rules.sh`) forbidding direct writes to
   the `g_ui` request-flag fields (`requestWindowResize`, `requestWindowWidth`, `requestWindowHeight`,
   `requestScreenshot`, `requestScreenshotPath`) from command-dispatch TUs (`Source/Core/src/Commands/**`)
   outside a `RunOnUiThread*` closure. Sibling handlers (`debug.dock.*`, `bug.report`) already conform, so
   the rule is green on HEAD and fires only on a NEW off-thread-write regression — the #1390 pre-fix shape,
   caught statically with zero test-infra dependency.
2. **#1409 class — a runtime leg, not a unit test.** The Windows-on-ARM **native test leg** #1409 itself
   added is the structural answer (atomics execute on real hardware threads there); extend it (or the
   in-flight `feat/tsan-subset-sync-layer` TSan subset) to exercise the AI-client request paths so a
   non-atomic shared-flag regression surfaces at runtime, plus a lint flagging plain (non-`std::atomic`)
   shared mutable cross-thread flags in the AI-client TUs.

### Filed as
New tooling per-entry backlog file
[`categories/tooling/2026-06-19-concurrency-correctness-no-headless-test-home.md`](categories/applied.md)
(P2) — carries both concrete gates above as its `Concrete next action`, cross-ref'd to #1390 / #1409 and
`feat/tsan-subset-sync-layer`.

## 2026-06-16 · PR #1328 · override: cr-out-of-band (CodeRabbit false-positive finding it later retracted in-thread)

### What escaped
`feat(core): AppController fan-in Phase 2 — close the json doors (json_fwd)` (#1328, head
`97480e23`, merge `15:08:59Z`) merged to `develop` with a `cr-out-of-band` label downgrading
CodeRabbit's `COMMENTED + 1 actionable` block to WARN. The single actionable (Major) finding was on
`Source/Standalone/main.cpp:96`: CR claimed `CommandRegistry.h` declares
`Dispatch(const nlohmann::json&)` without including the json header, "forcing main.cpp to include it"
— i.e. a spurious / redundant include introduced by the PR.

### Root cause
Not a defect — the CR finding was a **verified false positive**. `Commands/Command.h:19` owns the
full `#include <nlohmann/json.hpp>`; `CommandRegistry.h:4` includes `"Commands/Command.h"`, so it
inherits the `nlohmann::json` type transitively and correctly omits a direct include (its
`Dispatch(..., const nlohmann::json&, ...)` at line 57 compiles fine). main.cpp:96's
`<nlohmann/json.hpp>` is unrelated to `CommandRegistry` — it exists because *that TU uses
`nlohmann::json` directly* now that Phase 2 closed `AppController.h`'s transitive json door
(`json.hpp` → `json_fwd.hpp`), and the include carries an inline comment saying exactly that. The
author posted an in-thread rejection ("Triaged — rejecting (out of scope + inaccurate premise …)")
and **CodeRabbit itself acknowledged the premise was wrong** ("Acknowledged — premise was wrong.
`Command.h:19` already owns the full `<nlohmann/json.hpp>` include …"). But CR does not re-flip its
review state from `COMMENTED + 1-actionable` to `APPROVED` after retracting a finding in-thread, so
the merge-gate poller still counted it as a CR block — the only escape hatch is the blanket
`cr-out-of-band` label.

### Preventing gate
**none — override legitimate** (the sole CR actionable was a factually-wrong premise, refuted from
the code and retracted by CR in-thread; CI was green; the include the finding objected to is correct
and necessary). The gate hole — CR leaving a retracted finding as a live `actionable` so the poller
blocks until a blanket downgrade is applied — is real but not worth a bespoke auto-detector here:
trusting CR's "Acknowledged" reply text to auto-clear the block is exactly the
"never trust a CodeRabbit ✅-annotation blindly" foot-gun AGENTS.md § Merge gates warns against (it
matches phrasing, not the diff). The durable mitigation is the **machine-readable disposition trail**
already tracked as `cr-out-of-band-disposition-trail` (process.md): #1328's rejection rationale
existed only as PR-thread prose, so the poller couldn't see it and the override's legitimacy was
reconstructable only from the thread — the same evidence-gap that entry exists to close, now with a
new sub-case (CR-retracted-but-still-actionable, not just CR-skipped/no-actionables).

### Filed as
Recurrence note appended to [`process.md`](categories/process.md)
`cr-out-of-band-disposition-trail` (P3; recurrence set now #945 / #953 / #1046–#1072 / #1265 /
#1328 — #1328 is the first instance where a human-readable disposition was present in-thread but not
in the grep-able `cr-disposition:` marker form, reinforcing concrete-action (1)). No new category
entry — the gate is already tracked.

## 2026-06-16 · PR #1317 · override: tests-out-of-band (red Test-delta gate) — behaviour-preserving header→cpp body relocation

### What escaped
`refactor(debt): move dictation hook body out of hot localized-imgui header` (#1317) merged to
`develop` with a `tests-out-of-band` label dismissing a genuinely-RED `Test-delta gate`. The gate
fired because the diff touched `Source/Core/include/SmatchetLocalizedImGui.h` plus a new
`Source/Core/src/SmatchetDictationHook.cpp` with **zero** paired `tests/Core/*.test.cpp` delta.

### Root cause
Not a defect — the diff relocates one function body across the header→TU boundary with **no
behaviour change**. `SmatchetLocalizedImGui.h` drops the `inline` definition of
`HookDictationOnLastItem(char*, std::size_t)` for a bare declaration (header annotated "Behaviour is
identical to the prior inline body."); the byte-identical body moves into a new TU
`SmatchetDictationHook.cpp` in the same `namespace SmatchetLocalizedImGui`. The function is
ImGui-coupled (Class-C — pulls `imgui.h`), so it has no headless unit-test home: the moved body
can't be exercised by a pure-logic doctest TU on the desktop test target. The win (de-inlining a
hot header → recompile-blast-radius shrink) is verified by the build itself, not by a test. Same
behaviour-preserving cross-TU class as #1016 / #1083 / #1096 / #1308 (residue (a) of the Test-delta
override family): `coverage-delta-gate.sh` `_classify_diff` counts a new production `.cpp` with no
`*.test.cpp` delta as a fail and still has no auto-exemption for a pure body relocation, so the
`tests-out-of-band` override was applied — correctly.

### Preventing gate
**none — override legitimate** (byte-identical body relocated across the header→cpp boundary, no
behaviour change, ImGui-coupled Class-C with no headless test home; the de-inline win is verified by
the green dual-target × dual-toolchain build, not a unit test). This is the **5th** ledgered
instance of residue (a) — the behaviour-preserving cross-TU refactor the Test-delta gate cannot
distinguish from an untested logic change (after #1016 / #1083 / #1096 / #1308). No NEW gate is
filed; the existing follow-up (`coverage-gate-platform-else-arm-exemption`, residue (a), P2) gets a
5th-recurrence note naming **header→cpp body relocation** (inline-in-header → out-of-line definition
in a new TU, body unchanged) as a second clean mechanical sub-case to auto-detect alongside the
fwd-decl-only diff (#1308).

### Filed as
5th-recurrence note appended to [`tooling.md`](categories/tooling.md)
`coverage-gate-platform-else-arm-exemption` residue (a) (P2; recurrence set now
#1016 / #1083 / #1096 / #1308 / #1317). No new category entry — the gate is already tracked.

## 2026-06-16 · PR #1308 · override: tests-out-of-band (red Test-delta gate) — behaviour-preserving header-lift refactor

### What escaped
`feat(core): AppController fan-in Phase 1` (#1308) merged to `develop` with a `tests-out-of-band`
label dismissing a genuinely-RED `Test-delta gate`. The gate fired because the diff touched
`Source/Core/src/AppController*.cpp` (3 TUs) with **zero** paired `tests/Core/*.test.cpp` delta.

### Root cause
Not a defect — the diff is a pure include / forward-declaration restructuring with **no behaviour
change**. `AppController.h` swaps `<nlohmann/json.hpp>` → `<nlohmann/json_fwd.hpp>` and
`#include "LocalCacheManager.h"` → a `class LocalCacheManager;` forward-decl (the
`unique_ptr<LocalCacheManager>` member is fine with the incomplete type — `~AppController` is
out-of-line, identical to the ~16 other fwd-declared `unique_ptr` members), plus IWYU direct
includes pushed into the 3 calling TUs and a new `appcontroller_fan_in_audit.py` ratchet gate.
There is no testable logic delta to pair a unit test with — the win (recompile blast-radius
shrink) is verified by the build itself: dual-target × dual-toolchain (`SmatchetStandalone` GL
json-less PCH + `SmatchetCore_DX12`, MSVC 14.38 + Clang) all link clean. Same
behaviour-preserving-header-lift class as #1016 / #1083 / #1096 (residue (a) of the Test-delta
override family): `coverage-delta-gate.sh` `_classify_diff` counts production `.cpp` churn with no
`*.test.cpp` delta as a fail and still has no auto-exemption for a behaviour-preserving cross-TU
refactor, so the `tests-out-of-band` override was applied — correctly.

### Preventing gate
**none — override legitimate** (pure include/forward-decl restructuring, no behaviour change, no
testable-logic delta; the recompile-blast-radius win is verified by the green dual-target ×
dual-toolchain build, not by a unit test). This is the **4th** ledgered instance of residue (a) —
the behaviour-preserving cross-TU refactor the Test-delta gate cannot distinguish from an untested
logic change (after #1016 / #1083 / #1096). No NEW gate is filed; instead the existing follow-up
(`coverage-gate-platform-else-arm-exemption`, residue (a), already bumped to P2 on #1096) gets a
4th-recurrence note reinforcing that an auto-honoured "behaviour-preserving-refactor" exemption is
overdue.

### Filed as
4th-recurrence priority note appended to [`tooling.md`](categories/tooling.md)
`coverage-gate-platform-else-arm-exemption` residue (a) (P2; recurrence set now
#1016 / #1083 / #1096 / #1308). No new category entry — the gate is already tracked.

## 2026-06-16 · PR #1301 · discretionary (advisory-red, NOT an owed escape) — merged past a RED `Fuzz smoke` whose libFuzzer driver failed to compile

> Flagged **discretionary**, not owed: `Fuzz smoke (Linux libFuzzer)` was a non-required ADVISORY
> lane, so `postmortem-owed.sh` correctly owes nothing for #1301 (advisory red ≠ gate escape).
> Logged here only because the red was a *real* broken-develop build, not a false red — exactly
> the breakage an advisory lane is meant to eventually gate. This PR promotes the deterministic
> half so the next #1301 blocks.

### What escaped
#1301 merged to `develop` past a RED `Fuzz smoke` check. The check went red because a libFuzzer
driver **failed to compile** (a stale `include/` path after a header move) — a genuinely broken
fuzz-driver build on `develop` — but the check was non-required and absent from the meant-to-block
allow-list, so the gate-poller waved it through.

### Root cause
The `Fuzz smoke` job folds a DETERMINISTIC half (configure → build drivers → `ctest -runs=0`) and
a STOCHASTIC half (time-boxed libFuzzer run) into ONE check name. It was kept fully advisory
because naively allow-listing the whole check would also gate the stochastic fuzz run — the exact
poller-jam that got the Mesa `Bucket-` lanes removed 2026-06-15. So the deterministic compile —
which IS a real-breakage signal — had no enforcement.

### Preventing gate
Make the deterministic build/ctest a merge blocker WITHOUT gating the stochastic run, in one
atomic change: (1) add `continue-on-error: ${{ github.event_name != 'schedule' }}` to the
workflow's time-boxed fuzz STEP — a stochastic PR crash is masked (advisory) while configure /
build-drivers / `ctest -runs=0` carry NO `continue-on-error`, so a real compile break still reds
the check; the nightly `schedule` keeps the step HARD-fail so the tracking Issue still opens;
(2) add `Fuzz smoke` to `MERGE_GATES_BLOCK_ALLOWLIST_RE` in `merge-gates.sh`. The check now reds
(and blocks) ONLY on a deterministic build/compile/ctest failure — the #1301 class — and the
paths-scoped `pull_request` trigger means it only appears on fuzz-relevant PRs. Both halves MUST
ship together (allow-listing without the step-guard would re-create the poller-jam); they do, in
this PR, with two `merge_gates.bats` cases locking the FAILURE-blocks + IN_PROGRESS-pending
contract.

### Filed as
This entry + the workflow + allow-list change shipped together in this PR (discretionary hardening
— no category backlog entry; the gate ships with the postmortem).

## 2026-06-15 · merge-watcher daemon (latent post-merge bug; fix branch `fix-merge-watcher-daemon-crash`) · unhandled `gh pr merge --auto` subprocess timeout crashed the whole daemon, stranding every registered PR

> Shared-infra outage (not a red-check escape): the long-lived `smatchet-merge-watcher`
> daemon died mid-run ~2026-06-15 and stopped polling ALL registered PRs. A
> `subprocess.TimeoutExpired` from `squash_merge_pr`'s `gh pr merge --auto` (`timeout=60`)
> escaped `handle_pass`'s `except RuntimeError`, unwound `daemon_loop`'s unguarded per-PR
> body past `except StopSignal`, reached `main`, and crashed the process.

### What escaped
No gate covered the daemon's crash-resilience. `squash_merge_pr` (merge-watcher.py) ran
`gh pr merge --auto` under `timeout=60` with NO try/except, while every caller relies on
the single-`RuntimeError` contract (`handle_pass`: `except RuntimeError`).
`subprocess.TimeoutExpired ⊂ subprocess.SubprocessError`, NOT `RuntimeError` — so it
slipped the contract. `daemon_loop`'s `for entry in entries:` body was likewise unguarded
(only `write_state` caught `OSError`), so the escaped exception unwound the whole loop past
the outer `except StopSignal` into `main`. No bats test exercised a squash timeout or a
per-PR exception — the crash path was untested.

### Root cause
Two-layer gate hole. (1) **Source contract not honored** — `_gh_json` (merge-watcher.py:644)
already normalizes `(OSError, subprocess.SubprocessError) -> RuntimeError` precisely so
callers' `except RuntimeError` holds; `squash_merge_pr` was added later as the queue-safe
`--auto` path and did NOT adopt that normalization, leaving a timeout/launch failure as a
raw non-`RuntimeError`. (2) **No loop backstop** — the per-PR body had no per-iteration
guard, so ANY unhandled exception from ANY sub-handler (not just this one) crashed the whole
daemon and stranded every other registered PR. The blast radius (all PRs, one shared daemon)
is the structural defect; the timeout was only the trigger.

### Preventing gate
Five, all in this PR. (1) **`squash_merge_pr` normalizes launch/timeout to `RuntimeError`**
(mirrors `_gh_json`) — the timeout now degrades to a clean `merge_failed` + retry. (2)
**Per-PR backstop** — the loop body is extracted to `process_registered_pr()` and wrapped:
`except StopSignal: raise` (clean Ctrl-C/SIGTERM shutdown MUST propagate) BEFORE
`except Exception: WARN + continue` — so one PR's failure can never crash the daemon or
strand the others. (3) **Per-CYCLE backstop** — the cycle body (`read_registry()` + the
per-PR loop) is wrapped in the same `except StopSignal: raise` / `except Exception: WARN +
skip-cycle` shape, because `read_registry` runs at cycle scope OUTSIDE the per-PR try and
raises a bare `RuntimeError` (malformed/non-list registry) or an uncaught `OSError`
(a concurrent session's tempfile-rename write / a transient Windows file lock) — the SAME
all-PRs-stranded crash class. Gates (2)+(3) together are the load-bearing structural gate:
every unhandled exception at PR scope OR cycle scope now degrades to a retry, never crashes
the daemon. (This cycle-scope hole was caught by an adversarial Workflow verification pass on
the diff BEFORE merge — itself the "gate, don't trust" pattern working.) (4) **Cascade
narrow-`except` widened** — a second adversarial Workflow pass surfaced a sibling instance one
layer down: `cascade_update_child`'s `gh api PUT update-branch` runs `subprocess.run(timeout=30)`
un-normalized, and the post-merge cascade loop guarded it with `except TimeoutError` ONLY.
`subprocess.TimeoutExpired` is a `subprocess.SubprocessError`, NOT a `builtins.TimeoutError`,
so a hung child slipped that clause and unwound out of `handle_pass` MID-cascade — contained by
gate (2) (daemon survives) but masked: every sibling after the hung child silently lost its
update-branch dispatch, surfacing only as a coarse per-PR WARN. Widened to
`except (TimeoutError, OSError, subprocess.SubprocessError)` so one hung child degrades to a
per-child ERR row and the cascade still dispatches to its siblings. (5) **7 bats regression
tests** (merge_watcher.bats): squash `TimeoutExpired`→`RuntimeError`; `handle_pass`
→`merge_failed` on squash timeout; per-PR backstop logs + continues across PRs; per-PR
StopSignal re-raise; per-cycle `read_registry` raise logs + continues; per-cycle StopSignal
re-raise; cascade hung-child `TimeoutExpired` degrades per-child + loop continues to siblings —
the two StopSignal tests are ordering guards that fail if the `except` clauses are swapped.

### Filed as
[`infra.md`](categories/infra.md) 2026-06-15 `daemon-loop-per-iteration-backstop-audit`
(P2) — audit the other agentic daemons for a missing per-iteration backstop + the
timeout-bearing `subprocess.run` sites that feed `except RuntimeError`-only callers.

## 2026-06-15 · PR #1265 · `cr-out-of-band` after CodeRabbit rate-limit skipped a code/CI harness review

### What escaped
PR #1265 (`Stabilize spawned UI test runner`, head `b271e5373`, merge
`9fd92514`) changed five files across CI, the spawned UI-test command path, the
standalone hidden loop, and a regression test. CodeRabbit selected those files
for processing, then posted its `Review limit reached` rate-limit comment and did
not produce an inline review. The merge gate was run and all CI was green
(including Bucket-E and the label-triggered Perf PR-fast rerun), but the
CodeRabbit condition was waived with `cr-out-of-band`. The escaped class is not a
known product defect; it is a code-bearing PR landing without the intended
automated CodeRabbit review signal.

### Root cause
CodeRabbit review capacity is external and the hard signal arrived only after the
PR existed. The existing `pr-burst-guard` cheapest form is advisory and counts
current open-PR pressure; it does not detect CodeRabbit's own rate-limit comment,
pause a code PR until review capacity returns, or require an explicit
rate-limit disposition before accepting `cr-out-of-band`. Once CR had skipped the
review, `cr-out-of-band` was the documented narrow escape hatch. The waiver
decision was deliberate and bounded by local validation, user validation, and a
green merge-gate run, but it still suppressed the CR signal the gate normally
expects.

### Preventing gate
Add a code-PR CodeRabbit rate-limit pause/disposition gate: when CR posts a
rate-limit / `review-skipped` comment on a non-pure-docs PR, the ship loop should
either wait/retry after the reported cooldown or require a `cr-disposition:`
marker recording the substitute review evidence before `cr-out-of-band` can be
treated as sufficient. This is the richer, load-bearing follow-up to the existing
`pr-burst-guard`; the pure-docs auto-downgrade remains a separate safe case.

### Filed as
[`infra.md`](categories/infra.md) `cr-rate-limit-code-pr-auto-pause` (new) +
[`process.md`](categories/process.md) `cr-out-of-band-disposition-trail`
(recurrence: #1265 had no disposition marker because CR skipped before review).

## 2026-06-14 · PR #1230, #1235, #1240 · direct/manual merge past PENDING→RED `Sanitizer (ASAN via MSVC)` — the non-required-Sanitizer direct-merge-bypass the #1242 poller fix structurally could not reach (now closed by the live required-context bind)

### What escaped
Three security-hardening PRs squash-merged to `develop` in a 6-min window — #1230
`fix(logging): redaction hardening` (22:09:06Z), #1235 `fix(security): network/bounds
hardening (Whisper redirect, cleartext base, MCP SSE bound)` (22:12:33Z), #1240
`harden(ui): cap image-preview dimensions at 16384` (22:15:36Z) — each with `Sanitizer
(ASAN via MSVC)` non-terminal/red at merge. All three: `autoMergeRequest=null`,
`mergedBy=alexandrosk0` → landed via a **direct/manual `gh pr merge` / `gh api … PUT
…/merge`**, NOT `--auto`. They merged in the window AFTER #1237 (22:01Z) but BEFORE the
#1242 `$blocking`-pending poller fix landed (22:33Z). Same non-required Sanitizer lane as
#1220/#1229/#1237; the product fixes are sound (security-hardening, each carries its own
coverage — cross-ref security.md #1230/#1235), no GitHub Issue owed.

### Root cause (blameless)
The #1242 fix that closed the four sibling escapes (#1237/#1232/#1227/#1220/#1198) extended
the **poller's** pending count to the `$blocking` set — but the poller is consulted ONLY on
the `--auto` / scripted path. These three merged via a **direct/manual merge**, which never
invokes the poller at all: GitHub-native branch-protection enforced only the 6 required
contexts at that moment, and `Sanitizer (ASAN via MSVC)` was NOT among them (the #1130
option-A Sanitizer half, still unbound at 22:09–22:15Z). So a direct PUT resolved "all
required green" and merged past the in-flight/red Sanitizer — the exact non-poller-merge-path
residual the #1237 entry explicitly predicted ("GitHub's native auto-merge has the same blind
spot … those checks are non-required") but that #1242 (a poller-only fix) structurally could
not reach. The escape is the MECHANISM (a direct merge bypasses every poller-side guard), not
a poller bug.

### Preventing gate
The gate already existed as a filed-but-unbound action — `sanitizer-required-context`
(tooling.md, the #1130 option-A Sanitizer half) — and it is now **bound live**: develop
branch-protection `required_status_checks.contexts` enforces **9** contexts incl. `Sanitizer
(ASAN via MSVC)`, `Sanitizer (UBSan via Clang)`, and `Coverage (windows-2022 +
OpenCppCoverage)` (confirmed `gh api …/required_status_checks` 2026-06-15). A required context
gates EVERY merge path — `--auto`, the merge button, AND a direct `gh api … PUT …/merge`
(GitHub refuses the merge until the required context is terminal-green) — so it closes the
direct-merge-bypass the poller never could. No new poller knob needed: promotion-to-required
is the correct hammer for the direct-merge path (vs the `Bucket-*` lane, intentionally
advisory → #1218's inverse downgrade-label route). **Residual now LIVE:** the bind landed
BEFORE its documented dependency — the ASAN-unsafe deep-nest fixture (`kDeepAdfDepth=400`,
still unhardened) — so the now-required Sanitizer lane can false-red and deadlock-by-reflex
every merge until the fixture is hardened. That prerequisite is therefore elevated P2 → P1.

### Filed as
[`tooling.md`](categories/tooling.md) `sanitizer-required-context` — status flipped to
**applied + bound (live — 9 required contexts confirmed 2026-06-15)**, escape list extended
#1230/#1235/#1240 (direct-merge-bypass variant); [`test.md`](categories/test.md)
`adf-deep-nest-fixture-asan-unsafe` — elevated **P2 → P1** (deadlock risk now live: Sanitizer
required while the fixture is still unhardened). No GitHub Issue — the three product fixes are
sound.

## 2026-06-14 · PR #1218 · force-merged via direct REST PUT past a CANCELLED `Bucket-E` UI-tests check (no scoped override label exists)

> User-authorized force-merge while landing the issue-comments feature (Jira
> read+count slice, PR-B of #1217/#1218/#1219). #1218 squash-merged `1aa25cf15`
> (2026-06-14T22:02:09Z) via `gh api -X PUT …/pulls/1218/merge` while `Bucket-E`
> was terminal **CANCELLED** (the 30-min job timeout killing a ~21-min Mesa
> software-GL startup hang, reproduced 2×). All 6 required branch-protection
> checks — incl. `Sanitizer (ASAN via MSVC)` — were green.

### What escaped
The poller's meant-to-block `Bucket-*` rule. `merge-gates.sh:374` blocks a red
`Bucket-*` (block-list `Coverage|Sanitizer|Bucket-|Perf PR-fast|Android security
gate`). The direct `gh api …/merge` path gates on the 6 GitHub *required* contexts
only — it never consults the poller — so the CANCELLED Bucket-E (non-required) did
not stop the merge. Same non-poller-merge-path class as #1130 (Coverage) and
#1220/#1229 (Sanitizer).

### Root cause
Two layers. (1) **Env-outage producer** — Bucket-E is dead env-wide
(`bucket-mesa-exe-boot` P1, infra.md): the Mesa software-GL exe can't boot / hangs
~21 min at the scenario step until the 30-min job timeout kills it (GH reports a
timeout as CANCELLED); zero terminal bucket-E in ~40 runs across all branches; CI's
own label "dead harness, not a flaky test". PR-B adds zero UI and bucket-E
exercises only mock/standalone backends, so the lane never touched the diff.
(2) **No scoped override** — of the five block-list members only `Test-delta gate`
and `Perf PR-fast` carry a downgrade label (tests/perf-out-of-band, `:376-378`);
`Bucket-*` (and `Coverage`/`Sanitizer`/`Android security gate`) have none. With the
lane un-greenable and no label to wave it through the poller, the only path to land
an otherwise-green PR was a raw direct PUT — which bypasses the ENTIRE block-list,
not just the one dead lane (the same keystroke would equally have passed a real red
Coverage/Sanitizer). The override DECISION was legitimate (confirmed env-outage,
zero diff exposure, all required green); it was executed via an unscoped mechanism
only because the scoped one does not exist.

### Preventing gate
Add a `bucket-out-of-band` (UI-lane) downgrade label to `merge-gates.sh` mirroring
tests/perf-out-of-band, so a confirmed env-outage on an advisory `Bucket-*` lane is
waved through the AUDITABLE poller path (labeled, logged in the `WARN: out-of-band
label(s) downgraded …` line, post-merge-strippable, postmortem-tracked) instead of
a raw direct PUT that escapes every block-list entry. NOT the #1130/#1220 "promote
to required" route — a `Bucket-*` lane is intentionally advisory (a 30-min Mesa lane
on every PR is wrong), so it needs the inverse: a scoped downgrade. Belt-and-
suspenders: a direct-PUT guard that refuses the merge while any block-list check is
non-green absent its matching out-of-band label (the general form, closing the
raw-PUT hole for all block-list members). The root-cause boot fix
(`bucket-mesa-exe-boot`) is the real cure — it removes the NEED for any override;
this gate makes the rare, legitimate override safe until then.

### Filed as
[`docs/self-improvement/categories/tooling.md`](categories/tooling.md) (2026-06-14, P2 — `bucket-ui-lane-out-of-band-label`: scoped downgrade label for advisory `Bucket-*` lanes + optional direct-PUT guard).

## 2026-06-14 · PR #1229 · merged while `Sanitizer (ASAN via MSVC)` was still PENDING — the non-required Sanitizer lane (same #1130 option-A hole as #1220) + the inherited ASAN-unsafe fixture

### What escaped
`fix(security): canonicalize alternate IP encodings before SSRF denylist (audit #14)` (head `a87ba4ea`) squash-merged to `develop` at 17:18:02Z while **Sanitizer (ASAN via MSVC)** was still running — the check started 17:17:28Z and did not reach terminal FAILURE until 17:23:50Z, ~6 min AFTER the merge. No override label. This is the merge-while-pending variant of the #1220 escape (which merged past a *terminal* red): the same non-required Sanitizer lane neither blocks a red NOR makes the merge wait for it to finish. `Sanitizer (UBSan via Clang)` passed (17:25:22Z). The product change (SSRF IP-canonicalization + 68 lines of new `AiEndpointSanitize.test.cpp`) is sound and tested.

### Root cause (blameless)
Same two holes as #1220 — the product fix is NOT implicated (no GitHub Issue owed):
1. **The red is a pre-existing fixture stack-overflow in the shared doctest rig, not a heap finding in the new SSRF parser.** The ASAN log shows `AddressSanitizer: stack-overflow` (no symbolized frames; MSVC ASAN aborts a stack-overflow without a backtrace) inside the `smatchet_tests` binary — the recursion-depth fixture class, same as #1220 / #1183 / #1215. The new IP-canonicalization code is non-recursive string parsing; ASAN found nothing in it. So #1229 *inherited* a red from a fragile fixture it did not touch.
2. **Sanitizer is non-required on every merge path, so the merge never waited for it.** Because `Sanitizer (ASAN via MSVC)` is absent from `project.config.json` `required_contexts` and live GitHub branch-protection, `gh pr merge --auto` resolved "all required contexts green" and merged at 17:18Z without waiting the ~6 min for Sanitizer to finish — a required context would have BLOCKED the merge until the lane reached terminal-success. This is the #1130 option-A Sanitizer half (never applied), the same hole that hit #1183 / #1210 / #1211 / #1220 on the ASAN lane.

### Preventing gate
Identical to #1220 — #1229 is a second same-day datapoint, not a new class:
- **Promote `Sanitizer (ASAN via MSVC)` (+ `Sanitizer (UBSan via Clang)`) to required contexts** (the #1130 option-A Sanitizer half). A required Sanitizer cures BOTH variants: it blocks a terminal red (#1220) AND forces the merge to wait for the lane to finish (#1229's merge-while-pending). Filed in `tooling.md` (`sanitizer-required-context`) — #1229 added to its escape list. NOTE the ordering dependency: harden the ASAN-unsafe fixture FIRST, else a required-but-flaky Sanitizer deadlocks merges.
- **Make the ADF deep-nest regression fixture ASAN-safe** (the inherited overflow source) so the shared rig stops false-reddening unrelated PRs. Filed in `test.md` (`adf-deep-nest-fixture-asan-unsafe`).

### Filed as
Folded into the #1220 filings (no new entries needed — same class): [`tooling.md`](categories/tooling.md) `sanitizer-required-context` (P1; escape list now #1220 + #1229) + [`test.md`](categories/test.md) `adf-deep-nest-fixture-asan-unsafe` (P2). No GitHub Issue — the SSRF product fix is sound and carries its own regression test.

## 2026-06-14 · PR #1227 · merged past RED `Coverage` + `Pillar 2 scanner` — #1130 `coverage-required-context` applied in config but never bound on GitHub, + two CI-infra false-reds

### What escaped
`fix(config): harden POSIX secret-at-rest perms` (head `d59e975d`) squash-merged to `develop` at 16:40Z with TWO terminal-RED checks on its head and **no override label**: **Coverage (windows-2022 + OpenCppCoverage)** (FAILURE 16:20Z) and **Pillar 2 scanner** (FAILURE 16:17Z). A third, non-required **Mobile texture-guard smoke (Mesa headless GL)**, completed FAILURE at 16:47Z — after the merge. `postmortem-owed.sh` flagged only Coverage; the Pillar-2 red was under-counted by the nudge. All three reds are CI-infra / environment fragility, verified — no product defect.

### Root cause (blameless)
1. **The #1130 `coverage-required-context` gate is applied in config but NOT bound on GitHub — so it does nothing for the exact merge paths that keep escaping.** #1130's preventing gate landed `Coverage` into `project.config.json` `required_contexts` + `ci.required_checks` (marked `applied 2026-06-14`), but its own resolution flagged that a **maintainer must run `setup-branch-protection.sh`** to make the context binding for GitHub-native merge paths — and that bind never ran. Live `repos/.../branches/develop/protection/required_status_checks.contexts` still enforces only six contexts (Test-delta gate · Windows + MSVC · Windows + MSVC (light) · Shell lint · Doc anchors + agent contract · Perf PR-fast) — Coverage (and Sanitizer) absent. So `gh pr merge --auto`, which waits on GitHub-required contexts only, sailed straight past the red Coverage exactly as in #1130 / #923. The fix is code-complete but GitHub-inert.
2. **The Coverage red was an OpenCppCoverage infra crash, not a real threshold miss** — `0% - 1 hit, 544 misses`, `No files were found … coverage/coverage.xml` (the instrumented binary produced no coverage data). The job reports an instrumentation crash identically to a genuine threshold failure, so an infra crash is indistinguishable from real breakage at the rollup.
3. **The Pillar-2 red was a transient base-ref failure, fail-closed by design** — `Pillar 2 scanner: FAIL — 'git diff origin/develop...HEAD' exited 128. Refusing to skip the scan on a diff error.` (the #518 fail-closed guard tripping on a fetch / shallow-clone failure, NOT a real UI-thread sync-I/O finding). Correct to fail closed; but a transient infra failure on a non-required scanner then merged past.

### Preventing gate
- **Bind the already-applied Coverage required-context** — maintainer runs `setup-branch-protection.sh` so live GitHub branch-protection matches `project.config.json`. Until bound, the "applied" `coverage-required-context` gate is inert for `--auto` / direct-merge. (Reinforced in the `coverage-required-context` tooling entry — recurrence logged, escalated P2 → P1, `Status` corrected to "applied (config only — GitHub bind owed).")
- **Harden the flaky producers so a transient infra failure cannot masquerade as a real red** — OpenCppCoverage "no / empty `coverage.xml`" must be a distinct, retried, clearly-labelled infra failure (not a `0%`-threshold red); diff-based gates (Pillar-2 scanner) must fetch the base ref robustly / retry before fail-closing on exit-128. Filed in `infra.md`. **Diff-gate half SHIPPED 2026-06-14 (feat/pillar2-fetch-depth):** the exit-128 was self-inflicted — the gates re-shallowed develop with `git fetch --depth=1 origin <base_ref>` after a `fetch-depth: 0` checkout, breaking the three-dot merge-base. Dropping `--depth=1` across all 5 diff consumers (`pillar2-scan.yml`, `dup-scan.yml`, `build-and-test.yml` ×2, `perf-pr-fast.yml`) + a `tests/bats/delta_gate_base_ref_fetch.bats` reintroduction-sweep closes it; no retry/unshallow needed. Coverage-producer half (a) still open.

### Filed as
[`infra.md`](categories/infra.md) (2026-06-14, P2 — CI-infra-flake reds masquerade as real breakage: OpenCppCoverage crash-vs-threshold + diff-gate base-ref robustness + the recurring Mesa Launch-smoke flake) + reinforced [`tooling.md`](categories/tooling.md) `coverage-required-context` (recurrence #1227; GitHub bind owed; P2 → P1).

## 2026-06-14 · PR #1220 · merged past RED `Sanitizer (ASAN via MSVC)` — Sanitizer never got the #1130 option-A promotion, + an ASAN-unsafe regression fixture

### What escaped
`fix(tracker): bound ADF parser recursion depth (security MEDIUM / Pillar 3)` (final head `2294521b`) squash-merged to `develop` at 16:17Z with **Sanitizer (ASAN via MSVC)** terminal-FAILURE (16:08Z, on the final commit — 9 min before merge, not a stale-check race) plus a non-required **Mobile texture-guard smoke (Mesa headless GL)** Launch-smoke flake. No override label.

### Root cause (blameless)
Two holes; the product fix itself is sound (no GitHub Issue owed):
1. **The escaped red is the regression FIXTURE, not the walker.** The walker is correctly bounded (`kMaxAdfRecursionDepth = 256`, threaded through both `CollectAdfText` + `ExtractAdfTextToStream`, graceful truncate + one-shot `WarnAdfDepthCapped()` WARN). The ASAN stack-overflow (`std::_Char_traits<char,int>::move`) is in the *test fixture*: a deep `nlohmann::json` tree whose recursive ctor/dtor overflows under ASAN's inflated frames. The author already diagnosed the fixture-vs-walker split (capped `kDeepAdfDepth` 5000 → 400) but 400 is still too deep under ASAN's instrumentation. Same ASAN-frame-fragility class as #1183 / #1215 (a regression guard that itself overflows under ASAN), NOT an escaped product bug.
2. **Sanitizer is non-required on every merge path — #1130 option-A promoted Coverage ONLY, never Sanitizer.** `Sanitizer (ASAN via MSVC)` is absent from both `project.config.json` `required_contexts` and live GitHub branch-protection, so `gh pr merge --auto` (required-contexts-only) merged straight past the red. **Lane-recovery confirmation (owed by the #1210/#1211 postmortem):** #1220 is the first PR with a head built past #1215 to run the ASAN lane — it confirms the #1183/#1210/#1211 ReDoS-timing false-red is GONE (no `CHECK(elapsedMs < …)` red), but the lane re-reddened for a *new* cause (the fixture overflow), and the same non-required structural hole let the new red through.

### Preventing gate
- **Give `Sanitizer (ASAN via MSVC)` (+ `Sanitizer (UBSan via Clang)`) the same option-A promotion Coverage got** — into `project.config.json` `required_contexts` + `ci.required_checks` with a docs-only self-gate companion so they don't deadlock, then the maintainer branch-protection bind. This is the #1130 option-A **Sanitizer half**, never applied. Filed in `tooling.md` (`sanitizer-required-context`).
- **Make the ADF deep-nest regression fixture ASAN-safe** — build the deep tree without `nlohmann::json`'s recursive ctor/dtor (manual iterative teardown), or guard the fixture depth under `__SANITIZE_ADDRESS__`, so the regression guard cannot itself stack-overflow under ASAN. Filed in `test.md`.

### Filed as
[`tooling.md`](categories/tooling.md) (2026-06-14, P1 — `sanitizer-required-context`: promote Sanitizer ASAN/UBSan to required contexts; #1130 option-A Sanitizer half) + [`test.md`](categories/test.md) (2026-06-14, P2 — ASAN-safe ADF deep-nest fixture).

## 2026-06-14 · PR #1212 · `tests-out-of-band` shipped a security behaviour change with no regression test (#1124 class)

### What escaped
`fix(tracker): disable redirect-following so the API token can't leak cross-host (security H4 / E2)` squash-merged to `develop` at 14:44Z under a `tests-out-of-band` label — changing product (`TrackerHttpUtils.{h,cpp}`, `JiraIssueMutation.cpp`) with **no `*.test.cpp` delta**. The `Test-delta gate` was FAILURE @ 10:27Z then SUCCESS @ 11:16Z on the *same* SHA (no new commit between). A non-required **Mobile texture-guard smoke** Mesa flake was also merged past.

### Root cause (blameless)
The new no-follow redirect policy (`MakeTrackerRedirectPolicy()`, `TrackerHttpUtils.h:27`, applied at `JiraIssueMutation.cpp:593`) is a **security property** — an attacker-controlled cross-host redirect must not carry the API token to the redirect target. It shipped with zero regression test (`tests/` contains no redirect-policy test — confirmed by recursive search; every `redirect` hit is unrelated `TestEnvGuard` directory-redirect noise), the test-delta requirement dismissed by `tests-out-of-band`. The override may itself be legitimate — a redirect-no-follow regression test needs an HTTP-redirect fixture that did not exist — but `tests-out-of-band` is a blunt instrument: it suppresses the requirement and creates **no durable obligation** to add the deferred test, so a security fix's regression test silently never gets written. Same class as #1124 (a legitimate override whose self-declared follow-up never happened). The preventing gate is therefore **not** "none / moot" — the owed test must be *tracked*, not evaporate.

### Preventing gate
A `tests-out-of-band` / `perf-out-of-band` override on a diff touching a **strict-zone / security trust-boundary** path must auto-file a tracked deferred-test obligation (a `test.md` entry or GitHub Issue) at ship — wired into the existing override-snapshot machinery (`mandatory-merge-snapshot-on-override-merge`) so the merge that consumes the label also records the owed test. Plus the concrete owed test here: a regression asserting tracker requests do not follow a cross-host redirect (auth header / token not re-sent to the redirect target). Filed in `tooling.md` + `test.md`. (The non-required Mesa Launch-smoke flake is the same structural non-required hole tracked by `sanitizer-required-context` / `coverage-required-context`.)

### Filed as
[`tooling.md`](categories/tooling.md) (2026-06-14, P2 — `out-of-band-on-trust-boundary-owes-tracked-test`; reinforces #1124 + `postmortem-owed-moot-override-false-positive`) + [`test.md`](categories/test.md) (2026-06-14, P2 — redirect-no-follow security regression test).

## 2026-06-14 · PR #1210, #1211, #1207, #1198 · auto-merged past RED Sanitizer (ASAN via MSVC) — same flaky ReDoS-timing class as #1183, in the gap before the fix (#1215) landed

### What escaped
Two PRs squash-merged to `develop` with the meant-to-block **Sanitizer (ASAN via MSVC)** lane RED and **no override label**: **#1211** (`fix(tracker): escape server-supplied values in JQL literals`, head `402998ea`) at 10:33Z, and **#1210** (`fix(security): contain AgentsMd override paths`, head `aa9e4f92`) at 11:31Z. Both had all six GitHub-**required** contexts green (Test-delta gate · Windows + MSVC · Windows + MSVC (light) · Shell lint (shellcheck) · Doc anchors + agent contract · Perf PR-fast). `Sanitizer` is on the merge-gates "meant-to-block" allow-list (`merge-gates.sh`) but is **not** a GitHub-required context — so the GitHub-native auto-merge path (`gh pr merge --auto`, which waits on required contexts only) merged both straight past the non-required ASAN red. Same flaky assertion as #1183: the `CallstackParser.test.cpp` ReDoS-sentinel wall-clock cap blown by ASan's instrumentation slowdown (a timing false-red — no `AddressSanitizer:` marker in either log). **Two further PRs (added on the owed-nudge's second pass) hit the identical sentinel false-red in the same pre-#1215 window and merged past the non-required ASAN lane the same way:** **#1207** (`feat(shortcuts): rebindable keyboard-shortcut foundation (PR1, behavior-neutral)`, head `3c5cc519`) at 10:58Z, and **#1198** (`fix(ui): reset layout rebuilds docking live instead of orphaning nodes`, head `f55f62bb`) at 11:37Z — both red on the exact same `CallstackParser.test.cpp(304) CHECK(elapsedMs < 2000)` (verified in both ASAN logs; no `AddressSanitizer:` marker). #1207's head predated #1215; #1198 merged ~7 min after #1215 reached `develop` but its own head was built before the fix, so the lane stayed red — a reminder that strict-off "merge the moment own-head checks pass" lets an in-flight PR escape on a flake already fixed on `develop`. Neither PR's product code (keybindings foundation / docking-reset) is implicated.

### Root cause (blameless)
Identical false-red to #1183 (the entry directly below): the ASAN lane's first hard step **"Run ctest under ASAN"** (`build-and-test.yml:956`, `ctest --output-on-failure`) runs the FULL `smatchet_tests`, including the ReDoS sentinel whose fixed `CHECK(elapsedMs < 2000)` deterministically blows under ASan's ~2-3× instrumentation slowdown. The structural hole is also identical: the **automated required-only merge path** (`--auto`) does not block on the non-required Sanitizer lane — so, unlike #1183's human-manual override, #1210/#1211 escaped with **no human in the loop and no override label** to mark the decision. The aggravating factor is **timing**: #1183's postmortem (filed 00:45Z, landed via #1209 at 09:47Z) had ALREADY diagnosed this exact flake and prescribed the fix, but the fix (#1215) did not land until 11:30Z. #1211 (10:33Z) and #1210 (11:31Z — one minute after #1215, but on a head built before it) both escaped inside that ~10 h window between diagnosis and fix-landing.

### Preventing gate
The root-cause false-red fix **landed as #1215** (`36521f72`, merged 11:30Z; verified an ancestor of `develop` HEAD): it wraps the ReDoS sentinel in `#if defined(__SANITIZE_ADDRESS__)` and widens the budget `2000 ms → 20000 ms` (`CallstackParser.test.cpp:309-315`). This is the exact "sanitizer-aware budget" remedy the #1183 postmortem prescribed, applied at the **test level** — which is strictly better than the prescribed "move the `--test-case-exclude` onto the `:956` step", because changing the assertion itself fixes the sentinel in BOTH the full-`ctest` (`:956`) and clean-subset (`:972`) steps at once; that half of #1183's prescription is therefore **mooted, not skipped**. **Verification residual (NOT yet confirmed green):** no completed post-#1215 ASAN run has been observed pass — `develop` merged four PRs in ~10 min (1211 → 1215 → 1210 → 1198) and each post-merge develop ASAN run was cancelled/superseded by the next push, while the only post-#1215 PR that ran the lane (#1198) carried a pre-#1215 head and stayed red. The lane-recovery confirmation is owed by the first PR rebased past #1215 (filed below). **Structural residual (accepted, same as #1183):** binding the automated required-only merge path to the non-required Sanitizer lane — promote it to a required context with a skip companion, or `enforce_admins=true` — is the deferred **#1130 option-A** branch-protection change (deadlock-risky while the lane was flaky; safer to land now that #1215 removed the false-red).

### Filed as
`docs/self-improvement/categories/test.md` — the 2026-06-07 P2 ReDoS-timing entry closed `applied (#1215)`; the 2026-06-13 P1 entry's ReDoS-timing subcase closed via #1215 (its INT_MAX-clamp subcase stays open). Both carry the post-#1215 **lane-green confirmation** as their residual (owed by the first PR rebased past #1215).

## 2026-06-14 · PR #1183 · manually merged past a pending→RED Sanitizer (ASAN via MSVC) check — a known flaky timing test

### What escaped
PR #1183 (`feat(mobile): CI smoke gate for the #1122 texture-guard crash class`) was **manually** squash-merged to `develop` at 00:45 by the human authority while the **Sanitizer (ASAN via MSVC)** check was still PENDING; it completed FAILURE at 00:53 (8 min post-merge). `Sanitizer` is on the merge-gates "meant-to-block" allow-list (`merge-gates.sh`) but is **not** a GitHub-required context, so no GitHub-native merge path blocks on it. `cr-out-of-band` was on the PR — that label downgrades **CodeRabbit only**, never a CI Sanitizer red. The merge landed **37 min after** the `safe-admin-merge-guard` (#1193) reached develop.

### Root cause (blameless)
Two layers, neither a product defect:
1. **The red was a false-red, not a memory-safety finding.** The "Sanitizer (ASAN via MSVC)" job's first step, **"Run ctest under ASAN"** (`build-and-test.yml:956`, `ctest --output-on-failure`, hard — not continue-on-error), ran the FULL `smatchet_tests` and failed on a known-flaky wall-clock assertion: `tests/Core/CallstackParser.test.cpp:304 CHECK(elapsedMs < 2000)` (a ReDoS sentinel — ASan's ~2-3× instrumentation slowdown blows the 2000 ms bound, measured ~3002 ms). No `AddressSanitizer: heap-*` marker anywhere in the log. This subcase was ALREADY known-flaky and `--test-case-exclude`'d — but only from the LATER **"Run sanitized doctest rig (ASan, clean subset)"** step (`:972`), NOT from the full `ctest --output-on-failure` at `:956` that actually produces the lane's red. The exclusion sits on the wrong step.
2. **`safe-admin-merge-guard` is opt-in.** `safe-admin-merge.sh` refuses a merge past a non-green allow-listed check (pending counts as non-green) — but ONLY when the merge is routed through the script. A manual GitHub-UI merge / raw `gh pr merge --admin` / `gh pr merge --auto` (which waits on required contexts only) never invokes it. A human manual merge bypasses the guard structurally, independent of its allow-list logic.

### Preventing gate
The merge itself was a **legitimate human-authority override** of a known-flaky check (AI_POLICY.md — humans own quality + cost): no new merge-time gate is warranted for the human-manual path. Binding that path would require `enforce_admins=true` / promoting the lane to a required_context with a skip companion — the deferred #1130 option-A item, a branch-protection change needing explicit human authorization and deadlock-risky while the lane is flaky. The concrete preventing action targets the ROOT TRIGGER (the false-red that invited the override): **fix the flaky `CallstackParser.test.cpp:304` ReDoS-timing assertion (sanitizer-aware budget / non-sanitized lane) AND move its `--test-case-exclude` onto the load-bearing "Run ctest under ASAN" step (`:956`)** so the meant-to-block Sanitizer lane stops manufacturing false-reds that train override-by-reflex. Residual (accepted, not fixed here): the opt-in nature of `safe-admin-merge-guard` — binding all merge paths is the deferred #1130 option-A branch-protection change.

### Filed as
`docs/self-improvement/categories/test.md` — updated the existing `CallstackParser` ASan-timing entry (2026-06-13, `asan-doctest-rig` wrap-up): the `:304` exclusion does not cover the full-ctest meant-to-block lane (`:956`), which red on #1183; elevated P2 → P1 (now a confirmed gate-escape trigger, not a latent flake).

## 2026-06-13 · PR #1180 · admin-merged past RED Bucket-C + Bucket-E (allow-listed blocking checks)

### What escaped
PR #1180 (the bucket-lane gate-hardening PR) was squash-merged to `develop` at 18:53 via `gh pr merge --squash --admin` while its **Bucket-C screenshot diff** and **Bucket-E UI tests** checks were RED (the new launch-smoke step it added was failing on the Mesa exe-boot). Both `Bucket-*` checks are on the merge-gates "meant-to-block" allow-list (`merge-gates.sh`, #923 fix). `--admin` bypassed GitHub branch protection. Net: a gate the PR itself introduced shipped to develop while red, red-walling bucket-C/E develop-wide (remediated by #1187 making the launch-smoke advisory).

### Root cause (blameless)
The admin-merge had **no programmatic green-check gate**. The orchestrator ran a pre-merge re-confirm as an informational `echo` (`... | if 0-failures "all green" else "FAIL: …"`) and then ran `gh pr merge --admin` as a **separate unconditional statement** — the echo's "FAIL: Bucket-C, Bucket-E" output did not, and could not, stop the merge. The `cr-out-of-band` justification (CR findings verified-fixed in the diff) was sound and unrelated; the failure was that the bucket-C/E reds were **live, real, non-overridden** checks, and the "admin only when everything is actually green" carve-out was not *enforced* — it was asserted in prose and printed, not gated on an exit code. Bare `--admin` is a foot-gun: it bypasses the very rollup the poller checks.

### Preventing gate
A `safe-admin-merge` guard the orchestrator MUST use instead of bare `gh pr merge --admin`: it reads the head's `statusCheckRollup`, and **refuses (non-zero exit, no merge)** if ANY required-or-allow-listed check (`Bucket-*` / `Coverage` / `Sanitizer` / the required contexts) is non-green — only a genuinely stale-BLOCKED-green PR can be admin-merged. This makes "admin-merge past a real red" structurally impossible while preserving the legitimate stale-BLOCKED-green carve-out. Plus the discipline rule: **never gate a merge on an `echo`** — the green assertion must be an exit code (`if ! all_checks_green <pr>; then abort`), never advisory text in the same command as the merge.

### Filed as
`docs/self-improvement/categories/tooling.md` — `safe-admin-merge-guard` (the wrapper + the never-gate-on-echo rule).

## 2026-06-13 · Issue #863 · config-skew sanitizer-nightly break (`-Werror,-Wunused-function`) reached `develop`

> Filed retroactively (the product fix already landed in `61b17427` / PR #945). The
> escaped class — not the specific symbol — is what this gate closes. GitHub Issue #863
> ("Sanitizer nightly failed (ASan+UBSan)"); CI runs `26997373785` / `27053572861` /
> `27083859902` (2026-06-05 → 06-07, three consecutive red nights); green again
> `27118115403` (06-08) onward.

### What escaped
The **PR-time CI gate** (the 5 required Windows MSVC checks). A regression that made
`Source/Core/src/AppController.cpp` fail to **compile** in the Lua-OFF config
(`-Werror,-Wunused-function` on the free function `LogLuaScriptFileProbe`) sailed through
every PR check green and was only caught post-merge by the **nightly Clang ASan+UBSan**
job — which builds the Lua-OFF config the PR jobs never compile. The sanitizer gate did
its job (it red-flagged the break) but **too late** (post-merge, on `develop`, for three
nights). Note also: the nightly auto-Issue (#863) mislabelled a **compile** failure as a
"runtime AddressSanitizer / UBSan report" — the binary never linked.

### Root cause (blameless)
`LogLuaScriptFileProbe(const char*, const std::string&)` had its **two call sites**
wrapped in `#if defined(SMATCHET_WITH_LUA_AUTOMATION)` but its **definition** left
unguarded at file scope. With Lua OFF the definition has zero callers; Clang at `/WX`
promotes `-Wunused-function` to a hard error and the TU never compiles. **Config skew**:
PR-time CI compiles only Lua-ON / MSVC configs, and MSVC `/W4` does not warn on an unused
internal-linkage free function the way Clang `-Wall` does — so no PR-gated job ever
exercised the Lua-OFF `-Werror` path that breaks. The asymmetry (def unguarded, refs
guarded) is invisible to every gate that ran pre-merge.

### Preventing gate
**New PR-time lint `unused-symbol-under-config-guard`** in
`agents/scripts/project/test-lint-rules.sh` (contract-card row in `AGENTS.md` §
Enforcement contract-card). It flags a column-0 free-function **definition** that sits
unguarded while **every** in-file reference is inside the TRUE branch of a **positive**
`#if defined(SMATCHET_WITH_*)` guard — exactly the dead-in-the-feature-OFF-build shape
that trips `-Werror,-Wunused-function`. A pure-bash preprocessor-depth heuristic (no
compiler / AST), modelled on the existing `cmake-local-gate-ci-scope` /
`no-glfw-in-core-headers` lints. `--selftest` + `tests/bats/lint_rules.bats` replay the
`61b17427~1` pre-fix shape (detected on line 293) and the #945 fixed shape (clean); a
regression-replay against the pre-fix `AppController.cpp` confirms it would have flagged
#863.

**Shipped WARN-first (advisory; calibration phase, same path as the DRY `duplication`
gate), scoped to the files CHANGED in the diff — NOT absolute-0.** This is a deliberate,
documented down-scope from the plan's preferred absolute-0: a clean-tree scan during
implementation surfaced benign idioms the per-file text proxy cannot statically separate
from the #863 shape — an out-of-line member def (`Type::method`, excluded via the `::`
discriminator), a real impl in the `#else` of a `#if !defined(SMATCHET_WITH_*)` (excluded
via the positive-guard discriminator), and a helper called only in a `SMATCHET_WITH_MCP`
path inside a TU that is itself MCP-gated (`CliCommandRunner.cpp` — irreducible from text;
3 residual advisory hits). Shipping absolute-0 over those would have **red-walled
develop** — the exact failure the plan's § Verification flagged as CRITICAL ("do NOT ship
a false-positive-prone gate"). WARN-first surfaces the #863 shape at PR time (the signal
the gate exists for) without that risk; the nightly Lua-OFF sanitizer build stays the
authoritative backstop, and the rule graduates to blocking once the FP rate is calibrated
low. A full `SMATCHET_WITH_*` permutation compile matrix was rejected as too costly for
prerelease (revisit if a second config-skew escape lands). `// SMATCHET_DEVIATION(rule=
unused-symbol-under-config-guard; …)` above the def suppresses.

### Filed as
[`docs/self-improvement/categories/infra.md`](categories/infra.md) — "`unused-symbol-under-config-guard`
PR-time lint (config-skew `-Werror` escape, #863)". Plus a separate one-line `infra.md`
backlog entry for the nightly auto-Issue mislabelling compile failures as runtime
sanitizer findings (not implemented this PR).

## 2026-06-11 · PR #1130 · merged past a RED "Coverage" check (non-poller merge path — #923 recurrence)

> Surfaced by the improved `postmortem-owed.sh` (this session's
> `feat/postmortem-owed-cleanup`): PR #1130 ("fix(mobile): guard ImGui 1.92
> dynamic-texture orphans on Android", merge `5fc21b34`) merged at 03:34:54 UTC
> while `Coverage (windows-2022 + OpenCppCoverage)` was terminal **FAILURE** (run
> completed 03:21:42, ~13 min before merge). No override label.

### What escaped
The meant-to-block **Coverage** check. Since #923 (2026-06-06) `Coverage` is on
the curated non-required-but-blocking allow-list in `merge-gates.sh`
(`Coverage|Sanitizer|Bucket-|Perf PR-fast|Android security gate`), so the
**poller** blocks a red Coverage. #1130 reached `develop` past a red Coverage
anyway — i.e. via a merge path that did NOT consult the poller.

### Root cause
#923's chosen remedy was **option (B)** — the poller-side allow-list — and its
**option (A)** (make `Coverage` a GitHub *required* context) was deferred. The
allow-list therefore binds **only poller-mediated merges** (the orchestrator's
`handle_pass` / the merge-watcher's `merge-gates.sh` poll). `Coverage` is still
**non-required** in `branch_protection.required_contexts`, so every GitHub-native
merge path that gates on *required* contexts only — `gh pr merge --auto` (GitHub
auto-merge gates required-only), an admin / direct `gh api …/merge`, or the merge
button — sails past a red non-required Coverage. #1130 took one of those paths.
The #923 fix closed the watcher-poller hole but left the non-poller paths exposed;
this is the same class recurring through the very gap option (A) was meant to close.
(Detection worked as designed — the post-merge detector flagged it; that is how
this entry exists.)

### Preventing gate
Take #923 **option (A)** — promote `Coverage (windows-2022 + OpenCppCoverage)` to
`project.config.json` `branch_protection.required_contexts` + `setup-branch-protection.sh`,
paired with a `coverage-skip.yml` companion (Pattern B) so docs-only / path-filtered
PRs don't deadlock on a never-run Coverage. A *required* Coverage binds **all**
merge paths (`--auto`, button, REST), not just the poller — closing the non-poller
hole. (Branch-protection change → maintainer approval.) Belt-and-suspenders: keep
the now-improved `postmortem-owed.sh` allow-list detection as the post-merge backstop.

### Filed as
[`docs/self-improvement/categories/tooling.md`](categories/tooling.md) (2026-06-11, P2 — promote Coverage to a required context + coverage-skip companion; #923 option A, the deferred half).

## 2026-06-11 · PR-less direct push `90cfd5d6`, `578d21ea` · docs(backlog) commits to develop bypassing PR/CI/CR

> Surfaced by the improved `postmortem-owed.sh` trigger 4 (direct-push detection,
> this session). Two `docs(backlog)` commits reached `develop` with no PR
> (`commits/{sha}/pulls == 0`): `578d21ea` (2026-06-04, "merge-gates poller scores
> absent required-check as pass") and `90cfd5d6` (2026-06-05, "file 2 more
> reduce-agent-prompt-bloat session learnings").

### What escaped
The **PR-only / branch-protection gate** for `develop` — no PR, no CI, no
CodeRabbit. Content was benign (backlog docs), but the gate was bypassed via the
repo owner's admin credentials (which branch protection does not stop).

### Root cause
Identical to the 2026-06-05 `a678741f` escape (same class): branch-state drift /
convenience direct-push to `develop`. The **preventing gate for this class was
already filed** on 2026-06-05 (the `pre-push` develop-guard hook, `tooling.md`)
but has **not yet been implemented** (still `Status: open`), so the class kept
recurring. Both commits predate this detection (2026-06-04/05) but were invisible
until trigger 4 existed — not a new escape *path*, just newly *seen* ones.

### Preventing gate
The already-filed **`pre-push` hook rejecting a `develop`/`main` same-named push
unless `SMATCHET_ALLOW_DEVELOP_PUSH=1`** (a local hard stop admin creds can't
silently bypass) — `tooling.md` 2026-06-05, P2. Recurrence (≥3 instances now:
`a678741f`, `578d21ea`, `90cfd5d6`) → **bump to P1**. No second system.

### Filed as
[`docs/self-improvement/categories/tooling.md`](categories/tooling.md) — recurrence note + P2→P1 bump on the existing `pre-push develop-guard hook` entry (2026-06-05).

## 2026-06-10 · PR #1124 · `tests-out-of-band` — override legitimate, but a self-declared "elevate to GitHub Issue at ship" never elevated

### What escaped
PR #1124 (shorten long UI texts behind `(?)` help-marker tooltips) merged to
`develop` carrying `tests-out-of-band`, which dismissed a **genuinely RED**
`Test-delta gate`. Two things to separate:

- **The override itself was legitimate.** #1124 added real UI logic (the
  `SmatchetHelpMarker` widget + a tab-aware Preferences footer that records
  `preferencesActiveTab`), so a RED Test-delta gate was *correct* — there is new
  untested surface. But the only honest coverage home is bucket-E **hover/tooltip**
  testing (ImGui Test Engine has no hover-surface tests today). The PR did the
  right thing: it filed a detailed `test.md` P2 entry (2026-06-10) with a concrete
  `test-author` next action (`ItemHover` on a marker inside the Assistant disabled
  block, both `Render` paths, FA-atlas-absent fallback). Disposition trail present.
- **The actual escape:** that same `test.md` entry also recorded a **UX Pillar 4
  (Accessibility) regression** — the ~38 long-form explanations moved from
  always-visible inline text to **mouse-hover-only**, so keyboard-only users lost
  access entirely — and stated it "should be elevated to a GitHub Issue at ship
  (user-observable, per `issue-triage.md`)". **That Issue was never filed.** A
  user-observable regression that `issue-triage.md` makes a mandatory GitHub Issue
  shipped with the intent-to-file recorded only in a backlog-row prose sentence no
  gate reads. (Filed retroactively during this postmortem as **#1128**.)

### Root cause
Blameless, two layers:
- **Test-delta has no honest "coverage-is-bucket-E-only" path.** A change whose
  only test home is hover/tooltip surface (which the harness can't yet drive) can
  only ship via `tests-out-of-band` + a backlog entry. That half worked as
  designed — the backlog entry is the disposition trail.
- **The self-elevation marker is unenforced (the real hole).** `issue-triage.md`
  mandates a GitHub Issue for a user-observable regression, but nothing connects a
  backlog/plan row that *declares its own intent to elevate* ("should be a GitHub
  Issue at ship") to an actual Issue. The signal lived entirely in prose; the
  ship-loop closeout never checked it, so the mandatory Issue was silently skipped.

### Preventing gate
- **New (process P2): `ship-time-issue-elevation-check`.** Extend the closeout
  sweep (`issue-sweep.sh`) to grep a merged PR's added
  `docs/self-improvement/categories/*` + `docs/plans/active/*` lines for an
  "elevate to … GitHub Issue" / "should be a GitHub Issue" marker; if found and the
  PR body carries no `Issue: #N` / `Fixes #N` to an open Issue, emit a closeout WARN
  + `[issue-propose]` line. Plus a one-line convention in `issue-triage.md`: a
  self-elevation marker owes either an Issue link in the PR body or a rewrite to
  "deferred — no Issue (reason)". (The Test-delta-bucket-E-only half is **not** a
  new gate — the existing backlog disposition is the correct mechanism.)
- Remediation already applied: missing Issue filed as **#1128** (a11y, P2, area:ui).

### Filed as
- [`categories/process.md`](categories/process.md) — `ship-time-issue-elevation-check` (P2, 2026-06-10, #1124).

## 2026-06-10 · PR #1110, #1095, #1096 · `cr-out-of-band` ×2 + `tests-out-of-band` — three overrides surfaced together by the postmortem-owed nudge

### What escaped
Three PRs merged to `develop` carrying an override label that dismissed a
non-required block. None shipped a defect; the SessionStart `postmortem-owed.sh`
nudge surfaced all three together. They are **three distinct classes** —
disposition differs per PR:

- **#1110** (mobile WS6 close-out, pure-docs) — `cr-out-of-band` dismissed a
  `CR finding gate` block raised by **two CodeRabbit false positives**: (F1)
  flagged the tier-less plan-ref `docs/plans/mobile-mvp-completion.md` as
  "missing `shipped/`", and (F2) claimed `docs/plans/INDEX.md` was out of sync
  ("gate RED"). Both refuted by deterministic ground truth on the head
  (`3cde8676`): `test-plan-ref-integrity.sh` exit 0 ("all 126 referenced plan
  paths resolve" — the tier-less `docs/plans/<slug>.md` form resolves against any
  tier, the intentional **move-proof** convention), and `test-plan-index.sh
  --check` exit 0 ("index up to date") with live CI "Doc anchors + agent
  contract" = success. CR re-flags this convention on every plan-archive PR
  because nothing teaches it the rule.
- **#1095** (ADR-0019 + a shipped-plan archive, pure-docs) — `cr-out-of-band`
  dismissed a CR **review-skipped** block whose cause was CodeRabbit's own
  **"Review limit reached" rate limit**, *not* a finding (CR never reviewed the
  diff). The override was correct, but it was a **manual** step on a pure-docs PR
  that CR could not have meaningfully reviewed anyway. (The `Test-delta gate`
  showing `cancelled` on this head is a CI concurrency-group artifact of a
  superseded run on a pure-docs diff — **not** a real escape; do not chase it.)
- **#1096** (off-thread the toolbar per-tracker append disk read) —
  `tests-out-of-band` dismissed a **genuinely RED** `Test-delta gate` on a
  **behaviour-preserving** off-thread perf refactor (logic moved to a worker, no
  semantic change, existing suite stayed green). This is the **same class
  already postmortem'd** twice: `2026-06-08 · #1021/#1016` and `2026-06-09 ·
  #1083`. No new gate — covered below by reference.

### Root cause
Blameless, per class:
- **#1110 (CR convention-blindness).** `.coderabbit.yaml` has no `path_instructions`
  entry for `docs/plans/**`, so CodeRabbit has no way to learn the repo's
  tier-less move-proof plan-ref convention or that `INDEX.md` is gate-synced by
  `doc-validation.yml`. It therefore re-derives both as defects every time a plan
  archives `active/` → `shipped/`, forcing a manual `cr-out-of-band` each time.
- **#1095 (no auto-downgrade for CR-can't-review on low-risk diffs).** A CR
  `review-skipped` caused by an upstream **rate limit** is an infra condition, not
  a signal about the diff. On a **pure-docs** PR (`is-pure-docs-diff.sh` true)
  there is nothing for CR to find, yet the gate still hard-blocks until a human
  hand-applies `cr-out-of-band` — a recurring manual override for a deterministically
  safe case.
- **#1096 (Test-delta has no behaviour-preserving-refactor exemption).** Same
  root cause as the two prior entries: `coverage-delta-gate.sh` `_classify_diff`
  has no exemption for `Source/Core/src/*.cpp` changes that **cannot** carry a
  desktop test delta by construction (behaviour-preserving refactor / cross-compile-only
  arm). Third recurrence — raises the priority signal on that already-filed residue.

### Preventing gate
- **#1110 → new (tooling P2): `.coderabbit.yaml` `path_instructions` for `docs/plans/**`.**
  Teach CodeRabbit the tier-less move-proof plan-ref convention (a `docs/plans/<slug>.md`
  reference with no `active/`|`shipped/`|`deferred/` segment is valid by design and
  must not be flagged as "missing a tier") and that `docs/plans/INDEX.md` is
  auto-synced by CI's "Auto-sync plan INDEX" job (don't assert it RED from a stale
  pipeline view). Stops the recurring false positives at the source so no future
  plan-archive PR needs `cr-out-of-band`.
- **#1095 → new (tooling P2): auto-downgrade CR `review-skipped`→WARN when cause is
  a rate limit AND the diff is pure-docs.** In the CR gate (`merge-gates.sh` CR
  condition), when CodeRabbit's review state is `review-skipped` with a
  rate-limit cause **and** `agents/scripts/core/is-pure-docs-diff.sh` returns true,
  treat it as WARN (the existing `cr-out-of-band` semantics) automatically — no
  manual label. Scoped to **pure-docs only** on purpose: CR's review stays a hard
  signal on any code diff.
- **#1096 → none new — already covered.** The behaviour-preserving / cross-compile-only
  Test-delta exemption is filed as `coverage-gate-platform-else-arm-exemption`
  (the `2026-06-08 · #1021/#1016` entry) with a behaviour-preserving-refactor P3
  residue; the `2026-06-09 · #1083` entry is a second recurrence. This is the
  **third** — the residue should graduate from P3 to P2 (signal raised in the
  filed entry).

### Filed as
- [`tooling.md`](categories/tooling.md) — `coderabbit-plan-ref-convention-path-instruction` (P2, #1110)
- [`tooling.md`](categories/tooling.md) — `cr-review-skipped-pure-docs-auto-downgrade` (P2, #1095)
- #1096 → no new file; priority-raise note appended to the existing
  `coverage-gate-platform-else-arm-exemption` residue line.

## 2026-06-09 · PR #1083 · `tests-out-of-band` — Test-delta gate RED on a dual-target compile-guard
### What escaped
The **Test-delta gate** (`scripts/dev/coverage-delta-gate.sh`) tripped RED on
#1083 and was waved through with `tests-out-of-band`. The product-code change
that triggered it was a single `#ifndef SMATCHET_EMBEDDED_IN_UNREAL` guard
wrapped around the **existing** `PendingShotStamp()` definition in
`SmatchetBugReportUi.cpp` — the function is byte-identical on the desktop test
target; the guard only stops it compiling on the DX12 / Unreal target (where
every call site is `#ifdef`'d out), silencing `-Wunused-function -Werror`. No
new runtime surface exists for the desktop test binary to assert, so the
coverage-keyed gate can never be satisfied and always trips RED.
### Root cause
**Not a new gate hole — a recurrence of an already-diagnosed, already-filed,
still-unapplied one.** The `test-delta-test-light-exemption` class was diagnosed
in the 2026-06-06 postmortem and filed to `infra.md`, but the carve-out classifier
was never implemented, so every legitimately-untestable correctness diff keeps
paying the `tests-out-of-band` + postmortem tax. #1083 is the ≥10th instance
across ≥4 unrelated work-streams. Additionally, the existing classifier spec
enumerated `static_assert`-only / logging-only / comment-only / CMake-only but
did **not** name the **preprocessor-guard-only** sub-case (a diff that only
adds/moves `#if`/`#ifdef`/`#ifndef`/`#else`/`#endif` around otherwise-unchanged
code) — exactly the #1083 shape — so even once built, the planned classifier
would have missed it.
### Preventing gate
**Escalate + extend the already-filed gate, not a new one.** The recurrence is an
*application* gap, not a *diagnosis* gap — a second duplicate entry would add
noise, not coverage. So: (1) escalated `test-delta-test-light-exemption` P2→P1
in `infra.md` (recurrence ≥10 PRs, still unapplied → the override+postmortem tax
now dominates); (2) extended its no-new-runtime-surface classifier spec to add
the **preprocessor-guard-only** sub-case, with a matching bats fixture called
out in the Concrete-next-action; (3) referenced #1016/#1021/#1083 as recurrence
evidence so `postmortem-owed.sh` dedupes them against the one open entry.
### Filed as
`docs/self-improvement/categories/infra.md` — `test-delta-test-light-exemption`
(escalated P2→P1, preprocessor-guard-only sub-case added, recurrence PRs logged).

## 2026-06-09 · PR #1074, PR #1075 · `cr-out-of-band` ×2 (batch tail) + a configure-time gate that FATAL'd all CI
### What escaped
Two things, neither of which shipped *broken* to develop, but both owe the ledger:
1. **`cr-out-of-band` ×2** — #1074/#1075 are the tail of the same close-gate-gaps burst as the 13-PR batch directly below; CodeRabbit's org-credit/rate-limit was still exhausted, so both merged with the label and no `cr-disposition:` trail. Same class + root cause as that batch.
2. **#1074's new MSVC toolset guard FATAL'd every Windows CI required check** (Coverage / Windows+MSVC / Windows-light / Perf-fast / Packaging). The guard read `build.msvc_toolset_pin` (`14.38`, a **local-dev** convention) and `FATAL_ERROR`'d when the compiler minor differed — but CI runners use their own consistent (non-14.38) toolset. This did **not** escape: the merge-gate correctly **blocked** #1074 until it was fixed (`NOT DEFINED ENV{CI}` → guard is local-only). The "gate I added needed a gate" irony.
### Root cause
(1) The `pr-burst-guard` (infra P1, filed for the batch below) is still open — a >10-PR burst by one author always blows CR's hourly quota; nothing throttles it. (2) A **gate that encodes a local-dev assumption (the pinned toolset) was applied unconditionally**, so it fired in the one environment (CI) where the assumption is false. The local-only intent lived in the comment, not the condition.
### Preventing gate
- For the `cr-out-of-band` tail: no NEW gate — same as the batch below (`pr-burst-guard` throttle + `cr-disposition` trail, both already filed). Override legitimate (CR billing-unavailable; content reviewed by the orchestrator + specialist agents per-PR).
- For the toolset-guard-broke-CI class: **rule — a configure-time / build gate that encodes a *local-dev* convention (a pinned toolset, a machine path, a `$HOME` assumption) MUST be scoped to local (`NOT DEFINED ENV{CI}`), or it breaks every CI runner.** Codified in the new infra self-improvement entry + the guard now carries the env-gate. Cheap future check: a reviewer/lint nudge on a new `message(FATAL_ERROR` in `CMakeLists.txt` that references a `project.config.json` *local* knob without an env-scope guard.
### Filed as
`docs/self-improvement/categories/infra.md` (local-dev gates must be CI-scoped; subagent build-dir reconfigure hazard).

## 2026-06-09 · PR #1046, PR #1049, PR #1052, PR #1053, PR #1056, PR #1057, PR #1058, PR #1059, PR #1060, PR #1061, PR #1062, PR #1064, PR #1072, PR #1075 · `postmortem-owed` batch (14 PRs) — `cr-out-of-band` ×14 + phantom red-checks

> **#1075 folded in (2026-06-09, post-merge of this entry).** A later
> same-class straggler from the same close-gate-gaps sprint, flagged by the next
> SessionStart nudge after this batch shipped. Identical disposition — routine
> `cr-out-of-band` + a phantom `CANCELLED`-beside-`SUCCESS` Test-delta twin
> (CANCELLED 14:27:17 + SUCCESS 14:27:27). No new RCA or gate; referenced here
> so `postmortem-owed.sh` dedupes it. Counts below updated 13→14 / 11→12.
> (#1075 is also covered by the `PR #1074, PR #1075` entry above, filed
> concurrently by PR #1078; the double reference is intentional — either entry
> dedupes it.)

### What escaped
A single SessionStart `postmortem-owed` nudge for **14 develop merges** (13 in
the original batch + #1075 folded in). Triaged against the live
`statusCheckRollup` (the snapshot ledger is uncommitted on develop — see Root
cause), **12 of 14 are detector false-positives, not real escapes**; 2 facets
are real-but-healed:

- **`cr-out-of-band` ×14 (all of them)** — every PR in a ~14-PR "close-gate-gaps"
  burst (#1046–#1075) carried `cr-out-of-band`. CodeRabbit's hourly per-author
  review quota was exhausted by the burst (CR posted its rate-limit auto-comment
  on #1046 and #1052), so CR could not review most of them in time → the label
  downgraded the CR block to WARN ×14. **Exact recurrence of the 2026-06-06
  #905–#908 PR-burst cascade.**
- **"red `Test-delta gate`" on #1072/#1062/#1064/#1060/#1058/#1059/#1049/#1075 —
  phantom.** Each is a `CANCELLED` concurrency-superseded twin sitting ~10 s
  beside a `SUCCESS` run for the same context (verified on #1072: CANCELLED
  13:21:47 + SUCCESS 13:21:57; and on #1075: CANCELLED 14:27:17 + SUCCESS
  14:27:27). The gate passed; GitHub merged on the SUCCESS run; the detector read
  the CANCELLED twin.
- **#1064 `Mobile — Android NDK arm64-v8a` (advisory) red — phantom.** A transient
  `sdkmanager` "Error on ZipFile" at the NDK install step on a `continue-on-error`
  lane outside the merge-gates meant-to-block allow-list — it can never block a
  merge, so it owes no postmortem.
- **#1062/#1049/#1046 `tests-out-of-band` — moot.** Test-delta gate was `SUCCESS`
  on the merge head; the override was non-load-bearing. **Recurrence of the
  2026-06-08 #991 moot-override class.**
- **#1072 `Sanitizer (UBSan via Clang)` — real-but-healed.** Genuinely
  `IN_PROGRESS` at the maintainer's manual merge (started 13:33:41, merge
  13:36:14) and only reached `SUCCESS` at 13:44:14 — a manual `PUT …/merge` fired
  past a non-terminal meant-to-block allow-list check, which then passed. No
  product harm; the automated poller would have blocked (the manual merge bypassed
  it).
- **#1046 `Bucket-E UI tests` red — real-but-healed.** The `Run bucket-E …`
  scenario step PASSED; the red was an `actions/cache` "Post Cache FetchContent
  _deps" teardown SAVE failure after the tests, manually merged past by the
  maintainer (Bucket- is on the meant-to-block allow-list, so the teardown-red
  twin tripped it).

### Root cause
Two independent gate holes plus a shared meta-cause:

1. **Detector over-reports (the dominant hole).** `postmortem-owed.sh`'s JQ_ROWS
   filter flags any `statusCheckRollup` row whose conclusion ∉
   {SUCCESS, SKIPPED, NEUTRAL}, with **no** reconciliation to (a) the latest run
   per context, (b) the merge-gates blocking scope (required ∪
   `Coverage|Sanitizer|Bucket-`), or (c) a genuine terminal FAILURE. So a
   CANCELLED concurrency twin, an advisory-lane flake, and an IN_PROGRESS-then-
   SUCCESS check all read identically to a hard required-check failure — 10 of the
   14 phantom rows come from this alone.
2. **PR-batching is prose-only.** `AGENTS.md` § Autonomous ship-loop "one PR per
   logical feature" is unenforced; nothing measures the burst or the CR
   rate-limit comment before opening PR N+1, so the quota blew exactly as on
   #905–#908.
3. **Meta-cause — the snapshot ledger is dark.** `merge-snapshots.jsonl` is
   uncommitted/0-bytes on develop, so `postmortem-owed.sh` runs **entirely on the
   degraded live-`statusCheckRollup` fallback**, where post-merge re-runs +
   CANCELLED twins + non-terminal rows are all visible. A lossless ADR-0017
   snapshot would record the single terminal conclusion per context at merge and
   starve both hole (1) and the #991 moot-override class at the source.

Blameless: no operator did anything wrong — the burst followed a legitimate
gate-hardening sprint, the manual merges were past genuinely-green test steps,
and the overrides were correct. Every false "owed" is a **gate-don't-trust
inversion**: the detector cries wolf 11/13, training the operator to wave the
nudge through — which is precisely how a real escape would slip past.

### Preventing gate
- **NEW (P1):** `postmortem-owed.sh` must reconcile the rollup the way
  `merge-gates.sh` does before flagging a `red-check` — dedupe to the latest run
  per context (drop CANCELLED-beside-SUCCESS twins / exclude CANCELLED), restrict
  to the merge-gates blocking scope (advisory lanes dropped), and require a
  terminal FAILURE.
- **ESCALATED P2→P1:** `pr-burst-guard` (infra) — a pre-ship check that counts
  open-PR / `gh pr create` rate (and/or detects the CR rate-limit comment) and
  pauses before blowing the quota. Second confirmed occurrence (#905–#908, now
  #1046–#1072) → escalated.
- **Reinforced (already filed, recurred):** `postmortem-owed-moot-override-false-positive`
  (tooling P2, #991 — #1062/#1049/#1046 again); `cr-out-of-band-disposition-trail`
  (process P3 — all 13 lacked a disposition trail);
  `mandatory-merge-snapshot-on-override-merge` (tooling P1, #966 — the dark-ledger
  meta-cause). No new entry for the #1072/#1046 manual-merge-past-running-check
  facet — the detector terminal-state fix covers the false nudge, and the
  bypass-the-poller theme is already tracked by `postmortem-owed-direct-push-blindspot`
  (tooling P2).

### Filed as
- `docs/self-improvement/categories/tooling.md` — NEW P1
  `postmortem-owed-overreports-nonblocking-and-cancelled-twins`; recurrence note
  on `postmortem-owed-moot-override-false-positive`.
- `docs/self-improvement/categories/infra.md` — `pr-burst-guard` escalated
  P2→P1 + recurrence note.
- `docs/self-improvement/categories/process.md` — recurrence note on
  `cr-out-of-band-disposition-trail`.

## 2026-06-08 · PR #1021, #1016 · `tests-out-of-band` override (load-bearing, both legitimate)

### What escaped
Nothing defective. Two PRs merged carrying a **load-bearing** `tests-out-of-band`
label that dismissed a RED Test-delta gate — both correct to ship without a new
desktop test:
- **#1021** (Phase-0 mobile triple-target build infra, Slices 0–2) — touched
  `Source/Core/src/Tracker/TrackerHttpUtils.cpp` + `Source/Core/src/SubprocessCapture.cpp`
  alongside build-only CMake/CI/preset files. The two Core edits are
  **cross-compile-only**: a `static_cast<std::int32_t>` that is an **identity no-op
  on the desktop test target** (LLP64 `long` is already 32-bit — it only narrows on
  LP64 Android/Linux), and a `std::string(ptr,length)` ctor swap living in a
  **Bionic-only `#else` arm the desktop unit-test binary never compiles**. No
  meaningful `*.test.cpp` delta is possible on the desktop test target; the edits
  were validated by the advisory `android-ndk-arm64` + `posix-core-check` jobs.
- **#1016** (AppController pImpl / sol2 header-lift) — a **behaviour-preserving
  refactor**; logic moved between TUs with no semantic change, so no new
  `*.test.cpp` is warranted (the unchanged existing suite already covers it and
  stayed green).

Both overrides were load-bearing (the Test-delta gate was genuinely RED and the
label dismissed it), but neither change is desktop-unit-testable and each was
validated by other means.

### Root cause
Blameless. The Test-delta line-classifier (`coverage-delta-gate.sh` `_classify_diff`)
has no exemption for two legitimate classes of `Source/Core/src/*.cpp` change that
**cannot** carry a desktop test delta by construction:
1. **Cross-compile-only edits.** A hunk confined to a platform `#else`/`#elif` arm of
   a `#if defined(<platform-macro>)` block is unreachable on the desktop test target
   (it compiles only under the other platform's toolchain); an identity cast that is
   a no-op on the test platform's type model is untestable there.
2. **Behaviour-preserving refactors.** Logic moved between files with no semantic
   change adds production-line churn the classifier counts as testable surface, even
   though the existing suite already covers it.
The classifier sees production `.cpp` churn + zero `*.test.cpp` delta and trips,
forcing a manual `tests-out-of-band` override for changes correct to ship without a
new test. (The existing auto-exemptions cover comment/log/`static_assert`/include/
catch-scaffold/build-only — not a real statement inside a platform `#else` arm.)

### Preventing gate
Extend `coverage-delta-gate.sh` `_classify_diff` with a **platform-guard exemption**:
while walking the diff, track `#if defined(<macro>)` / `#ifdef` / `#else` / `#elif` /
`#endif` nesting, and auto-exempt added/removed lines that sit inside an
`#else`/`#elif` arm of a guard keyed on a known cross-target macro set (`__ANDROID__`,
`__APPLE__`, `__linux__`, and the non-`_WIN32` else of a `_WIN32`/`WIN32` guard) —
unreachable on the desktop test target by construction, exactly like the existing
comment/log/include auto-exemptions. Filed to tooling (P2,
`coverage-gate-platform-else-arm-exemption`). **P3 residue** (same entry, harder to
classify mechanically — likely stays a manual override): (a) behaviour-preserving
cross-TU refactors like #1016; (b) an identity cast on the desktop-**reachable**
side — #1021's LP64 cast is compiled by both targets and is *not* `#else`-confined,
so the platform-arm exemption won't cover it (would need a separate
"no-op-on-test-platform" heuristic, probably not worth the complexity).

### Filed as
`docs/self-improvement/categories/tooling.md` 2026-06-08 —
`coverage-gate-platform-else-arm-exemption` (P2) + the refactor / identity-cast P3 residue note.

## 2026-06-08 · PR #991 · `tests-out-of-band` override (moot at merge — non-load-bearing)

### What escaped
Nothing defective. #991 (log Ollama streaming transport + HTTP errors) merged
carrying a `tests-out-of-band` label that was **moot by merge time**. The label
was applied on commit `3ef73d64` while the diff was logging-only; a later commit
`644b32be` then extracted the message assembly into pure helpers
(`OllamaStreamError.{h,cpp}` — `FormatOllamaTransportError`,
`FormatOllamaHttpError`) and added `tests/Core/OllamaStreamError.test.cpp`
(4 `TEST_CASE`s / redaction-aware), so on the merged head the **Test-delta gate
passes on its own "production + test files both changed" branch** —
`coverage-delta-gate.sh:447`. The override was no longer load-bearing, but the
label was never removed, so `postmortem-owed.sh` flagged a *resolved* override as
an escape.

### Root cause
Blameless — two gate holes, neither an agent/person:
1. **Stale-override hygiene.** An override applied mid-PR (when the diff genuinely
   tripped the gate) was not removed after a follow-up commit resolved the gate
   *in kind* (added the test). No step in the ship-loop prompts dropping a
   now-moot `*-out-of-band` label before merge.
2. **`postmortem-owed.sh` keys on label _presence_, not load-bearing-ness.** A
   resolved/moot override reads identically to one that actually dismissed a RED
   required check. So the detector raises a phantom "owed" nudge — the same
   false-positive class as the 2026-05-23 revert-prose detector bug (which matched
   commit *bodies* and flagged feature PRs that merely mentioned "revert").

### Preventing gate
Teach `postmortem-owed.sh` to **suppress an `*-out-of-band` flag when the override
was not load-bearing** — i.e. the named check is terminal-`SUCCESS` on the merge
head AND (for `tests-out-of-band`) the PR's diff carries a test delta
(`tests/**/*.test.cpp` add/modify), meaning the gate would have passed without the
label. Only a load-bearing override (the named check would be RED without the
label) owes a postmortem. Mirrors the 2026-05-23 subject-match tightening that
stopped phantom revert nudges. Filed to tooling. **Defensive sibling** (also
filed, the latent hole that would have forced a *real* override had `644b32be`
not added the test): teach `coverage-delta-gate.sh` to join multi-line `LOG_*`
continuations before the per-line classifier — a logging-only `LOG_` call wrapped
across lines (forced by `.clang-format` ColumnLimit 120, leaving an
identifier-bearing tail like `r.error.message.c_str());`) is currently classified
as real runtime surface and trips the gate, even though the whole statement is a
single no-new-runtime-surface log call.

### Filed as
`docs/self-improvement/categories/tooling.md` 2026-06-08 — two entries:
`postmortem-owed-moot-override-false-positive` (P2) +
`coverage-gate-multiline-log-join` (P3).

## 2026-06-08 · PR #995 (fix); escaped via an earlier merge · `test-shell-lint.sh` SIGPIPE-aborted (exit 141), blocking the required Shell-lint check on ALL open PRs

### What escaped
The required **Shell lint (shellcheck)** check went red on `develop` (~01:31 UTC 2026-06-08) and stayed red on every open PR built afterward (#993, #994, and any other). The failure was **exit 141 (SIGPIPE)**, not a real finding: `test-shell-lint.sh`'s deps rule extracted the first hit's line number with `lno=$(printf '%s\n' "$real_use" | head -1 | cut -d: -f1)`. Once a scanned script used an allow-listed tool on enough lines that `$real_use` exceeded the **64 KB pipe buffer**, `head` closed the pipe after one line → `printf` got SIGPIPE → under `set -euo pipefail` the **plain assignment** returned 141 → `set -e` aborted the whole gate. The script that crossed the threshold merged in the 00:51–01:31 window.

### Root cause
Two compounding holes:
1. **The gate's own CI run never reproduced the failure mode it ships under.** `test-shell-lint.sh` runs on the **msys2** dev shell locally (which sets `SIGPIPE` to `SIG_IGN`, inherited by children — so `printf` gets a benign `EPIPE` write error, not a signal) and passed **137/137**. CI runs on **ubuntu** with the **default** SIGPIPE disposition, where the same pipeline kills `printf` and trips `set -e`. The 137/137 local pass was a false green for the CI environment.
2. **Pipe-fragile idiom under `pipefail`.** `producer | head -N` in a plain assignment is inherently SIGPIPE-prone with `set -euo pipefail`; the gate had no rule against its own shape, and the failure was **data-dependent** (only trips past 64 KB), so it lay dormant until a large-enough script entered the scan set.

### Preventing gate
A bats regression in the **required** Shell-lint set that runs `test-shell-lint.sh` with the **default SIGPIPE disposition** (`trap - PIPE`) against a **>64 KB** unguarded-tool fixture and asserts a clean finding (exit 1), **never 141** — shipped in PR #995 (`tests/bats/shell_lint.bats` "many-line unguarded use does not SIGPIPE the gate"; fixture `tests/fixtures/shell_lint/known-bad-1-deps-manylines.sh`). Mutation-verified: the case fails (141) against the old pipeline. This makes the CI-only environment difference reproducible in the gate's own test suite, closing hole 1 for this class. Follow-up (filed below) generalizes hole 2: a lint forbidding `… | head` in a plain assignment under `pipefail`.

### Filed as
[`docs/self-improvement/categories/tooling.md`](categories/tooling.md) — 2026-06-08 P2: a shell self-lint rule flagging `<producer> | head` in a bare (`set -e`-exposed) assignment under `pipefail` as SIGPIPE-fragile, repo-wide.
## 2026-06-07 · PR #966 · vsync CR-953 follow-ups merged past RED Tests + Perf via tests-out-of-band + perf-out-of-band

### What escaped
PR #966 (`fix(vsync): honour --vsync/--no-vsync on hidden-window boot + config.set
string forms`) merged to develop carrying BOTH `tests-out-of-band` and
`perf-out-of-band` — i.e. it shipped past a red required Tests check AND a red
required Perf PR-fast check, each downgraded to WARN by its named override. No
`merge-snapshots.jsonl` line was written for #966, so the exact red checks can no
longer be reconstructed (post-merge re-runs overwrote the live rollup); only the
two override labels survive. postmortem-owed flagged it via trigger 2 (override
label), not trigger 1 (no lossless snapshot to read).

### Root cause
Blameless — three gate holes, no person:
1. **Perf gate is warmup-dominated.** A vsync change shifts frame pacing → the
   perf-pr-fast p99 ceiling fires; per the #963 postmortem this ceiling currently
   fires on *every* perf-relevant PR (cold-start frames dominate p99), so
   `perf-out-of-band` is the routine escape, not a rare exception. #966 is another
   instance of that still-open class.
2. **Override labels can't downgrade a re-run** — `perf-pr-fast.yml` reads the
   frozen `github.event.pull_request.labels` payload, so applying the label then
   re-running replays the old payload; the author had to mint an empty commit to
   apply it (already filed tooling P2).
3. **No lossless audit of what an override bypassed.** ADR-0017's merge-snapshot
   ledger was NOT written for #966, so the override-label merge left no record of
   which checks were red. The `tests-out-of-band` half is now unrecoverable — we
   cannot say which test was red.

### Preventing gate
NET-NEW (the auditability hole): **make the merge-snapshot ledger write mandatory
+ verified for any override-label merge.** The merge actors (orchestrator
`handle_pass` / git-janitor / merge-watcher) must append the ADR-0017
`{pr, mergeCommit, redChecks, overrideLabels}` line BEFORE an override-downgraded
merge (fail the merge if the append fails), and postmortem-owed (or a post-merge
job) must WARN when a develop merge commit's PR carried an override label but has
no matching snapshot line. That guarantees every override is auditable after the
fact, closing the "tests-out-of-band masked an unknown test" hole. The other two
holes already have owners — cross-ref `p99-gate-warmup-frame-exclusion` (tooling
P1, from #963) for #1 and the frozen-payload label read (tooling P2, PR #966) for
#2. Do not duplicate those.

### Filed as
`docs/self-improvement/categories/tooling.md` 2026-06-07 `mandatory-merge-snapshot-on-override-merge` (P1).

## 2026-06-07 · PR #945, #953 · cr-out-of-band overrides — legitimate (findings triaged out-of-band, none dropped)

### What escaped
PR #945 (multi-grid Slice 1a, GridLiveContext extraction) and PR #953 (full
vsync toggle) each merged with the `cr-out-of-band` label, downgrading
CodeRabbit's `COMMENTED + actionable` block to WARN. Override-label use owes a
postmortem per AGENTS.md regardless of legitimacy.

### Root cause
Blameless — designed use of the label, not a hole. Both PRs were reviewed
out-of-band of the CodeRabbit merge gate during the 2026-06-07 sprint:
- **#945**: the in-repo `code-review` agent (opus/high) reviewed pre-merge and
  caught 2 HIGH raw-pointer-across-async (backend-latch) bugs, fixed in-branch
  before merge. CR's COMMENTED findings were triaged against that pass.
- **#953**: CR's actionable findings were triaged into follow-up PR #966
  (`fix(vsync): honour --vsync/--no-vsync on hidden-window boot + config.set
  string forms (CR-953 follow-ups)`) — every actionable carried forward, none
  dropped.

### Preventing gate
none — override legitimate (label used as designed: review happened
out-of-band with a verifiable disposition for every actionable — in-branch
fixes for #945, follow-up PR #966 for #953). One conformance residue found
during this RCA: `merge-gates.md` says the label "MUST NOT stay on the PR
post-merge", yet it was still on both PRs (and `perf-out-of-band` on #963) —
all three stripped 2026-06-07. Residual class risk: the label *could*
silently drop findings if applied without a disposition trail; a cheap
tightening (label application must cite where each actionable was triaged,
plus a janitor sweep for stale post-merge labels) is filed in the § Filed as
entry rather than mandated here.

### Filed as
`docs/self-improvement/categories/process.md` 2026-06-07
`cr-out-of-band-disposition-trail` (P3).

## 2026-06-07 · PR #963 · perf-out-of-band override merged the 100 Hz floor past a red required Perf PR-fast check

### What escaped
PR #963 (raise the Pillar-1 floor 60 Hz → 100 Hz; p99 ceiling 16.67 → 10.0 ms)
was merged with the `perf-out-of-band` label, which downgraded a RED required
check (`Perf PR-fast (windows-2022)`) to WARN. The check failed on
`SmatchetUI::Draw` p99 **43.1 ms** and `drawEnsureCatalogAndInitialSync`
**41.4 ms** — both far over the new 10.0 ms ceiling AND over the prior 16.67 ms
floor. Merging past a required check via a documented override label is a
gate-escape class per AGENTS.md (override-label use owes a postmortem).

### Root cause
Blameless — two gate holes, not a person:
1. **The p99 ceiling is warmup-dominated.** Each PR-fast scenario's p99 is taken
   over a short frame window that includes cold-start frames (font-atlas build,
   first-frame layout, initial catalog sync). Those one-time spikes (40+ ms on a
   software-GL CI runner) dominate the 99th percentile, so the umbrella
   per-frame scope `SmatchetUI::Draw` reports a p99 that reflects warmup, not
   steady state. The ceiling therefore fires on every perf-relevant PR
   regardless of the cap value — it would have fired at 16.67 ms too; it was
   silent only because the ceiling was structurally inert until CR-949-1 made it
   live.
2. **No steady-state isolation in the gate.** `perf-compare.py` compares fresh
   p99 against the absolute ceiling with no warmup-frame exclusion, so a gate
   meant to protect steady-state framerate is gated on cold-start outliers.

### Preventing gate
Add **warmup-frame exclusion** to the p99 path: drop the first N frames (or
first M ms) of each scenario before the ring feeds `ComputeP99`, so the absolute
p99 ceiling measures steady-state work, not cold-start. The 10.0 ms (100 Hz)
ceiling then becomes enforceable for real and perf-relevant PRs stop needing
`perf-out-of-band`. This is the substance of the parked perf-gate-revival work
(`docs/plans/active/build-quality-velocity-hardening.md` #8/#13); the #963
override is the forcing signal to unpark it. Until it lands, perf-relevant PRs
that trip the umbrella warmup spike legitimately use `perf-out-of-band` (WARN),
and a RUN failure (build/exe/plumbing) still hard-blocks regardless of the label.

### Filed as
`docs/self-improvement/categories/tooling.md` 2026-06-07 `p99-gate-warmup-frame-exclusion` (P1).

## 2026-06-07 · PR-less direct push 93c63d0f · code-review model change shipped to develop bypassing the PR flow + 6 required checks

### What escaped
Commit `93c63d0f` (code-review agent `sonnet/high` → `opus/high`) landed on
`origin/develop` via a **direct push**, bypassing branch protection ("Changes
must be made through a pull request" + "6 of 6 required status checks") through
the repo-admin bypass — no PR, no CI, no `merge-snapshots.jsonl` line. The change
itself was trivial + explicitly user-directed; the escape is that **the escape
detector never saw it**. `postmortem-owed.sh`'s three triggers all key on a
merged PR (non-SUCCESS check on a merged head, override label on a merged PR,
a `Revert` commit) or the pr+mergeCommit-keyed snapshot ledger. A PR-less direct
push produces none of those, so the class is structurally invisible to the
SessionStart nudge — it owed a postmortem only because a human noticed in-session.

### Root cause
Two stacked holes, neither an agent/person:
1. **`postmortem-owed.sh` is PR-centric.** Every trigger derives from a merged PR
   or the pr-keyed snapshot ledger. A commit pushed straight to develop (admin
   bypass) never appears in `gh pr list` and writes no ledger line, so the
   detector is blind to direct-push escapes — the *highest-trust* escape (no
   review, no CI at all) is the one it cannot see.
2. **Local guard hooks are env-overridable with no audit trail.**
   `guard-head-drift.sh` (no direct commit to develop) and `guard-shared-tree.sh`
   (no HEAD mutation under a concurrent session) are defeated by
   `SMATCHET_ACK_BRANCH_DRIFT=1` / `SMATCHET_ALLOW_SHARED_SWITCH=1`. Legitimate
   escape hatches, but they leave no record that an override fired — so even the
   hook side offers the detector nothing to key on.

### Preventing gate
Add a **fourth trigger to `postmortem-owed.sh`**: in the develop scan window,
flag any non-merge commit on develop with **no backing PR** — its subject lacks
the `(#N)` squash-merge suffix AND `gh pr list --search <sha> --state merged`
returns nothing → "PR-less direct push, owes a postmortem", deduped by commit
SHA (as the PR triggers dedupe by `#N`). The subject-suffix half works offline
via `git log`, so the detector degrades gracefully when `gh` is down (it was
unauthenticated during this very incident). Secondary (optional): have the
override hooks append a one-line `{sha, override-name, branch}` record to a
committed audit log when an override fires, giving the detector a second,
hook-side source. Bats coverage: a direct-push fixture commit must produce a
`postmortem owed` line.

### Filed as
`docs/self-improvement/categories/tooling.md` 2026-06-07 `postmortem-owed-direct-push-blindspot` (P2).

## 2026-06-07 · PR #441 (escape origin), fixed by PR #937 · bucket-C/E green-but-broken for 2 weeks (continue-on-error masked total harness death)

### What escaped
The bucket-C screenshot-diff and bucket-E ImGui-Test-Engine jobs (the
"headless GL" validation lanes added by #441, 2026-05-24) showed **green on
every run while zero tests ever executed successfully on CI**. Observed
directly on #937's bucket-C run: `Passed: 0  Failed: 3`, step exit 1, job
green. Every visual/UI regression those lanes exist to catch was unguarded
for the whole period.

### Root cause
Two stacked holes, neither an agent/person:
1. **Incomplete Mesa provisioning**: the #441 install step copied only
   `opengl32.dll` from mesa-dist-win. Mesa ≥ 22 splits the driver —
   `opengl32.dll` is a 137 KB thin loader hard-requiring `libgallium_wgl.dll`
   (53 MB) + `libglapi.dll` beside it — so every exe in the build dir died at
   process start (`STATUS_DLL_NOT_FOUND`), before any test logic. Silent: the
   Windows loader writes nothing to the console.
2. **`continue-on-error: true` masks *total* harness death the same as
   *partial* flakiness**: the advisory lane was designed to tolerate flaky
   individual tests, but it equally swallows "the harness never ran at all" —
   `Passed: 0` and `Passed: 47, Failed: 1` look identical from outside
   (both green). No signal distinguishes an advisory lane that is degraded
   from one that is dead.

Fixed (the Mesa half) by PR #937: 3-DLL copy, strict final `cp` (fail loudly),
cache key bumped `mesa-dlls-24.2.5-v2`, verified by local two-phase repro +
a live CI run (`run_failure_count=0`).

### Preventing gate
A **launch-smoke hard step** in front of every advisory exe-running lane:
a NON-`continue-on-error` step that runs the freshly-provisioned exe once
(`Smatchet.exe cmd app.version --spawn --yes`) after Mesa install and before
the advisory bucket step. "The exe cannot even start" then fails the job hard
regardless of how flaky the tests behind it are — separating *dead harness*
(hard fail) from *flaky tests* (advisory). NOTE (corrected in PR #1180): the
outer `timeout` MUST sit ABOVE the app's own `--spawn` ready window
(`SMATCHET_SPAWN_READY_MS`, default 30 s — `--spawn` boots the full GUI app
+ MCP server, not a bare CLI). The first cut used `timeout 10`, which
undercut the 30 s ready budget and red-walled bucket-C/E on a slow-but-healthy
Mesa boot; the gate now pins `SMATCHET_SPAWN_READY_MS=30000` with a 45 s
outer hang-guard.
Plus, inside the advisory steps: treat `Passed: 0` with `Failed: > 0` as a
hard exit (a lane that passes nothing is not flaky, it is broken).

### Filed as
`docs/self-improvement/categories/infra.md` 2026-06-07 `bucket-lane-launch-smoke` (P1).

## 2026-06-07 · coverage.yml (since #834 graduation), fixed by PR #941 · documented `coverage-out-of-band` escape was implemented nowhere (prose-promise gate)

### What escaped
`coverage.yml`'s header has documented "Below-threshold PRs escape with the
`coverage-out-of-band` label" since the gate graduated to blocking
(#834, 2026-06-04) — but no code read the label: not the workflow, not
`merge-gates.sh`. The first PR that legitimately needed the hatch (#939,
structural measured-set expansion 70% → 64% while absolute coverage rose)
found it didn't exist; the merge path was blocked until the escape was
implemented mid-flight (#941).

### Root cause
The escape was specified in prose at graduation time and never wired —
exactly the "prose promise, no gate" class AGENTS.md § Merge gates warns
about, inverted: here the *escape* (not the gate) was prose-only. Nothing
validates that a documented override label has a reader.

### Preventing gate
A self-test-style lint: every `*-out-of-band` label string mentioned in
`.github/workflows/*.yml` comments or `AGENTS.md` § Merge gates must be
grep-matched by an implementation site (a `labels`-reading step in a
workflow, or a `merge-gates.sh` downgrade branch). Cheapest form: a case in
`agents/scripts/project/test-lint-rules.sh` (or `test-docs.sh`) that extracts
documented label names and asserts each appears in at least one non-comment
code line. Catches the class for all future labels.

### Filed as
`docs/self-improvement/categories/tooling.md` 2026-06-07 `oob-label-implementation-lint` (P2).

## 2026-06-07 · PR #939 · `coverage-out-of-band` override used (legitimate)

### What escaped
Nothing defective: #939 (multi-grid Slice 0 WS2) linked 5 real `JiraClient`
impl TUs into `SmatchetTests` for the catalog-build fixture, structurally
expanding the coverage denominator (70% → 64%) while **absolute covered lines
rose** (33 new test cases / 157 assertions; full rig 13,683 assertions green).

### Root cause
The line-rate threshold measures a ratio; adding production code to the
measured binary for legitimate fixture reasons dilutes the ratio without any
testing regression. This is the documented use case for the label.

### Preventing gate
none — override legitimate (structural measured-set expansion, absolute
coverage increased; the real follow-up — raising backend-impl coverage so the
class shrinks — is filed as a debt entry, `categories/debt.md` 2026-06-07).

### Filed as
`docs/self-improvement/categories/debt.md` 2026-06-07 `backend-impl-coverage-recovery` (P2).

## 2026-06-06 · PR #923 · auto-merged past a RED non-required "Coverage" check (spec inconsistency)

> Self-reported. The `smatchet-merge-watcher` auto-merged #923 (via
> `gh pr merge --squash --auto`) while the **non-required** `Coverage
> (windows-2022 + OpenCppCoverage)` check was RED — it was a `0x80000003`
> debugger-break crash from #923's own intentional `WARN`-on-false flaky-quarantine
> self-test under OpenCppCoverage (all 1314 tests PASSED; the process broke at
> teardown). `postmortem-owed.sh` did NOT flag it — by the gate's own design it was
> a clean merge (all 5 *required* checks were green).

### What escaped
A check that is **intended to block** (its CI step is literally named
`Capture coverage (blocking; --threshold 65)`) but is **configured non-required**
and **gate-ignored**. Two layers let it through:
1. The merge-watcher's gate (`merge-gates.sh`) only blocks on `isRequired==true`
   contexts (`GATE_FILTER` line 345: `$failing` is computed over `$req`, not all
   `$ctx`). This is **deliberate + tested** — `tests/fixtures/merge_gates_pass.json`
   contains a `non-required-fail` check and the "all gates pass → return 0" test
   asserts the gate PASSES past it.
2. GitHub auto-merge (`--auto`) likewise only gates on required checks, so even
   without the poller a non-required red never blocks `--auto`.

So #923 merged at its pre-fix head past the red coverage check, briefly leaving
develop's coverage job broken for any coverage-triggering PR. (Remediated same day:
PR #927 added `coverage.sh --no-breaks` so OpenCppCoverage's attached-debugger no
longer turns a failing/WARN assertion into a `STATUS_BREAKPOINT` crash.)

### Root cause
A **spec inconsistency**, not a code bug: `AGENTS.md` § Merge gates prose says
*"Never merge past ANY red check — required or not,"* but the merge-gates
implementation + its bats contract deliberately **ignore non-required checks**, and
`Coverage` (intended "blocking") is configured non-required with no skip-companion.
The prose policy and the tested implementation directly contradict; the watcher
followed the implementation. Coverage rarely runs (path-filtered to Source/tests),
so the contradiction lay dormant until a coverage-triggering PR with a red coverage
job hit the watcher.

### Preventing gate
**Resolve the inconsistency — a DESIGN DECISION surfaced to the maintainer (this
session), one of:**
- **(A)** Make `Coverage (windows-2022 + OpenCppCoverage)` a **required** check
  (`project.config.json` `branch_protection.required_contexts` + `setup-branch-protection.sh`)
  **and** add a `coverage-skip.yml` companion (Pattern B) so docs-only PRs don't
  deadlock. The watcher's existing required-only gate then blocks it. (Branch-protection
  change → maintainer approval.)
- **(B)** Add a curated **non-required-but-blocking allow-list** to `merge-gates.sh`
  (broaden `$failing` to include non-required contexts whose name is NOT advisory
  and IS in the allow-list — e.g. Coverage, Sanitizer, Bucket-E), update
  `merge_gates_pass.json` + add a bats case. Keeps truly-advisory checks
  (`Duplication scanner (advisory)`) non-blocking. (Code change; contradicts the
  current tested "non-required → pass" contract, hence needs the explicit decision.)
- **(C)** Accept Coverage as advisory — rename the step to drop "blocking" and
  document that only required checks gate merges. (Cheapest; weakens Pillar-1/3 coverage
  enforcement.)
Filed to `infra.md` (P1). **RESOLVED — maintainer chose (B), shipped in PR #933:**
`merge-gates.sh` `$failing` now computes over all `$ctx` and blocks a failing check
when it is required OR (non-required AND name matches `Coverage|Sanitizer|Bucket-`
AND not "advisory"); non-allow-listed non-required reds still pass (contract
preserved — verified by a direct jq test + a new `merge_gates.bats` case). The
allow-list regex is the single extension point to gate more checks later.

### Filed as
`docs/self-improvement/categories/infra.md` — *merge-gates non-required-red policy
(AGENTS.md "never merge past any red" ⇄ tested "non-required → pass" contradiction)* (P1, decision-pending).

## 2026-06-06 · PR #905, #906, #907, #908 (recurring class: #892, #894, #896, #897, #898) · 6-PR burst exhausted CodeRabbit quota → override cascade

> Surfaced while merging the build-quality-velocity-hardening Sprint-1 PRs: a
> 6-PR-per-feature split blew CodeRabbit's hourly review quota, and the
> `Test-delta gate` fired on test-light correctness fixes — both waved through
> with override labels.
>
> Covers (clears the owed nudges): PR #905, PR #906, PR #907, PR #908, and the
> recurring funcsize instances PR #892, PR #894, PR #896, PR #897, PR #898.
> Also PR #915 (Sprint-1 hygiene finish) and PR #917 (#22 SHA-pin + Lua-mirror
> smoke) — same root cause (test-light correctness diffs tripping `Test-delta
> gate` → `tests-out-of-band`). The preventing gate has since SHIPPED: PR #918
> taught `coverage-delta-gate.sh` to auto-exempt no-new-runtime-surface diffs, so
> this class should stop requiring the override going forward.

### What escaped
Two gate classes, both via sanctioned-but-cascading overrides:
1. **CodeRabbit never reviewed #905–#908** — `cr-out-of-band` downgraded the CR gate to WARN on all four — because a 6-PR burst exhausted CR's hourly per-developer quota. The green `CodeRabbit` / `CR findings (0 actionable)` checks were **status-only default-passes**, not real reviews (the only CR comment on the unreviewed PRs was the rate-limit notice). Nothing prevented opening PRs faster than CR's quota; CR demonstrably adds value (it caught a real `STL1001` terminology/accuracy issue on #909, which *was* reviewed before the limit).
2. **`Test-delta gate` fired RED on legitimately test-light correctness changes** — #906 (a `LOG_WARN` replacing an empty catch) and #907 (a compile-time `static_assert`) this session, and recurrently #892/#894/#896/#897/#898 (funcsize decompositions) — each merged via `tests-out-of-band`. The gate has no exemption for diffs that are inherently compile-time-tested / logging-only / no-new-runtime-surface.

(Also 2 admin force-merges of strict-`BEHIND` #908/#911 — deliberate, conflict-free, user-authorized to beat concurrent plan-doc churn; no gate owed per [ADR-0013](../adr/0013-solo-no-required-review.md), same as the 2026-05-23 entry.)

### Root cause
1. **CR quota**: the PR-batching rule (`AGENTS.md` § Autonomous ship-loop default — "one PR per logical *feature*… related slices accumulate on one branch") was violated. Sprint-1 was split into 6 subsystem PRs opened back-to-back, exceeding CodeRabbit's hourly per-developer limit. The rule is prose-only — nothing measures the burst or warns before it blows the quota.
2. **Test-delta shape**: `coverage-delta-gate.sh` keys purely on coverage / test-file delta. A correctness change with no new runtime surface (a `static_assert`, a `LOG_*` line, a marker/comment, a CMake edit, a pure relocation) *cannot* add coverage, so it always trips → recurring override. ≥7 PRs across two unrelated work-streams hitting the same override shows the gate's shape — not the PRs — is wrong.

### Preventing gate
1. **`pr-burst-guard`** (NEW) — a pre-ship check (wired into `scripts/dev/pre-ship.sh` / the autonomous ship-loop) that counts the author's open PRs + recent create-rate and WARNs (or pauses the loop) before opening a PR that would exceed CodeRabbit's hourly quota — enforcing the PR-batching rule mechanically instead of by prose. Filed to infra.
2. **Test-delta test-light exemption** (NEW) — extend `coverage-delta-gate.sh` to auto-PASS (no override needed) a diff whose product-code change is provably compile-time-tested / no-new-runtime-surface: `static_assert`-only, logging-only (`LOG_*` additions), comment/marker-only, or CMake-only. Removes the standing incentive to reach for `tests-out-of-band`. Filed to infra.

### Filed as
[`docs/self-improvement/categories/infra.md`](categories/infra.md) — two entries: `pr-burst-guard` (CR-quota-aware PR spacing) + `test-delta-test-light-exemption`.

## 2026-06-05 · PR #880, #881, #882 · required-but-path-filtered check deadlocked product-only PRs

> Discovered while a merge-gate poller exhausted its window against three PRs that
> were green on every other required check yet stuck `BLOCKED`.

### What escaped
The **branch-protection required-checks configuration** itself. `Doc anchors +
agent contract` is a **required** context (`project.config.json` §
`branch_protection.required_contexts`) but its workflow `doc-validation.yml` was
**path-filtered** to docs/agents paths. On a PR touching none of those paths the
workflow never runs → the required context is never reported → GitHub holds the
PR `BLOCKED` forever. No gate flagged that making a path-filtered workflow a
*required* context creates a permanent deadlock for any diff outside the filter.

### Root cause
The required context was added to live branch protection without a companion
always-runs emitter. The deadlock only manifests on a PR touching **none** of the
filtered paths — rare, because almost every PR also touches a `.md` (a plan / ADR
/ backlog update) which trips the filter. So it lay dormant: the last 8 pure-product
PRs (#766–#844) all merged 2026-06-03/04 *before* the context became live-required,
and #880/#881/#882 (pure product/test diffs) are the first to hit it. The merge-gates
poller's own `req-missing` detector (#877) correctly *flagged* the block — detection
worked; what was missing was a gate preventing the deadlock-prone config.

### Preventing gate
PR #884 — `doc-validation.yml` drops its `pull_request.paths` filter and the
`Doc anchors + agent contract` job **self-gates** (a `Detect doc-relevant changes`
step runs the real validation or no-ops green), so the required context is reported
on **every** PR. Durable class-fix (filed below): a selftest asserting every
`branch_protection.required_contexts` entry maps to a workflow that runs
unconditionally on `pull_request` (no `paths:` filter, or an internal self-gate) —
so a path-filtered required context can never be re-introduced.

### Filed as
`docs/self-improvement/categories/infra.md` — *required-context ⇄ unconditional-workflow parity selftest* (P1).

## 2026-06-05 · develop direct-push (`a678741f`) · direct push to `develop` (no PR/CI/CR)

> Self-reported. A one-line docs link fix was committed + pushed straight to
> `develop`, bypassing the PR/CI/CodeRabbit gates, because the orchestrator was on
> the `develop` branch (from a prior `git checkout develop` to start merge-gate
> pollers) and never switched back to the intended feature branch before
> `git commit` + `git pull && git push`.

### What escaped
The **PR-only / branch-protection gate** for `develop`. The fix (`a678741f` —
`docs/agent-rules/delegation.md`, adding the `../../` prefix to the
`scratchpad-recall` skill link) reached `develop` with no PR, no CI run, and no
CodeRabbit review. Branch protection (strict + required checks) did not block it
because the push used the repo owner's credentials (admin bypass).

### Root cause
Branch-state drift in a long multi-PR session. The orchestrator ran
`git checkout develop` to start the merge-gate pollers (which don't need a feature
branch), then — several steps later, fixing a CI failure on PR #858 — edited
`delegation.md` and `git commit`ed WITHOUT re-checking `git branch --show-current`.
The commit landed on local `develop`; `git pull --no-edit` (clearing a
non-fast-forward) then `git push` sent it to `origin/develop`. The content was
correct + locally-verified (`test-markdown-links` + `test-portable-purity` passed),
so no breakage shipped — develop's latent broken link was actually fixed — but the
gate was bypassed. The intended target was `claude/slice1-pre-first-push-gate`
(#858), which now inherits the fix via update-branch.

### Preventing gate
A git **`pre-push` hook that rejects any direct push to `develop` / `main`** from a
local same-named branch (a `develop -> develop` push) unless an explicit
`SMATCHET_ALLOW_DEVELOP_PUSH=1` escape is set — turning the branch-protection
contract (which admin credentials bypass) into a **local hard stop**. Pairs with an
orchestrator discipline: **verify `git branch --show-current` immediately before
every `git commit` in a multi-branch session** — the pollers' `git checkout develop`
is the recurring trigger for branch-state drift.

### Filed as
[`docs/self-improvement/categories/tooling.md`](categories/tooling.md) (2026-06-05, P2 — pre-push develop-guard hook + branch-verify discipline).

## 2026-06-04 · PR #844 · override label (`tests-out-of-band`)

> Flagged by `postmortem-owed.sh` because #844 merged carrying a `tests-out-of-band`
> override. Recorded for completeness; the override was **legitimate** — no new gate
> owed. Blameless: the gate worked, the escape hatch was used as designed.

### What escaped
The **Test-delta gate** (`FAIL: Source/Core/ changes without test deltas`) was
dismissed on #844 by the `tests-out-of-band` label. #844 shipped `Source/Core`
changes with no accompanying test delta.

### Root cause
#844's `Source/Core` diff was entirely a **build-define relocation** — moving
`NOMINMAX` / `WIN32_LEAN_AND_MEAN` out of two `.cpp` files into
`target_compile_definitions` (for the PCH-off publish path) plus dead-include /
dead-variable cleanup — all confined to `Source/Core/src/Ui/`, the **light** lint
zone. Ui is **excluded from the coverage surface** (`project.config.json`
`coverage.excluded`) and is exercised by **bucket-C/E screenshot tests**, not ctest
unit tests. A compile-define move + dead-code removal has **no executable-logic
surface a unit test could assert**, so the Test-delta gate's demand cannot be
satisfied in kind — the override label is the gate's intended escape hatch for
exactly this case, and the merge carried a justification comment naming the zone.
No breakage shipped (develop's post-merge build-and-test was green).

### Preventing gate
**None — override legitimate** (Ui-zone compile-define + dead-code change; the
`light` zone is coverage-excluded and bucket-C/E-tested, so no unit-test delta is
meaningful). A *possible* future tightening — auto-exempt diffs confined to the
`light`/`Ui/` zone that add or remove no executable statements, so the label isn't
needed — is **deferred**: a reliable "no logic changed" classifier is non-trivial
(real Ui logic changes must still demand tests), and the manual label + zone-citing
justification is the correct lightweight control today. Recorded, not gated.

### Filed as
No new category entry (no gate owed). This ledger entry is the record.

## 2026-06-03 · PR #792 · red-check (non-required doc-validation gate) — THIRD recurrence, gate still unapplied

> Same class as the two entries below (#780/#784 and #771/#774/#776/#778). Logged
> separately so `postmortem-owed.sh` dedupes #792, and to record that the
> already-filed preventing gate has now been escaped a **third time in one day** —
> escalation, not a new gate.

### What escaped
#792 (`plan: ci-build-time-reduction`) merged with **"Doc anchors + agent
contract" = `failure`** on its head (`b648abb8`), no override label. It shipped
two doc-validation defects to `develop`: an **MD028** blank-line-in-blockquote in
`docs/plans/deferred/self-improvement-one-entry-per-file.md` (carried by an
active→deferred `git mv`), and a **broken `AGENTS.md §` anchor ref** in
`docs/plans/shipped/ci-build-time-reduction.md:116` (`§ Scope-reduction edits +
final-check grep` — an inline mid-bullet bold the anchor-collector never registers
as an anchor, compounded by `+` being a `TERMINATOR_CHARS` split point). Both
`md_lint --all` + `test-doc-anchors` scan tree-wide, so the red surfaced on every
subsequently-opened PR. The anchor half was healed independently by a parallel
session in **#795** (merged 14:26, repointed to `§ Process rules § Scope-reduction
edits`); the **MD028** half was still live on develop and is healed by #793 — two
sessions hit the same escape, a side-effect of the third recurrence going unnoticed
long enough for concurrent heals.

### Root cause
**Identical to the filed gate hole** — "Doc anchors + agent contract" is still not
in the `develop` required-status-check set (required: `Test-delta gate`,
`Windows + MSVC` ×2, `Shell lint`). Timeline rules out a stale-pending read: the
doc job was terminally `failure` at 14:05:19, #792 merged at 14:09:05 — ~4 min
later. So the red was visible and terminal at merge. The prose rule ("never merge
past ANY red check") + the filed structural gate both already exist; the gate was
simply **never applied**, so the advisory-only state bit a third time. This is now
a pattern: a prose rule cannot hold a discipline that a one-click/poller merge path
keeps defeating — only the required-check flip removes the path.

### Preventing gate
**No new gate — applied the existing overdue one.** The fix was the already-filed
infra entry "make the doc-validation contexts required": **"Doc anchors + agent
contract"** added to `project.config.json` `branch_protection.required_contexts`
+ `ci.required_checks` and pushed live via `setup-branch-protection.sh`
(develop required set 4 → 5). **APPLIED 2026-06-03** — GitHub now blocks any
merge with that job RED, removing the merge path that defeated the prose rule
three times. The third recurrence escalated the entry **P2 → P1**; applying it
closes the structural hole. No second system; this postmortem is the escalation
evidence that finally drove the fix.

### Filed as
[`docs/self-improvement/categories/infra.md`](categories/infra.md) 2026-06-03
"doc-validation gates are NON-required" — **escalated P2 → P1** with #792 added as
the third recurrence.

## 2026-06-03 · PR #780, #784 · admin-merged past a red check

### What escaped
The orchestrator direct-merged two PRs (`gh api -X PUT … /merge`) while a check
was RED: #780 past a red **CR-findings** check, #784 past a red **"Doc anchors +
agent contract"** doc-validation job. Each shipped real breakage to `develop`
(an unaddressed CR finding; a `SMATCHET_DEVIATION` portable-purity leak + a
dangling `active/` plan ref) that needed a follow-up heal (#781, #785).

### Root cause
The merge decision gated only on the **four required** checks + CR-pass, treating
any **non-required** red check as ignorable. "Non-required" governs what *blocks*
in GitHub — it does not mean the failure is fake. Compounded by using a direct
admin `gh api` merge, which bypasses the gate-poller that would have surfaced the
red job. The orchestrator had local evidence the doc-suite was red but merged on
the required-only signal anyway.

### Preventing gate
Encoded the rule in `AGENTS.md` § Merge gates: **never merge past ANY red check,
required or not** — every check on the head must be terminal-green before a
squash-merge, *especially* a direct admin `gh api` merge; the only exceptions are
a named override label or a positively-confirmed irrelevant flake. Pairs with the
infra-P2 "make doc-validation contexts required" (below) — that makes the gate
*structural* so the discipline can't be forgotten.

### Filed as
`AGENTS.md` § Merge gates (the rule) + [`docs/self-improvement/categories/infra.md`](categories/infra.md)
2026-06-03 "doc-validation gates are NON-required" (the structural fix).

## 2026-06-03 · PR #771, #774, #776, #778 · red-check (non-required doc-validation gate)

> #780's CR-findings escape is a distinct incident — see the "admin-merged past a
> red check" entry above; this entry is the doc-validation-job class only.

### What escaped
The whole `test-docs.sh` doc-validation suite (`test-portable-purity`,
`test-plan-index`, `test-plan-ref-integrity`) runs only in the CI job **"Doc
anchors + agent contract"**, which is **not** in the repo's required-status-check
set. So PRs merged with that job RED.

### Root cause
Branch protection gates only the four required contexts (`Test-delta gate`,
`Windows + MSVC`, `Windows + MSVC (light)`, `Shell lint`). Any other check —
including all doc-validation and CodeRabbit-findings — is advisory, so the
merge-watcher + admin merges let red non-required checks through. Concrete
damage: a `Source/Core` literal leak into a portable dir, a `docs/plans/INDEX.md`
drift (concurrent-archive race), and a dangling plan ref in `.cpp` comments all
reached `develop`; each needed a follow-up heal.

### Preventing gate
Make the doc-validation contexts **required** (add "Doc anchors + agent contract"
to branch-protection's required set + `project.config.json`
`branch_protection.required_contexts`), so a portable-purity leak / INDEX drift /
dangling ref can never merge. Secondary: move INDEX regeneration to **merge time**
to kill the concurrent-archive drift; add an archive helper that repoints **all**
refs (git grep across all tracked files, not just `*.md`) on `git mv`.

### Filed as
[`docs/self-improvement/categories/infra.md`](categories/infra.md) — 2026-06-03
infra P2 "doc-validation gates are NON-required" (shipped in PR #780).

## 2026-06-03 · PR #791 (escape) / #796 (surfaced) · gate-escape (concurrent-PR lint gap)

### What escaped
`docs/plans/deferred/self-improvement-one-entry-per-file.md:6` shipped to `develop`
with an **MD028** markdown violation (bare blank line inside a blockquote) — a rule
the `md_lint.py --all` gate (doc-validation.yml) enforces. No single PR ever went
red on it; it ambushed the next unrelated docs-touching PR (#796, CI build-time
reduction), where `md_lint --all` ran against the merged tree and failed the "Doc
anchors + agent contract" job. Fixed inline on #796 (one `>` continuation line).

### Root cause
A **concurrent-PR gate gap**, not an admin-merge-past-red. The md_lint gate landed
in **#789** (`6987b7d5`). The violating file landed in **#791** (`d8e7c421`), which
had branched *before* #789 merged — so #791's "Doc anchors + agent contract" PR run
executed a `doc-validation.yml` that did **not** yet contain the md_lint step and
reported **pass** (run 26888295853, 16s). GitHub did **not** re-run #791 against
#789's newly-merged gate before merging #791 (branch-protection's "Require branches
to be up to date before merging" is **off**). After both merged, `develop` carried
the gate *and* the violation, but no PR was ever red. The post-merge `push`
doc-validation on #791's merge commit (it matches `**/*.md`) would have gone red on
`develop` — a red post-merge run blocks nothing and went unnoticed. General class:
**Gate added in PR-A + violation added in concurrently-open PR-B → neither PR red
alone, merged tree violates.** Distinct from the "admin-merged past a red check"
incidents above (#780, #784) — here every PR was genuinely green.

### Preventing gate
**ENABLED 2026-06-03** — branch-protection **"Require branches to be up to date
before merging"** turned on for `develop` (`project.config.json`
`branch_protection.strict: true`, applied via `setup-branch-protection.sh`; GitHub
confirms `required_status_checks.strict == true`). Forces PR-B to
rebase onto the latest `develop` — re-running CI **with** any gate PR-A just added —
before it can merge, so a concurrently-introduced violation is caught on PR-B's own
run instead of the next innocent PR. Trade: every PR must be current before merge
(more rebases; the merge-watcher already polls, so it can drive the update). The
lighter, already-shipped half-measure — making doc-validation **required** (the
2026-06-03 infra-P2 entry) — does NOT close this class: #791's run was *green*
(stale workflow), so a required-context check still passes. Up-to-date-before-merge
(or a GitHub merge queue, which re-tests the merge result) is the structural fix.

### Filed as
[`docs/self-improvement/categories/infra.md`](categories/infra.md) — 2026-06-03
infra "require-branches-up-to-date (concurrent-PR gate gap)".

> **SUPERSEDED 2026-06-07 (#920 decision, #950 config, CR-sweep CR-950-1/-2).**
> The preventing gate above (`strict: true`) was deliberately turned OFF by the
> merge-throughput decision (AGENTS.md § Merge gates: merge on own-head green;
> GitHub merge queue unavailable on a user-owned repo) — #950 aligned the config
> after #946's protection re-apply made the stale `strict:true` value live and
> immediately produced the BEHIND/update-branch dance the decision retired.
> **Accepted residual risk**: the concurrent-PR class this entry documents
> (gate-in-PR-A + violation-in-PR-B, both green alone) is REOPENED and has no
> structural mitigation — post-merge CI goes red on develop but blocks nothing
> (proven by this very incident). Accepted because: solo-dev cadence makes the
> A/B window small, the class has recurred once in ~3 weeks, and the structural
> fixes (strict rebasing every PR, or a merge queue) cost more than the class
> burns today. Revisit trigger: a second occurrence of this class, or the repo
> moving under an org (merge queue becomes available). Watch entry:
> `categories/infra.md` 2026-06-07 "strict-off residual".

## 2026-05-23 · commit 831d0342 (revert of c78ad386) · direct-push to develop, self-reverted

> Backfilled 2026-06-04 while sweeping stale `postmortem-owed.sh` hits. Recorded for
> completeness; the escape was a **deliberate, self-corrected** admin direct-push — no
> new gate owed for the revert itself. The sweep *did* surface a real tooling bug (the
> detector's false positives) — that fix is this entry's preventing gate.

### What escaped
`c78ad386` ("feat(p4-gated-ship-loop): split `p4-task-stream-to-pr.sh` into 3 modes +
AGENTS/ADR/AGENT_FLOWS rules") reached `develop` at 10:09 with **no PR, no `(#N)`, no
CI / CodeRabbit / merge-gate run** — a direct push — and was reverted 15 minutes later
by `831d0342` at 10:24. Both commits bypassed the entire PR ship-line.

### Root cause
A direct admin push to `develop` bypasses PR review, CI, CodeRabbit, and the
merge-gate poller entirely. This is *possible* because `enforce_admins=false`
(`project.config.json` `branch_protection`), a deliberate solo-repo tradeoff per
[ADR-0013](../adr/0013-solo-no-required-review.md) so the maintainer can break a
stale-`BLOCKED` state. Here it was used for a quick in-progress commit during the
p4-gated-ship-loop work that was immediately judged wrong and backed out; the script
split later re-landed properly through the normal ship-line (PR #609, scripts reorg).
No defect persisted on `develop` beyond the 15-minute window.

### Preventing gate
**For the revert: none — direct-push deliberate and self-corrected** (the revert *is*
the correction; `enforce_admins=false` is an intentional ADR-0013 tradeoff, not a hole
to close). **The actionable gate from this sweep is a `postmortem-owed.sh` fix**: the
detector used `git log --grep='^Revert'`, whose multiline `^` matched commit *bodies*,
so feature/docs PRs with revert *prose* ("Reverts the index row …" #512; "Reverted
the read-only widget …" #199) were flagged as phantom reverts owing postmortems. Fixed
to gate on the **subject** (`Revert "…"`) so only genuine revert commits trigger —
shipped in this PR. That stops the false-escape nudges that obscured this real one.

### Filed as
This entry + the `postmortem-owed.sh` subject-match fix in this PR (no category entry —
the revert owes no gate; the detector fix is the change).

## 2026-06-09 · PR #1092, #1095 · override: cr-out-of-band (+ phantom red Test-delta on #1095)

### What escaped
Both merged to `develop` with the `cr-out-of-band` label, waiving the CodeRabbit review
block: CodeRabbit was org-credit/rate-limited for the **entire session**, so the label was
applied to keep shipping. #1092 is a 12-file Core refactor (`refactor(tracker): dedup
query-suggest helpers`); #1095 is a docs-only ADR (`docs(adr): ADR-0019`) whose snapshot
*additionally* shows a red `Test-delta gate`.

### Root cause
Two distinct things the sweep conflated:
1. **#1092 (real)** — a Core-cpp refactor merged without an automated CodeRabbit pass. The
   override was *operationally* correct (CR genuinely unavailable), and the diff still
   cleared CI + delta-lint + the coverage gate + orchestrator review, so no defect shipped —
   but the automated review surface was skipped, a true (if low-residual-risk) gap.
2. **#1095 (false)** — `cr-out-of-band` on a docs-only diff waives nothing material (CR is
   advisory and adds little to prose), and the red `Test-delta gate` is a phantom:
   `coverage-delta-gate.sh` PASSES any diff with zero `Source/Core/src/*.cpp` files
   (`PROD_CHANGES==0 → exit 0`), so it cannot legitimately fail a docs-only ADR — the
   snapshot captured a transient non-terminal check state. Both triggers are Core-cpp-scoped
   yet fired on a no-Core-cpp PR.

### Preventing gate
`postmortem-owed.sh` now **drops a flagged PR whose SOLE trigger(s) are `cr-out-of-band`
and/or a red `Test-delta gate` when the PR touched no `Source/Core/src/*.cpp`** (new
`core_scoped_only_trigger` + `pr_touches_core_cpp` guards). Both gates are Core-cpp-scoped,
so their trigger on a non-Core-cpp diff is a false positive — same spirit as the
revert-subject fix above. This de-noises #1095 (and every future docs/non-Core PR) so the
ledger stays focused on real escapes like #1092. For #1092 the residual action is a
post-recovery CodeRabbit pass (CR-on-`develop`) once org credit is restored — tracked here,
not auto-enforced (advisory-CR, solo-repo human-on-the-loop).

### Filed as
This entry (resolves the owe for both PRs) + the `postmortem-owed.sh` Core-cpp-scope
de-noise gate in this PR.

## 2026-06-09 · PR #1096 · override: tests-out-of-band (+ red Test-delta gate)

### What escaped
`perf(ui): off-thread the toolbar per-tracker append disk read (#611 site #7)` merged with
the `tests-out-of-band` label dismissing the red `Test-delta gate`. The diff is UI-only
(`Source/Core/src/Ui/SmatchetToolbarUi.cpp` + its header) — moving a per-frame
`LoadPersistentViewsFromDisk` onto a `LaunchBackgroundTask` worker — with no paired test.

### Root cause
The coverage delta gate requires a paired `tests/Core/*.test.cpp` delta for any
`Source/Core/src/*.cpp` change, and that glob includes `Source/Core/src/Ui/` even though
ImGui render code has no unit-test surface (it is covered by bucket-C/E visual + scenario
harnesses, not doctest). `tests-out-of-band` is the documented, intended override for exactly
that case; it was applied correctly. No defect — the change only *removes* UI-thread work.
(Process note: it was armed for auto-merge and landed before the held visual sign-off; the
toolbar append behaviour should still be eyeballed post-merge, revert if wrong.)

### Preventing gate
`tests-out-of-band` on a diff whose only `Source/Core/src/*.cpp` files are under `Ui/` is an
**intended** override, not an escape — the same false-positive shape as the cr-out-of-band
Core-cpp-scope de-noise added in this PR. Deliberately NOT folded into that de-noise yet:
suppressing `tests-out-of-band` UI merges wholesale risks hiding a UI `.cpp` that *does* carry
testable non-render logic, so it stays a visible (cheap) ledger line pending a tighter
"render-only" classifier. Tracked here as the named follow-up gate.

### Filed as
This entry. Follow-up gate (render-only `tests-out-of-band` de-noise) noted, not yet shipped.

## 2026-06-14 · PR #1237 (+ #1232 #1227 #1220 #1198) · red-check: Sanitizer / Coverage merged while IN_PROGRESS

### What escaped
`fix(security): bound value.dump() fallbacks on deep server json (ASAN DoS)` (#1237) merged
to `develop` at 22:01:59Z while its `Sanitizer (ASAN via MSVC)` check was still
`status=in_progress` (started 22:01:12Z, completed `success` only at 22:13Z — 11 min AFTER
the merge). The merge-gate poller had recorded `GATES_PASSED` at 22:01:56Z with `0 fail,
0 pending`. Same shape as the four other owed escapes this session (#1232 ASAN, #1227
Coverage, #1220 ASAN, #1198 ASAN): each merged before a non-required allow-listed build
(Sanitizer/Coverage/Bucket) reached a terminal state. #1237 was benign only by luck — the
fix genuinely passed ASAN — but the gate provided no protection.

### Root cause
The #923 fix added the meant-to-block allow-list (`Coverage|Sanitizer|Bucket-|Perf
PR-fast|Android security gate`, non-advisory) to the poller's **`$failing`** set, so a
*terminally-failed* non-required allow-listed check blocks. But it never extended the
**pending** count, which was computed over `$req` (required contexts) ONLY:

    ([$req[] | select((.__typename=="CheckRun" and .status!="COMPLETED") or ...)] | length)

So a non-required allow-listed check still `IN_PROGRESS` (not yet terminal) fell into a blind
spot: not in `$failing` (not terminal-failed) and not in the pending count (not required) →
`fail==0 && pending==0` → `GATES_PASSED`. The merge fired the instant the 5 *required*
checks went green, racing — and beating — the ASAN/Coverage/Bucket build to the finish line.
GitHub's native auto-merge has the same blind spot (those checks are non-required), so this
also explains escapes that merged via `--auto`.

### Preventing gate
`merge-gates.sh` now binds a `$blocking` set = `$req` ∪ (non-required allow-listed
non-advisory contexts) — the SAME predicate `$failing` already unions — and computes the
**pending** count over `$blocking` instead of `$req`. An in-flight Sanitizer/Coverage/Bucket
now counts as pending, so the poller WAITS for it to finish (then `$failing` blocks if it
fails) instead of waving the merge through mid-build. Two `tests/bats/merge_gates.bats`
cases lock it: a non-required `Sanitizer (ASAN via MSVC)` `IN_PROGRESS` → `1 pending` → block;
an advisory non-allow-listed `IN_PROGRESS` → `0 pending` → still passes (prior contract
preserved). Closes the in-flight half of the #923 allow-list; the terminal-failure half was
already gated.

### Filed as
This entry (resolves the owe for #1237; the #1232/#1227/#1220/#1198 owes share this single
root cause and gate) + the `$blocking`-pending fix in this PR.

## 2026-07-10 · PR #1698 · red-check: test-orphan-bats (required "Doc anchors") ran POST-merge

### What escaped
`feat(test): mutation-smoke gate (Slice F)` (#1698) added `tests/bats/mutation_smoke.bats`
with **no `test-*.sh` wrapper**. `scripts/dev/test-all.sh` discovers suites by the
`test-*.sh` glob and never runs a bare `.bats`, so the suite was both dead weight CI never
executed AND flagged by `test-orphan-bats.sh` — the gate that exists precisely to catch an
un-wrapped `.bats`. That gate lives inside the **required** `Doc anchors + agent contract`
check. #1698 merged at `08:48:56Z`; its `Doc anchors` check-runs did not *start* until
`08:49:56Z` (failure) / `08:50:41Z` (success) — the required check ran entirely **after** the
merge. So the orphan landed on `develop` un-caught, `Doc anchors` has been RED on the develop
tip since, and under **block-on-any-red** that red was inherited onto every open PR's own
head (it blocked #1704 / the #1666 fix, which is how it surfaced).

### Root cause
Two independent safety nets both failed to fire *before* the merge:
1. **Local pre-ship** — `scripts/dev/pre-ship.sh` runs `test-docs.sh`, which DOES invoke
   `test-orphan-bats.sh` (line ~60). Had the author run pre-ship after adding the `.bats`, it
   would have flagged locally. Evidently not run (or run before the file was added).
2. **Required CI** — same class as the #1237 family (merged-before-terminal): the merge fired
   ~60 s *before* the required `Doc anchors` check even started, so CI could not block it. The
   squash was committed by GitHub (committer `GitHub`, author the repo owner) with no override
   label. The precise merge-path cause (native auto-merge racing an un-started required
   context, a required-contexts reconfiguration around the merge instant, or a manual merge)
   is **not fully determinable** from the available APIs (branch-protection has no history
   endpoint) — flagged honestly rather than guessed. What IS certain from the timestamps: the
   required check had not run at merge time.

The detecting gate worked; the miss was purely *timing* — a required check that runs post-merge
provides zero pre-merge protection, and a single un-wrapped `.bats` then converts into a
develop-wide, every-PR block.

### Preventing gate
Instance fixed in **#1705** (`agents/scripts/core/test-mutation-smoke.sh` — the missing
wrapper; `test-orphan-bats` now PASSES, 63/63 suites wrapped, suite runs 9/9 green).
Class prevention proposed (not yet landed): a lightweight **develop-tip health assertion** —
a SessionStart / periodic check (e.g. extend `agents/scripts/core/postmortem-owed.sh`'s sweep,
or a new `develop-tip-required-green.sh`) that queries the develop tip's *required* check
conclusions and raises a loud, attributable nudge the moment any required context (here
`Doc anchors + agent contract`) is RED — converting "silent red develop silently blocks every
PR" into an immediate signal tied to the PR that introduced it, instead of the next author
discovering it by inheritance. This is the durable complement to #1705: the wrapper stops
*this* orphan; the tip-health assert stops the *class* of "required check goes red on develop
and nobody notices until it blocks the next PR" (of which the #1237-family merge-before-terminal
race is one upstream cause).

### Filed as
This entry + the #1705 wrapper (instance) + a follow-up backlog item for the develop-tip
health assertion (class).

## 2026-08-05 · PR #1957 · red-check: Windows x64 / ARM64 installer smoke red on develop for 3 merges

### What escaped
Slice E of the kill-PowerShell plan (#1957, `1ec9fb0c`) ported `scripts/publish/release_github.ps1`
to `scripts/publish/release-github.sh`. The port builds Inno Setup's argv as
`/DMyAppVersion=$PROJECT_VERSION`, `/DMySourceDir=…` etc. Git Bash rewrites a *whole* argument
that looks like an absolute POSIX path, so `/DMyAppVersion=0.1.0` reached ISCC.exe as
`C:/Program Files/Git/DMyAppVersion=0.1.0` — no longer a switch. ISCC counted it as a second
script filename and aborted:

```
You may not specify more than one script filename.
```

Both `Windows x64 installer smoke` and `Windows-on-ARM ARM64 installer smoke (runner-gated)`
have been RED on develop since #1957. #1959 and #1960 then merged on top of a red develop.

### Root cause
Three independent failures compounded:

1. **The bug itself is a knowledge gap, not a slip.** The author *half*-anticipated it — the
   surviving comment reads "MSYS argument translation is not dependable for /D-style switches,
   so convert explicitly" — but converted only the *values* via `winpath()`. The leading `/D`
   is what triggers the rewrite; converting the value cannot help. (An argument whose value
   already looks like a Windows path, e.g. `/DMySourceDir=D:\a\x`, survives — which is exactly
   why the failure looked arbitrary.) The same exposure applies to `signtool`'s
   `/fd /td /tr /f /p /sm /sha1 /n /pa` and to a bare `cmd.exe /c` (`/c` → `C:/`).
2. **No pre-merge gate could see it.** The installer-smoke jobs are deliberate POST-MERGE
   BACKSTOPS — `if: github.event_name == 'push' || 'workflow_dispatch'`, never on
   `pull_request` or `merge_group`, because the LTO publish build costs ~20–30 min. So a break
   in `release-github.sh` is structurally invisible to PR checks.
3. **The post-merge red was never surfaced.** #1957's own develop run was *cancelled* by a
   superseding push, so the failure did not even announce itself on the PR. Nothing asserts
   develop-tip health at the next merge, so two more PRs merged on top of a red develop
   without any signal.

Failure 3 is the **same class** the 2026-07-10 / #1698 entry already proposed a gate for
(develop-tip health assertion) and which was filed as backlog rather than landed. This
incident is that backlog item's second occurrence — evidence to promote it.

### Preventing gate
Instance + class fixed in this PR:

- `scripts/publish/release-github.sh` gains `native_exec()` (`MSYS_NO_PATHCONV=1 "$@"`), applied
  at the ISCC invocation and both signtool call sites. The signtool sites were latent
  release-blockers: CI has no signing cert, so they would only have bitten on a real signed
  release.
- Same guard applied to the three sibling `cmd.exe /c` call sites the sweep surfaced —
  `scripts/dev/local/build-deploy-and-open-unreal.sh` (×2, Unreal `Build.bat` never ran),
  `scripts/dev/local/rebuild-testproject-plugin.sh`, and `scripts/dev/coverage.sh` (the merge
  carrier was silently a `cmd.exe` with no command switch).
- **New gate**: `tests/bats/msys_argv_switches.bats` +
  `scripts/dev/test-msys-argv-switches-bats.sh` (auto-enrolled by `test-all.sh`, so it runs on
  every PR — closing failure 2 for this bug class without paying the publish-build cost). It
  asserts statically that every native-Windows-exe `/switch` invocation across all tracked
  `*.sh` carries `MSYS_NO_PATHCONV=1` / `native_exec`, and behaviourally (Windows-only) that
  MSYS really does mangle a bare `/switch` and that the guard restores it. All five cases are
  mutation-proven: removing each guard turns the matching case red.

Still open (class, failure 3): the develop-tip health assertion proposed in the 2026-07-10
entry. Second occurrence now recorded; backlogged rather than landed here to keep this PR
scoped to the break.

### Filed as
This entry + the `native_exec` / `MSYS_NO_PATHCONV` fixes + the new bats gate in this PR.
## 2026-08-06 · PR #1937 · masked gate: bucket-C golden diff swallowed a stale-golden verdict

### What escaped
`feat(about): About Smatchet dialog under Help` (#1937) moved `drawMenuBarHelpMenu(ctx)`
outside the `trackerLocked` `BeginDisabled()` block in `SmatchetUI_MainMenu.cpp:142-174`,
which permanently changed the rendered "Help" menu-bar label from dim `(154,154,154)` to
bright `(232,232,232)`. Four `user-info-*` bucket-C goldens were not regenerated. The
bucket-C golden-diff step then failed on every subsequent run — `linf=81`, confined to
`y=[8,19] x=[273,296]` — and reported green anyway, because that step is one of the three
sanctioned step-level masks (`AGENTS.md` § Merge gates). Found ~3 weeks later, by hand,
while debugging an unrelated screenshot flake. Three further goldens
(`code-syntax-coloring`, `command-palette-fuzzy`, `dock-gap-sentinel`, `linf≈240`) turn out
to be stale the same way from an older theme-palette change (bg `(15,15,15)` → `(31,31,36)`);
those files date to 2026-05-26/31. Seven stale goldens, zero signals emitted.

### Root cause
The mask is **total, not graduated**. It was added for a real reason — scenario
nondeterminism must not block merge — but it discards the step's verdict rather than
downgrading it, so a golden stale for a perfectly *deterministic* reason (a deliberate,
permanent UI change nobody regenerated for) is indistinguishable from a clean run. The
detecting gate ran, computed the correct answer, and threw it away.

Nothing else covers the gap: `postmortem-owed.sh` keys on merge-instant signals
(non-SUCCESS checks, override labels, `Revert`, overdue deviations) and a masked step emits
none, so no owe was raised for #1937. Goldens have no age nag, no staleness inventory, and
no expiry — the only detection path is a human diffing them by hand, which is exactly what
happened, three weeks late.

Same shape as the 2026-07-10 #1698 entry (a working gate whose *result* never reached a
blocking position), but the failure is in signal handling rather than timing: there, a
required check ran after the merge; here, it ran before and its answer was suppressed.

### Preventing gate
**Split reporting from blocking — a masked step must still publish its verdict.** Have the
bucket-C step always write per-scenario results (`name`, `linf`, band `y=[a,b]`, golden
mtime) to the job summary / an artifact regardless of the mask, and surface that on the PR.
A stale golden then lands attributably on the PR that changed the pixels without gaining the
power to block a flaky lane. This generalises to the other two sanctioned masks (fuzz-smoke's
stochastic run, bucket-E's Mesa per-test run), which discard their verdicts for the same
reason.

Instance ratchet, available now: PR #1962 removes the three nondeterminism sources behind
the `user-info-*` flake (pre-`Draw` dispatcher-drain clobber of `g_ui.cfg`, docked-tab focus
via `TabBar->NextSelectedTabId`, and ephemeral-session suppression of the update modal),
measured 0/20 deviations twice. The flakiness that justified masking no longer applies to
that subset, so `user-info-*` can carry an **unmasked** diff while the rest stay masked
pending their own determinism work (`ScenarioRunner::Tick` runs twice per rendered frame,
duplicating content for any scenario that draws in `OnFrame`).

Prerequisite for both: regenerating the seven stale goldens, which is approval-gated by
`docs/agent-rules/golden-image-approval.md`.

### Filed as
This entry + [`tooling/2026-08-06-bucket-c-golden-mask-hides-stale-goldens.md`](categories/applied-2026-08.md)
(the report-don't-discard gate) + PR #1962 (the determinism work the instance ratchet rests on).
