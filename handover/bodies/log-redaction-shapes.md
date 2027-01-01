## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

The log redactor finds more kinds of named secrets and hides each value whole. It guards the local log, the report that a user can send, and the text copied from the app.

- **Changed behaviour:** more names count as secrets, and a value may be quoted, in brackets, or JSON inside JSON. A quoted or bracketed value is hidden to its closing character, and the rest of an `Authorization` line goes with it.
- **Changed behaviour:** a 40-character hexadecimal run right after a secret's name is hidden. Commit hashes elsewhere stay readable.
- **Cost:** still linear in the length of the line, about 23 ms per MiB on hostile input.
- **Docs:** the header lists what is recognised and what is not.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches the log redactor.

## Test plan

- [x] `tests/Core/TextRedactionScan.test.cpp`: 8 cases, 158 assertions pass with Clang and `-Werror`, and with GCC under the address and undefined-behaviour sanitizers. One case generates 20,000 lines and requires that no part of a quoted named value survives.
- [x] The log sink, log tail and report body tests pass with the changed source.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] Not built locally: MSVC.
- [ ] Manual residue: none.

VERDICT_LINE
INDEPENDENT_LINE
security-review: a separate security-review agent; no Critical or High, its four Mediums are fixed in this head
test-first: covered — tests/Core/TextRedactionScan.test.cpp, tests/Core/BugReportBody.test.cpp

## Decisions taken (autonomous mode)

- An unquoted value ends at the first space, so ordinary sentences stay readable. The header says so.

## Plan revision

None.

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
