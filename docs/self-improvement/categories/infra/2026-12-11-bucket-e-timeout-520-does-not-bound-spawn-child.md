# A hung bucket-E attempt outlives its `timeout 520` and burns the whole 50-minute job

- **Category**: infra
- **Priority**: P2
- **Date**: 2026-12-11
- **Observed on**: alexandrosk0/Smatchet#2705, `Bucket-E UI tests (Mesa headless GL)` job 149856950053 (run 48745446533). Attempt 1/3 started at 09:01:43Z and printed nothing more until the job was cancelled at its 50-minute cap (09:38:39Z), about 37 minutes later. The post-job cleanup then logged `Terminate orphan process: pid (3580) (Smatchet)`. The PR touched no C++, UI or Windows code; the one re-run passed in normal time.
- **Status**: root fix applied — the `--spawn` child (and every `SubprocessCapture` child) now inherits only its own stdio, never the parent's stdout/stderr pipe: `ChildProcessSpawn` (Windows `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, POSIX descriptor sweep before `execve`), regression `tests/Core/ChildProcessSpawn.test.cpp`. The CI side (capture to a file, reap and log at the per-attempt bound, next actions 1-2) is #2708. Archive once both are on develop and a bucket-E attempt killed at its bound returns there instead of running out the job cap.

## What happened

The test step runs `out="$(… timeout 520 ./Smatchet.exe cmd ui_test.run --all … --spawn --yes 2>&1)"`. The `timeout 520` should end each attempt after about 9 minutes, after which the loop reaps orphans with `taskkill` and retries. Here the first attempt never returned, so neither the reap nor attempts 2 and 3 ran, and the job ran out its 50-minute cap.

Cause (confirmed in the code): `timeout` signals only the parent `Smatchet.exe`. The `--spawn` child was created with `CreateProcessA(…, bInheritHandles=TRUE, …)` and no handle list, so it inherited every inheritable handle of the parent, including the write end of the `$(…)` pipe on the parent's stdout and stderr. Command substitution waits for EOF on that pipe, not for the parent to exit, so a hung child that outlives the parent keeps the substitution blocked indefinitely. The `taskkill //F //IM Smatchet.exe //T` that would free it runs only after the substitution returns. The orphan the runner terminated at job end fits this.

## Concrete next action

1. Make the per-attempt bound cover the whole process tree: e.g. redirect the command's output to a file instead of capturing it with `$(…)` (so no pipe is held open), and run a background watchdog that does `taskkill //F //IM Smatchet.exe //T` at the deadline; or have the parent pass the child a non-inherited handle for its output.
2. Log a line when an attempt is killed by the outer bound, so a hang reads as a timeout in the step log rather than as silence followed by a job cancel.
3. Add a bats or workflow-lint check that the attempt's process tree is reaped on the deadline path, not only after a normal return.

Related: [`2026-11-18-bucket-e-retry-reuses-profile.md`](2026-11-18-bucket-e-retry-reuses-profile.md) (same retry loop).
