# Release soak gate (R7): small points left for one follow-up

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-28
- **Status**: open
- **Last-reviewed**: 2026-12-29 (points 5 to 9 are done; 1, 2 and 4 wait for #3506, which changes the same files; 3 needs a test seam)

## What happened

Reviews of release gate R7 ([plan](../../../plans/shipped/release-gate-r7-soak.md)) raised points that do not let a bad commit through and were left out of its pull request:

1. `release-gate.py`: a snapshot without `open_issues` reads as "none open". The live path always fills it; a hand-made snapshot should be refused.
2. `release-gate.py`: the `--allow-open-findings` reason only has a length rule (15 to 500 characters).
3. No UI test that the Preferences "Restart Smatchet now" button launches nothing while a test holds quit requests (`SmatchetPreferencesUi_General.cpp`). The hold itself is covered by `CommandDispatch/MenuExit_AsksTheAppToQuit`. Left on purpose (2026-12-29): the button appears only after the storage mode was changed, so a test has to rewrite the marker file beside the exe under test, the changed state stays set until the app ends, and a regression would start a second app from inside the suite. It needs a seam for both first.
4. The updater's "install now" path starts the installer before it asks the app to quit, so under a quit hold a monkey walk could still launch it (`AttachmentAppUpdateService.cpp`).
5. Done: the minidump on a walk that timed out is also tested for exit codes 124 and 137.
6. Done: the `crash` issue and the comment on a recurrence carry the dump note, and the comments say when a dump is taken.
7. Done: when the process list cannot be read, the log and `dump_note` say so.
8. Done: `AppController::RequestAppQuit` (UI-test builds) counts a held quit in one compare-exchange loop.
9. Done: `ui-monkey-soak.sh` uses `wait_started_from_gone` and `sanitizer_report_pattern`; `run-release-ui-suite.sh` says when the app refused to quit and its exit was not checked.

Also: the review fingerprint (`RA_ENFORCEMENT_GLOBS`) does not cover `scripts/ci/` or `scripts/publish/`, where the runners and the gate live.

## Proposed change

One pull request for the open points with a bats case each; the fingerprint globs are a layer change of their own.
