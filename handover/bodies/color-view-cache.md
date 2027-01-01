## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

The colours of a code block are stored as positions in its text and found again by a hash of that text. The cache now also compares the text's length, so the positions it returns always lie inside the text that is drawn.

- **Changed behaviour:** none that a user sees.
- **Test hook:** `SetContentHashForTest` lets a test give different texts the same hash.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches the code view.

## Test plan

- [x] `tests/Core/CodeColorViewLang.test.cpp`: 25 cases pass on Linux. The new case fails without the length comparison.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] Not built locally: MSVC.
- [ ] Manual residue: none.

VERDICT_LINE
INDEPENDENT_LINE
security-review: covered by the same separate review, which also looked at every other cache under `Source/` that stores positions
test-first: covered — tests/Core/CodeColorViewLang.test.cpp

## Decisions taken (autonomous mode)

- The filter list keeps its remembered rows as they were: every use of them is already checked against the list's size.

## Plan revision

None.

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
