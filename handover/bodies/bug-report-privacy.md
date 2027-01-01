## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

A bug report, the log and the copied About text do not carry the name of the user's profile folder. It appears as `[user]`, and the rest of each path stays.

- **Changed behaviour:** `RedactLogLine` replaces the name in profile paths, so the local log shows `[user]` too. The report's description, title, environment and audit blocks and the About text do the same.
- **Changed behaviour:** text that is not valid UTF-8 no longer stops a report from being sent. Such bytes appear as a replacement character.
- **Limits:** the header says which layouts are recognised. A name elsewhere in a text is not.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches the bug report's text.

## Test plan

- [x] `tests/Core/BugReportBody.test.cpp`, `AboutInfo.test.cpp`, `TextRedactionScan.test.cpp` and `LocalCacheQueueSurvival.test.cpp` pass on Linux with the changed sources. Seven kinds of names are tried under two folder layouts, through the log and into the report.
- [x] The whole `SmatchetCommandsTests` program (627 cases) ran with the previous version of this change; its one failure was a wrong expectation in a new test, corrected since.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] Not built locally: MSVC.
- [ ] Manual residue: none.

VERDICT_LINE
INDEPENDENT_LINE
security-review: a separate security-review agent; its High and the Medium about text encoding are fixed in this head, the Medium about a log line of the Perforce client is outside this change and tracked for the owner
test-first: characterization 111281e — the About text's folder rows

## Decisions taken (autonomous mode)

- The local log is redacted as well: the report is built from it, and a path loses its shape in the later passes.

## Plan revision

None.

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
