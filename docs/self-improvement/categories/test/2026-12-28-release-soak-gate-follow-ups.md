# Release soak gate (R7): small points left for one follow-up

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-28
- **Status**: open
- **Last-reviewed**: 2026-12-30 (all points but 3 are done; 3 needs a test seam)

## What happened

Reviews of release gate R7 ([plan](../../../plans/shipped/release-gate-r7-soak.md)) raised points that do not let a bad commit through and were left out of its pull request:

1. Done: a snapshot without `open_issues` is refused as unreadable.
2. Done: the `--allow-open-findings` reason waives only the issues it names as `#N`, as in the promotion step.
3. No UI test that the Preferences "Restart Smatchet now" button launches nothing while a test holds quit requests (`SmatchetPreferencesUi_General.cpp`). The hold itself is covered by `CommandDispatch/MenuExit_AsksTheAppToQuit`. Left on purpose (2026-12-29): the button appears only after the storage mode was changed, so a test has to rewrite the marker file beside the exe under test, the changed state stays set until the app ends, and a regression would start a second app from inside the suite. It needs a seam for both first.
4. Done: while a UI test holds quit requests, `AppController::DownloadAndLaunchInstallerUpdate` counts the quit and starts nothing (`CommandDispatch/Update_IsNotStartedWhileATestHoldsTheApp`).
5. Done: the minidump on a walk that timed out is also tested for exit codes 124 and 137.
6. Done: the `crash` issue and the comment on a recurrence carry the dump note, and the comments say when a dump is taken.
7. Done: when the process list cannot be read, the log and `dump_note` say so.
8. Done: `AppController::RequestAppQuit` (UI-test builds) counts a held quit in one compare-exchange loop.
9. Done: `ui-monkey-soak.sh` uses `wait_started_from_gone` and `sanitizer_report_pattern`; `run-release-ui-suite.sh` says when the app refused to quit and its exit was not checked.

Also: the review fingerprint (`RA_ENFORCEMENT_GLOBS`) does not cover `scripts/ci/` or `scripts/publish/`, where the runners and the gate live.

## Proposed change

One pull request for the open points with a bats case each; the fingerprint globs are a layer change of their own.
