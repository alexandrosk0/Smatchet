# 05 · Report a problem from the app — Plan

> Signed off by the user on 2027-01-01 (UTC), at commit `f0e30be`, together with [the specification](1-specification.md) and [the design](2-design.md).

Six pull requests, in this order, **one open at a time**, each useful and complete without the next. For each: tests first, the fast gates,
a code review and a security review in separate contexts, French texts, snapshots.

`pr-split:` each step crosses a different trust boundary and can be reverted alone.

| PR | Result for the person | Needs |
|---|---|---|
| 1 | the dialog sends what it shows, once, and never gets stuck | sign-off |
| 2 | a redacted screenshot is unreadable and is shown before sending | 1 |
| 3 | Report a Problem: usage reports, kept reports, Open in GitHub | 2 |
| 4 | the relay recognises repeats (deployed by a person) | 3 |
| 5 | Improve with AI and Troubleshoot with AI | 3, #3584 merged |
| 6 | the same for an AI program over MCP | 5 |

PR 4 can move behind 5 or 6: nothing waits for the relay.

## Step 0: coverage map and characterization tests

Before the first change of behaviour, in PR 1.

| Behaviour that changes | Tests today | To add first |
|---|---|---|
| target and token choice; the tracker token is never used | `tests/Core/BugReportBody.test.cpp`, `BugReportIssue.posix.test.cpp` | none, must stay green |
| text of the Issue | `BugReportBody.test.cpp` | fences, order of parts, size |
| relay request and answers | `BugReportBody.test.cpp` (request only) | answers against a local server: 200, 4xx, 5xx, broken JSON, no answer |
| dialog: open, close, send | `window_escape_keys`, `ui_monkey`, `funcsize_window_render_smoke` | close and reopen during a send; edits; crash start |
| screenshot redaction | none found | draw-list test (PR 2) |
| `bug.report`, refusal for MCP and scripts | command and MCP snapshots | refusal and dry-run text |
| crash report at the next start | crash-sink tests | hand-over to the dialog |
| relay | `tools/bug-report-relay/test/index.test.mjs` | none before PR 4 |
| one-shot AI request | commands tests with a scripted client | timeout and cancel, before `AiOneShot` is taken out (PR 5) |
| log entries | logger and `LogTailSelect` tests | none before PR 6 |

## PR 1: the dialog's bugs

#3173, #3174, #3235, #3232, #3233, #3234, and from the specification: silent cuts, redaction of change history and crash summary, inert log
lines, direct mode's left-behind picture.

1. Failing tests for each Issue (`ReportDocument.test.cpp`, `ReportTextSafety.test.cpp`, `ReportRedactor.test.cpp`, bucket E
   `bug_report_dialog.test.cpp`).
2. `ReportDocument`, `ReportTextSafety`, `ReportRedactor` (new, pure). `BuildMarkdownBody` and `BodyOverride` go.
3. `ReportSender` out of `BugReportService.cpp`: catch-all, certain or unknown failure, removal of picture and minidump after a refusal
   in direct mode.
4. `SmatchetBugReportUi.cpp` on the document: growing text fields, send state in the session, crash data cleared after its report.
5. `Source/Standalone/main.cpp` hands over the crash summary without a path.

Names, defaults and the look stay as they are in this PR. Fixes A2, A7, A25 in direct mode, A3 and A19 for reports, and A5 without the restart.

## PR 2: the screenshot

#3171, #3172, pictures.

1. Failing test: a draw list with a normal font, a fallback glyph, an `ImGui::Image` and a callback, rendered to pixels in the existing
   screenshot rig, with each font of #3171 and script of #3172.
2. `RedactDrawData` in `Source/Core/src/Ui/`; the capture frame in `main.cpp` (OpenGL and DX12 path) uses it.
3. Capture on tick, picture in the dialog, the shown bytes are the sent bytes, file removed. The box appears only where a host can capture.

Fixes A4. Golden images are not touched: only the report's own frame is redacted.

## PR 3: Report a Problem

1. Kind, title, new names, unticked boxes, version part with the id, link to the filed Issue; French.
2. `ReportStore`, ordinary and crash; the switch between them; "send started" on disk first; the crash hand-over with acknowledgement. Tests:
   close and open again keeps the file; a second window cannot open a report after a save; list it, send it in the first window, open it in the
   second; two windows starting after one crash; a process ended during a send; a write that fails; a folder without locks; two crashes in a
   row; a failed
   save of a crash report and a restart, which keeps the right log and minidump; an end between saving and acknowledging, which gives one
   report; a second window that starts before the first acknowledged.
3. `FindFiledReport`, the "may have arrived" message, Open in GitHub.
4. `bug.report`: `kind`, `title`, full dry run, only B2.1. `bugreport_screenshot_default` without effect.
5. Menu entry before a tracker is set up. `PRIVACY.md`, the user guides, snapshots, `scripts/publish/lib/differential_script.py`.

6. A UI test that writes, attaches and sends by keyboard only.

Fixes A1, A5, A6 (old relay), A13 for crash reports, A15 to A17 for this part.

## PR 4: the relay

1. Failing tests: the same id twice; a second request while the first waits for GitHub (the test's `fetch` is held back); changed text;
   "started" without a result; refusal after an upload of picture and minidump; no id; `DEDUPE = "off"`.
2. `src/index.js`, `wrangler.toml` (Durable Object with SQLite storage and its migration), README, `/health`.
3. App: `existing`, `sameContent`, and the question to `/health`.
4. **Deployment, by a person with access to the Cloudflare account**, after the merge. No key is sent to anybody:
   1. On a computer that has the repository and Node.js, open a terminal in `tools/bug-report-relay`.
   2. `npm install`, then `npx wrangler login`. A browser window asks for the Cloudflare account.
   3. `npx wrangler deploy --dry-run` shows what would change. Then `npx wrangler deploy`.
   4. Open the relay's address with `/health` at the end. It must show `"recognisesRepeats":true`.
   5. If something is wrong: set `DEDUPE = "off"` in `wrangler.toml` and run `npx wrangler deploy` again. The relay then works as before,
      and so does the app. Do not use `wrangler rollback`: Cloudflare refuses it after the storage was added.

Fixes A6 and A25 (new relay).

## PR 5: the AI assistant

Starts after #3584.

1. `AiOneShot` taken out of `BuiltinCommands_Ai.cpp` without a change in behaviour.
2. `AssistantReplyReader`, with tests for forged blocks, wrong types, size, two blocks, a wrong nonce.
3. Improve with AI: request, suggestion beside the original, accept, undo, questions.
4. The bodies of the diagnostic commands become functions that fill `DiagnosticsSnapshot`, with the commands' answers unchanged. Then
   `DiagnosticsCollector`, `TroubleshootSession` with tests for every rule and limit.
5. `SmatchetReportConsentUi`, `SmatchetTroubleshootUi`, the three ways to start, the hand-over to the dialog.
6. Bucket E tests with a scripted client (`AiClientFactory::SetTestOverride`): A8 to A12, A14. They compare the whole request. A14 plants a
   marker in an answer of the assistant.
7. A3, A13 and A19 again for diagnostics, conclusions, quotes and assistant text; a keyboard-only test of one troubleshooting.

## PR 6: MCP

1. Failing tests: A21 to A24 at the command layer and one live over HTTP, also with the assistant switched off and in a build without it.
   A22 covers a line written with `debug.log`, by a worker that a call started, before a crash, by a sync over MCP with a query the client
   chose, by such a sync that had to wait, by the MCP server itself (a refused
   tool name), and rows of `ticket.add_comment` and of an
   offline replay.
2. The source of each log entry, in memory and in the log file, from `FieldEditAuditSource`; the source carried into the
   sync worker, a sync that waits for a running one, the later apply, both post functions
   and the MCP server's own handlers.
3. `BuiltinCommands_Report.cpp`; the notification and notice, with a keyboard-only test; refusal of screenshots while a report is shown;
   `bug.report`'s hint.
4. MCP snapshot, `docs/guides/mcp.md` with an example, `PRIVACY.md`.

## Build targets

The pure files go into the fast doctest target, the workers into the commands rig, the UI into the UI-test target. Core sources are listed by CMake
for the standalone and the Unreal library alike; each PR compiles both. `SMATCHET_WITH_AI` off and `SMATCHET_WITH_MCP` off are built in PR 5
and 6.

## Performance gate

PR 1, 2, 3, 5 and 6 touch `Source/Core/`. Expected effect while the dialog and the troubleshooting are closed: none, apart from one pointer for each
log entry in PR 6. The PR-fast performance check runs on every one of them. In PR 3 a scenario with the dialog open and 60 KB of text is
measured once against the 6.94 ms budget.

## Verification for each PR

- `bash scripts/dev/pre-ship.sh`, the fast doctest rig, the commands rig, the UI tests named above, `bash scripts/dev/test-docs.sh`.
- PR 4: `bash scripts/dev/test-bug-report-relay.sh`.
- Address and thread sanitizer lanes in CI.
- `independent-review:` and the security review's result in the PR text.

## QA

Two checks need a person, once, before the item is closed (A20):

- **A real report.** Send one usage report through the deployed relay, look at the Issue, close it.
- **A real provider.** Do one troubleshooting with the person's own assistant, and look at each text before approving it.

## Not in this plan

Everything under Out of scope in the specification. A new idea or defect that turns up goes to `Spawned.md` or an Issue.

## Implementation log

- PR 1, the dialog's bugs: characterization tests first, then `ReportDocument`, `ReportTextSafety`, `ReportRedactor` and `ReportSender`, with the
  dialog, `bug.report` and the crash hand-over on top of them.

## Deviations from plan

PR 1:

- The dialog's tests run headless in `SmatchetCommandsTests` (`BugReportDialog.posix.test.cpp`: ImGui without a window, a loopback relay), not in
  bucket E: they run on every pull request, and cannot reach the real relay.
- The user data folder is no longer in the report. It held the user's name and helped nobody.
- The tracker and the read-only state stay in the "Version and system" part until PR 3.
- The issue has a new order: the person's text, then the version and system, the crash summary, the log and the change history.
- When the contents cannot be collected during a send, nothing is sent and the dialog says so; before, the report was stuck.
- A report whose attachments are too large for the relay gets its message in PR 2, with the screenshot.
- The uploaded picture has a random part in its name, so that one found after a lost answer is this report's own.
