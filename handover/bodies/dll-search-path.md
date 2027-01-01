## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

The published Windows program finds the system DLLs that it is linked with in System32 only, the rule that `main()` already sets for DLLs loaded later.

- **Changed behaviour:** none that a user sees. Developer, sanitizer and UI-test builds are unchanged; the last one runs with Mesa's `opengl32.dll` beside it.
- **Release check:** `scripts/publish/check-dll-search.py` reads the rule from the finished exe. `test-release-smoke.sh` runs it on the portable program on every develop commit, and on the portable and light programs before a release. No lane checks the ARM64 program, which is linked by the same rule.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches how the program is linked.

## Test plan

- [x] `tests/bats/release_package_contents.bats`: 11 of 11 pass; `release_workflow_shape.bats`: 114 of 114 pass.
- [x] The check tells two exes apart that `lld-link` made with and without the option.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] The MSVC publish build first runs after the merge, in the installer lane on develop.
- [ ] Manual residue: none.

VERDICT_LINE
INDEPENDENT_LINE
security-review: covered by the same separate review
test-first: n/a — build-system only: a linker option for the release exe; main.cpp changes a comment

## Decisions taken (autonomous mode)

- Only the publish builds get the option: sanitizer and UI-test builds need a DLL from beside the program.

## Plan revision

None.

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
