# The in-app update is not run end to end: no test clicks "Download and Install" and lets the installer finish

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

Release gate R8 tests the updater's steps one by one (`tests/Core/AppUpdateCheck.test.cpp`, `tests/Core/AppUpdateListing.test.cpp`): the judgement of a release listing, the request against a loopback stand-in, the download failures and the verify-and-launch step with the launch replaced. The upgrade matrix installs real installers over each other, rollback included. Nothing joins the two: no test has a running build find an update in a feed, download the installer, verify it and start it, with the installer then replacing that build.

Three things stand in the way, each on purpose:

1. **The feed address is a constant and the download must end on GitHub's hosts over HTTPS.** A stand-in feed needs TLS for `api.github.com` and `github.com` that the build accepts. No setting changes either address, and none was added: a switch that moves the updater's source would be a way to feed any user a foreign installer.
2. **Only a dialog starts a download.** No command, MCP tool or Lua binding does, and the dialog never opens in an `--ephemeral` session.
3. **The installer is started through the shell and shows its wizard.** The updater passes no silent switch.

Lines of `AttachmentAppUpdateService.cpp` that no test reaches for these reasons: a download that succeeds (the final address is GitHub's), the publisher pin with a signed running build, and `DownloadAndLaunchInstallerUpdate` past its address check on Windows.

## Proposed change

A Windows lane that runs a UI-test build with a throwaway root certificate in the runner's store and an HTTPS interception proxy (`HTTPS_PROXY`) answering for the two GitHub hosts with a stand-in feed and a test-signed installer; the ImGui Test Engine opens the dialog and presses the button; the test waits for the installer process and drives or pre-answers its wizard. It needs a certificate revocation answer the build accepts, and a decision on whether a test build may pass the installer a silent switch. Smaller first step: a signed test executable in the unit rig, so the publisher pin and the success path of the verify step run.

## Before the first promotion

The promotion counts an open Issue that names the version as a regression report (`release-gate.json` § `staged_exposure.regression_issues`). Many of the owner's own open Issues name 0.8.0 as the version they were found in or planned for. Read the list the promotion's dry run prints before the first real promotion: each such Issue is closed, reworded, or named as `#N` in `allow_open_regressions`.

## Evidence

- `Source/Core/src/AttachmentAppUpdateService.cpp` (`DownloadAndLaunchInstallerUpdate`, `DownloadInstallerFileImpl`, `VerifyAndLaunchInstallerImpl`)
- `Source/Core/src/Ui/SmatchetUI_AppUpdate.cpp` (the dialog; the `ephemeralSession` gate)
- `docs/plans/active/release-gate-r8-staged-exposure.md`, § Out of scope
