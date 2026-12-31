# 05 · Report a problem from the app, with help from the AI assistant — Specification

> Draft, not signed off. The user answered the first questions and added troubleshooting (see Decisions by the user).

Extends the shipped [log-a-bug-github](../../../plans/shipped/log-a-bug-github.md). There stays one report dialog and one way to send.

## Goal

1. A person using Smatchet can report a usage problem (confusing, awkward, missing or wrong, no crash) or a bug from inside the
   app, and it becomes a GitHub Issue. No GitHub account is needed.
2. If an AI assistant is set up, it can improve the text of the report.
3. The AI assistant can also find out what is wrong with the application, from its logs and other diagnostics. When it
   concludes that there is a bug, it opens the report with everything filled in. The person reads it and sends it.

Without an assistant, everything except 2 and 3 works.

## Priorities

1. **Nothing leaves unseen.** The Issue is public. The person sees the exact text, and what is attached, before a clear action
   sends it. The same holds for text that goes to an AI provider.
2. **The assistant proposes, the person decides.** Its answers, and the logs it reads, are untrusted text.
3. **No report is lost, none is filed twice.**
4. Everything else follows the project's quality pillars. The UI thread never waits on the network or the disk.

## Terms

- **Report**: a title, a text, a kind and chosen attachments.
- **Kind**: *Usage problem* or *Bug*. A report after a crash is a Bug.
- **Relay**: the project's server that files a report without a GitHub token on the person's computer.
- **Diagnostic**: one item of the fixed list in B6 that describes the running application.

## What exists today

Read in the code at develop `ff8c628`; not run.

- The dialog (Help > Report a Bug, Ctrl+Shift+B) sends to the relay by default, which files in the public Smatchet repository. With no
  relay it files directly, to a repository named in the settings, with a token from an environment variable or the settings.
- Every title starts with `[Bug]`. The title is made from the first line of the description and is never shown.
- Unless the person edits the preview, every report carries recent log lines, recent change history, the kind of tracker and the user
  data folder, which usually holds the account name. The preview is collapsed, so a report can be sent without seeing them.
- The screenshot box is ticked by default. The picture is taken after Send and is never shown to the person. Its text is drawn as
  blocks, but pictures, such as attachment previews, stay readable.
- Log lines are searched for tokens and e-mail addresses. Change history is redacted by field name.
- A failed send keeps the text in memory only. Nothing recognises a retry of a report that did arrive.
- The menu entry is disabled until a tracker is set up or setup is skipped; the shortcut works. The phone layout has no entry. Most of
  the dialog is English only.
- The assistant exchanges text and nothing else. It cannot ask for data or start an action in the app. It is not part of the
  Unreal and Android builds.

## Behaviour

### B1. The report dialog

1. The menu entry and the window are named "Report a Problem". The shortcut and the command names stay.
2. The dialog has a kind, a title and a description. The kind starts as Usage problem; a crash report starts as Bug.
   The Issue title starts with `[Usage]` or `[Bug]`.
3. The report is made of separate parts, all visible and editable: the title, **the person's own text**, and one part for each thing
   Smatchet adds (version, log, change history, crash summary). **What is sent is the title and these parts, in the order shown.** A part
   the person edited is not generated again. What was deleted stays deleted, and an emptied part stays empty. Removing the tick of a part
   takes the part out; if it was edited, Smatchet asks first.
4. Attachments are listed by name next to Send. A screenshot is shown as the picture that will be sent. The minidump cannot be shown; the
   dialog says so, as today. The only thing added after Send is the link to an attachment, or a fixed note that it could not be
   uploaded; the dialog says this.
5. The dialog names where the report goes and says that it becomes public, unless the person set up another destination.
6. It opens before a tracker is set up. All its texts are in English and French. It works by keyboard alone.
7. After sending, the message shows the number of the Issue and a way to open it.

### B2. What a report contains

1. By default: the person's title and text, the kind, the Smatchet version and build, and the operating system and
   architecture. Nothing else.
2. Recent log, change history and screenshot are separate boxes, not ticked, whatever an older settings file or a command says.
   Ticking a box shows its part or picture at once. A screenshot is taken when the person ticks the box, never after Send. The box is
   shown only where the build can take one.
3. After a crash, the crash summary is a part of its own, and it and the minidump box start as today, for that one report only.
4. In everything Smatchet adds, change history included, tokens and e-mail addresses are redacted by their shape. The addresses of the
   configured trackers, the account names in the settings and the person's home folder are replaced by neutral words. This is a help,
   not a guarantee, and the dialog says so. The person's own words are not changed.
5. In a screenshot, both text and pictures are made unreadable. If that is not possible, it is not attached and the dialog says why.
6. `bug.report` on the command line sends only B2.1, unless an option asks for the log or the change history.

### B3. Where it goes

1. The public Smatchet repository, through the relay. The settings for another relay or repository stay.
2. The tracker's GitHub token is never used.
3. When sending through the relay fails, the dialog also offers **Open in GitHub**. It opens GitHub's new-issue page in the
   browser with the title and text filled in. This needs a GitHub account and carries no attachments; the dialog says both, and says so
   when the text had to be shortened to fit in an address.
4. Open in GitHub is offered only when Smatchet knows the repository: the project's own relay, or a repository named in the
   settings when no relay is set. While another person's relay is set it is not shown.
5. Open in GitHub gives the same warning as B4.4 when the report may already have arrived. Smatchet cannot see whether the page was
   submitted, so it keeps the report and asks.
6. Neither the assistant, nor a script, nor an MCP client can choose the destination, labels or attachments. The present refusal of
   reports that an MCP client or a script sends without the dialog stays.

### B4. Offline, failure and retry

1. An unsent report is kept on the computer as the person types, and survives a close, a restart and a crash. It is removed after it was
   sent or when the person discards it. A kept report never includes Smatchet's own tokens. One ordinary report and one crash report can
   be kept at the same time; neither replaces the other, and the dialog lets the person switch.
2. A failed or offline send keeps the report and says so. **Smatchet never sends it by itself.** The person presses Send again.
3. Every report has a random id that says nothing about the person or the computer. Sending the same report again returns the
   Issue that already exists instead of making a second one. If the person changed the report in between, the message says that the
   earlier version was filed, links to it and keeps the changed text.
4. This needs a change to the relay, deployed by someone with access to its Cloudflare account. The new app works with the old relay, and
   the old app with the new one. The relay says whether it recognises repeated
   reports; no answer counts as no. Without it, a send whose answer was lost says that the report may have arrived and offers to look at
   the list of Issues before sending again.
5. While a report is being sent, the dialog can be closed and opened again. It shows the same send, never a second Send button.
   A failure is shown even when the dialog is closed. No failure leaves the dialog stuck.

### B5. Improve with AI

1. The button **Improve with AI** is shown only when an assistant is set up. It names the provider, and the
   server when it is not the provider's own, before it sends.
2. It sends the kind, the title and the person's own text (B1.3). No log, crash summary, history, screenshot, ticket, chat, custom instruction
   file or generated part of the report goes with it.
3. The answer is a suggested title and own text, and at most three questions. The suggestion is shown beside the original. Nothing
   changes until the person accepts it, and accepting can be undone.
4. The person can answer the questions and ask again, cancel, or ignore it. A failure leaves the report as it was. Sending the report
   never depends on the assistant.

### B6. Troubleshoot with AI

1. **Start.** "Troubleshoot with AI" is in the Help menu, in the assistant panel and in the report dialog, when an assistant is set up.
   It runs in the assistant panel. The person says what is wrong; a description already typed in the dialog is taken along.
2. **Diagnostics.** The assistant can work with this fixed list, and nothing else:

   | Diagnostic | Content |
   |---|---|
   | Version | Smatchet version, build, operating system, architecture |
   | Log | recent lines of this run, with a lowest level and a search word |
   | Connection | whether the tracker answers, the last connection error, online or offline |
   | Sync and queue | counts and times of the last sync, number of waiting and failed offline changes |
   | Settings | switches and numbers from a fixed list of harmless settings; never tokens, addresses or names |
   | Performance | memory and frame-time figures |
   | Last crash | the crash summary that the report dialog shows; never the minidump |
   | Change history | recent changes, as in a report |

3. **Asking for more.** The first message offers Version, Log, Connection, and Sync and queue. In a later answer the assistant can ask for
   others from the list. Smatchet then shows what is asked for and why.
4. **Consent.** Each time, the person sees the exact text that would go, and the provider and server as in B5.1, and presses Send or
   refuses. Refusing ends nothing: the assistant goes on without it. The redaction of B2.4 applies. If the provider or the
   server changes before the text is sent, Smatchet asks again.
5. **Only looking.** Troubleshooting changes nothing. The assistant cannot run a command, change a setting, read a file, open an
   address or touch a ticket. It can tell the person what to try.
6. **Bounded.** One troubleshooting has a limit on rounds and on the size of what is sent, and can be cancelled at any time.
7. **Nothing else goes along**: only Smatchet's own fixed instructions, this troubleshooting's messages and the approved
   diagnostics. No tickets, views, ordinary chat or custom instruction files.
8. **Where it stays.** Diagnostics go only to the provider and server that were named when they were approved. After a change they are
   not sent on. A troubleshooting, answers included, is not written to the saved chat history.

### B7. The conclusion

1. A troubleshooting ends in one of three ways, and the panel says which:
   - **Not a bug**: a setting, the network, the tracker or a misunderstanding. The assistant says what to do.
   - **Bug in Smatchet**: with what goes wrong, the steps, and the evidence.
   - **Not clear**: with what is missing.
2. "Bug in Smatchet" counts only with evidence: lines quoted from the diagnostics that were sent, or steps that the person confirmed.
   **Smatchet checks that every quoted line really was in what it sent.** That shows where a quote comes from, not that the conclusion
   is right. The person confirms steps with a button in the panel; the assistant saying so does not count. Without evidence that
   passes, the outcome is Not clear, and the person can still open the report from there.
3. On "Bug in Smatchet", the report dialog opens by itself, with everything filled in: the kind, the title, what happened, what was expected,
   the steps, the quoted evidence, and the version part. The quotes are visible in the text like everything else. The report
   says that an AI assistant helped to write it.
4. **It is never sent by itself.** The person reads it, changes it and presses Send. The attachment boxes start unticked.
5. The dialog opens only as the answer to a message the person sent in this troubleshooting. If another unsent report exists, a dialog is
   open or the person is typing elsewhere, the panel shows an "Open the report" button instead, and nothing is overwritten without
   asking.
6. A usage problem found this way opens the same dialog with the kind Usage problem, on a button.

### B8. Untrusted text

1. Log lines and change history can contain text from tickets and servers. They are given to the assistant marked as data. An
   instruction in them has no effect beyond what B6 and B7 allow in any case.
2. The assistant's answer is read by a strict, size-limited reader that accepts only the fields of B5.3, B6.3 and B7. Anything else is shown
   as plain text and starts nothing.
3. In everything that the assistant wrote or Smatchet added, log lines and quotes included, mentions, images, links, HTML and issue
   references do not become active in the Issue, and no line can break out of its block.

## Bugs to fix first

The new parts stand on this dialog, so these are fixed before them, each with a test that fails first. The coordinator checks
beforehand that no other session has them.

| Issue | Why it blocks |
|---|---|
| #3173, #3174, #3235 | text the person removed is sent, or typed text is missing (B1.3) |
| #3232, #3233 | stuck and double sends (B4.5) |
| #3234 | old crash data would go out with a usage report (B2.3) |
| #3171, #3172 | a "redacted" screenshot can be readable (B2.5) |

The same step brings the parts that exist today up to B2.4 (change history), B2.5 (pictures in a screenshot) and B8.3 (log lines). No
Issue covers these three yet.

#2974 (an old Unreal log) stays separate.

## Out of scope

- Finding possible duplicates of an Issue before sending.
- Sending a kept report automatically.
- Letting the assistant repair something, run commands or read files.
- An external AI program, connected over MCP, that fills in the report.
- Troubleshooting in builds without the assistant (Unreal, Android). In Unreal the report dialog itself works.
- An entry for the dialog in the phone layout.
- Following the Issue inside the app after it was filed.
- The remaining hardening of [bug-report-font-redaction-censor](../../../plans/active/bug-report-font-redaction-censor.md).

## Acceptance criteria

- **A1** A usage report with default boxes contains only what B2.1 names, also from the command line and with an older
  settings file that ticks the screenshot. The bytes sent equal the title and parts shown.
- **A2** For each text edit in #3173, #3174 and #3235, what is sent equals what is shown.
- **A3** Markers for a tracker address, an account name, the home folder, a token and an e-mail address, planted in the log and in the
  change history, appear neither in a report nor in a diagnostic.
- **A4** With each font named in #3171 and text in each script named in #3172, the screenshot is unreadable or not
  attached. The same holds for a visible attachment picture. The file sent is the picture that was shown.
- **A5** After each way a send can fail (offline, timeout, refusal, broken answer, an exception), the dialog can be used, the text is there,
  and it is there again after a restart.
- **A6** A report sent twice with the answer to the first lost makes one Issue with the new relay, and a warning with the old one, also
  before Open in GitHub. A report changed in between is kept, and the person is told that the earlier version was filed.
- **A7** Closing and reopening the dialog during a send makes no second send. A failure is shown while the dialog is closed.
- **A8** Improve with AI: the request holds only B5.2, also for a crash report. The report is unchanged until the suggestion is accepted.
- **A9** Troubleshooting: the whole request holds only what B6.7 names. No diagnostic is in it before it was approved, and a refused one
  never is.
- **A10** A scripted assistant whose answer asks for something outside the list, names a repository, a label or an attachment, or asks
  to send starts nothing.
- **A11** A scripted bug conclusion with real evidence opens the filled-in dialog and sends nothing. With an invented quote, or steps that only
  the assistant calls confirmed, it does not open the dialog.
- **A12** A forged conclusion inside a log line is never read as one. A conclusion that the assistant was tricked into sends nothing and ticks
  nothing.
- **A13** An unsent report is not overwritten by a conclusion or by a crash report at the next start.
- **A14** A change of provider or server in the middle sends no earlier diagnostic to the new one. The chat database holds nothing of a
  troubleshooting.
- **A15** Without the assistant, in the build or in the settings, its buttons are absent and A1 to A7 hold. The Unreal build compiles and
  opens the dialog.
- **A16** Every new text has a French version. Every action can be reached by keyboard.
- **A17** Command, config and MCP snapshots, the differential script and PRIVACY.md match the change.
- **A18** A security review in a separate context is done, besides the code review.
- **A19** Log lines, change history, quotes and assistant text with a mention, an image, a link, an issue reference, HTML and backticks
  stay plain text in the Issue.
- **A20** Manual, once: a real report through the deployed relay, and one troubleshooting with a real provider.

## Decisions by the user

- **Request:** "Besides crash, I want to be able to report issues of usage and create issues in GitHub from the application, maybe using the
  AI assistant if available, to enhance".
- **First questions (2026-12-31):** "Use the recommended answers". In the agent's words, these were: the public Smatchet
  repository; the relay, plus Open in GitHub when it
  fails; only text, version and system by default, with the final title and text always visible; Improve with AI on a button, applied only
  when accepted; unsent reports are kept and sent again by hand, with a change to the relay against duplicates.
- **Troubleshooting (2026-12-31):** "I also want to be able to use the AI assistant to troubleshoot what happens with the application through
  logs or other means. Once the certain troubleshooting concludes that there is a bug, the AI assistant should be able to open the bug and
  show everything prefilled."

## To confirm at sign-off

The agent chose these; the user has not decided them.

- **S1, meaning of "open the bug":** the assistant opens the filled-in report, and the person presses Send (B7.3, B7.4).
- **S2, consent while troubleshooting:** one press for each round of diagnostics (B6.4), not once for the whole troubleshooting.
- **S3, ordinary bug reports** get the same unticked boxes as usage problems (B2.2). Today they carry the log and the change history. The
  setting `bugreport_screenshot_default`, which is on by default, would then no longer have an effect.
- **S4, when the report opens by itself:** only with a checked quote or confirmed steps (B7.2). Otherwise it opens on a button.
- **S5, what the assistant can look at:** the fixed list in B6.2.
- **S6, smaller choices:** the name "Report a Problem", the note that an AI assistant helped, and the items under Out of scope.

## Open questions handed to design

- **How the assistant asks and concludes.** The providers' own tool calls, or a marked block in the text that works with every provider,
  local models included.
- **How the relay recognises a report it already filed.** It stores nothing today, and two sends can arrive at the same moment.
- **Direct mode.** How a retry finds the existing Issue without the relay.
- **Panel or separate conversation.** How B6.7 and B6.8 are met next to the ordinary chat, whose earlier turns are sent along and saved.
- **The kept report.** Whether the existing draft store fits its size and the crash case.
- **The list of harmless settings**, and which existing diagnostic commands can supply B6.2.
