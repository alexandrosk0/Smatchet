## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

The backend audit trail and the offline queue's conflict record now keep a record whose text was cut or is not valid UTF-8.

- **Cut on a character boundary:** long audit text is still cut at 1000 bytes, but never inside a character.
- **Invalid text is kept readable:** an audit event, and the conflict context the offline queue stores, are written with U+FFFD in place of bytes that are not valid UTF-8 (`json_safe::DumpLossy`). The payloads sent to a tracker are not changed.
- **Dropped events are counted:** the audit writer's queue is bounded so callers never wait for the disk. Events it drops are now counted, and the count is written to the audit file as an `audit_events_dropped` record. A count that could not be written is kept and written later.
- **Write results are real:** the writer flushes before it checks a write, so a full disk is seen.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches the audit trail or the offline queue's conflict path.

## Test plan

- [x] `SmatchetTests -tc="BackendAuditTrail*,json_safe*,AuditLineQueue*,AuditDropLedger*,OfflineQueue*,Offline*,TestEnvGuard*"` built with Clang on Linux: 192 cases pass. New cases cover the cut, invalid text in an event, `DumpLossy`, the queue, the drop ledger, dropped events reaching the file, a count kept after failed writes, and scalar and text conflicts with invalid text.
- [x] The two file-based cases passed 4 runs in a row here and 3 more in review.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] Not run locally (no Windows toolchain in this environment): MSVC and the DX12 target. CI runs them.
- [ ] Manual residue: none.

VERDICT_LINE
INDEPENDENT_LINE
security-review: a separate security-review agent, one pass; no Critical, High or Medium; three of its four Low findings fixed in this head
test-first: characterization 7fbe150 — where the audit trail cuts long text, and that the cut event reads back

## Decisions taken (autonomous mode)

- The audit window shows the new record as a failed row; no UI change was made for it.
- Left for a follow-up, from the reviews: a test for the flush on a full disk (POSIX only); treating a key that is not valid UTF-8 as sensitive; a log line for a count still unwritten at exit.
- Not in this change, found by the security review in code it does not touch: the offline queue reports a conflict as recorded without checking the cache write's result.

## Plan revision

n/a

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
