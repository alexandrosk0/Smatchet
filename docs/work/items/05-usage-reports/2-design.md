# 05 · Report a problem from the app — Design

> Signed off by the user on 2027-01-01 (UTC), at commit `f0e30be`, together with [the specification](1-specification.md) and [the plan](3-plan.md). `B…` and `A…` refer to the specification.

## Approach in short

One pure report document, one pure troubleshooting session, and thin layers around them:

```
 dialog (ImGui) ──► ReportDocument ──► ReportSender (worker) ──► relay | direct GitHub | browser page
                         ▲
 assistant panel ──► TroubleshootSession ◄── report.* commands (MCP)
                         │
                 DiagnosticsCollector ──► ReportRedactor
```

The assistant and the MCP commands are two front ends of the same `TroubleshootSession`. Consent, the quote check and "who may open the dialog"
live there once. Neither front end can reach the sender.

## Components

All new domain code is in `Source/Core/{include,src}/Diagnostics/`. It includes nothing from `Ui/` and not `AppController.h`. *Pure* means no
thread, file, network or ImGui, tested in the fast doctest rig.

| Component | Kind | Responsibility |
|---|---|---|
| `ReportDocument` | pure | title, own text, parts, kind, id, attachment choices, send state; compose; size check; JSON for the kept report |
| `ReportTextSafety` | pure | makes assistant text inert, fences blocks |
| `ReportRedactor` | pure | the redaction of B2.4 |
| `DiagnosticsCollector` | worker | turns a request into the text of B6.2, redacted and size-limited |
| `TroubleshootSession` | pure | state machine: requests, consent, allowed text, limits, quote check, conclusion |
| `AssistantReplyReader` | pure | the strict reader of B8.2 |
| `ReportStore` | worker | the kept reports: one file each, locked by the window that has it open |
| `ReportSender` | worker | relay, direct mode, looking for an existing Issue, removing an orphaned picture |
| `AiOneShot` | worker | one request to `IAiClient` with a deadline and a cancel token; taken out of `BuiltinCommands_Ai.cpp`, which then uses it |
| `SmatchetBugReportUi` | UI | the dialog (file and command names stay) |
| `SmatchetTroubleshootUi` | UI | the troubleshooting view in the assistant panel |
| `SmatchetReportConsentUi` | UI | the exact text to approve; used by both front ends; the notice of B9.5 |
| `BuiltinCommands_Report` | command | the MCP commands of B9 |

`BuildMarkdownBody`, `BuildIssueTitle`, `BodyOverride` and the fixed `char` buffers go away. `ResolveBugReportTarget`, `BuildRelayRequest` and
the upload functions stay.

### Report document

```cpp
enum class ReportKind : unsigned char { Usage, Bug };
enum class ReportPartId : unsigned char { Version, CrashSummary, Evidence, Log, ChangeHistory };

struct ReportPart {
    ReportPartId Id;
    std::string Text;      // exactly what is sent, without its fence
    bool Included = false;
    bool Edited = false;   // never generated again
};

struct ReportDocument {
    std::string Id;        // SecureRandomHex(16)
    ReportKind Kind = ReportKind::Usage;
    std::string Title, OwnText;
    std::vector<ReportPart> Parts;
    ReportAttachments Attach;   // choices only, never a picture or a path
    ReportSendState Send;       // NotSent, Started{utc, hash of what was sent}, MaybeArrived, Filed{key, url}
    bool AiHelped = false, OutsideAiHelped = false;
};

ComposedReport ComposeReport(const ReportDocument& doc);   // {title, body}; no other function builds a body
```

- `ComposeReport` is the only source of the bytes. The dialog shows the same strings and the sender receives its result by value, so
  "sent equals shown" (A1, A2) is one equality test. The part headings and fences are drawn as fixed text between the edit boxes.
- **Size.** `ComposeReport` never cuts. GitHub's limit is 65,536 characters. A report may use 60,000 bytes, which leaves room for
  attachment links; above that Send is disabled with the excess shown. Generated parts have their own limits (Log 24 KB, Change history
  12 KB, Crash summary 12 KB, Evidence 6 KB) and state how many lines were left out. A screenshot is scaled down until the request fits
  the relay's 2 MiB; a minidump that does not fit is named as too large before Send.
- **The id** is a line of the Version part: `Report id: …`.

### Text safety (B8.3)

- Log, history, crash summary and evidence go into a fenced block. The fence is one backtick longer than the longest run in the text
  (at least three), computed in `ComposeReport`. GitHub does not process mentions, links, references or HTML there.
- **The person's text cannot open a later block.** If the own text ends inside an open code fence (`` ` `` or `~`) or an open HTML comment,
  `ComposeReport` adds the line that closes it, and the dialog shows that line.
- Prose by an AI is changed when it enters the document. A word that contains `@`, `#` before a digit, `GH-`, `://`, `www.` or 7 to 40
  hexadecimal digits is put into a code span whose
  delimiter is longer than any backtick run in the word, with a space inside each end and no escapes. In all other words `<`, `[`, `` ` ``,
  `~` and `&` are escaped. The person sees the result and can edit it; then
  it is the person's text.
- An AI title is one line, at most 200 characters, without control characters. GitHub does not process mentions or references in titles.

### Redaction (B2.4)

`ReportRedactor` is built from a config snapshot. Literal replacements come first, longest first and case-insensitive: hosts and addresses of
all configured trackers and AI servers, workspace names, e-mail and account names, the home and user-data folders in both slash
forms. Names shorter than three characters are skipped; names match whole words only. Then `privacy::RedactLogText` runs for token and e-mail
shapes. JSON history is redacted by key first, as today, then as text. It runs on the worker.

### Screenshot (B2.5; #3171, #3172)

Today a block font replaces the normal one for one frame. That leaves readable every glyph the block font does not cover, and every picture.

The font swap stays, because it hides letter widths. A second step does not depend on fonts: in the capture frame, after `ImGui::Render()` and
after `GuardImGuiDynamicTextures` (which could point a command back at the font), **every draw command gets one 1×1 white texture**. A glyph
then is a solid rectangle in the text colour, and a picture is a
solid rectangle, whatever the font, script or source. `RedactDrawData(ImDrawData&, ImTextureRef)` is a pure function over the draw lists. A
draw list
with a user callback is dropped, because its output is unknown.

The white texture is created before the capture frame. Directly before drawing, every command is checked to use it. If the block font is
missing, or the texture, the step or the check fails, there is no picture and the dialog says why. The rectangles still show
where text was and roughly how long. That is part of the remaining hardening listed as out of scope. The person sees the picture before
it can be sent.

The picture is taken when the box is ticked, on a frame without the dialog, then loaded and shown in it. The file is in the user-data folder
and is deleted on untick, after sending, on discard and at the next start. The bytes shown are held in memory and sent; the file is not read
again (A4).

### Kept report (B4.1)

`ReportStore`: one small JSON file for each kept report, `<user data>/reports/<report id>.json`, written with `WriteFileAtomically` on a worker.
Not the draft store: its windows share one file in which the later entry wins, so one window could replace or erase another's report, and
a write there has no answer that says "it is on disk".

- A window holds a `persistence::FileLease` on a separate file, `<report id>.json.lock`, for the report it has open. Not on the report itself: the
  lease removes its file at the end. **The report is read only after the lease is held**, so a window cannot open an old copy of a report that
  another one just sent. A lease ends with its process, so the next start finds the reports left behind and offers them. A lease can fail
  for a moment on Windows, so it is
  tried again as in the draft store. In a folder without locks the report still opens, with a warning, and the lookup always runs before a send.
- One ordinary and one crash report are open in a window. More can be on the disk after several windows; they are offered one after the other.
- `Save(document, done)` answers after the file is in place, written with `Durable = true` so that it survives a power loss. It runs half a
  second after the last change, on close, and before a send. **A send
  starts only after `Started` is on the disk.** If it cannot be written, the dialog says that a repeated send could then make a second Issue,
  and the person decides.
- JSON is read with `json_safe::ParseBounded`, at most 1 MiB. A file with an unknown version is left alone.
- **Crash hand-over.** `CrashSinkConsume` is split into reading and acknowledging. The crash marker is removed only after the crash report is on
  the disk, and a lease is held around reading, saving and acknowledging, so that two windows do not make two reports of one crash. The
  hand-over can be
  repeated at any point: `CrashSinkInit` stores the log path of the crashed run once, beside the marker, and later starts do not replace
  it (today they do); reading changes nothing, and the minidump is archived only when acknowledging; the report id is made once for each
  crash and kept beside the marker, so a second try finds the saved report instead of making another. Every
  crash gets its own report, so none replaces another; the five newest are kept, like the minidumps.

### Sending (B4)

```
Idle ─Send─► Started (kept) ─► Filed
                 ├─ certain failure ─► NotSent
                 └─ answer lost ─────► MaybeArrived ─ lookup ─► Filed | MaybeArrived + warning
```

- One `LaunchBackgroundTask` with a catch for every exception, answering through `PostCompletionToMainThread`. The state is in the session,
  not in the window, so closing the dialog changes nothing. There is one send slot per document.
- **Certain failure**: no connection was made, GitHub answered 4xx in direct mode, or the relay answered 4xx or `created: false`. Everything
  else is "answer lost". The old relay answers 502 also when GitHub refused, which cannot be told apart, so there the lookup decides.
- **Lookup** (`FindFiledReport`): lists the Issues updated since the first try and searches the bodies for the id. In direct mode it uses the
  bug-report token. With the project's own relay the repository is public, so it needs no token. It runs after a lost answer and before
  sending a report that is not `NotSent`. Not found counts as "may have arrived", because the list can be late.
- **New relay**: the app sends `reportId`. If the relay already filed it, it answers with `existing: true` and `sameContent`. The app asks
  `/health` for `"recognisesRepeats": true` only after a lost answer.
- **Direct mode** uploads after the lookup. If GitHub refuses the Issue (4xx), it deletes the
  uploaded picture and minidump; the upload functions return what deleting needs (content SHA, asset id). If that fails, it shows the
  address. After an unknown outcome the picture stays and the lookup runs.

### Relay

A Durable Object named by the report id, one for each report:

1. Two sends of one id make one Issue. An object can take a second request while the first waits for GitHub, so it keeps the running
   work as a promise, and the second request waits for the same result.
2. It stores: started, then `{issue number, url, SHA-256 of title and body}`. No text, no address of the sender. An alarm deletes it after
   30 days.
3. If it finds "started" without a result, it looks for the id in recent Issues before it creates one.
4. If GitHub refused the Issue, uploaded attachments are deleted and the answer is
   `{ok:false, created:false, attachments:[{kind, removed, url}]}`. When the outcome is unknown they stay.
5. A variable `DEDUPE = "off"` in `wrangler.toml` makes the relay work as today, with the object still deployed. That is the way back:
   Cloudflare does not roll back over a storage migration.

Rejected: Workers KV (two sends at the same moment can both miss), and GitHub search alone (late by up to minutes). A request without `reportId`
works as today, and an old relay ignores the field. The app does not wait for this change: with the lookup it already covers the usual lost
answer. The relay closes the rest: two sends at once, other people's relays, and pictures left behind.

### How the assistant asks and concludes

A marked block of JSON at the end of the answer. `IAiClient` has no tool calls, the providers' forms differ, and many local models have none.

The fence is `smatchet-<nonce>`. The nonce is random for each troubleshooting, is only in Smatchet's instructions, and is never logged. So a block
inside a log line or a ticket cannot be taken for the assistant's (A12). `AssistantReplyReader` accepts exactly one block, at the end, at most
32 KB, parsed with `ParseBounded`, with known fields of the right type and length:

```json
{"ask":[{"item":"log","level":"warn","search":"sync"}],"why":"…","steps":["…"],
 "conclusion":{"outcome":"bug","usage":false,"title":"…","what":"…","expected":"…","steps":["…"],"quotes":["…"]}}
```

Unknown fields are ignored. A field of the wrong type makes the whole block plain text. There is no field for a destination, label, attachment
or sending. Improve with AI uses the same reader with `{"title","text","questions"}`.

### Troubleshooting session

```cpp
class TroubleshootSession {   // UI thread only; no thread, file, network or ImGui
  public:
    RequestResult Ask(const std::vector<DiagnosticRequest>& items, const std::string& why);
    void SetCollected(std::uint64_t request, std::vector<DiagnosticText> texts);
    void Allow(std::uint64_t request, std::int64_t nowMs);
    void Refuse(std::uint64_t request);
    ConclusionResult Conclude(const Conclusion& c, std::int64_t nowMs);
    void ConfirmSteps(std::int64_t nowMs);
};
```

- `Allow` moves the text that was shown, by value, into the allowed set. Nothing collects it again, so what goes out equals what was shown.
- **Quote check**: a quote must equal one whole entry of the allowed set after trimming, with at least 12 characters of which one is a
  letter. An entry with a line break is one entry.
- **Text a client or script caused does not count.** There is already a thread-local source, `FieldEditAuditSource`: `CommandRegistry` sets
  it for MCP, and `LaunchBackgroundTask` carries it into workers. Every log entry stores it. Entries from `mcp` or `lua` are shown with the
  mark `[from a client or script]`, also in the log file, so they keep it in the summary of a crash. The source is lost today in the sync
  worker (a plain `std::thread`), in
  `PostToMainThread` and `PostCompletionToMainThread`, and in the MCP server's own handlers; a sync that waits for a running one starts
  later without it. PR 6 carries it through all of
  them; when waiting requests are merged, `mcp` or `lua` wins over `ui`. Change
  history never
  counts as evidence, because most of its rows do not say who started the change. The evidence says
  where a line comes from, not that it is true (B7.2).
- **Opening**: `Conclude` answers `OpenDialog`, `OfferButton` or `NotClear`. `OpenDialog` needs passing evidence, a press by the person less than
  two minutes ago (for the assistant: any answer to a message of this troubleshooting), and that it did not open before. The UI turns it
  into `OfferButton` when B7.5 or B7.6 says so.
- **Limits**: 10 rounds, 5 items for each, 24 KB for each approval, 96 KB in all, 10 minutes for an unanswered request.

### The built-in assistant

A view of its own inside the assistant panel, not the ordinary chat, which sends earlier turns and saves replies. The messages are held in
memory by the session and go to `AiOneShot` with a fixed instruction text. `AiAssistantController` and its database are not involved, which
gives B6.7, B6.8 and A14 without a filter.

The provider, server and model are fixed when a request is shown. At Allow they are compared with the current settings; if they differ,
that troubleshooting ends for sending: a new one starts with the person's own messages only. The assistant's earlier answers quote
diagnostics, so they do not go along either.

`AiOneShot`, `AssistantReplyReader`, `SmatchetTroubleshootUi` and the Improve view compile under `SMATCHET_WITH_AI`. The session, the collector, the
consent window, the suggestion view and the notice compile always, because MCP needs them without an assistant. None of them uses anything
from `Source/Standalone/`. Turning that switch on for Unreal or Android is
enough to get them.

### MCP commands (B9)

| Command | Arguments | Answer |
|---|---|---|
| `report.troubleshoot.start` | `client_name`, `problem` | `key`, the list of items, the limits |
| `report.troubleshoot.request` | `key`, `items`, `why` | `state: waiting` |
| `report.troubleshoot.result` | `key` | `waiting`, `allowed` with the text, `refused`, `timed_out`, `stopped` |
| `report.troubleshoot.conclude` | `key`, the fields of the conclusion | `opened`, `notice_shown`, `not_clear` |
| `report.suggest_text` | `key`, `title`, `text`, `questions` | `shown`, or `no_report` |

- They run on the UI thread through `RunOnUiThreadAsCommandResult`; collecting is on a worker. Nothing waits for the person.
- `key` is `SecureRandomHex(16)`. One troubleshooting is open at a time; a new start needs the old one to be finished
  or idle for 10 minutes.
- `report_text` is an item only here. It holds the title and own text of the open report, and the answers to earlier questions.
- An allowed text can be read for two minutes. A Lua caller gets `forbidden`. A command line that attaches to a running app counts as an
  outside AI.
- A request first shows only a notification, which takes no focus. The person opens the exact text from it, by mouse or keyboard. The
  window with Allow therefore never appears by itself under the pointer.
- `debug.window.screenshot` and scenario screenshots answer `forbidden` to MCP and scripts while a report, a consent text or a troubleshooting
  is drawn.
- `bug.report` for MCP still opens the empty dialog; its refusal loses the hint about the command line. `screenshot` is accepted and ignored.

### Where each diagnostic comes from

| Diagnostic | Source |
|---|---|
| Version | `GatherContext` version, build, system, architecture |
| Log | `Logger::GetEntriesSnapshot` with `SelectLogTail` |
| Connection | the data of `sync.tracker_status` |
| Sync and queue | the data of `sync.stats` and the counts of `offline.list_pending`, without tickets |
| Settings | kind of tracker, read-only mode, language, theme, font size, vsync, log level, HTTP body logging, MCP on or off, LAN access |
| Performance | the data of `perf.memory` and the frame times of `perf.snapshot` |
| Last crash | the kept crash report |
| Change history | `BackendAuditTrail::ReadRecentEvents` |

Several of these are written inside a command today. Their bodies become functions that fill a plain `DiagnosticsSnapshot`, which the commands use
too. The snapshot is taken on the UI thread, outside `Diagnostics/`, without disk or network. The collector gets it by value on a worker, reads
the change history there, and formats and redacts.

## Pillars

- **UI thread.** Collecting, redacting, sending and AI run on workers. The dialog composes only after a change. Closed, it costs nothing;
  open, it draws a few text boxes. The capture frame is one frame on a press.
- **Never crash.** Values are passed by copy to workers; every worker has a catch-all that logs and answers. All JSON is bounded.
- **Offline first.** Everything except sending and the AI works offline, and says so.
- **Keyboard, languages.** Existing input helpers and `SmatchetLocalization`; one French entry for each text.

## Command, settings and contract changes

- New commands: the five above. `bug.report` gets `kind` and `title`, and `--dry-run` prints the full text.
- `bugreport_screenshot_default` is still read and written so an older version keeps its value, but has no effect.
- Snapshots for commands, MCP tools and config, the differential script, `PRIVACY.md`, `docs/guides/mcp.md` and `docs/guides/cli.md` change.

## Risks

| Risk | Answer |
|---|---|
| Small local models do not write the block correctly | the answer stays readable text; the person can still pick diagnostics and open the report by hand |
| A convincing but wrong conclusion | it only fills in the dialog; the evidence is visible; nothing is sent |
| Redaction misses something | defaults leave log and history out; the text is shown; the dialog says it is a help, not a guarantee |
| #3584 changes the assistant panel | the AI step starts after it is merged |
| An outside AI gets round the consent with existing commands | stated in the consent text and to the user; a separate decision |

## Answers to the specification's open questions

How the assistant asks: a marked block. How the relay recognises a report: a Durable Object for each id. Direct
mode: the id in the Issue text and `FindFiledReport`. Panel or conversation: a view of its own in the panel. The kept report: a file of its
own for each report. Outside AI: five commands over the shared
session. Settings and sources: the table above.
