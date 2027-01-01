# 05-usage-reports — Review resolution (round 1, pre)

The constant-time comparison of `key` was dropped as the review suggested.

---

## R1 — Two windows overwrite each other's kept report

- **Raised by:** 4-review-1-claude-opus §1
- **Disposition:** fix
- **Resolution:** design § Kept report: `ReportStore`, one locked file for each report, instead of the draft store; plan PR 3.2 with a two-window test.

---

## R2 — A Durable Object does not serialise requests across `fetch()`

- **Raised by:** 4-review-1-claude-opus §2
- **Disposition:** fix
- **Resolution:** design § Relay 1: the running work is kept as a promise that the second request awaits; plan PR 4.1 holds the stub back.

---

## R3 — The rollback instructions fail

- **Raised by:** 4-review-1-claude-opus §3
- **Disposition:** fix
- **Resolution:** design § Relay 5 and plan PR 4.4: the variable `DEDUPE = "off"` is the way back; `wrangler rollback` is ruled out.

---

## R4 — A definite GitHub refusal looks like a lost answer

- **Raised by:** 4-review-1-claude-opus §4
- **Disposition:** fix
- **Resolution:** design § Sending and § Relay 4: `created: false` with the list of attachments; the minidump is covered; with the old relay the lookup decides.

---

## R5 — "Send started" is not on disk before the send

- **Raised by:** 4-review-1-claude-opus §5
- **Disposition:** fix
- **Resolution:** design § Kept report: `Save` answers when the file is in place, and a send starts only then; what happens if it cannot be written is stated.

---

## R6 — A client can still make its own evidence

- **Raised by:** 4-review-1-claude-opus §6
- **Disposition:** fix
- **Resolution:** design § Troubleshooting session: `FieldEditAuditSource` on each log entry, also in the log file, carried through the sync worker and the post functions;
  change history never counts as evidence (also specification B7.2); plan PR 6.1 names all routes.

---

## R7 — After a provider change, earlier answers still carry diagnostics

- **Raised by:** 4-review-1-claude-opus §7
- **Disposition:** fix
- **Resolution:** design § The built-in assistant: a new troubleshooting with the person's own messages only; plan PR 5.6 plants a marker.

---

## R8 — Open Markdown in the person's text activates the log

- **Raised by:** 4-review-1-claude-opus §8
- **Disposition:** fix
- **Resolution:** design § Text safety: an open fence or comment is closed by a visible line; `~` is escaped.

---

## R9 — The code-span rule can be escaped

- **Raised by:** 4-review-1-claude-opus §9
- **Disposition:** fix
- **Resolution:** design § Text safety: longer delimiter, spaces inside, no escapes in the span.

---

## R10 — The consent window can take a click meant for something else

- **Raised by:** 4-review-1-claude-opus §10
- **Disposition:** fix
- **Resolution:** design § MCP commands: only a notification appears; the person opens the text from it.

---

## R11 — Criteria are closed before half of them exists

- **Raised by:** 4-review-1-claude-opus §11
- **Disposition:** fix
- **Resolution:** plan PR 1, 3, 5, 6; design names what compiles without the assistant.

---

## R12 — The crash hand-over does not fit `CrashSinkConsume`

- **Raised by:** 4-review-1-claude-opus §12
- **Disposition:** fix
- **Resolution:** design § Kept report: read and acknowledge are split, and each crash has its own report; plan PR 3.2.

---

## R13 — The white texture can be swapped back to the font

- **Raised by:** 4-review-1-claude-opus §13
- **Disposition:** fix
- **Resolution:** design § Screenshot: after the guard, texture created before, every command checked.

---

## R14 — The collector's thread and data sources are not settled

- **Raised by:** 4-review-1-claude-opus §14
- **Disposition:** fix
- **Resolution:** design § Where each diagnostic comes from: `DiagnosticsSnapshot` taken on the UI thread; plan PR 5.4.

---

## Second pass of the same reviewer

It found R1 and R6 not finished, and one point that would mislead. All three are fixed as it proposed.

- **R1:** the lock is a separate file, the report is read after it is held, a folder without locks is covered, writes are durable (design § Kept report,
  plan PR 3.2).
- **R6:** the source did not reach the sync worker and the post functions, and most history rows do not store it (as under R6).
- **Crash hand-over:** a lease covers reading, saving and acknowledging (design § Kept report).

---

## Third pass, by another reviewer, on those three fixes

Two major findings, both fixed as proposed.

- **Crash hand-over:** a lease alone did not make it repeatable; the log path, the minidump and the report id are now settled once for each crash
  (design § Kept report, plan PR 3.2).
- **Source of log entries:** the plan left out the MCP server's own handlers, and a sync that waits for a running one lost its source
  (design § Troubleshooting session, plan PR 6.1 and 6.2).
