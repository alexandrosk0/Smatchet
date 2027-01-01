# 05 · Report a problem from the app — Pre-implementation review (pass 1)

Problems only. Reviewed commit `bf7937e` plus the uncommitted working tree (`05-usage-reports`) against `1-specification.md`, `2-design.md`
and `3-plan.md` as a set. By reading only: nothing was built or run. The Cloudflare statements (2, 3) and the GitHub Markdown statements (8,
9) are from knowledge of those platforms, not tested here.

**Not ready: 10 major, 4 minor.**

---

## 1. [major] Two windows overwrite each other's kept report
Design § Kept report uses fixed keys: `report` / `ordinary|crash`. All windows share one file, and `DraftMap::PickMerged`
(`DraftStorePure.h`) keeps the entry with the later time. Window B's typing replaces A's report. When A sends or discards, its erase removes
B's copy. `Started` can be lost the same way, which allows a second send. Only `kQuickCreateScope` is per window (`DraftStore.h`,
`PutIfNone`). This breaks B4.1 and priority 3.
- **Disposition:** fix. Use one scope per report id and claim it for one window. Add a two-window test to PR 3.

## 2. [major] A Durable Object does not serialise requests across `fetch()`
Design § Relay, point 1: "It handles one request at a time for that id". Input gates hold other events only during storage operations. While
the object awaits GitHub, a second request runs, finds "started", finds no Issue yet (the list is late) and creates one. This is the case
the object exists for.
- **Disposition:** fix. Keep the in-flight promise in the object and let the second request await it. The PR 4 test must interleave two
  requests during the GitHub call, because the current stub (`test/index.test.mjs`) answers at once.

## 3. [major] The rollback instructions fail
Plan PR 4, step 4.5. Cloudflare refuses a rollback across a Durable Object migration. The fallback, deploying the old folder "without its
storage lines", is refused too, because the script no longer exports a class that existing objects depend on.
- **Disposition:** fix. Ship a `[vars]` switch that bypasses the object while the class and migration stay. Rollback is then: set the
  switch, deploy.

## 4. [major] A definite GitHub refusal looks like a lost answer
The design counts only 4xx as certain failure. The relay returns **502** when GitHub refuses the Issue (`src/index.js`, "GitHub create
failed"). Every refusal would show "may have arrived", with the new relay too. The relay contract also has no field for "picture removed" or
"picture still public at …", which B4.6 needs. Points 3 and 4 name only the picture, but the minidump is uploaded before the Issue as well.
Both upload functions return only a URL, not the sha or asset id needed for deletion.
- **Disposition:** fix. Specify the refusal answer, e.g. `{ok:false, created:false, attachments:[{kind, removed, url}]}`. Cover the dump in
  the relay and in direct mode. Add tests for both.

## 5. [major] "Send started" is not on disk before the send
`drafts::Put` changes memory only. The worker writes after 750 ms of quiet, or 2 s at most (`kDraftWriteQuiet`, `kDraftWriteMaxWait`), and
waits 5 s after a failed write. There is no flush call. A crash just after Send loses `Started`, so the next start sends again without a
lookup. This breaks B4.4 and A6 ("also holds when the application ended during the send").
- **Disposition:** fix. Add a flush with a completion result to the draft store and begin the request only after it. Say what happens when
  the write fails. Test by ending the process during the send.

## 6. [major] A client can still make its own evidence
Three routes pass the quote check:
- **Workers.** The design leaves entries from workers unmarked, and admits that they "may contain a value the client chose". A22 excludes
  any line "caused by a call".
- **Last crash.** `CrashSinkConsume` builds `LogTail` from the text log file, where `FromRemoteCall` does not exist. A line written with
  `debug.log` before a crash returns as clean evidence.
- **Change history.** A client's own ticket edits appear there with its values.
- **Disposition:** fix. `FieldEditAuditSource` is already a thread-local source, set by `CommandRegistry::Dispatch` for MCP and carried into
  workers by `AppController::LaunchBackgroundTask`. Use it for log entries instead of a new scope. Write the mark into the log file. Exclude
  history rows whose source is `mcp` or `lua`. Add all three routes to the A22 tests.

## 7. [major] After a provider change, earlier answers still carry diagnostics
Design § The built-in assistant leaves out "the earlier diagnostics", but keeps the assistant's earlier messages. Those quote log lines, so
approved text reaches a provider it was not approved for (B6.8, A14).
- **Disposition:** fix. After a change, send only the person's own messages, or start a new troubleshooting. The A14 test should plant a
  marker in an assistant answer.

## 8. [major] Open Markdown in the person's text activates the log
Design § Text safety computes each fence from its own part only. If the person's text has an unclosed ```` ``` ````, the log's opening fence
can close it, and the log then renders live, mentions included. AI prose has the same gap with `~~~`, which is not in the escape list. An
unclosed `<!--` in the person's text hides later parts, so the Issue does not look as shown. This breaks B8.3 and A19.
- **Disposition:** fix. `ComposeReport` closes any open fence or comment at the end of each prose part, visibly. Escape `~` in AI prose.
  Test both cases.

## 9. [major] The code-span rule can be escaped
The design puts a risky word "into a code span" and escapes backticks with a backslash. Backslashes do not work inside a code span, so
``x`@name`y`` ends the span and leaves `@name` active.
- **Disposition:** fix. Use a delimiter longer than the word's longest backtick run, padded with spaces, with no escaping inside. Add this
  word to the A19 tests.

## 10. [major] The consent window can take a click meant for something else
A client chooses when the MCP consent window appears. The design prevents a focus change but not a click: the window can open under the
pointer, and a press on Allow hands over the log unread. This breaks "nothing leaves unseen".
- **Disposition:** fix. Show only the notification first, and let the person open the text from it. Otherwise, ignore Allow for about a
  second after the window appears and for a press that began earlier. Add this to A23's test.

## 11. [minor] Criteria are closed before half of them exists
- PR 1 claims A3 and A19, but diagnostics, quotes and assistant text arrive in PR 5.
- PR 3 claims A13, but "not overwritten by a conclusion" needs PR 5.
- PR 5 lists only A8 to A12 and A14.
- A15 needs A21 to A24 to hold with the assistant off. The plan only *builds* that variant, and the design does not say which UI files
  compile without `SMATCHET_WITH_AI`.
- A16's keyboard half has no test in any step.
- **Disposition:** fix. Add A3, A13 and A19 to PR 5. Run PR 6's tests with AI off. Name the files outside the AI switch. Add a keyboard test
  to PRs 3, 5 and 6.

## 12. [minor] The crash hand-over does not fit `CrashSinkConsume`
The design keeps "both crash markers" when an older crash report is unsent. `CrashSinkConsume` deletes the marker, archives the dump, and is
the only reader. `MaybePrimeCrashReport` runs at start, when `PutIfNone` can still answer `NotReady`. There is also only one marker path, so
a later crash replaces the waiting one.
- **Disposition:** fix. Split it into read and acknowledge, retry until `drafts::IsLoaded()`, and acknowledge only after the report is on
  disk. Say that a third crash replaces the second. Add this to PR 3.

## 13. [minor] The white texture can be swapped back to the font
The design redacts "after `ImGui::Render()`". `GuardImGuiDynamicTextures` runs after that and points any command whose texture is not ready
at the live font atlas. If the white texture is not uploaded or registered, readable glyphs can come back, or the image is wrong.
- **Disposition:** fix. Create the texture before the capture frame, redact after the guard, and check every command's texture before the
  draw. Attach no picture if the check fails.

## 14. [minor] The collector's thread and data sources are not settled
"The functions behind the commands are called" does not hold: the `perf.memory`, `perf.snapshot` and `sync.tracker_status` bodies are
lambdas inside the command registration. `SyncStatsToJson` and `ListPending` are file-local. `sync.stats` reads UI-thread state through
`RunOnUiThreadAsCommandResult`, while `DiagnosticsCollector` is a worker. `perf.memory` also needs `AppController`, which `Diagnostics/` may
not include.
- **Disposition:** fix. Gather a plain snapshot struct on the UI thread, outside `Diagnostics/`, and pass it to the worker for formatting
  and redaction. Add the extraction as a step in PR 5.

---

**Could be dropped without losing a requirement:** the new RAII log scope (see 6), and the constant-time comparison of `key`, since the
caller already holds the MCP token.
