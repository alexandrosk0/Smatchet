# A hung bucket-E attempt outlives its `timeout 520` and burns the whole 50-minute job

- **Category**: infra
- **Priority**: P2
- **Date**: 2026-12-11
- **Observed on**: alexandrosk0/Smatchet#2705, `Bucket-E UI tests (Mesa headless GL)` job 149856950053 (run 48745446533). Attempt 1/3 started at 09:01:43Z and printed nothing more until the job was cancelled at its 50-minute cap (09:38:39Z), about 37 minutes later. The post-job cleanup then logged `Terminate orphan process: pid (3580) (Smatchet)`. The PR touched no C++, UI or Windows code; the one re-run passed in normal time.
- **Status**: both halves applied — the CI side (capture to a file, reap and log at the per-attempt bound) in #2708, and the C++ root fix in #2709: the `--spawn` child (and every `SubprocessCapture` child) inherits only its own stdio, never the parent's stdout/stderr pipe (`ChildProcessSpawn`: Windows `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, POSIX descriptor sweep before `execve`; regression `tests/Core/ChildProcessSpawn.test.cpp`). Still open: the developer-only `scripts/dev/test-ui-*.sh` `$(…)` captures and the multi-line lint gap (Fix, item 2), which the C++ fix makes harmless for `--spawn` but which stay unbounded. Archive once a Bucket-E run shows a killed attempt retried in-step.

## What happened

The test step runs `out="$(… timeout 520 ./Smatchet.exe cmd ui_test.run --all … --spawn --yes 2>&1)"`. The `timeout 520` should end each attempt after about 9 minutes, after which the loop reaps orphans with `taskkill` and retries. Here the first attempt never returned, so neither the reap nor attempts 2 and 3 ran, and the job ran out its 50-minute cap.

Cause (confirmed by reading the code and by a reproduction): `timeout` signals only the parent `Smatchet.exe`. The `--spawn` child was created with `CreateProcessA(…, bInheritHandles=TRUE, …)` and no handle list, so it inherited every inheritable handle of the parent, including the write end of the `$(…)` pipe on the parent's stdout and stderr. Command substitution waits for EOF on that pipe, not for the parent to exit, so a hung child that outlives the parent keeps the substitution blocked indefinitely. The `taskkill //F //IM Smatchet.exe //T` that would free it runs only after the substitution returns. The orphan the runner terminated at job end fits this.

## Concrete next action

1. Make the per-attempt bound cover the whole process tree: e.g. redirect the command's output to a file instead of capturing it with `$(…)` (so no pipe is held open), and run a background watchdog that does `taskkill //F //IM Smatchet.exe //T` at the deadline; or have the parent pass the child a non-inherited handle for its output.
2. Log a line when an attempt is killed by the outer bound, so a hang reads as a timeout in the step log rather than as silence followed by a job cancel.
3. Add a bats or workflow-lint check that the attempt's process tree is reaped on the deadline path, not only after a normal return.

Related: [`2026-11-18-bucket-e-retry-reuses-profile.md`](2026-11-18-bucket-e-retry-reuses-profile.md) (same retry loop).

## Fix

- **Cause confirmed.** `LaunchEphemeralInstance` (`Source/Standalone/CliSpawn.cpp`) calls `CreateProcessA(..., bInheritHandles=TRUE, ...)`. The child's own stdout and stderr go to its log file, but every inheritable handle the parent holds is inherited too, including the parent's stdout pipe. The job log fits: one orphan `Smatchet` (the child) was left once the parent was gone. `tests/bats/bucket_e_attempt_bound.bats` reproduces it with a stub whose child sits outside `timeout`'s process group: the pre-fix step prints `attempt 1/3` and nothing more, and never reaches `taskkill`.
- **CI side (this fix).** The bucket-E step runs each attempt through `ui_test_capture` (`scripts/dev/lib/ui-test-driver.sh`). Output goes to a file under `timeout -k 5 520`, so nothing waits for a pipe EOF. A killed attempt logs `::warning::bucket-E: attempt N/3 hit the 520s per-attempt bound`, is reaped by `taskkill //F //IM Smatchet.exe //T`. It is then judged like the CLI's own deadline path: by the child log's `Tests Result` line when there is one, otherwise as a collapse that is retried. The step's mask and the lane-integrity step are unchanged. The same pipe capture is removed from launch-smoke, DX12-on-WARP, mobile-texture-guard, bucket-C (`test-screenshot-diff.sh`), `perf-run.sh`, the `perf-full.yml` scenario list, and the six drivers in the Jira fixture-backend job, and the nightly `test-ui-sync-stall-visible-cue.sh`. That job's three driver loops that had no reap now reap after each attempt. The bulk-edit and spreadsheet drivers no longer retry a killed run in-driver. Launch-smoke, DX12-on-WARP and texture-guard give the child 10 s to finish its teardown, then kill it with a warning (`ui_test_reap_lingering`). A lint case in the bats file fails any workflow step, or any script a workflow runs (found from the workflows, following `exec`), that captures a `--spawn` run through `$(…)`, `<(…)`, a backtick or a pipe.
- **Product side (#2709).** `LaunchEphemeralInstance` now spawns through `ChildProcessSpawn::SpawnDetached`: the child inherits only its log and a null stdin (Windows handle list; POSIX descriptor sweep), so no caller's capture pipe can be wedged by it.
- **Still open.** (1) Done in #2709 (see above). (2) About 24 `scripts/dev/test-ui-*.sh` drivers that no workflow runs still capture with `$(…)` and no bound, so a developer run can still wedge. The lint misses a `$(` that spans lines without a backslash continuation.
