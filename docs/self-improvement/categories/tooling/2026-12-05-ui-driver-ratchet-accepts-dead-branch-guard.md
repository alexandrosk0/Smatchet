# The UI-driver count-guard ratchet accepts a guard that never executes (dead-branch guard)

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-05
- **Observed on**: CodeRabbit review of PR #2616 (`tests/bats/ui_driver_filters.bats`, `driver_count_problems`); triaged as valid and deferred.
- **Status**: open

## What happened

`driver_count_problems` holds every `scripts/dev/test-*.sh` that launches `"$EXE" ... ui_test.run` to the count guard `ui_test_require_counts "$PASSED" "$FAILED" || exit/return N`. It checks only that such a line exists in the non-comment body and that no numeric compare of `PASSED`/`FAILED`/`TESTED` appears on an earlier line. A guard inside `if false; then ... fi`, in a function that is never called, or after an early `exit` satisfies it, so a driver with `PASSED=None FAILED=0` could still exit 0 while the ratchet reports no problem. No driver has that shape today: all call the guard at top level (or, in `test-ui-views-columns-reorder.sh`, directly inside `evaluate_ui_json`). Other known limits: only scripts containing the literal `"$EXE"` are checked, and the compare detection is a regex on the variable names `PASSED`/`FAILED`/`TESTED`.

## Concrete next action

Tighten the ratchet structurally, not by regex alone:

- Require the guard at top-level indentation (no leading whitespace, not inside `if`/`for`/`while`/`case`/a function body), or directly inside the driver's named parser function, which the ratchet names explicitly and requires to be called.
- `test-ui-views-columns-reorder.sh` is the complication: its guard sits inside `evaluate_ui_json` (indented, in a function) and the function is invoked from the main body and from `--selftest`. The rule needs an explicit allowance for "guard inside the function that the main path calls before its numeric compare", for example by requiring the function name to appear as a call at top level after the `JSON_LINE` extraction.
- Add negative bats fixtures: guard inside `if false; then ... fi`, guard in an uncalled function, guard after `exit`; plus positive fixtures for the top-level shape and the parser-function shape.
- Optional: widen the "launches the exe" test beyond the literal `"$EXE"` (for example `"${EXE}"` or a wrapper) and the compare detection beyond the three variable names.
