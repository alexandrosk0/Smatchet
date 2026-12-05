# 31 `test-ui-*.sh` drivers capture the exe output with a plain `$(...)`, which can wedge on a `--spawn` child

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-05
- **Observed on**: resolving `2026-11-29-ui-test-drivers-do-not-guard-counts-as-integers` (PR #2616), which fixed the integer guard only and left the capture swap as this follow-up.
- **Status**: open

## What happened

Of the drivers under `scripts/dev/test-ui-*.sh` that run `"$EXE" cmd ui_test.run`, 31 capture the output with `RAW_OUTPUT="$("$EXE" cmd ui_test.run ... 2>&1 || true)"`. When the `--spawn` grandchild inherits the pipe and outlives the CLI, the `$(...)` waits for EOF and the driver hangs forever, with no wall-clock bound. `ui_test_capture` in `scripts/dev/lib/ui-test-driver.sh` avoids this (output goes to a temp file, `timeout -k5`, stdin from `/dev/null`) and only 3 drivers use it today.

## Concrete next action

Switch the 31 plain-`$(...)` drivers to `ui_test_capture <secs> "$EXE" cmd ui_test.run ...` and read `UI_TEST_OUTPUT`. Report `ui_test_timed_out` as a FAILED row, as the 3 migrated drivers do. The swap changes timeout semantics across the fleet, so pick one generous default (the retry-loop drivers need a per-attempt bound) and keep it overridable by env var. Add a bats ratchet in `tests/bats/ui_driver_filters.bats` that reds on a driver launching `"$EXE"` through `$(...)`, mirroring the count-guard ratchet from #2616, and a stub-exe case that holds the pipe open.
