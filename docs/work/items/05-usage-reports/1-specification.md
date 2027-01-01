# 05 · Report a problem from the app, with help from the AI assistant — Specification

> The user confirmed the choices S1 to S6 on 2026-12-31 and then added B9 (see Decisions by the user). How B9 works in detail was the agent's
> proposal. **Signed off together with the design and the plan on 2027-01-01** (UTC), at commit `f0e30be`.

Extends the shipped [log-a-bug-github](../../../plans/shipped/log-a-bug-github.md). There stays one report dialog and one way to send.

## Goal

1. A person using Smatchet can report a usage problem (confusing, awkward, missing or wrong, no crash) or a bug from inside the
   app, and it becomes a GitHub Issue. No GitHub account is needed.
2. If an AI assistant is set up, it can improve the text of the report.
3. The AI assistant can also find out what is wrong with the application, from its logs and other diagnostics. When it
   concludes that there is a bug, it opens the report with everything filled in. The person reads it and sends it.
4. An AI program outside Smatchet that is connected over MCP can do the same as the assistant in 2 and 3.

Without an assistant, everything except 2 and 3 works. 4 does not need the assistant to be set up.

## Priorities

1. **Nothing leaves unseen.** The Issue is public. The person sees the exact text, and what is attached, before a clear action
   sends it. The same holds for text that goes to an AI provider, and for what the commands of B9 hand over. The one exception is
   `bug.report` on the command line: it sends what was typed there, with the version and system (B2.6).
2. **The assistant proposes, the person decides.** Its answers, and the logs it reads, are untrusted text.
3. **No report is lost, none is filed twice.**
4. Everything else follows the project's quality pillars. The UI thread never waits on the network or the disk.

## Terms

- **Report**: a title, a text, a kind and chosen attachments.
- **Kind**: *Usage problem* or *Bug*. A report after a crash is a Bug.
- **Relay**: the project's server that files a report without a GitHub token on the person's computer.
- **Outside AI**: a program with its own AI that is connected to Smatchet's MCP server.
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
- Log lines are searched for tokens and e-mail addresses. Change history is redacted by field name. The crash summary names the full path of
  the minidump, which usually holds the account name, and says that it will be uploaded even when its box is not ticked.
- A long description, log or report is cut before sending without a word to the person.
- The screenshot is uploaded before the Issue is made. If making the Issue fails, the picture stays public.
- A failed send keeps the text in memory only. Nothing recognises a retry of a report that did arrive.
- The menu entry is disabled until a tracker is set up or setup is skipped; the shortcut works. The phone layout has no entry. Most of
  the dialog is English only.
- An MCP client can open the empty dialog, but cannot fill it in or send a report. With the token it can read the recent log, sync counts,
  waiting offline changes, settings and performance figures through existing commands, without a question to the person. No command
  gives it the change history or the last crash.
- The assistant exchanges text and nothing else. It cannot ask for data or start an action in the app. It is not part of the
  Unreal and Android builds.

## Behaviour

### B1. The report dialog

1. The menu entry and the window are named "Report a Problem". The shortcut and the command names stay.
2. The dialog has a kind, a title and a description. The kind starts as Usage problem; a crash report starts as Bug.
   The Issue title starts with `[Usage]` or `[Bug]`.
3. The report is made of separate parts, all visible and editable: the title, **the person's own text**, and one part for each thing
   Smatchet or an AI adds (version, log, change history, crash summary, evidence of a troubleshooting). **What is sent is the title and
   these parts, in the order shown.** A part
   the person edited is not generated again. What was deleted stays deleted, and an emptied part stays empty. Removing the tick of a part
   takes the part out; if it was edited, Smatchet asks first.
4. Attachments are listed by name next to Send. A screenshot is shown as the picture that will be sent. The minidump cannot be shown; the
   dialog says so, as today. The only thing added after Send is the link to an attachment, or a fixed note that it could not be
   uploaded; the dialog says this.
5. The dialog names where the report goes. For the project's own repository it says that the report becomes public, for another
   destination that it may be public, unless Smatchet knows that the repository is private.
6. It opens before a tracker is set up. All its texts are in English and French. It works by keyboard alone.
7. After sending, the message shows the number of the Issue and a way to open it.
8. Nothing is cut after it was shown. Generated parts are kept within their size when they are made, and say when something was left out. If
   the report is still too long, the dialog says by how much and Send is not available. The same holds for the size of the attachments.

### B2. What a report contains

1. By default: the person's title and text, the kind, the Smatchet version and build, the operating system and
   architecture, and the random id of B4.3. Nothing else.
2. Recent log, change history and screenshot are separate boxes, not ticked, whatever an older settings file or a command says.
   Ticking a box shows its part or picture at once. A screenshot is taken when the person ticks the box, never after Send. The box is
   shown only where the build can take one.
3. After a crash, the crash summary is a part of its own, without a path, and it and the minidump box start as today, for that one report only.
4. In everything Smatchet adds, change history and crash summary included, tokens and e-mail addresses are redacted by their shape. The
   addresses of the
   configured trackers, the account names in the settings and the person's home folder are replaced by neutral words. This is a help,
   not a guarantee, and the dialog says so. The person's own words are not changed.
5. In a screenshot, both text and pictures are made unreadable. If that is not possible, it is not attached and the dialog says why.
6. `bug.report` on the command line sends only B2.1, never a log, change history or picture. It takes the kind and the title as
   options; without them it is a Bug, as today, with the first line as title. `--dry-run` prints the exact title and text. Sending
   needs the confirmation (`--yes`) as today, and prints them as well.

### B3. Where it goes

1. The public Smatchet repository, through the relay. The settings for another relay or repository stay.
2. The tracker's GitHub token is never used.
3. When sending fails, or when direct mode has no token, the dialog also offers **Open in GitHub**. It opens GitHub's new-issue page in the
   browser with the title and text filled in. This needs a GitHub account and carries no attachments; the dialog says both, and says so
   when the text had to be shortened to fit in an address.
4. Open in GitHub is offered only when Smatchet knows the repository: the project's own relay, or a repository named in the
   settings when no relay is set. While another person's relay is set, or a GitHub server whose web address Smatchet cannot derive, it is
   not shown.
5. Open in GitHub gives the same warning as B4.4 when the report may already have arrived. Smatchet cannot see whether the page was
   submitted, so it keeps the report and asks.
6. Neither the assistant, nor a script, nor an MCP client can choose the destination, labels or attachments. The present refusal of
   reports that an MCP client or a script sends without the dialog stays.

### B4. Offline, failure and retry

1. An unsent report is kept on the computer as the person types, and survives a close, a restart and a crash. It is removed after it was
   sent or when the person discards it. Smatchet adds none of its own tokens to it. The
   attachment choices are kept, but a screenshot is not: the person ticks its box again. One ordinary report and one crash report can
   be kept at the same time; neither replaces the other, and the dialog lets the person switch.
2. A failed or offline send keeps the report and says so. **Smatchet never sends it by itself.** The person presses Send again.
3. Every report has a random id that says nothing about the person or the computer. It is shown in the version part. If the person deletes
   it there, B4.4 applies as without a relay that recognises repeats. Sending the same report again returns the
   Issue that already exists instead of making a second one. If the person changed the report in between, the message says that the
   earlier version was filed, links to it and keeps the changed text.
4. This needs a change to the relay, deployed by someone with access to its Cloudflare account. The new app works with the old relay, and
   the old app with the new one. The relay says whether it recognises repeated
   reports when the app asks; no answer counts as no. Without it, a send whose answer was lost says that the report may have arrived and
   offers to look at
   the list of Issues before sending again. That a send was started is kept before it starts, so this holds after a crash or a restart too.
   Where
   Smatchet knows the repository and can read it, it first looks for the id among the Issues made since then, and links to the one it finds.
5. While a report is being sent, the dialog can be closed and opened again. It shows the same send, never a second Send button.
   A failure is shown even when the dialog is closed. No failure leaves the dialog stuck.
6. The id is checked before anything is uploaded. When an attachment was uploaded and GitHub definitely refused the Issue, it is removed
   again. When the outcome is unknown it stays, and B4.4 applies. If that
   fails, the person is told that the picture is public and where. With the old relay the app cannot know, and says so.

### B5. Improve with AI

1. The button **Improve with AI** is shown only when an assistant is set up. It names the provider, and the
   server when it is not the provider's own, before it sends.
2. It sends the kind, the title and the person's own text (B1.3), and when asked again also its last suggestion, its questions and the
   person's answers. No log, evidence, crash summary, history, screenshot, ticket, chat, custom instruction
   file or generated part of the report goes with it.
3. The answer is a suggested title and own text, and at most three questions. The suggestion is shown beside the original. Nothing
   changes until the person accepts it, and accepting can be undone. Accepted text counts as text of the assistant for B8.3.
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
   | Last crash | the crash summary of the crash report, while that is kept (B4.1); never the minidump |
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
   - **Bug in Smatchet**: with what goes wrong, the steps, and the evidence. It can be marked as a usage problem: Smatchet works as built, but
     is confusing or awkward.
   - **Not clear**: with what is missing.
2. "Bug in Smatchet" counts only with evidence: lines quoted from the diagnostics that were sent, or steps that the person confirmed.
   **Smatchet checks that every quoted line really was in what it sent.** That shows where a quote comes from, not that the conclusion
   is right. The assistant can propose steps in
   any answer. The person confirms them with a button in the panel; the assistant saying so does not count. Without evidence that
   passes, the outcome is Not clear, and the person can still open the report from there. A quote is a whole line of a diagnostic, and not a
   trivial one.
   Change history is shown as context but never counts as evidence: its rows hold values that a client or a tracker chose.
3. On "Bug in Smatchet" that is not marked as a usage problem, the report dialog opens by itself, with everything filled in: the kind, the
   title, what happened, what was expected,
   the steps, the evidence as a part of its own, and the version part. The evidence never goes with Improve with AI. The report
   says that an AI assistant helped to write it.
4. **It is never sent by itself.** The person reads it, changes it and presses Send. The attachment boxes start unticked.
5. The dialog opens only as the answer to something the person did in this troubleshooting: a message, an approval, or confirming the steps.
   If another unsent report exists, another dialog is open or the person is typing elsewhere, the panel shows an "Open the report" button
   instead, and nothing is overwritten without asking.
6. **When the troubleshooting was started from a report**, that report is the one that is filled in, also while its
   dialog is open. The assistant's title and text are
   shown beside the person's, as in B5.3; the person accepts them or not. The evidence is added as a part.
7. A conclusion marked as a usage problem opens the same dialog with the kind Usage problem, on a button.

### B8. Untrusted text

1. Log lines and change history can contain text from tickets and servers. They are given to the assistant marked as data. An
   instruction in them has no effect beyond what B6 and B7 allow in any case.
2. The assistant's answer is read by a strict, size-limited reader that accepts only the fields of B5.3, B6.3 and B7. Anything else is shown
   as plain text and starts nothing.
3. In everything that the assistant wrote or Smatchet added, log lines and quotes included, mentions, images, links, HTML and issue
   references do not become active in the Issue, and no line can break out of its block. This is done when the text is put into the report, so
   the person sees it as it will be sent. The marks around a block are shown but cannot be edited, and grow when an edit needs it.

### B9. An AI program connected over MCP

1. An outside AI can troubleshoot (B6), conclude (B7) and suggest a better text for a report (B5), through commands of the MCP server.
   Smatchet enforces three limits: **nothing is read through these commands without consent, a conclusion needs evidence, and only the
   person sends.** It cannot tick a box or choose the destination or labels either (B3.6). Smatchet cannot control what the program does
   with an allowed text, nor what else it can do with its access.
2. **Diagnostics.** It asks for items of the list in B6.2, with a reason. Smatchet shows the person the exact text, the name the client gave
   itself (short, marked as not checked), its address when it is another computer, that the text goes to a program outside Smatchet, and
   that Smatchet does not control what happens to it there. The person presses Allow or Refuse. Only an allowed text is handed over, and
   only to the client that asked (it holds a random key made for this troubleshooting; the server does not know clients in another way).
   It can read it again for a short time, in case an answer was lost. A request without an answer ends after a while and counts as refused.
3. The client never waits inside a command for the person. It gets "waiting" and asks again.
4. **A better text.** With the same consent it can ask for the title and own text of the open report, never for the evidence. It can hand
   over a suggestion and up to three questions. They are shown as in B5.3 and change nothing before the person accepts them. The answers
   the person types go back with the same consent.
5. **The conclusion.** It hands over the fields of B7. Quotes are checked against what was allowed in this troubleshooting. With a quote
   that passes, the dialog opens filled in as in B7.3, once, and only within a short time after the person pressed Allow or confirmed the
   steps: that press is what B7.5 asks for. In every other case the person sees a notice with an "Open the report" button, and can confirm
   the steps there.
6. **A client cannot write its own evidence.** Log entries written while Smatchet handles a call of an MCP client or a script are marked
   as such wherever they are shown, and do not count as evidence. Quotes are compared with whole log entries, so a line break inside one
   does not help.
7. The report says that an AI program outside Smatchet helped, without the name it gave itself.
8. The client learns whether its request is waiting, allowed, refused, timed out or stopped, and whether the dialog was opened. It does not
   learn what the person changed.
9. **Bounded.** One request at a time is open, with limits on size and number. The person can stop further requests until the next start.
   Requests never take the keyboard focus from what the person is typing. While a request or a report is on the screen, a screenshot
   command from an MCP client or a script is refused.
10. **The commands that exist today stay as they are**, and an outside AI can already read the log with them without a question. The request
    says so. What it reads that way does not count as evidence.
11. Scripts cannot use these commands. Builds without the MCP server (Unreal, Android) do not have B9.
12. The refusal of `bug.report` no longer suggests the command line to an MCP client. A program that can also run commands on the computer
    acts as the person there; Smatchet cannot tell the two apart.

## Bugs to fix first

The new parts stand on this dialog, so these are fixed before them, each with a test that fails first. The coordinator checks
beforehand that no other session has them.

| Issue | Why it blocks |
|---|---|
| #3173, #3174, #3235 | text the person removed is sent, or typed text is missing (B1.3) |
| #3232, #3233 | stuck and double sends (B4.5) |
| #3234 | old crash data would go out with a usage report (B2.3) |
| #3171, #3172 | a "redacted" screenshot can be readable (B2.5) |

The same step brings the parts that exist today up to B1.8 (silent cuts), B2.4 (change history, crash summary), B2.5 (pictures in a
screenshot), B4.6 (a picture left behind; direct mode only, the relay part comes with its change) and B8.3 (log lines). These are not
among the eight Issues.

#2974 (an old Unreal log) stays separate.

## Out of scope

- Finding possible duplicates of an Issue before sending.
- Sending a kept report automatically.
- Letting the assistant repair something, run commands or read files.
- Putting the commands that an MCP client can already use behind the consent of B9.2 (B9.10).
- Bringing the assistant to Unreal and Android. The user plans that for later. Until then the report dialog works in Unreal without the
  parts B5 to B7. Those parts do not depend on the standalone application, so they appear in a build as soon as it has the assistant.
- An entry for the dialog in the phone layout.
- Following the Issue inside the app after it was filed.
- The remaining hardening of [bug-report-font-redaction-censor](../../../plans/active/bug-report-font-redaction-censor.md).

## Acceptance criteria

- **A1** A usage report with default boxes contains only what B2.1 names, also from the command line and with an older
  settings file that ticks the screenshot. The bytes sent equal the title and parts shown.
- **A2** For each text edit in #3173, #3174 and #3235, what is sent equals what is shown.
- **A3** Markers for a tracker address, an account name, the home folder, a token and an e-mail address, planted in the log, the change
  history and the crash summary, appear neither in a report nor in a diagnostic.
- **A4** With each font named in #3171 and text in each script named in #3172, the screenshot is unreadable or not
  attached. The same holds for a visible attachment picture. The file sent is the picture that was shown.
- **A5** After each way a send can fail (offline, timeout, refusal, broken answer, an exception), the dialog can be used, the text is there,
  and it is there again after a restart.
- **A6** A report sent twice with the answer to the first lost makes one Issue with the new relay, and with the old one the link to the
  existing Issue or a warning, also
  before Open in GitHub. A report changed in between is kept, and the person is told that the earlier version was filed. All of this
  also holds when the application ended during the send. Direct mode without a relay finds the first Issue.
- **A7** Closing and reopening the dialog during a send makes no second send. A failure is shown while the dialog is closed.
- **A8** Improve with AI: the request holds only B5.2, also for a crash report, for one with evidence of a troubleshooting, and when asked
  again. The report is unchanged until the suggestion is accepted.
- **A9** Troubleshooting: the whole request holds only what B6.7 names. No diagnostic is in it before it was approved, and a refused one
  never is.
- **A10** A scripted assistant whose answer asks for something outside the list, names a repository, a label or an attachment, or asks
  to send starts nothing.
- **A11** A scripted bug conclusion with real evidence opens the filled-in dialog and sends nothing. With an invented quote, or steps that only
  the assistant calls confirmed, it does not open the dialog. Started from a report, it changes that report only when accepted.
- **A12** A forged conclusion inside a log line is never read as one. A conclusion that the assistant was tricked into sends nothing and ticks
  nothing.
- **A13** An unsent report is not overwritten by a conclusion or by a crash report at the next start.
- **A14** A change of provider or server in the middle sends no earlier diagnostic to the new one. The chat database holds nothing of a
  troubleshooting.
- **A15** Without the assistant, in the build or in the settings, its buttons are absent, and A1 to A7 hold, and A21 to A24 where the MCP
  server is present. The Unreal build compiles and
  opens the dialog. The code for B5 to B7 needs nothing that only the standalone application has.
- **A16** Every new text has a French version. Every action can be reached by keyboard.
- **A17** Command, config and MCP snapshots, the differential script, PRIVACY.md and
  `docs/guides/mcp.md` match the change.
- **A18** A security review in a separate context is done, besides the code review.
- **A19** Log lines, change history, quotes and assistant text with a mention, an image, a link, an issue reference, HTML and backticks
  stay plain text in the Issue.
- **A20** Manual, once: a real report through the deployed relay, and one troubleshooting with a real provider.
- **A21** Over MCP, the commands of B9 return no diagnostic and no text of a report before the person allowed it,
  after a refusal, after the time limit, or to a client without the key. What is returned equals what was shown.
- **A22** Over MCP, a conclusion with a real quote opens the filled-in dialog and sends nothing. One with an invented quote, with a quote
  read through another command, with a line the client itself wrote to the log or caused by a call, also with a line break in it, with a row
  of the change history, long after the last approval, or with steps the client calls confirmed, only shows the notice. No argument sends,
  ticks
  a box or names a destination.
- **A23** A flood of MCP requests leaves one question on the screen, takes no focus and overwrites no report.
- **A24** A suggestion over MCP changes the report only after the person accepts it.
- **A25** A report over the limit cannot be sent and is not cut. When GitHub refuses the Issue after the picture was uploaded, the picture is
  removed or the person is told. When the answer is lost, the picture stays.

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
- **Choices of this document (2026-12-31):** the agent put six choices to the user, each with its recommendation. The user answered: "I
  agree. I will make the AI assistant available for Unreal and Android at some point." The six:
  - **S1** The assistant opens the filled-in report, and only the person sends it (B7.3, B7.4).
  - **S2** The person approves each round of diagnostics, not once for the whole troubleshooting (B6.4).
  - **S3** Ordinary bug reports start with the same unticked boxes as usage problems (B2.2). The setting `bugreport_screenshot_default`
    no longer has an effect.
  - **S4** The report opens by itself only with a checked quote or confirmed steps (B7.2). Otherwise it opens on a button.
  - **S5** The assistant can look only at the fixed list in B6.2.
    B9 gives an outside AI the same list.
  - **S6** The name "Report a Problem", the note that an AI assistant helped, and the items under Out of scope. One of those, an AI
    program over MCP that fills in the report, was taken back in by the next decision.
- **Outside AI (2026-12-31):** "An external AI session using the MCP should have the same capabilities." The agent reads "same capabilities"
  as including the same limits: the person allows what is read, and only the person sends (B9).
  The existing commands, which read the log without a question, are left alone (B9.10); changing that is a separate decision.

- **Sign-off (2027-01-01 UTC):** "I sign off", on the specification, design and plan at commit `f0e30be`. Deploying the relay keeps its own
  approval.

## Open questions handed to design

- **How the assistant asks and concludes.** The providers' own tool calls, or a marked block in the text that works with every provider,
  local models included.
- **How the relay recognises a report it already filed.** It stores nothing today, and two sends can arrive at the same moment.
- **Direct mode.** How a retry finds the existing Issue without the relay.
- **Panel or separate conversation.** How B6.7 and B6.8 are met next to the ordinary chat, whose earlier turns are sent along and saved.
- **The kept report.** Whether the existing draft store fits its size and the crash case.
- **Outside AI.** The commands of B9 and their answers, how a troubleshooting is tied to one client, and how the built-in assistant
  and MCP share one implementation of the diagnostics, the quote check and the filled-in report.
- **The list of harmless settings**, and which existing diagnostic commands can supply B6.2.
