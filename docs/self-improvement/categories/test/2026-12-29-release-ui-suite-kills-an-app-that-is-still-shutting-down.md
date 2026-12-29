# The release UI suite kills an app that is still shutting down, and its report with it

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open

## What happened

`cmd ui_test.run --spawn` waits 10 s for the app to exit, then prints "still shutting down" and answers ok. `scripts/publish/run-release-ui-suite.sh` ends the app right after that and reads its log. A sanitizer report late in the shutdown, or an app that never exits, is then a pass. `sanitizer-nightly.yml` runs this script on both sanitizer builds.

`scripts/ci/ui-monkey-soak.sh` and `ui_test_capture` (with `UI_TEST_CAPTURE_DIR`) already wait, and count an app that stays as a failure.

## Proposed change

Wait for the app's exit in `run-release-ui-suite.sh` too, and move the wait and the sanitizer pattern into one shared file, so the three runners cannot differ. The rule for which CLI results may be tried again belongs there too. Cover it in `tests/bats/release_ui_suite.bats`.
