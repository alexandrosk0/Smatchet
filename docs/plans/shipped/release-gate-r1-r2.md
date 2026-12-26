# Plan — Release gates R1 and R2
<!-- plan-date: 2026-12-25 -->

> **Slug**: `release-gate-r1-r2` (matches this file's basename without `.md`).
>
> **Status**: `shipped`

## Context

The testing-infrastructure audit (`docs/audits/TESTING_INFRA_AUDIT.md`, PR #3367, § 6.3) found that `release.yml` builds, signs and publishes a tag without looking at any test result (finding 10), that a new push to `develop` cancels the previous commit's after-merge lanes (finding 11), that the nightly lanes gate nothing (finding 22), that the Release/LTO build and the DX12 renderer are barely exercised (findings 8, 9), that the light build is never launched (finding 12), and that `v0.7.0` shipped without its Lua scripts because no check compares a package with the previous release (finding 27).

The owner asked for gates R1 and R2 of that audit on the release workflow, "all the way". R3 to R9 are other work.

After this lands: a tag push publishes only when every counted check on the tagged commit passed, the nightly lanes passed on that commit, the shipped binaries passed their probes on DX12, a Release/LTO build with the test code passed `ctest` and the UI suite, and each package's file list matches the previous release except for reviewed changes. Any failure leaves the release as a draft or stops before the build.

## Approach

**R1** is a job, `prove-commit`, that runs first in `release.yml` and that the build job needs. Its decision logic is `scripts/publish/release-gate.py`, driven by a reviewed manifest, `scripts/publish/release-gate.json`. The script reads the workflow runs and jobs for the tagged commit through the REST API, decides, and when the only blockers are lanes that have not run (missing, skipped or cancelled) it dispatches them against the tag and waits. It fails closed: an API error, an unreadable response, a pending check at the deadline, or a workflow the manifest does not classify refuses the release. A manual dispatch can override it with `allow_unproven_commit`, which is logged in the run summary with every blocker it overrode; a tag push has no inputs and cannot.

**R2** is two jobs the un-draft waits for. `verify-shipped` downloads the release job's asset artifact, checks it against `SHA256SUMS.txt`, and runs `scripts/publish/verify-shipped-binaries.sh` on DX12 (WARP): the release smoke (now with the file-list comparison, the light-build launch and the installer round trip), a set of CLI probes, the PR-fast scenarios and the screenshot scenarios, all against the exe from the portable zip. `verify-release-tests` builds a sibling preset, `ninja-publish-test-msvc` (Release, LTO, the same runtime settings, plus the test code), and runs `ctest` and the UI suite on it. The un-draft moves to its own job, `publish`, which needs both and first checks that the draft's assets have the digests that were tested.

**After-merge lanes**: every workflow that runs on a push to `develop` cancels in-flight runs only for pull requests. A push, a merge-queue run and a manual dispatch each get their own concurrency group.

### Definitions the gate uses

- **The commit**: the commit the tag points at (`git rev-parse <tag>^{commit}`).
- **Counted run**: a workflow run with `head_sha` equal to the commit and an event in `counted_events` (`push`, `workflow_dispatch`, `schedule`, `pull_request`, `merge_group`). Runs from the events in `ignored_events` (`workflow_run`, `check_run`, `status`, `issue_comment`, `pull_request_review`, `pull_request_review_comment`) attach to whatever commit is the tip of `develop` when they fire and say nothing about its content; on `ab92f0d` there were over 60 of them. A lint fails when a workflow uses an event the manifest does not classify.
- **Workflow classes** (every file under `.github/workflows/` is in exactly one; a lint enforces it):
  - `required`: must have a deciding run that succeeded, and each of its `required_jobs` must have concluded `success` in that run. `build-and-test.yml` (the after-merge lanes) and the nightly lanes: `sanitizer-nightly`, `monkey-nightly`, `ui-monkey-nightly`, `perf-full`, `fresh-clone-configure-nightly`, `tsan-linux-nightly`, `linear-live-smoke`, `fuzz-smoke`.
  - `checked`: if it has a counted run on the commit, the deciding run must have succeeded. A path filter that did not fire leaves it absent, which is accepted (see Risks).
  - `ignored`: housekeeping that does not test the commit (`release.yml` itself, lock and issue janitors, cache warm-up, PR-review gates). Each entry carries a reason.
- **Deciding run** of a workflow: the newest counted run whose conclusion is not `skipped` (highest run id). A newer run supersedes an older one, so a later dispatch repairs a cancelled push run, and a later failure overrides an earlier success. A workflow whose counted runs were all skipped has no deciding run.
- **Success**: `status == completed` and `conclusion == success`. `cancelled`, `failure`, `timed_out`, `neutral`, `action_required`, `stale`, `startup_failure` and anything unknown refuse. `queued`, `in_progress`, `waiting`, `requested` and `pending` are pending: the gate waits, and refuses at the deadline.
- **Jobs**: in a deciding run of a `required` workflow, every job must be `success` or `skipped`; a `required_jobs` entry must be `success`. Jobs listed in `optional_jobs` (with a reason) may be skipped: the manual golden bootstrap, the two ARM64 lanes behind a repository variable, the failure-report jobs. A lint fails when a job of a required workflow is in neither list.
- **Other apps**: a check run on the commit from an app other than GitHub Actions must be completed with `success`, `neutral` or `skipped`. A commit status must be `success`. None exists on `develop` commits today; the rule is there so one that appears is not ignored.
- **How a release commit gets a skipped lane run**: the gate dispatches the workflow against the tag. `build-and-test.yml` gains a `full_run` input that forces every path filter on, and the two push-only high-integrity jobs also run under it. The owner can do the same before tagging with `release-gate.py run --dispatch` against `develop`, since proof is by commit, not by ref.

## Interface contracts

N/A for product interfaces — no C++ interface, command, Lua binding, MCP schema or storage format changes. The contracts this plan adds are tooling:

- `release.yml` `workflow_dispatch` input `allow_unproven_commit` (boolean, default false).
- `build-and-test.yml` `workflow_dispatch` input `full_run` (boolean, default false).
- `scripts/publish/release-gate.json`, schema 1: `counted_events`, `ignored_events`, `workflows.{required,checked,ignored}`.
- `scripts/publish/package-contents-approved.txt`: `baseline: <tag>` then lines `<package> <+|-> <path>`.
- CMake presets `ninja-publish-test-msvc` (configure, build, test: the unit-test rigs) and `ninja-publish-ui-test-msvc` (configure, build: the UI test engine).

## Files to modify

New:

1. `scripts/publish/release-gate.py` — R1 decision (`evaluate`), collection and dispatch (`run`), and the tested-bits check (`assets-match`).
2. `scripts/publish/release-gate.json` — the manifest.
3. `scripts/publish/package-contents.py` — lists a zip or an installed tree and compares two lists against the approved changes.
4. `scripts/publish/package-contents-approved.txt` — approved changes since `v0.7.0` (the four Lua scripts, the notices, the icon font).
5. `scripts/publish/verify-shipped-binaries.sh` — R2 driver for the shipped packages.
6. `scripts/publish/run-release-ui-suite.sh` — runs `ui_test.run --all` on a given exe and fails on any failed test or an empty run.
7. `tests/bats/release_gate.bats`, `tests/bats/release_package_diff.bats`, `tests/bats/release_workflow_shape.bats`, their `scripts/dev/test-*-bats.sh` wrappers, and `tests/fixtures/release-gate/`.

Changed:

8. `.github/workflows/release.yml` — `prove-commit`, `verify-shipped`, `verify-release-tests`, `publish` jobs; parameters become job outputs; the un-draft leaves the build job.
9. `.github/workflows/build-and-test.yml` — concurrency; `full_run`; the x64 installer lane runs `verify-shipped-binaries.sh` on its unsigned build.
10. Every other `required` or `checked` workflow that cancelled in-flight runs (`agent-layer-integration`, `agentic-selftests`, `codeql`, `coverage`, `coverage-gate`, `dep-cve-sbom`, `doc-validation`, `dup-scan`, `fuzz-smoke`, `lua-mirror-smoke`, `mobile-emulator-smoke`, `mobile-security`, `perf-pr-fast`, `pillar2-scan`, `scorecard`, `shell-lint`, `tsan-linux-nightly`) — concurrency only: cancel a superseded pull-request run, nothing else.
11. The inline detect step of `build-and-test.yml` — honours `full_run` in the existing event-forcing branch (the value arrives through `env:`); `scripts/ci/detect-changes.sh` is unchanged.
11a. Nightly lanes the gate dispatches, so that a green check means the tagged commit passed: `monkey-nightly.yml` and `fresh-clone-configure-nightly.yml` no longer check out a fixed `ref: develop` (a dispatch against a tag tested develop's tip), get a per-ref concurrency group and file issues for develop only; `fuzz-smoke.yml` masks a crash only on pull requests (a dispatch used to be masked too) and gives a dispatch the nightly budget; `ui-monkey-nightly.yml` and `perf-full.yml` gain a last step that fails the run on a finding, a regression or a scenario that did not run (both used to stay green and file an issue), and `perf-full.yml` files issues and pushes baseline branches for develop only.
11b. `scripts/dev/test-gui-user-data-override.sh` (`GUI_LAUNCH_RENDERER`, default `gl`) and `scripts/dev/test-first-run-fresh-profile.sh` (`FIRST_RUN_PACKAGE_DIR`: test an unpacked package as it is) — so the release check runs them against the shipped package on DX12.
11c. `scripts/publish/release-workflow-lint.py` — the checks behind `release_workflow_shape.bats`.
12. `scripts/publish/test-release-smoke.sh`, `scripts/publish/test-installer-smoke.sh` — file-list comparison, skip flags for packages the workflow does not build, light-build launch, required signatures.
13. `CMakePresets.json` — `ninja-publish-test-msvc`, `ninja-publish-ui-test-msvc`.
14. `scripts/publish/SIGNING.md`, `scripts/publish/INSTALLER_SMOKE_TEST.md`, `docs/security/VERIFYING_RELEASES.md`, `SECURITY.md` § Release integrity — the release path as it now is.

## Existing utilities reused

- `scripts/dev/lib/ui-test-driver.sh` (`ui_test_capture`, `ui_test_timed_out`) — bounded capture of a `--spawn` run.
- `scripts/ci/bucket-e-parse-counts.py` — pass/fail counts of a `ui_test.run`.
- `scripts/dev/perf-run.sh` — one scenario against `SMATCHET_EXE`, already run on DX12/WARP by the ARM64 lane.
- `scripts/dev/test-screenshot-diff.sh --bootstrap` with `SMATCHET_GOLDEN_DIR` — capture plus the golden-independent assertions, no pixel diff (the goldens are Mesa GL).
- `scripts/dev/test-command-contract.sh`, `test-first-run-fresh-profile.sh`, `test-gui-user-data-override.sh`, `test-spawn-mcp-default-auth.sh`, `test-lua-error-log.sh` — CLI probes that take `SMATCHET_EXE`.
- `.github/actions/install-mesa-gl`, `.github/actions/fetch-fontawesome` — as the bucket-E lane uses them.
- `tests/bats/workflow_test_commands.bats` — the pattern for a lint over workflow YAML with a self-test on a scratch tree.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted or split.

## UX Pillar callouts

- **Pillar 1**: no impact (no product code changes).
- **Pillar 2**: no impact.
- **Pillar 3**: no impact on product code; the gate adds a Release/LTO test run, which is where an optimiser-only crash would show.
- **Pillar 4**: no impact.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

N/A — the diff is CI configuration, scripts, one build preset and docs. No file under `Source/` changes.

## Risks / non-goals

- **A flaky nightly blocks a release.** Intended by R1. The override exists, and the refusal message names the lane and the command that re-runs it.
- **The UI suite or a probe fails on Release/LTO or DX12 the first time it runs there.** That is what the gate is for, but it would block the next release. Mitigation: the x64 installer lane runs the same shipped-binary script after every merge, and one dry run of `release.yml` (`publish=false`, `sign=false`) on this branch exercises both R2 jobs before the PR is called done.
- **The UI suite runs on Mesa GL, not DX12.** The suite has never run on WARP and its render-dependent tests key on the llvmpipe environment. The variable this job adds is Release/LTO. DX12 coverage of the UI suite is audit slice 10 (needs a GPU runner).
- **A `checked` workflow that a path filter skipped is accepted as absent.** Its last run on an earlier commit stands. Making all of them `required` needs a dispatch trigger on each and is left to the owner; the manifest is the one place to change it.
- **Waiting costs wall-clock.** A commit with nothing proven waits for a full CI run plus the nightlies before the build starts: two to four hours on a quiet queue. `prove-commit` has the hosted-runner ceiling (`timeout-minutes: 360`) and the script stops waiting at 340 minutes, naming what is still running. The gate is resumable: a second run of `release.yml` reads the lanes the first one started and does not start them again. Dispatching before tagging removes the wait.
- **The proven commit is pinned by id.** `prove-commit` resolves the tag once; every later job checks out that commit id, the build refuses when the tag no longer peels to it, and `publish` checks again before the release becomes public.
- **Known limits of "every other check"**, each one the owner's call and each changeable in the manifest alone: a `checked` workflow with no run on the commit is accepted as absent (the six push workflows with path filters have no dispatch trigger; `codeql`, `coverage` and `perf-pr-fast` only ever run on pull requests, so they are not evidence for a develop commit); the newest counted run of a workflow decides, so a later manual dispatch with weaker inputs supersedes an earlier run; `linear-live-smoke` passes when its sandbox key is not configured; a `pull_request` or `merge_group` run on the same commit id counts for a `required` workflow.
- **The package baseline.** The develop installer lane compares with the `baseline:` release named in `package-contents-approved.txt`; only `release.yml` also requires that baseline to be the latest published release. After each release the owner sets `baseline:` to the new tag and empties the list.
- **`actions: write` on `prove-commit`.** Needed to dispatch and to re-run a cancelled lane. The job has `contents: read`, `checks: read`, `statuses: read`, no secrets, no environment and no checkout of anything but the tag. `publish` is the only other job with a write scope it did not have before (`contents: write`, to make the draft public); the two test jobs are read-only.
- **More `develop` CI minutes.** Runs are no longer cancelled, so a burst of merges runs every commit to the end. Asked for by R1.
- Non-goals: R3 to R9; an ARM64 release; the Unreal plugin; changing branch protection.

## Implementation handoff

N/A — single slice, this session. Order: plan, tests (red against the missing scripts), scripts, workflows, docs.

## Verification

- **Test-first**: no product behaviour changes. The two smoke scripts change behaviour; their new logic lives in `package-contents.py`, whose bats suite lands in the same commit as the first version of the script, and the existing `release_package_contents.bats` stays green throughout. `test-first: N/A` in the PR body for product code.
- **Bucket A**: `tests/bats/release_gate.bats` (recorded API responses: green commit, cancelled lane, skipped required job, pending, failed nightly, superseding dispatch, unknown workflow, API error, malformed JSON, override, dispatch and wait with a fake `gh`), `tests/bats/release_package_diff.bats` (the real `v0.6.9` and `v0.7.0` portable lists: the missing Lua scripts are reported; approved changes pass; a stale approval fails), `tests/bats/release_workflow_shape.bats` (the un-draft needs every gate job; no publishing step outside `publish`; every workflow and event is classified; every job of a required workflow is classified; no unconditional `cancel-in-progress` on a push-to-`develop` workflow; each lint has a scratch-tree case that must fail).
- **Bucket E**: N/A — no UI change.
- **Bash-driver scenario / screenshot / sanitizer**: `actionlint` and `shellcheck` on every changed workflow and script.
- **Build gate**: `cmake --preset ninja-publish-test-msvc` cannot be configured in a Linux session; it is exercised by the dry run of `release.yml`.
- **Live**: one manual dispatch of `release.yml` on this branch with `publish=false`, `sign=false` and `tag=<the branch head's 40-character commit id>` (a branch name with a slash is not usable in asset names), if the session permits it. Nothing is published or signed. A manual dispatch of `build-and-test.yml` on the branch exercises the installer lane with the shipped-binary checks.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: an Opus reviewer challenges this plan against the audit and the workflows; outcome recorded under Deviations.
- **Manual residue**: none planned.

## Open questions

None for the implementer. For the owner, stated in the PR: whether path-filtered push workflows should become `required`, and whether the `release` environment has a required reviewer (the gate does not depend on it).

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — nothing is deferred from an earlier plan; no stray references to sweep.

- R3 to R9 of the audit — separate plans.
- A DX12 UI lane on a real GPU — audit slice 10.
- Extracting the bucket-E run step of `build-and-test.yml` into a shared script — the release UI run uses its own small driver (`run-release-ui-suite.sh`, which reuses the lane's `ui-test-driver.sh` and `bucket-e-parse-counts.py`). Not planned: the lane's step also carries lane-status and retry bookkeeping the release run has no use for.

## Implementation log
- `745d58c7` · the plan.
- `eed449f7` · `release-gate.py`, its manifest, `package-contents.py` comparison, the approved-changes file and their bats suites.
- `d0e3d7e7` · `release.yml` jobs `prove-commit`, `verify-shipped`, `verify-release-tests`, `publish`; PR-only cancellation in every required or checked workflow; nightly lanes made to answer for the ref they run on; the workflow lint; docs.
- `3d3db210` · two Release/LTO test presets instead of one; the gate refuses at once when a lane cannot be started.
- `ea7610a4` · `SMATCHET_LTO_TESTS`, so `ctest` in the gate runs on LTO code.
- `d3544f8d`, `997d1210`, `f6e9af3e`, `438705d1` · fixes the live installer lane found: a failure-location trap in the three smoke scripts, an unguarded `reg query /v` (pre-existing), and a wait for Inno's uninstaller copy before the next install.
- `04ff480c` · a negated assertion in `release_gate.bats` that could not fail.
- `c5bf37a4` and merges of `develop` · grants-ledger rows, no behaviour.
- After the second bot review: the commit-proof override takes a written reason (`allow_unproven_commit` is now that sentence; `release-gate.py` refuses one that is missing, not a sentence or over 500 characters, and writes it to the run summary); `scripts/publish/lib/own-processes.sh` (end only processes started from the exe under test; accept a `--spawn` reply only from an instance the CLI started); the UI suite finds the child log behind the arrow the CLI prints.

## Deviations from plan
*(what changed relative to the first committed version of this plan, with one-line rationale per item)*

- **Plan stress-test outcome.** An Opus reviewer challenged the first version against the audit and the workflows. Adopted: the nightly-lane fixes (row 11a: without them a dispatched lane could be green without testing the tag, or green with a finding), the pinned commit id, the 360/340-minute bounds and the resumability note, the wider concurrency sweep (row 10), `full_run` inside the existing forcing branch (row 11), the probe-script overrides (row 11b), `SECURITY.md`, the least-privilege permission list, the baseline rule for the develop lane, and one unfiltered run listing in the gate (a per-event query made the unknown-event refusal unreachable). Recorded as limits for the owner instead of changed: the four items under Risks, "Known limits".
- **Two Release/LTO test presets, not one** (second review round). With `SMATCHET_BUILD_UI_TESTS=ON` ImGui is compiled with test-engine hooks that the doctest rigs do not link, and no CI preset combines the two. Each new preset is the option set of a preset CI builds on every commit (`ninja-test-msvc`, `ninja-ui-test-msvc`, minus the texture fault injector, which the build refuses in Release/LTO) with only the code generation changed. The same round made the gate refuse at once when a lane could not be started, instead of waiting for the other lanes first.
- **`SMATCHET_LTO_TESTS`** (third review round): `SMATCHET_ENABLE_LTO` applies IPO to the shipped targets only, so `ctest` in the new preset would have run on ordinary Release code. The new option (default OFF, ON in `ninja-publish-test-msvc` only) applies it to `SmatchetTests` and `SmatchetLuaTests`, and stops the configure when LTO is not available. The one product-build-file change of this plan; no C++ source changes.
- **PCH is ON in the two new presets**, unlike `ninja-publish-msvc`. `tests/ui` has only ever been compiled with the precompiled header; PCH changes build time, not generated code.
- **`release-workflow-lint.py` is a script of its own** (row 11c), not inline Python in the bats file, so a weakening case runs the same code CI runs on a copy of the tree.
- **Code-review outcome** (Opus, separate context, on the whole diff). Fixed: the new preset turned on the texture fault injector, which `Source/Core/CMakeLists.txt` refuses in Release/LTO, so it could never configure (now off, and the lint checks the preset); the workflow lint passed several edits that remove a gate (it now pins the gating lines word for word, refuses an `if` on a gate step, and checks `--draft`; one test per weakening); `prove-commit` repeats the three cheap refusals of the build job before it starts waiting; a dispatch or re-run request is sent once (an error answer no longer repeats it); the uninstall cleanup in the installer smoke retries; the two "fail the run" steps are executed by their test, not grepped.
- **A cancelled lane is re-run, not dispatched afresh** (`POST .../actions/runs/<id>/rerun`): the verdict then belongs to the original event (a push to develop), and no second run competes for the newest-run rule.

## Verification (actual)
- **Passed, locally**: `release_gate.bats` 39, `release_package_diff.bats` 11, `release_workflow_shape.bats` 34, `msys_argv_switches.bats` 8 (one new), `release_package_contents.bats`, `detect_changes.bats`; a mutation check of `release-gate.py` (four weakenings, each fails a test); `release-workflow-lint.py` on the tree; `actionlint` (nothing new against `develop`); `shellcheck`; `scripts/dev/pre-ship.sh`.
- **Passed, on Windows runners** (manual runs on the branch):
  - `release.yml` dry run 51842333361 (`publish=false`, `sign=false`, tag = the branch head `ea7610a4`): `prove-commit` in report mode, and `verify-release-tests` (both new presets build; `ctest` and the whole UI suite pass on Release/LTO code).
  - `build-and-test.yml` dispatch 51862688501 on `438705d1`, all jobs green. Its installer lane ran `verify-shipped-binaries.sh` on DX12 (WARP): portable and installed file lists match v0.7.0 apart from the approved changes (which confirmed the `installer` entries), the previous release installs and uninstalls, the candidate installs, re-installs, launches and uninstalls, 4 command-line probes, 7 scenarios, 7 screenshots.
- **Not run**: `release.yml` jobs `release`, `verify-shipped` and `publish`. The `release` environment only deploys from protected refs, so they cannot run from a branch, and a tag push is the owner's. `verify-shipped` runs the same script the installer lane ran, plus the checksum, signature and light-package checks, which have only their bats and lint coverage. `prove-commit` in enforce mode (dispatching, re-running, waiting) has run only against recorded API responses.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
*The `git mv` is the step that reliably gets dropped. Bind it to the impl-log write: in the SAME PR that populates the three sections above —*
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
3. *regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.*
