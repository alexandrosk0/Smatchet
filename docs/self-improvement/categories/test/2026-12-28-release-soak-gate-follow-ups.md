# Release soak gate (R7): small points left for one follow-up

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-28
- **Status**: open
- **Last-reviewed**: 2026-12-30 (the nine points are done; what is left is the fingerprint globs, a layer change)

## What happened

Reviews of release gate R7 ([plan](../../../plans/shipped/release-gate-r7-soak.md)) raised points that do not let a bad commit through and were left out of its pull request:

1. Done: a snapshot without `open_issues` is refused as unreadable.
2. Done: the `--allow-open-findings` reason waives only the issues it names as `#N`, as in the promotion step.
3. Done: the Preferences "Restart Smatchet now" button starts no second instance while a test holds quit requests (`StorageRestart/StartsNothingWhileATestHoldsTheApp`). UI-test builds can put a stand-in in place of the start, and whether the mode was changed is kept in the session, so the test changes no marker file and starts no app.
4. Done: while a UI test holds quit requests, `AppController::DownloadAndLaunchInstallerUpdate` counts the quit and starts nothing (`CommandDispatch/Update_IsNotStartedWhileATestHoldsTheApp`).
5. Done: the minidump on a walk that timed out is also tested for exit codes 124 and 137.
6. Done: the `crash` issue and the comment on a recurrence carry the dump note, and the comments say when a dump is taken.
7. Done: when the process list cannot be read, the log and `dump_note` say so.
8. Done: `AppController::RequestAppQuit` (UI-test builds) counts a held quit in one compare-exchange loop.
9. Done: `ui-monkey-soak.sh` uses `wait_started_from_gone` and `sanitizer_report_pattern`; `run-release-ui-suite.sh` says when the app refused to quit and its exit was not checked.

Also: the review fingerprint (`RA_ENFORCEMENT_GLOBS`) does not cover `scripts/ci/` or `scripts/publish/`, where the runners and the gate live.

## Proposed change

The fingerprint globs are a layer change of their own.
