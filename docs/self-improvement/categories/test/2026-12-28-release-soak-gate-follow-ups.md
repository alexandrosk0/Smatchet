# Release soak gate (R7): seven small points left for one follow-up

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-28
- **Status**: open

## What happened

Reviews of release gate R7 ([plan](../../../plans/shipped/release-gate-r7-soak.md)) raised points that do not let a bad commit through and were left out of its pull request:

1. `release-gate.py`: a snapshot without `open_issues` reads as "none open". The live path always fills it; a hand-made snapshot should be refused.
2. `release-gate.py`: the `--allow-open-findings` reason only has a length rule (15 to 500 characters).
3. No deterministic UI test for the quit hold the UI monkey uses (a held quit is counted and the app keeps running).
4. The updater's "install now" path starts the installer before it asks the app to quit, so under a quit hold a monkey walk could still launch it (`AttachmentAppUpdateService.cpp`).
5. `ui-monkey-soak.sh`: the minidump on a timed-out walk is tested for the timeout envelope only, not for exit codes 124 and 137.
6. `ui-monkey-nightly.yml`: the issue body for kind `crash` does not carry the dump note, and some comments still say a dump comes only from an app that did not exit.
7. `ui-monkey-soak.sh`: when the process list cannot be read after a timeout, nothing says why no dump was taken.

Also: the review fingerprint (`RA_ENFORCEMENT_GLOBS`) does not cover `scripts/ci/` or `scripts/publish/`, where the runners and the gate live.

## Proposed change

One pull request for points 1 to 7 with a bats case each; the fingerprint globs are a layer change of their own.
