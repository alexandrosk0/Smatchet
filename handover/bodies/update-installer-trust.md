## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

The in-app updater checks every downloaded installer's signature and publisher before it starts it. Nothing in the environment or the settings can switch that check off.

- **Changed behaviour:** `SMATCHET_UPDATE_ALLOW_UNSIGNED` is no longer read. The deployment guide says so and asks administrators to remove it, because older installed versions still read it.
- **Release validation:** `scripts/publish/SIGNING.md` now describes the one supported way to test the update with a self-signed certificate: trust the test root on a disposable machine, sign both the installed application and the installer with it, and remove the root afterwards.
- **Tests:** the launch step (file held open, cancel, launch once, remove on refusal) is tested through `LaunchInstallerJudgedBy`, which is compiled into `SmatchetTests` only. `scripts/dev/test-updater-seam.sh` fails if product code names it or another target switches it on.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches the updater.

## Test plan

- [x] The changed sources compiled and linked into the Linux test program: 142 installer and update cases pass. The Windows-only cases are compiled out there.
- [x] `AttachmentAppUpdateService.cpp` parses for Windows with a cross-compiler, with and without the test switch, no warnings.
- [x] `scripts/dev/test-updater-seam.sh`: 13 of 13 checks pass.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] The Windows cases in `tests/Core/AppUpdateListing.test.cpp`, the one that sets the retired variable included, first run in CI. Not built locally: MSVC.
- [ ] Manual residue: none.

VERDICT_LINE
INDEPENDENT_LINE
security-review: a separate security-review agent, one pass; no Critical or High, its Medium and three Lows are fixed in this head
test-first: covered — tests/Core/UpdateInstallerSignaturePolicy.test.cpp, tests/Core/AppUpdateListing.test.cpp

## Decisions taken (autonomous mode)

- The variable is removed outright and not kept for test builds: the tests supply the verdict, and the release pipeline can trust a test certificate.

## Plan revision

`docs/plans/active/release-gate-r8-staged-exposure.md` § Deviations from plan: the launch step is no longer tested through the variable.

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
