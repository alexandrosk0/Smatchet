# No `test-ui-*.sh` driver checks that the ui_test.run counts are integers

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-29
- **Observed on**: independent review of `scripts/dev/test-ui-whisper-setup-banner.sh` (PR #2573), which was derived from `test-ui-ai-prefs-autosave-flow.sh`.
- **Status**: open

## What happened

The drivers parse `passed` and `failed` from the `ui_test.run` envelope and compare them with `[ ... -eq 0 ]`. A `null` or string count makes that test error out inside an `if`, which falls through to exit 0, so a broken envelope passes. The new banner driver now rejects non-integer counts; its template and the sibling drivers (about two dozen share the shape) do not. They also capture the exe output with a plain `$(...)`, which can hang if a `--spawn` child holds the pipe open, where `ui_test_capture` avoids that.

## Concrete next action

Move the integer guard (and the `ui_test_capture` capture) into `scripts/dev/lib/ui-test-driver.sh` as one helper, then switch the drivers to it. Cover it with a bats case that feeds a stub envelope with `null`, `"x"` and `-1` counts.
