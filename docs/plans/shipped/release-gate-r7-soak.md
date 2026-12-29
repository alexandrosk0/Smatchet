# Plan — Release gate R7: soak the candidate
<!-- plan-date: 2026-12-28 -->

> **Slug**: `release-gate-r7-soak`
>
> **Status**: `shipped`

## Context

[`docs/audits/TESTING_INFRA_AUDIT.md`](../../audits/TESTING_INFRA_AUDIT.md) § 6.3 row R7: *"Soak the candidate. Sanitizer rigs, both monkeys, the fuzzers and full perf run against the candidate commit for a fixed time with zero findings, and the release waits for them."* It closes findings 13 (feature and sanitizer combinations missing) and 22 (scheduled lanes gate nothing).

R1 (`scripts/publish/release-gate.py`, job `prove-commit` of `release.yml`) already makes the release wait for a green run of every nightly lane on the exact commit. Three things are still missing, and this plan adds them:

1. **A fixed time.** The lanes run at their nightly size whatever started them, and a five-second manual run on the commit counts the same as a full one.
2. **Zero findings, checked.** A green run is read as "no finding". Where that is not true it has to become true. Nothing refuses a release while a lane's own tracking issue is still open.
3. **Finding 13.** No sanitizer lane builds with Lua or Whisper on, and no lane uses `ninja-ui-test-asan-clang` or `ninja-ui-test-asan-msvc`.

After this lands: `prove-commit` refuses a commit whose soak lanes did not run at the release size, or whose lanes have an open finding, and says which lane and what is missing.

### Measured on develop (runs API, 2026-12-28)

| Lane | Run | Job time | Build | The part that soaks |
|---|---|---|---|---|
| `monkey-nightly.yml` | 52307447045 | 16 min | 14 min | 82 s: 2,000,000 pre-handler steps in 65 s (about 31,000 steps/s), 200,000 handler steps in 17 s |
| `ui-monkey-nightly.yml` | 52104117942 | 21.5 min | 18 min | 129 s for one 2,500-step walk, boot included (about 20 steps/s); the seed is the built-in default every night |
| `fuzz-smoke.yml` | 52305532045 | 25.5 min | 6.5 min | 18 min: 1,800 s shared by 21 drivers, about 50 s each |
| `sanitizer-nightly.yml` (Clang) | 51776390232, 52297487899 | 36 to 52 min | 28 to 42 min | rig 5 to 9 min |
| `sanitizer-nightly.yml` (MSVC) | same | 34 to 39 min | 13 to 18 min | rig 19.6 min in the passing run; **20 min step timeout, hit on 12-26, 12-27 and 12-28** (Issue #3400, open). The same rig takes 23 to 27 min in the per-PR lane |
| `tsan-linux-nightly.yml` | 52102414006 | 37 min + 19 min | 9 min, 17 min | ctest 1 min, mutation gate 26 min |
| `perf-full.yml` | 51787340894 | 32 min | 12 min + 15 min | 2 min: 6 scenarios, one pass each |
| `build-and-test.yml` bucket E | three develop pushes | 29 to 33 min | 12 to 17 min | UI suite 14 to 15 min, uninstrumented |

Queue delay: on most days a scheduled lane finishes within an hour of its start; on 2026-12-23 every lane took about three hours end to end.

### Zero findings today, lane by lane (read from the workflow files at `c9eb96d51`)

| Lane | Does a finding fail the run? |
|---|---|
| `sanitizer-nightly.yml` | Yes. The only `\|\| true` are in the summary and issue steps. A rig that runs no test fails. The MSVC job currently fails for a different reason: its step timeout (above). |
| `monkey-nightly.yml` | Yes for a crash, a violation and a hang (exit code of the driver, `timeout`). No check that any step ran. |
| `ui-monkey-nightly.yml` | Yes since the `Fail the run on a finding` step; the audit's sentence is out of date. **But the walk has two silent early returns** (`app not booted`, `main UI never settled; skipping walk`) that end the test as passed, so a walk that never walked is green. |
| `fuzz-smoke.yml` | Yes on `schedule` and `workflow_dispatch`; the pull-request run is masked and R1 already refuses it as proof. |
| `tsan-linux-nightly.yml` | Yes. |
| `perf-full.yml` | Yes since the `Fail the run on a regression or a scenario that did not run` step. |
| Any lane | An open issue filed by a lane stops nothing. |

Not soak lanes, recorded and left: `linear-live-smoke.yml` is green when its key is absent (finding 18); CodeQL alerts and cppcheck never fail a check (the rest of finding 22).

## Approach

**1. A run states that it is a release soak in two ways, and the gate needs both.** Each soak workflow gets a `soak` input (`nightly` or `release`). (a) `run-name` ends with `[release soak]` when the input is `release`; the runs API returns it as `display_title` from the moment the run is queued, so the gate can tell a soak run from a nightly-size run while it is still running. (b) A last job, `Release soak proof (<lane>)`, runs only in a release soak, after the lane's job, and passes only if the size the lane *measured* (seconds, steps, seeds, drivers, passes, read from the drivers' own output) is at least the minimum in `release-gate.json`. The check is `scripts/publish/soak-profile.py verify`, covered by bats. The gate counts a run as the lane's soak proof only when it carries the marker and that job succeeded.

Why this and not an artifact or a job summary: all three are written by the workflow file on the candidate commit, so none is stronger against a changed workflow; that is what review and `release-workflow-lint.py` guard. What differs is how the gate reads them. A job name and conclusion are in the jobs listing the gate already reads and holds to completeness. An artifact adds a download, an archive to unpack, a retention period after which proof disappears, and a second parser inside the gate. A job summary is not in the REST API. The marker alone would be a statement of intent; the proof job alone cannot be seen until the run ends. A manual run with small inputs cannot count: with `soak=release` the sizes come from the manifest and an explicit `seed` or `steps` input fails the run; without it the run has no marker and no proof job.

**2. Sizes.** One rule: every random lane soaks for 60 minutes of driver time, fuzz for 120 because its time is shared by 21 drivers.

| Lane | Nightly | Release soak (request) | Minimum the proof job accepts | Expected job time |
|---|---|---|---|---|
| Command monkey | 1 seed, 2,000,000 + 200,000 steps (82 s) | 3 random seeds; pre-handler 900 s each, handlers 300 s each, step caps out of reach | `prehandler_seconds` 2700, `handlers_seconds` 900, `seeds` 3 | 14 + 60 min, cap 110 |
| UI monkey | 1 walk, 2,500 steps | 12 walks, seeds derived from the run id, each to the walk's 240 s budget | `walks` 12, `steps` 20000 (measured 2026-12-28 on windows-2022 under llvmpipe: 1,884 to 3,487 steps a walk in the 240 s budget, 26,177 over ten walks; the first plan value of 30,000 would have failed on a slow runner with no finding behind it) | 18 + 60 min, cap 150 |
| Fuzz | 1,800 s total | 7,200 s total, about 307 s a driver | `drivers` 21, `min_driver_seconds` 180 | 7 + 120 min, cap 170 |
| Perf | 1 pass, confirm on exceed | 3 passes a scenario, gate on the median | `passes` 3, `scenarios` 6 | 32 + 5 min, cap 75 |
| Sanitizer rigs, TSan | fixed work | the same work; no size to raise | (no soak entry) | below |

All lanes run in parallel and the longest is about 130 minutes, inside the 340 minutes `prove-commit` already waits; that number stays. On a day like 2026-12-23 the wait runs out, the gate says which lanes are still running, and a second release run picks them up without starting them again (existing behaviour).

The nightly UI monkey also moves from the fixed default seed to a seed derived from the run id, logged as before, so each night walks a different sequence.

**3. Which run decides.** For a lane with a soak entry the gate judges two runs: the newest run that ran (as R1 does: a newer failure overrides an older pass) and the newest run carrying the marker (must be complete, successful, proof job successful). When they are the same run it is judged once. A scheduled nightly-size run that lands on the commit after the soak therefore neither replaces the soak nor is ignored if it fails. No marked run: one `missing` blocker whose action dispatches the lane with `soak=release`.

**4. Zero findings made real.** The UI monkey's runner requires the walk's own completion line with a step count above zero in every profile (the two silent returns stop being green). The command monkey's runner requires the summary line with a step count above zero. Both runners move out of the workflow YAML into `scripts/ci/` so the judging is testable with a stub executable. The MSVC rig's step timeout was 20 minutes; #3465 on `develop` raised it to 40 (job 75) while this plan was in progress, and R7 no longer changes it (measured here: the rig step takes up to 30 minutes).

**5. Open findings block.** `prove-commit` lists the repository's open issues authored by `github-actions[bot]` and refuses when one has a title starting with a prefix the manifest lists (`finding_issues.title_prefixes`: the titles the lanes file under). A fixed-but-open issue is not told apart from a live one by machine: a lane that passed after the last recurrence is what an intermittent finding looks like too. Closing the issue is the statement that it is fixed; the refusal names the issue, its last update and the command. The override is a new manual-run input, `allow_open_findings`, a written reason under the same rule as `allow_unproven_commit` (15 to 500 characters, more than one word); it waives only this check and is recorded in the summary. The lint requires every issue title a required workflow files to match a listed prefix.

**6. Finding 13.** Three jobs join `sanitizer-nightly.yml`:

- `Sanitizer nightly (MSVC ASan, all features, both rigs)`: `ninja-msvc-asan` with Lua and Whisper left on and `SMATCHET_BUILD_LUA_TESTS=ON`; builds and runs `SmatchetTests` and `SmatchetLuaTests`, both instrumented (`tests/Lua/CMakeLists.txt` applies the sanitizer to the Lua rig under `SMATCHET_SANITIZE_TESTS`). The two existing jobs keep Lua and Whisper off: they are the backstop for the feature-off build (`unused-symbol-under-config-guard`).
- `Sanitizer nightly (Clang ASan+UBSan, UI tests + UI monkey)`: `ninja-ui-test-asan-clang`, the whole UI suite through `run-release-ui-suite.sh` (nothing masked), then two UI monkey walks.
- `Sanitizer nightly (MSVC ASan, UI tests + UI monkey)`: the same on `ninja-ui-test-asan-msvc`.

Nightly or release only is decided by measured cost, with this rule: a job that finishes inside 120 minutes runs every night, because a lane that only runs at release time rots between releases (finding 25). A job over that runs only when `soak=release`. A combination that does not build, or is red on develop, is fixed here when the fix is a few lines, otherwise filed and named in § Deviations and in the audit; it is not dropped.

**7. Perf.** One pass is not enough as release evidence: the existing confirm-on-exceed protects against a slow outlier failing the gate, and nothing protects against a fast outlier hiding a regression. A release soak takes three passes per scenario and gates on the median (`perf-median.py`, already used by the confirm path); confirm-on-exceed stays on top. Cost: about four more minutes.

## Interface contracts

N/A for product interfaces — no C++ interface, command, Lua binding, MCP schema or storage format changes. The contracts that change are release tooling:

- `scripts/publish/release-gate.json`: a required workflow may carry `"soak": {"marker": "[release soak]", "proof_job": "<job name>", "request": {<name>: <int>}, "minimum": {<name>: <int>}}`; `proof_job` must be in `required_jobs` and `dispatch.inputs` must hold `soak: release`. New top-level `"finding_issues": {"author": "github-actions[bot]", "title_prefixes": [...]}`. `schema` stays 1: both are additions, and the loader rejects a malformed one.
- `release-gate.py` snapshot: runs carry `display_title`; new key `open_issues` (list of `{number, title, author, updated_at, html_url}`). `run` gains `--allow-open-findings <reason>`. New blocker kind `finding`.
- `release.yml`: new `workflow_dispatch` input `allow_open_findings` (string, default empty); job `prove-commit` gains `issues: read`.
- `soak-profile.py`: `request --workflow <file>` prints `name=value` lines for `$GITHUB_OUTPUT`; `verify --workflow <file> --measured name=value…` exits 0 only when every `minimum` key is measured as an integer at least as large.
- Soak workflows: input `soak` (`choice`: `nightly`, `release`; default `nightly`).

## Files to modify

1. `scripts/publish/release-gate.json` — soak entries for four lanes, `finding_issues`, the new sanitizer jobs and proof jobs.
2. `scripts/publish/release-gate.py` — manifest validation, soak decider, open-issue check and its override, report rows.
3. `scripts/publish/soak-profile.py` (new) — `request` and `verify`.
4. `scripts/publish/release-workflow-lint.py` — soak workflow shape (input, `run-name`, proof job wiring), issue-title prefixes, the new pinned lines and env of `prove-commit`.
5. `.github/workflows/release.yml` — input `allow_open_findings`, its env and argument, `issues: read`.
6. `.github/workflows/monkey-nightly.yml`, `ui-monkey-nightly.yml`, `fuzz-smoke.yml`, `perf-full.yml` — `soak` input, `run-name`, sizes from the manifest, measured output, proof job.
7. `.github/workflows/sanitizer-nightly.yml` — the three finding-13 jobs; MSVC rig timeout.
8. `scripts/ci/command-monkey-soak.sh`, `scripts/ci/ui-monkey-soak.sh`, `scripts/ci/nightly-issue.sh` (new) — the runners and the shared issue upsert for the new jobs.
9. `scripts/publish/run-release-ui-suite.sh` — a label for its messages, so an ASan run does not say "Release/LTO build".
10. `tests/Lua/CMakeLists.txt` — instrument `SmatchetLuaTests` under `SMATCHET_SANITIZE_TESTS`.
11. `tests/bats/release_gate.bats`, `tests/bats/release_workflow_shape.bats`, `tests/bats/soak_profile.bats` (new), `tests/bats/monkey_soak.bats` (new), `tests/fixtures/release-gate/fake-gh.py`.
12. `docs/audits/TESTING_INFRA_AUDIT.md`, `scripts/publish/SIGNING.md`, `BUILD.md` (sanitizer paragraph), this plan.

## Existing utilities reused

- `release-gate.py` `evaluate` / `_judge_run` / `_judge_jobs` / `_progress` / `gh_pages` — the soak decider and the issue listing go through them; no second API client.
- `_clean_reason` and the `OVERRIDE_REASON_*` rule in `release-gate.py` — reused for `allow_open_findings`.
- `scripts/publish/run-release-ui-suite.sh` — the unmasked UI-suite judge, reused for the ASan builds.
- `scripts/dev/perf-median.py` — the median of the three release passes.
- `.github/actions/install-mesa-gl`, `.github/actions/setup-pinned-llvm` — as the existing lanes use them.
- `tests/fixtures/release-gate/fake-gh.py` — the stubbed API for the new `run` cases.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — two inline workflow scripts move to `scripts/ci/`, but no file under a size cap is involved.

## UX Pillar callouts

- **Pillar 1 (perf)**: no product impact; the release perf proof becomes a median of three passes.
- **Pillar 2 (UI never freezes)**: no impact; the one product-source change (below) is compiled only into UI-test builds.
- **Pillar 3 (never crash)**: this is the pillar's release gate: more sanitizer coverage (Lua, Whisper, the UI under ASan) and a soak that must pass before a release.
- **Pillar 4 (accessibility)**: no impact.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

Revised 2026-12-28, after the first run of the UI sanitizer jobs: the diff now touches two files under `Source/Core/src/` (`AppController_HostIntegration.cpp`, `Ui/SmatchetPreferencesUi_General.cpp`), so this section applies.

- **What changes on a hot path**: nothing. `AppController::RequestAppQuit` runs once in a process's life; the Preferences restart button runs on a click. Neither is per-frame or per-row.
- **Shipped build**: the seam is inside `#if defined(SMATCHET_BUILD_UI_TESTS)`, which only the UI-test presets define (`ninja-ui-test-*` and `ninja-publish-ui-test-msvc`, none of them shipped). A shipped build gains a file-local function that returns `false`, and one branch on it in the Preferences restart button that is never taken.
- **Scenarios**: `scripts/dev/perf-scenario-map.json` maps `Ui/SmatchetPreferencesUi*.cpp` to `preferences-slider-drag`; `AppController_HostIntegration.cpp` has no row. The PR's Perf PR-fast lane runs that scenario and must stay green; no local Windows perf run was possible from this session.
- **Budget**: no new `SMATCHET_UI_PERF_SCOPE`, no baseline change.

## Risks / non-goals

- **A release takes longer.** About two more hours of lane time, in parallel with what R1 already waits for. Accepted: it is the point of the gate.
- **New seeds and new sanitizer lanes will find things**, and each finding opens an issue that now blocks a release. Accepted, and the override exists for a release that cannot wait.
- **The UI suite under ASan may have timing-sensitive failures** on llvmpipe. It starts unmasked. If tests fail there without a sanitizer report, the decision is made on the evidence and written in § Deviations; a sanitizer report or a crash always fails.
- **A schedule run landing mid-wait** could have made the gate think its own dispatch left the gap. The dispatch bookkeeping for a soak lane therefore looks at marked runs only.
- **Sanitizer coverage is per target.** `cmake/Sanitizers.cmake` instruments the targets it is applied to; vendored libraries and plugin static libraries stay as they are. Not changed here.
- **Non-goals**: CodeQL and cppcheck as release blockers; the Linear smoke's skip without a key; more fuzz targets or a wider fuzz PR trigger (finding 20); perf gates for the scenarios without a baseline (finding 7); a Whisper-on Clang lane.

## Implementation handoff

N/A — single slice, this session. Order: bats cases for the gate and for `soak-profile.py` (red) → gate, manifest, script → runners with their bats → workflows and lint → dispatch each soak lane and the sanitizer lanes once on the branch → fix or file what they find → docs and audit → PR.

## Verification

- **Test-first (keep this bullet)**: the new cases in `tests/bats/release_gate.bats` (soak refusals and passes, open-issue refusal and override), `tests/bats/soak_profile.bats`, `tests/bats/monkey_soak.bats` and `tests/bats/release_workflow_shape.bats` land before the code they test and are red on it. Existing cases pin R1's behaviour and stay green.
- **Bucket A (bats, CLI)**: the four suites above, plus `python3 scripts/publish/release-workflow-lint.py` on the tree.
- **Bucket E**: N/A — no UI test is added; the UI suite runs under ASan in the new lanes.
- **Bash-driver scenario / screenshot / sanitizer**: one `workflow_dispatch` of each soak lane with `soak=release` on the branch, and one of `sanitizer-nightly.yml`; run ids, durations and findings go into the PR body and § Verification (actual).
- **Build gate**: N/A locally (no product code; the Windows builds happen in the dispatched lanes and in PR CI).
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: run against this plan before the PR; outcome recorded in § Verification (actual).
- **Manual residue**: none planned. The release workflow itself cannot run from a branch (the `release` environment takes tag runs only), so `prove-commit`'s new behaviour is proven by bats with stubbed API answers and by the lint, as R1's is.

## Open questions

None for the owner. Settled by measurement during implementation: whether each of the three finding-13 jobs builds and is green, and how long each takes (decides nightly or release only by the rule in § Approach 6).

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- CodeQL alerts and cppcheck as release blockers (rest of finding 22): follow-up, needs `security-events: read` and a triage rule.
- `linear-live-smoke.yml` passing without its key (finding 18): follow-up.
- Sharding the MSVC ASan rig (another session's probe branch `claude/probe-asan-rig`): no action here beyond the timeout.
- R5, R8, R9: their own plans.

## Implementation log
- `2c3a8267e` · the plan.
- `5a8c94dcf` · bats cases for the soak proof and the open-findings check, red first.
- `d43003f5b` · `release-gate.py` and `release-gate.json`: a release soak per lane, and no open lane finding.
- `e2c4e4d28` · `soak-profile.py`; the monkey runners move to `scripts/ci/` and need a verdict line.
- `3cf021c84` · the soak profile in the four lane workflows, three more sanitizer jobs, `allow_open_findings` in `release.yml`.
- `669781a42` · Issue #3461 points 2 and 3 in `release-workflow-lint.py`.
- `02b41cd2a` · review round before the first runs.
- `1be093b23` · `BUILD.md`: the five jobs of the sanitizer nightly.
- `d2c6920d9`, `907a330c4` · the UI monkey holds app-quit requests (UI-test builds only) and counts them; first clang-cl fix in `tests/ui`.
- `5b5a426c8` · UI monkey step minimum 20,000, from the measured walks.
- `9efc66219`, `d69dbac87`, `dc4a41fe9` · finding kinds `quit` and `hung`; second clang-cl fix; `-k 0` on the UI sanitizer builds.
- `bca0ad4e5`, `127874de9`, `feac9e6eb` · a minidump of an app that does not exit or whose walk timed out, taken from outside the process (first a PowerShell script, proven in run 52409595290; replaced by `scripts/ci/write-minidump.py` because the repository allows no new `.ps1`).
- `751aa28f3`, `c44e6cf77` · merge of `develop` with R4 (#3466); `prove-commit` digest updated; the MSVC rig timeouts are `develop`'s.
- `bd4b21d71` · merge of `develop` with R5 (#3475) and #3467; the branch's own quit hold is replaced by `SmatchetUiTestHoldQuitRequests`, with `SmatchetUiTestQuitRequestsHeld` added for the Preferences restart button.

## Deviations from plan
- **Quit hold in product source.** The plan touched no file under `Source/`. The first release-size UI monkey run ended with the app quitting mid-walk (Issue #3469), so the walk now holds app-quit requests through a seam compiled only into UI-test builds. Held quits are input the monkey no longer exercises; the run summary counts them.
- **UI monkey step minimum 20,000, not 30,000.** A walk under the 240 s budget gave 1,884 to 5,458 steps on the runners, and the one complete run of twelve gave 34,605; 30,000 would fail a clean soak on a slow one.
- **Finding kinds `quit` and `hung`, and the minidump.** Not planned; added because the first run (the app quit, Issue #3469) and the second (the app did not exit, Issue #3479) ended in ways the `crash` kind described wrongly. The third was a walk that timed out, which stays `crash`; it prompted the dump on a timeout.
- **MSVC rig timeout.** Planned here, landed on `develop` first (#3465); this branch no longer changes it.
- **Clang UI sanitizer job is red.** It builds, and the app stops at start on a UBSan report inside sol2 (Issue #3481). The job stays required by the gate; nothing was suppressed.
- **Deferred to one follow-up PR** ([backlog entry](../../self-improvement/categories/test/2026-12-28-release-soak-gate-follow-ups.md)): a gate snapshot without `open_issues` reads as none; the waiver sentence rule is loose; a UI test that the Preferences restart button launches nothing under a quit hold; one atomic step for the held-quit count; the updater path launching the installer before a held quit; bats for the exit-code dump triggers; a dump line in the crash issue body; a note when the process list is unknown.
- **Parked**: the plan-lock claim (push to `refs/locks/` answered HTTP 403).

## Verification (actual)
- **bats** (passed): `release_gate`, `release_workflow_shape`, `monkey_soak` (30), `soak_profile`, `release_ui_suite`, `release_fixtures`, `release_upgrade_matrix`, `workflow_*`, `fail_open_gate_cluster`. `release-workflow-lint.py`: OK, 44 workflows. `test-docs.sh`: 19 of 19. `test-lint-rules.sh --diff origin/develop`: pass.
- **Release-size runs on the branch** (passed, each with its proof job): perf 52320709074 (32 min, 3 passes of 6 scenarios), command monkey 52320699055 (73 min, 3 seeds), fuzzers 52320705734 (1 h 53 min, 21 drivers).
- **UI monkey at release size**: 52320702345 failed (walk 11, app quit; fixed, replay 52342897152 passed with one held quit), 52342893255 failed (walk 10, app did not exit; #3479), 52370739695 failed (walk 2 hung; #3479), 52393377066 passed, with its proof job (12 walks, 34,605 steps, 68 min).
- **Sanitizer nightly** 52320712484, 52343006380, 52370742446: both rigs passed (MSVC 42 to 46 min, Clang 51 to 53 min); all features with both rigs passed (39 to 50 min); MSVC UI suite and monkey failed on the first run (the app quit mid-walk) and passed on the next two (35 to 43 min); Clang UI failed (two compile errors fixed, then #3481).
- **`grill-with-docs`**: not run as its own pass; the plan and the gate went through six rounds of the code-review agent instead.
- **Not run**: a local C++ or Windows build; `shellcheck`, `actionlint`, PowerShell (not installed here). The Python port of the minidump script has not yet run on Windows; one replay of seed 4201574148 on the pushed head is pending (the pull request carries its result).
