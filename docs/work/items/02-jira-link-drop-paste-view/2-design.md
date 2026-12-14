# 02 · Open dragged or pasted Jira links as a view — Design

Builds on `1-specification.md`. Produced from three area designs (core pipeline, OS drop path,
threat model) and two adversarial critiques (correctness, security); where they disagreed, the
choice and its reason are recorded under § Decisions between the area designs. Paths are relative
to `Source/Core/` unless they start with another top-level directory.

## Shape

```
 paste (any host)            drop, Windows (follow-up)         drop, Linux/X11
 Ctrl+V / Shift+Insert       OLE IDropTarget (S6b + follow-up) GLFW drop callback (unchanged)
        │                    Win32FileDropTarget.cpp                    │
        │                     │ files          │ text                   │ "paths"
        │                     ▼                ▼                        ▼
        │               ui::PostFileDrop   (sink.Text)          ui::PostFileDrop
        │                     │                │                        │
        │                     └──── droptext::SplitDroppedEntries ◄─────┘   (a scheme:// entry is never a file)
        │                                      │ link text
        ▼                                      ▼
   ui::PostLinkTextPaste ───────────►  one pending-text slot  (Ui/SmatchetLinkGesture.h)
                                               │  top of the next SmatchetUI::Draw
                                               ▼
                    jira_links::ParseLinkText → PlanGesture          (pure, Tracker, fuzzed)
                                               │
              ┌────────────────────────────────┼─────────────────────────────┐
              ▼                                ▼                             ▼
        open on a site               consent dialog (Add site)        Preferences-only dialog
              │                                │ Add site
              ▼                                ▼
   wait for unsent edits ──► AddExtra (if consented) ──► add-or-reuse view ──► PaneAddRequest
                                                                                  │ end of frame (existing)
                                                             switchActiveJiraSite + new pane + its sync
                                                                                  │
                                              result toast; first-fetch watch ──► auth dialog (401/403)
```

Everything between the slot and the `PaneAddRequest` runs on the UI thread from latched session
state. For links: no new thread, no new network call, no new blocking I/O; the one configuration save is the
blocking `ConfigManager::Save` already inside `switchActiveJiraSite`
(`src/Ui/SmatchetViewsDashboardUi.cpp:1227`, the existing "persist before sync" precedent).
**Bare keys (C10) add exactly one worker task** that reads the local cache and, in one case, makes one
project-list call to the active, already-configured site (online, from a Jira pane, keys-only text,
the call the project picker makes). The UI thread only starts it and polls an atomic. No host named
by the text is ever contacted.

## Components

### C1. `smatchet::jira_links` — the pure parser and planner (new, Tracker)

`include/Tracker/JiraLinkGesturePure.h`, `src/Tracker/JiraLinkGesturePure.cpp`. ImGui-free, no
I/O, no logging, no `TrackerConfig`. Depends on `Tracker/TrackerFieldValueParseExplain.h` and
`Tracker/JqlEscape.h` only, so it lists in `SmatchetTsanTests` and links into a libFuzzer target
with no network library in its closure (the structural proof that nothing between gesture and
consent can reach a host).

```cpp
namespace smatchet { namespace jira_links {

constexpr std::size_t kMaxTextBytes = 64 * 1024;   // B1.4
constexpr std::size_t kMaxUrls = 200;              // URL tokens examined, http and https alike
constexpr std::size_t kMaxUrlTokenBytes = 8192;    // a longer token is counted NotJira, never parsed
constexpr std::size_t kMaxJqlBytes = 511;          // the complete saved query
constexpr std::size_t kMaxKeyPrefixBytes = 64;
constexpr std::size_t kMaxKeyDigits = 10;
constexpr std::size_t kMaxReportedHosts = 3;

struct JiraLink { std::string Authority; std::string Key; };   // lower-case authority (+":port"); upper-case key

struct ParsedLinks {
    std::vector<JiraLink> Links;    // text order
    std::size_t NotJira = 0;        // URL tokens that are not Jira links (http, bad authority, no key, too long)
    bool TextTruncated = false;     // input longer than kMaxTextBytes, or truncatedAtSource
    bool UrlCapHit = false;
};
/// Never reads past len; len is clamped to kMaxTextBytes and a token touching the cut is dropped. Linear.
ParsedLinks ParseLinkText(const char* text, std::size_t len, bool truncatedAtSource);

/// `url` starts with "https://" (ASCII case-insensitive). The authority ends at the first '/', '?' or '#', or at
/// the end of the token. Allowed bytes are exactly: a-z A-Z 0-9 '.' '-' ':'. False on: empty; over 253 bytes; an
/// empty label (leading dot, "..", trailing dot); a label over 63 bytes or with an edge '-'; more than one ':';
/// a port that is not 1..5 digits. Fills the lower-cased authority.
bool ParseHttpsAuthority(const std::string& url, std::string& outAuthority);
/// Exactly "<label>.atlassian.net": three labels, the first 1..63 of [a-z0-9-], not "xn--"-prefixed, no port.
bool IsAtlassianCloudAuthority(const std::string& authority);
/// A configured Domain reduced the same way: scheme and path stripped, lower-cased, port KEPT; "" when it does
/// not pass ParseHttpsAuthority's grammar.
std::string ConfiguredSiteAuthority(const std::string& configuredDomain);

struct SiteRow { std::string Authority; bool HasOwnCredentials = false; };   // Cloud is decided from Authority, inside
struct SiteTable {                 // built by the UI from TrackerConfig::JiraBackends, index-aligned
    std::vector<SiteRow> Sites;
    int ActiveIndex = -1;          // -1 when Jira has no site
    bool FirstSiteHasCredentials = false;
};

enum class SiteAction : unsigned char { None, OpenOnActive, SwitchToKnown, OfferAddSite, PreferencesOnly };
enum class PreferencesReason : unsigned char { None, NotCloud, FirstSiteNotCloud, NoFirstSite, KnownWouldInherit,
                                               AmbiguousSite };

struct GesturePlan {
    SiteAction Action = SiteAction::None;        // None: the text held no Jira link
    PreferencesReason Reason = PreferencesReason::None;
    std::string Authority;                       // the chosen site (B2.1)
    int SiteIndex = -1;                          // >= 0 for a known site
    std::vector<std::string> Keys;               // kept, de-duplicated, first-seen order
    std::string Jql;                             // BuildKeyInJql(Keys), <= kMaxJqlBytes
    std::size_t KeysOverCap = 0, OtherSiteLinks = 0, NotJira = 0;
    std::vector<std::string> OtherSiteHosts;     // first kMaxReportedHosts distinct authorities
    bool TextTruncated = false, UrlCapHit = false;
};
GesturePlan PlanGesture(const ParsedLinks& parsed, const SiteTable& sites);

/// `key in ("A-1", "B-2")` over the keys sorted by (project, number); always the list form; each key through
/// tracker_jql::QuoteLiteral. "" for no keys.
std::string BuildKeyInJql(const std::vector<std::string>& keys);
std::string BuildViewName(const std::vector<std::string>& keysFirstSeen, const std::string& localizedPrefix);
}}
```

Rules the implementation carries:

- **Tokeniser.** One forward scan. A token starts at `http://` or `https://` (case-insensitive)
  when the previous byte is not an ASCII letter or digit, and runs to the first ASCII whitespace,
  control byte, NUL, byte ≥ 0x80, or one of `< > " ' ` ( ) [ ] { } |` (`EndsUrlToken`, shared through the
  header-only `Tracker/UrlTokenBreakPure.h`); trailing `. , ; : ! ?` are stripped. A dragged entry is one URL
  by construction, but GLFW on X11 percent-decodes it before the callback, so `%20`, `%22` or `%C3%A9` is back as
  a raw byte that would end the token: `SplitDroppedEntries` re-encodes every such byte of a web entry
  (`EncodeUrlTokenBreaks`) before it joins the link text, and the encoded size counts toward the 64 KiB budget. No `std::regex`, no recursion; each byte is visited a constant number of times.
- **Authority is ours, path is reused.** `TrackerParseExplain::SplitUrl` is lenient by design
  (keeps `user@`, strips dots), so it never makes the trust decision. Only after
  `ParseHttpsAuthority` passes is `ParseIssueReference(token)` asked for the key; the key must then
  pass `LooksLikeProjectIssueKey` and the two length bounds.
- **Known site.** A link's authority is a known site when it equals `SiteRow::Authority` of
  exactly one row **and** no other row shares its host with a different port
  (`switchActiveJiraSite` selects by `NormalizeJiraHost`, which drops the port, so two such rows
  cannot be told apart later: `PreferencesOnly / AmbiguousSite`). After a match only the row's
  stored `Domain` string travels onward; no string taken from the link is ever passed to
  `jira_backends::HostsMatch`, `FindByHost`, `SelectActive` or `switchActiveJiraSite`.
- **Decision table** (`PlanGesture`, after B2.1 picked the site):

  | Chosen site | Action |
  |---|---|
  | configured and active | `OpenOnActive` |
  | its host is configured with another port, or more than once | `PreferencesOnly / AmbiguousSite` |
  | configured, with its own e-mail and token | `SwitchToKnown` |
  | configured, inherits, not Cloud | `PreferencesOnly / KnownWouldInherit` |
  | configured, inherits, Cloud, first site not Cloud | `PreferencesOnly / FirstSiteNotCloud` |
  | configured, inherits, Cloud, first site Cloud | `SwitchToKnown` |
  | unknown, first site lacks domain, e-mail or token | `PreferencesOnly / NoFirstSite` |
  | unknown, not Cloud | `PreferencesOnly / NotCloud` |
  | unknown, Cloud, first site has credentials but is not Cloud | `PreferencesOnly / FirstSiteNotCloud` |
  | unknown, Cloud, first site Cloud with credentials | `OfferAddSite` |

  Whether a site is Cloud is computed inside the unit from its authority; the caller cannot say
  so. A port is one spelling only (no leading zero), so `:00443` is not an authority.
- **Jira routes only.** The key reader also accepts other trackers' routes (`/issue/KEY`). A link
  counts only when its key directly follows a `browse` or `issues` path segment, the path has a
  `servicedesk` segment, or the `selectedIssue` query parameter holds the key.

- **Key cap.** Keys of the chosen site are added in first-seen order while the complete query
  stays ≤ 511 bytes; the rest count in `KeysOverCap`.
- `JiraIssueSearch.cpp`'s file-local `BuildKeyInJql` is not lifted: its one-key form is
  `key = "K"` and it has no byte budget.

### C2. `smatchet::droptext` — pure helpers for OS drops (new, Core root)

`include/DroppedTextPure.h`, `src/DroppedTextPure.cpp`. Depends on `ClipboardImagePure.h` for
`clipboard::Utf16ToUtf8Strict`.

```cpp
namespace smatchet { namespace droptext {
constexpr std::size_t kMaxDroppedTextBytes = 64 * 1024;    // static_assert == jira_links::kMaxTextBytes in the Ui TU
constexpr std::size_t kMaxDropTextBlockBytes = 2 * kMaxDroppedTextBytes;   // 65536 UTF-16 units
constexpr std::size_t kMaxDropPaths = 256;                 // attachments plan, contract 20
constexpr std::size_t kMaxDropFilesBlockBytes = 8u * 1024u * 1024u;
constexpr std::size_t kMaxDroppedEntryBytes = 8192;
enum class DropKind : unsigned char { None, Files, Text };
DropKind ChooseDropKind(bool hasHdrop, bool hasUrlW, bool hasUnicodeText);          // CF_HDROP wins
constexpr std::uint32_t kEffectCopy = 1, kEffectMove = 2, kEffectLink = 4;
std::uint32_t ChooseDropEffect(std::uint32_t allowed, DropKind kind);  // files: copy; text: copy, else link; never move
/// Reads min(size, kMaxDropTextBlockBytes) bytes as UTF-16 (memcpy into uint16_t storage: the block may be
/// unaligned), stops at the first NUL unit, needs no terminator, ignores an odd trailing byte, drops a high
/// surrogate cut by the cap; a lone surrogate elsewhere fails. The UTF-8 is cut at kMaxDroppedTextBytes on a
/// code-point boundary. outTruncated when anything was cut.
bool DecodeUtf16TextBlock(const unsigned char* data, std::size_t size, std::string& outUtf8, bool& outTruncated);
struct DroppedEntrySplit { std::vector<std::string> Paths; std::string LinkText; bool Truncated = false;
                           std::size_t Skipped = 0; };
/// An entry that starts with an RFC 3986 scheme followed by "://" is not a file. http/https entries are joined
/// with '\n' into LinkText (skipped when over kMaxDroppedEntryBytes, holding a byte < 0x20 or 0x7F, or not valid
/// UTF-8; cut at kMaxDroppedTextBytes on an entry boundary); entries with any other scheme are skipped. Everything
/// else stays in Paths, in order. A drive-letter path ("C:\a.md") has no "//" and stays a path. An entry
/// holding a byte < 0x20 or 0x7F is skipped whatever it is: never a path, never a link.
DroppedEntrySplit SplitDroppedEntries(std::vector<std::string> entries);
}}
```

The control-byte rule matters on X11: GLFW 3.3.8 percent-decodes `text/uri-list` entries
(`_glfwParseUriList`, upstream `src/init.c:148-196`), so one dragged href holding `%0A` would
otherwise become two links.

### C3. The text slot and the drop seam (new, Ui)

`include/Ui/SmatchetLinkGesture.h`, `src/Ui/SmatchetLinkGestureDrop.cpp`. No ImGui, no platform
header; UI thread only; one file-static slot (text, source, truncated flag).

```cpp
namespace smatchet { namespace ui {
// For hosts and the OLE target:
void PostLinkTextDrop(std::string utf8, bool truncatedAtSource);  // dropped (counted, LOG_DEBUG) unless LinkTextDropAcceptable()
bool OsDropAcceptable();          // false while Core is inside SmatchetUI::Draw
bool LinkTextDropAcceptable();    // OsDropAcceptable() && the flag written at the end of the last Draw
// Core-internal:
void PostLinkTextPaste(std::string utf8, bool truncated);
bool LinkTextPending();
bool TakeLinkText(std::string& out, linkgesture::Source& outSource, bool& outTruncated);
void SetLinkTextDropAcceptable(bool acceptable);                   // end of Draw: no modal, stage Idle, desktop mode
class DrawScope { public: DrawScope(); ~DrawScope(); };            // RAII: marks "inside Draw" for OsDropAcceptable
}}
```

- `PostFileDrop` (`src/Ui/SmatchetFileDrop.cpp:56`) runs `droptext::SplitDroppedEntries` first,
  sends `LinkText` to `PostLinkTextDrop` and only `Paths` to the router (a drag-leave when none
  remain). Drop zones and Plan Docs therefore never see a URL; today's "File not opened" toast for
  a dragged URL on X11, and the opening of `https://host/x.md` as a relative local path, both go
  away (B1.3).
- **Mid-frame OLE callbacks.** OLE delivers drag callbacks from any message loop on the UI thread,
  and the file picker runs one inside a frame (`src/Win32PickFiles.cpp:106`). The sink therefore
  never calls ImGui and never posts while `OsDropAcceptable()` is false: the target answers
  `DROPEFFECT_NONE` for files and text alike during a frame.
- **Open question 3:** refused at `DragEnter` / `DragOver` (no-drop cursor) through
  `LinkTextDropAcceptable()`, re-checked at `Drop`, and `PostLinkTextDrop` re-checks once more.

### C4. The gesture state machine (new, Ui)

`include/Ui/LinkGestureSession.h` (plain data + pure predicates, ImGui-free, doctested) and
`src/Ui/SmatchetLinkGestureUi.cpp` (three `SmatchetUI` members and their file-static steps).
`UiDrawSession` gains `smatchet::linkgesture::Session linkGesture`,
`std::string lastPaneAddCreatedId` and `std::string preferencesRevealJiraHost` (in memory only).

```cpp
namespace smatchet { namespace linkgesture {
enum class Stage : std::uint8_t { Idle, AwaitProjects /* C10 */, AwaitEditsDrain, AwaitConsent, Commit, AwaitPane };
enum class Consent : std::uint8_t { None, AddSite, OpenPreferences, Cancel };
enum class Source : std::uint8_t { Paste, Drop };
struct FirstFetchWatch { std::string PaneId, ViewId, Query, Authority; std::vector<std::string> Keys;
                         std::uint64_t BaselineRequestId = 0; bool BaselineSet = false;
                         double NextPollAt = 0, Deadline = 0; bool SiteAdded = false; };
struct AuthNotice { bool Pending = false; std::string Authority; bool SiteAdded = false; };
struct Session {
    Stage stage = Stage::Idle;  Source source = Source::Paste;
    jira_links::GesturePlan plan;
    Consent consent = Consent::None;          // written by the dialog, read at the top of the next Draw
    bool consentedAdd = false, siteAdded = false, siteSwitched = false, viewReused = false;
    std::string viewId;  int commitAttempts = 0;  double dialogOpenedAt = 0, drainDeadline = 0, commitDeadline = 0;
    bool pasteChordPending = false, pasteEligible = false;
    std::vector<FirstFetchWatch> watches;     // at most kMaxWatches (4); the oldest is dropped (see below)
    AuthNotice auth;
};
bool GridHasNoSelection(const SpreadsheetState& gs);   // no active cell, no range, no selected rows, not editing
enum class FirstFetch : std::uint8_t { Pending, Answered, AuthRejected, QueryRejected, OtherError, Transient };
FirstFetch ResolveFirstFetch(const FirstFetchWatch& w, const sync::SyncSessionStats& s);  // the QueryRejectWatch guard
}}
```

Members (`include/Ui/SmatchetUI.h`, private), seven in all:
`applyPendingLinkGesture(AppController&, UiDrawSession&)`, `drawLinkGestureDialogs(UiDrawSession&)`,
`noteLinkGesturePasteChord(UiDrawSession&)` (in `SmatchetLinkGestureUi.cpp`);
`addOrReuseLinkView(UiDrawSession&, const jira_links::GesturePlan&, bool& outReused)` (C5);
`linkGestureSiteSwitchSafe(AppController&, UiDrawSession&)` and
`serviceLinkGestureWatches(AppController&, UiDrawSession&)` and, for C10,
`startLinkGestureProjectLookup(AppController&, UiDrawSession&, const std::vector<std::string>& projects,
bool keysOnly)` (all three in `SmatchetGridPaneWindows.cpp`, the TU that already includes
`AppController.h`).

**Per-frame order** (all UI thread):

| When | Step |
|---|---|
| between frames | A drop fills the slot (C3). |
| end of Draw, desktop path | `noteLinkGesturePasteChord`: only when `io.KeyCtrl \|\| io.KeyShift`, read the two chords; on a press record `pasteChordPending` and `pasteEligible` = `stage == Idle` && (no grid pane reported focus this frame (`d.paneWindowFocusedThisFrame` empty) \|\| `GridHasNoSelection(thatPane.gridState)`). The focused window need not be a grid (the user's decision on P5). Then `SetLinkTextDropAcceptable(...)`. |
| ImGui `RenderPre` hook | (precedent `src/Ui/SmatchetToast.cpp:146-195`) if pending && eligible && `!io.WantTextInput` && no modal: copy at most `kMaxTextBytes + 1` bytes of `ImGui::GetClipboardText()` and `PostLinkTextPaste`. `WantTextInput` is final here, plugin windows included; a widget that owns the keyboard as text (an `InputText`, the code editor widget) reports it and keeps its own Ctrl+V. |
| top of next Draw, after `applyPendingViewDelete` (`src/Ui/SmatchetUI.cpp:437`), before the desktop/mobile split | `applyPendingLinkGesture`. Idle gate: `stage == Idle && !LinkTextPending()` returns (two reads; A11). Mobile mode: discard the text and reset to Idle as Cancel. Otherwise run the stage below. |
| end of Draw | `drawLinkGestureDialogs`: the site dialog while `AwaitConsent`, the auth dialog while `auth.Pending`. |
| end of frame, existing | `drawGridPaneWindows` consumes the `PaneAddRequest`: `switchActiveJiraSite` when `targetJiraDomain` is set, then the pane; the wrapper records `d.lastPaneAddCreatedId`; then `serviceLinkGestureWatches(app, d)` (new, in the same TU). |

**Stages.**

1. **Idle → parse.** Build the `SiteTable` from `d.cfg` (read-only: `JiraBackends`, or the live
   `Domain` when it is empty; active index from `ActiveJiraDomain`), `ParseLinkText`,
   `PlanGesture`. *(C10: when `BareKeys` is not empty the stage `AwaitProjects` comes first: start the
   lookup, poll its atomic once a frame, then `ResolveBareKeys` and `PlanGesture`.)* `Action == None`: stay Idle, nothing happens (B1.3). `PreferencesOnly` or
   `OfferAddSite`: `AwaitConsent`. Otherwise `AwaitEditsDrain`.
2. **AwaitConsent.** The dialog writes `consent` and never mutates anything itself. An
   open-to-closed transition without a pick is Cancel (the Ui leaf's "a modal that keeps typed
   text keeps it however it closes" detection, asked through `WindowTitleFromSource`). Next top of
   Draw: Cancel → Idle. OpenPreferences → `OpenPreferencesAtJiraSite` (C6), Idle. AddSite →
   `consentedAdd = true`, `AwaitEditsDrain`.
3. **AwaitEditsDrain** (skipped for `OpenOnActive`). Wait while `linkGestureSiteSwitchSafe(app, d)`
   is false, until `drainDeadline` = `ImGui::GetTime()` + 2.0 s (clock time, not frames: the frame
   rate differs per host and when idle). It inspects the in-memory grid edit pipeline only: a
   Jira-target entry in `d.queuedFieldEdits`, or the one edit in flight. Rows already in the
   offline pending-action queue are not inspected: they are namespaced by site key and replay
   never sends one to another site (`src/Sync/AGENTS.md`). Timeout → toast `edits_pending`, Idle;
   nothing has been written at this point, a consented site included.
4. **Commit** (one frame). Requires `d.paneAddRequest.sourceId.empty()` and a focused pane to name
   as the source; otherwise wait a frame (until `commitDeadline`, 2.0 s, then toast `pane_failed`). Then, in order:
   - **Re-plan** against the live `d.cfg` (the user may have changed the active site while the
     gesture waited). If the fresh plan needs consent that was not given, go back to stage 1's
     routing.
   - If `consentedAdd` and the authority is still unknown, still Cloud, and the first site is
     still Cloud with credentials: `jira_backends::AddExtra(d.cfg, {authority, "", ""})`,
     `PreferencesNoteJiraSiteAdded(d, authority)` (C6), `MarkPrefsDirty(d)` (so the site is
     persisted even if the pane fails), `LOG_INFO` the host. `siteAdded = true`.
   - `viewId = addOrReuseLinkView(d, plan, viewReused)` (C5).
   - `d.paneAddRequest = {d.focusedPaneId, "Jira", viewId, domain}` where `domain` is `""` when
     the chosen site is active, else that row's configured `Domain`. `AwaitPane`.
5. **AwaitPane.** `d.lastPaneAddCreatedId` names a pane with `viewId` and `backendKey == "Jira"`:
   push the result toast (B5.1), push a `FirstFetchWatch` (bounded at `kMaxWatches`: each watch lives at most
   120 s and is polled every frame, so the bound keeps a run of hostile pastes from growing the per-frame work; a
   fifth gesture while four first fetches are still pending drops the oldest watch, and that pane keeps its own
   error banner, only the authentication dialog is lost), Idle. A "+" click that overwrote the
   request the same frame: retry Commit once (the re-plan now sees the added site as known), then
   toast `pane_failed`.

**Hazards and how the design answers them.**

- *The view-create latch is single-slot, last-wins, and `Views::Create` acts on the bucket of
  `cfg.TrackerType`*, which may be Plane or GitHub when the focused pane is. The gesture does not
  use that latch; C5 adds a non-activating insert that addresses the Jira bucket by name.
- *The new view must be in the disk bucket before `ResolveNewPaneView` reads it.* C5 writes it at
  the top of the frame; the pane-add consumer runs at its end.
- *The focused pane follows the global active view.* C5 does not activate, so the old focused pane
  is not rewritten; the existing focus switch to the new pane activates its view a frame later.
- *A Preferences window open with stale buffers would drop the new site on its next Save.*
  `PreferencesNoteJiraSiteAdded` appends the matching row to the Preferences buffers from inside
  the Preferences TU (not a re-seed, which would discard the user's unsaved Preferences edits).
- *A site switch moves every Jira pane, and an unsent edit would be written to the new site.*
  Stage 3 waits for them; the window between that check and the end-of-frame switch is closed at the
  switch itself: `dropUnsafeLinkGestureSwitch` asks `linkGestureSiteSwitchSafe` again immediately before
  `switchActiveJiraSite`, after the frame's edit pump has run, so an edit enqueued or dispatched this frame is
  seen; if one is, the request is dropped and the gesture ends with the edits-pending message. What no flag
  covers (a comment, transition or upload already being sent) is bug #2734 and is recorded under § Risks.
- *A second gesture mid-pipeline.* Refused at the slot (`LinkTextDropAcceptable`, and
  `pasteEligible` needs `stage == Idle`).
- *Shutdown with a gesture pending.* All state is plain session data; nothing to join or flush.

### C5. Adding or reusing the view (Views + a dashboard companion TU)

`include/Views.h` / `src/Views.cpp`:

```cpp
/// Adds `prototype` to the views bucket `backendKey` WITHOUT activating it, or returns the id of the first view
/// there whose Jql and HideParents equal the prototype's (outCreated = false; a view that hides parents is not
/// reused for one that shows them, so a pasted epic is never hidden with its story). The id is made unique in that bucket as Create
/// does. Bootstraps an absent bucket from `cfg`. Active bucket: pushes into the slice, so it RESIZES store.Views:
/// call only at the top of Draw. Other bucket: writes Disk.Backends[backendKey]. Persists and bumps the revision.
std::string AddOrFindInBucket(const std::string& backendKey, const ViewDefinition& prototype,
                              const TrackerConfig& cfg, bool& outCreated);
/// The slice for the active bucket, Disk for another; nullptr when absent. Valid until the next store mutation.
const ViewDefinition* FindInBucket(const std::string& backendKey, const std::string& id) const;
```

No `ViewDefinition` or views-file shape change. The caller is
`SmatchetUI::addOrReuseLinkView`, in a new dashboard companion TU
`src/Ui/SmatchetViewsDashboardUi_LinkView.cpp` (the Ui leaf gives view CRUD to the dashboard TUs;
`SmatchetViewsDashboardUi.cpp` itself is 1599 lines). It copies `Columns`, `SortSpecs`
and `StoryGroupSort` from the focused Jira pane's view, else the Jira bucket's current view; sets
`HideParents = false` (a view that hides parents would drop an epic the user pasted together with
one of its stories, and skew the found count); sets `Jql` and `Name`; clears `Id`.

### C6. Preferences entry points (Preferences TUs only)

In `src/Ui/SmatchetPreferencesUi_Shell.cpp`, declared in `SmatchetPreferencesUi_detail.h`:

- `OpenPreferencesAtJiraSite(d, authority)`: `showPreferences`, `requestPreferencesFocus`,
  `preferencesCategory = Tracker`, `preferencesRevealJiraHost = authority`. It writes no domain
  buffer and creates no row.
- `ConsumePreferencesRevealRow(d, rowDomain)`: true once for the row whose configured authority
  equals the request; the Jira block then scrolls that row into view. Two call sites in
  `SmatchetPreferencesUi.cpp` (first-site row, each extra row). A request no row matches is
  cleared when the block has drawn. `resetPreferencesWindowState` clears it.
- `PreferencesNoteJiraSiteAdded(d, authority)`: when the Preferences buffers are loaded, appends
  one extra row (`domain = originalDomain = authority`, empty e-mail and token). Called only from
  Commit, after consent.

`d.extraJiraAddDomainBuf` is written by no code of this item.

### C7. The error kind reaches the pane's stats (Sync)

`smatchet::sync::SyncSessionStats` gains `TrackerErrorKind ErrorKind = TrackerErrorKind::None`
(`include/Sync/SyncSessionStats.h`, which includes the header-only `TrackerError.h`).
`TicketSyncService` carries it beside `FetchErrorTransient` under the same mutex: set from
`summary.Error.Kind` where the transient flag is computed (`src/Sync/TicketSyncService.cpp:1412`),
reset wherever that flag is reset, copied into the stats where they are recorded. One helper,
`sync::KindOfFetchError`, keeps the invariant readers rely on: the kind is `None` exactly when the
error text is empty (an unclassified failure is `Unknown`, a session that ended without a result
is `Cancelled`). `sync.stats`
(`src/Commands/Builtin/BuiltinCommands_Sync.cpp`) emits it as an additive `errorKind` string.
This is the Tracker leaf's "every failure exit keeps its error kind" carried one hop further;
matching the error text was rejected (it is backend-formatted and may be localized).

`serviceLinkGestureWatches(app, d)` in `src/Ui/SmatchetGridPaneWindows.cpp` (already includes
`AppController.h`; the new gesture TU does not, so the `app-controller-fan-in` gate is not
touched) polls each watch at 4 Hz through `GetPaneLastSyncSessionStats` and
`linkgesture::ResolveFirstFetch`: `AuthRejected` (kind `Auth`) → `auth.Pending`; `QueryRejected`
(kind `InvalidRequest`: the site refused the query, as an older self-hosted Jira may for a key it
does not have) → the `query_rejected` toast; `Answered` with fewer of the watch's keys in the
pane's rows than asked → the "found N of M" toast, which for N = 0 also points at the site's
e-mail and API token in Preferences > Tracker (an account with no access to a site may get an
empty answer and not a 401); a closed pane or a 120 s deadline drops the watch silently.

Probed against a Jira Cloud site (2026-12-11, read-only): `key in ("<existing>", "<missing>")`
returns the existing issue with no error, for a missing number in an existing project and for a
project that does not exist.

### C8. The Windows drop target and host wiring — design for the follow-up, not built in this item

**Scope change (2026-12-11, user decision).** The attachments plan's slice S6b is being built by
another session under plan lock `att-w3-s6b-drop-target`, whose write set is this section's:
`Win32FileDropTarget.{h,cpp}`, `Win32PickFiles.cpp`, the four `Source/Standalone/` files and the
attachments plan. This item therefore writes none of them. S6b lands contract 20 for files; the
follow-up widens its sink and target by the text parts below and connects the host sink to C3's
seam. Everything else in this design is unaffected: C2's `ChooseDropKind`, `ChooseDropEffect` and
`DecodeUtf16TextBlock` are still built and tested here, so the follow-up is wiring.

The remainder of this section is the design the follow-up starts from. Where it says "this item
implements contract 20", read "S6b implements contract 20".

`include/Win32FileDropTarget.h` (no platform type), `src/Win32FileDropTarget.cpp` (body under
`#if defined(_WIN32)`, stub otherwise: the shape of `Win32PickFiles.cpp`). The names are the
attachments plan's contract 20; this item implements that contract and widens it.

```cpp
namespace smatchet {
struct FileDropTargetSink {
    std::function<void(std::vector<std::string>, float, float)> Drop;   // contract 20
    std::function<void(float, float)> Over;                             // contract 20
    std::function<void()> Leave;                                        // contract 20
    std::function<void(std::string, bool)> Text;    // new: UTF-8 <= 64 KiB, truncatedAtSource
    std::function<bool()> Blocked;                  // new: true -> refuse every kind (Core is inside a frame)
    std::function<bool()> TextBlocked;              // new: true -> refuse text (modal open, gesture in progress)
};
bool InstallFileDropTarget(void* nativeWindow, FileDropTargetSink sink);
void RemoveFileDropTarget(void* nativeWindow);
bool FileDropTargetActive();
void* FileDropTargetForTests(void* nativeWindow);
void SetFileDropTargetElevationProbeForTests(bool (*probe)());
}
```

- **Lifetime.** `class DropTarget final : public IDropTarget`, made with `std::make_unique`, owned
  by a file-static holder; `Release` never deletes. `RemoveFileDropTarget` revokes first; if OLE
  still holds a reference afterwards, or the process exits while registered, the holder
  **releases without deleting** (a deliberate leak of one small object, never a destructor run
  under a live registration).
- **Hover.** `DragEnter` asks `QueryGetData` for `CF_HDROP`, then `UniformResourceLocatorW`, then
  `CF_UNICODETEXT` (short-circuit) and caches the kind; `GetData` is never called while hovering.
  `DragOver` makes no call into the source but re-evaluates `Blocked` / `TextBlocked` and the
  effect. Files post `Over` / `Leave`; text posts no hover (no file zone outlines for text).
- **Effect.** Files: copy if offered. Text: copy, else link. Never move (a move answer lets the
  source delete the dragged text).
- **Drop.** One `GetData` under an RAII `STGMEDIUM` guard; `tymed == TYMED_HGLOBAL` and a non-null
  handle required; `GlobalLock` checked and RAII-unlocked; nothing is written into the medium.
  Files: `0 < GlobalSize <= kMaxDropFilesBlockBytes`, then
  `clipboard::ParseDropFilesBlock(data, size, kMaxDropPaths)`. Text: `UniformResourceLocatorW`
  when it was offered, else `CF_UNICODETEXT`, through `DecodeUtf16TextBlock`. `CF_TEXT`, the ANSI
  URL format, `HTML Format` and `FileGroupDescriptorW` are never read. A drop always ends the
  hover.
- **Thread, privilege, registration.** Every method checks the registering thread id. Install
  declines when the process is elevated (OLE drag does not cross integrity levels; GLFW's
  `WM_DROPFILES` does), or when `OleInitialize` / `RegisterDragDrop` fails; on success
  `DragAcceptFiles(hwnd, FALSE)`. Where it declines, the GLFW path is untouched: file drops work,
  link drops do not, paste does.
- **`Win32PickFiles.cpp:77`** `needUninit = SUCCEEDED(coinit)` (plan item 41): required here,
  because once OLE has initialised the UI thread every picker call returns `S_FALSE` and would
  leak one COM reference.
- **Host** (`Source/Standalone/`): `boot_detail::InstallFileDrop` / `RemoveFileDrop`
  (`StandaloneBoot_detail.{h,cpp}`; `glfwGetWin32Window` in the `.cpp` only) build the sink
  (`Drop/Over/Leave` → the three `ui::Post…` file calls, `Text` → `ui::PostLinkTextDrop`,
  `Blocked` → `!ui::OsDropAcceptable()`, `TextBlocked` → `!ui::LinkTextDropAcceptable()`), called
  from `InstallStandaloneInputBridges` / `UninstallStandaloneInputBridges`
  (`StandaloneTouchBridge.cpp:161-185`). `MarkdownFileDropCallback` returns early while
  `FileDropTargetActive()`. Two `glfwDestroyWindow` paths lack an uninstall today and gain one:
  `TeardownPartialBoot` (`StandaloneAppBootstrap.cpp`) and the `InitAppAndPlugins` failure path in
  `main.cpp`. Unreal and DX12 compile the TU and never install it.

**What this takes from the attachments plan, and what it leaves.** Implemented here: item 38 (the
TU), contract 20's registration, hover, file drop, thread and privilege rules, item 40 (host
helpers and the callback's early return), item 41. Deviations, recorded in that plan in this PR:
(a) the file list is parsed by the existing `ParseDropFilesBlock` instead of hand validation plus
`DragQueryFileW`, so item 39 (`ClampDropBatch`) is retired and a drop of more than 256 files, or
a pre-Unicode `DROPFILES` block, is refused; (b) `QueryGetData` only at `DragEnter`; (c) the sink
gains `Text`, `Blocked`, `TextBlocked` and the target accepts text. Left for S6b: its OQ6 probes
(zip-folder and cloud-placeholder drop timing, loop wake-up), the synthesized `WM_DROPFILES`
fallback test, and the hover outlines, which appear by themselves once S7a/S7b register zones.

### C9. Dialogs and strings

Both dialogs go through `SmatchetDialogScope.h` (`BeginDialog` / `ConfirmFooter` / `EndDialog`),
with file-static `DialogScopeState` in `SmatchetLinkGestureUi.cpp`.

- **Site dialog.** Footer `ConsentFooter("Add site")` with `AlternateLabel = "Open Preferences"`;
  `PrimaryEnabled` is false until 250 ms after the dialog appeared. The `PreferencesOnly` variants
  use `ConsentFooter("Open Preferences")` with no alternate: `SafeByDefault` keeps the keyboard on
  Cancel, so in every variant Enter and Esc cancel and Open Preferences is reached by Tab or the
  mouse. Body: the host alone on a line; the first site's host; the sentences of B3.1; a
  **Copy host** button. Every host shown is a grammar-checked authority (`[a-z0-9.:-]`, ≤ 253
  bytes) passed as a `%s` argument, never as the format.
- **Auth dialog.** Names the host; adds the "reused key was not accepted" paragraph when
  `SiteAdded`; **Open Preferences** → `OpenPreferencesAtJiraSite`; **Close**.
- **Strings.** About 30 new `link_gesture.*` keys in `src/SmatchetLocalization.cpp` (English and
  French), listed in the plan. Titles keep a fixed `###` id suffix. Toast lines are joined into
  one `Push`; the type is Success, or Warning when anything was left out; never Error (sticky).
- **Logging.** Counts, the accepted authority and the key count only. Never the text, a rejected
  token or host, an e-mail or a token.

### C10. Bare issue keys *(added 2026-12-12; spec B6)*

The idea in one line: **a bare key becomes a link on a configured site, so the planner, the consent
rules, the switch rules and the commit path need no new branch.** Everything new is in front of
`PlanGesture`: reading the keys, learning which site has the project, and turning the keys into
`JiraLink{configuredAuthority, key}` rows.

**C10.1 The scan (`jira_links`, pure).** `ParseLinkText` gains a second pass over the same bytes
that stays outside every URL token: it finds `[A-Z][A-Z0-9_]*-[0-9]+` tokens, accepts one by the
boundary rule of B6.1 (a fixed allow-list of bytes before and after, never a regex), runs the
project part through `LooksLikeProjectIssueKey` and the existing `KeyWithinBounds`, and
appends the upper-case key to `ParsedLinks::BareKeys` (at most `kMaxBareKeys` = 200 examined;
`BareKeyCapHit` otherwise). A token that reaches the cut of a truncated text is dropped, as a URL
is, so `BLOOP-10` is never read out of a `BLOOP-109` that was cut. `ParsedLinks::BareKeysOnly` is true
when the text held at least one bare key and nothing but bare keys and the separators of B6.6 (white space,
commas, semicolons, and the brackets, quotes and sentence punctuation of B6.1's boundary sets), so
the caller can tell "pasted a list of keys" from "a sentence that mentions `UTF-8`". The scan is one
forward pass; its cost is linear in the 64 KiB cap, like the URL pass.

**C10.2 Placing the keys (`jira_links`, pure).** `ResolveBareKeys(ParsedLinks&, const SiteTable&,
const std::vector<SiteProjects>&) -> BareKeyResolution`. `SiteProjects{Authority, Projects}` is what
the lookup learned: for each configured site, which of the *asked-for* project keys it has. The
function appends `JiraLink` rows to `parsed.Links` (links first, then bare keys, both in text order)
and returns how many keys it could not place and the project of the first one. Rules (B6.4): with
links in the text the keys join `ChooseSiteAuthority(links, sites)` only; without links each key goes
to the active site if that knows its project, else to the first row that does. The choice that
`PlanGesture` made inline (active wins when any link is on it, else the first link's site) moves into
the exported `ChooseSiteAuthority`, which both functions call: one rule, one place. Without links the row
for a key is the active row when it knows the project, else the first row that knows it **and that
a link could switch to** (a pure `KnownSiteVerdict`, factored out of `DecideKnownSite` so both use
one rule), else the first row that knows it. A placed key
carries the **configured row's authority string** (`SiteRow::Authority`), never anything from the
text, so the trust properties of the table are unchanged. To keep `OfferAddSite` from ever arising from a
key (the configuration can change while the gesture waits, and Commit plans again), a `JiraLink` gains
`FromBareKey`, and `PlanGesture` drops a `FromBareKey` row whose authority is not exactly one
configured row, counting it in `GesturePlan::BareKeysDropped`.

**C10.3 Learning what a site has (Core root, worker).** `known_projects::ReadKnownProjects(request, job)`
(`include/KnownJiraProjects.h`, `src/KnownJiraProjects.cpp`, no `AppController.h`, in the model of
`ProjectListLookup`) fills a `shared_ptr<KnownProjectsJob>` (`Done`, `LiveAsked`, `Offline` atomics and
the result vector, written before `Done` is released). `request` carries the site list with each
site's `JiraSiteCacheKey`, the asked-for projects, the `ILookupCache` / `ISyncCache` handles, an optional
backend handle and the offline flag, so the unit is testable with no `AppController`. The UI member
`startLinkGestureProjectLookup` builds the request from `app` (`LookupCacheShared()`, the new one-line
`SyncCacheShared()` beside it in the TU that already defines the former, `BackendShared()`,
`IsTrackerOffline()`) and runs the reader on `LaunchBackgroundTask`, never on the UI thread; a launch
that throws ends the gesture as "could not be checked". For each configured Jira site, keyed by `cache_keys::JiraSiteCacheKey(cfg, domain)`, it
reads (a) the saved project list (`ILookupCache::TryGetLookup(projects/all)`, `lookup::ParseProjects`)
and (b) the project part of every cached ticket id (`ISyncCache::GetAllTicketIds`; only the asked-for projects are kept, so a huge cache cannot grow the
answer past the number of keys in the text, and the loop stops as soon as every asked-for project is found);
it returns only the asked-for projects the site has. When some asked-for project is still unknown on the **active** site, the
text is keys-only (the request says so), the tracker is not offline and the focused backend is a Jira
one, it makes one `projects::LoadProjectList`
call on the focused backend (the call the project picker makes; it saves the list and honours the
lookup lifetime), sets `LiveAsked` before it starts, and adds what that returns. Offline it asks
nothing. Every path sets `Done`, a throw included; a cache that is closed or being recreated yields
"nothing known", never an error dialog.

**C10.4 The stage (`linkgesture::Session`, UI).** A new stage `AwaitProjects` sits between
parsing and planning: `StartGesture` parses; when `BareKeys` is not empty it starts the job (for the
distinct projects of the keys), stores it on the session and waits; each frame the stage looks at
`Done` (an atomic read, no future to join) and, once it is done or `kProjectWaitSeconds` (5 s) have
passed, runs `ResolveBareKeys`, then `PlanGesture`, then `RouteAfterPlan` as before. A job that
finishes after the deadline is ignored (the shared state outlives the session, and the late answer
was still saved for next time). While waiting, a second gesture is refused (the text slot already
refuses one while the stage is not Idle); `DiscardForMobile` ends the stage. Past 0.3 s with
`LiveAsked` (which only a keys-only text can set), one info toast says the project is being looked up.
`Session` also records `projectsTimedOut` and the job's `Offline` flag, which choose the wording of
the keys-only warning. A text with no bare key never enters the
stage, so the common paste path is unchanged and a text with links only costs nothing.

**C10.5 Messages (`SmatchetLocalization`).** Added rows (EN/FR): the unknown-project warning
(`link_gesture.toast.keys_unknown_project`, names the project key and tells the user how to teach Smatchet the
project), the could-not-check warning (`link_gesture.toast.keys_unchecked_project`, for a timeout or an offline
miss), the looking-up info toast, and a clause for the result toast ("N key(s) not opened: no project
known on this site"). The project key shown is the grammar-checked project part of a key, never other text.

**C10.6 What does not change.** `ParseHttpsAuthority`, `IsAtlassianCloudAuthority`, the consent dialog,
`AddConsentedSite`, `PrepareCommit`'s re-plan (it plans from the already-resolved `parsed.Links`
against the live site table), the view/pane creation and the first-fetch watches all take the rows
as they are. Nothing in a bare key's path reads or writes credentials.

**Alternatives considered.** (1) Ask the tracker for the issue on each configured site to see which has
it: sends the user's key to every site for text that may be anything, and is slow offline; rejected.
(2) Use only the active site: simple, but the user chose "the site whose projects include it".
(3) Treat every `ABC-123` as a key (no project check): opens a `Links:` view for `UTF-8`; rejected by
the user.

## Answers to the spec's open questions

1. **Auth failure:** the error kind is carried into `SyncSessionStats` (C7) and read by a
   per-pane first-fetch watch.
2. **Preferences at a row:** `OpenPreferencesAtJiraSite` + a one-shot reveal request (C6).
3. **Drop under a modal:** refused at `DragEnter` / `DragOver`, re-checked at `Drop` (C3, C8).
4. **Linux/X11:** no host change is needed for delivery. GLFW 3.3.8 hands a dragged URL to the
   drop callback as a percent-decoded "path" (read in the upstream source; a real drag is manual
   QA). The split lives in Core's `PostFileDrop` (C2, C3).
5. **Parser home:** `Tracker/JiraLinkGesturePure` (C1).

## Decisions between the area designs

| Point | Chosen | Reason |
|---|---|---|
| Text hand-off | one seam, `PostLinkTextDrop(text, truncated)` in `Ui/SmatchetLinkGesture.h` | Two incompatible seams were designed; the consumer owns it, and the truncation flag is needed because the OLE decode already cuts at 64 KiB. |
| X11 split | one pure `SplitDroppedEntries`, called from Core `PostFileDrop` | The host-callback placement would leave the bucket-E stand-in testing a path real drops never take; the Core-only version lacked the control-byte rule. |
| Trailing dot in a host | rejected | One rule, nothing to strip, matches the spec's host shape. |
| Port | kept in the authority; exact match for a known site; never Cloud | Rejecting every port would make a configured `jira.corp:8443` unreachable from a link. |
| URL token cap | 8192 | Real Jira URLs with `jql=…&selectedIssue=` exceed 2048. |
| Add site when the first site is self-hosted | not offered | Security critique S2. |
| Switch to a known inheriting self-hosted row | refused | Security critique S3; spec Out of scope. |
| Open Preferences pre-filling the add box | removed | Security critique S1 (blocker). |
| Modal predicate read from the OLE callback | a cached flag, no ImGui call | OLE callbacks can arrive mid-frame. |
| View-name uniqueness | id only | That is what `Views::Create` does; a name suffix would be new behaviour. |
| OLE text cap | 65536 UTF-16 units read, UTF-8 cut at 64 KiB | A 32768-unit cap would halve B1.4's limit for ASCII. |
| Two configured sites differing only by port | the link is not followed (`AmbiguousSite`) | `switchActiveJiraSite` selects by port-less host and could pick the wrong row; spec P10. |
| `HideParents` on the new view | always off | Spec B4.1; review finding. |
| Edit-drain bound | 2.0 s on the clock | Frames are not time: 120 frames is 0.8 s at 144 Hz and about 4 s when the loop idles at 30 Hz. |
| New command | none | Bucket E drives paste through the clipboard and drop through the seam; a `links.open --text` command would feed untrusted text into a consent flow from automation. |

## Trust boundary checklist

Carried into the plan's verification and the `security-review` pass.

1. One strict authority function decides; its output is the only link-derived host string that
   reaches the configuration, the dialog, a toast or the log.
2. `https` only; authority grammar as C1; Cloud is exactly `<label>.atlassian.net`.
3. Known-site matching compares full authorities and refuses ambiguity; afterwards only the
   stored `Domain` travels.
4. Add site: new host Cloud, first site Cloud with credentials, re-checked in Commit; it appends
   `{authority, "", ""}` and nothing else; nothing is written or sent before the click.
5. No link-started switch to a non-Cloud row that would inherit credentials.
6. Open Preferences never pre-fills and never creates a row.
7. No site switch while a Jira grid edit is unsent.
8. Consent dialog: Cancel holds the keyboard, Enter and Esc cancel, Add site armed after 250 ms,
   closed-from-outside is Cancel, a second gesture is refused while it is up.
9. Caps: 64 KiB, 200 URLs, 8192-byte token, key 64 + 10, query 511. Linear scan, no regex.
10. Keys pass `LooksLikeProjectIssueKey` and enter the query only through `QuoteLiteral`; the
    view name is built from validated keys and integers only.
11. OLE: `TYMED_HGLOBAL` verified, bounded unaligned-safe read with no terminator assumption,
    strict UTF-16, no ANSI format, one `GetData` at drop under RAII, never a move effect, UI thread
    only, declined when elevated, revoked before the window is destroyed, no destructor under a
    live registration.
12. X11: a `scheme://` entry is never a file; control bytes in an entry skip it.
13. Auth detection by `TrackerErrorKind::Auth`, never by text.
14. Logs and messages per B5.3.
15. *(C10)* A bare key never reaches the configuration, a dialog or a message except as a key that
    passed `LooksLikeProjectIssueKey` and `KeyWithinBounds`, in the query through `QuoteLiteral`; the
    project key shown in the unknown-project toast is its project part. Its site is always a configured
    row's authority, so it cannot add a site, offer one or name a new host.
16. *(C10)* The lookup reads the cache and calls the tracker only on a worker, only for a site the
    user configured (the active one for the live list), and never when offline; no secret is read,
    logged or returned (the job carries project keys and authorities).
17. *(C10)* The scan has fixed byte tables and one pass, a 200-key cap and the same truncated-cut rule
    as URLs; the worker bounds the distinct projects it keeps.

## Risks and residuals

- *(C10)* **A bare key can switch to an additional site the user added earlier.** When the active site does not
  know a key's project and the only configured sites that do are additional rows that inherit the first site's
  account (added once, with consent, from a link), a bare key opens there and switches to it, with no dialog,
  by the same rule a link to that site follows. A link names its host in front of the user; a key does not. The
  user consented to that site, and the key goes only to it, but a project of the same name created there by someone
  else would draw a key. Accepted for this item (the user chose "the site whose projects include it"); a consent
  step for a switch caused by a bare key is the remedy if it matters, recorded in `Spawned.md`.
- *(C10)* **The live project list is asked at most once at a time.** A process-wide latch keeps repeated pastes
  from stacking requests; a lookup that finds it set reports the answer as unchecked.

- **No Windows-only code is written in this item** (the drop target moved to the follow-up). The
  doctest rig's full target, bucket E and the dual-target build still run only on Windows CI,
  which is the check of record for them; the pure units are built and run on Linux where this
  item is authored (`ninja-test-linux`).
- **What a browser puts in the data object** (formats, allowed effects, no `CF_HDROP` on a link
  drag) is from general knowledge, not from this tree. If a browser did offer `CF_HDROP` for a
  link, the drag would be treated as a file. Manual QA Q1 checks it.
- **`WM_DROPFILES` under a registered target.** Expected to stop; whatever the OS does, a file is
  never delivered twice (`DragAcceptFiles(FALSE)` plus the callback's early return).
- **A drag source that hangs in `GetData`** freezes the UI thread at the drop. Inherent to OLE
  drop targets and already accepted by the attachments plan for files; a browser holds a link in
  memory.
- **One-frame window** between Commit and the end-of-frame site switch in which a new edit could
  be queued for the old site. Same exposure as today's "+ ▾" site pick.
- **The clipboard is converted in full by the backend** before the 64 KiB copy, and the grid's own
  Ctrl+V handler reads it again. Existing behaviour of every paste; not made worse than one extra
  read.
- **First-kick race (existing).** A new pane's first sync may read the views file before the new
  view is persisted and fetch with the previous query; the focus switch re-fetches a frame later
  and the watch matches on the query, so the wrong session is ignored.
- **A look-alike Atlassian site.** Anyone can register `acme-corp.atlassian.net` and invite the
  user's address. The token is not exposed (Atlassian terminates TLS), but after **Add site** the
  user's edits in Jira panes go to that tenant. The consent dialog is the defence: the host on its
  own line beside the first site's, the sentences of B3.1, Cancel on the keyboard.
- **On X11 the drag source chooses the dropped paths.** GLFW strips `file://`, so a web page can
  name any local path in a drop. Today a path is only opened for viewing; a consumer that uploads
  one (the attachments plan's zones) must show it and ask first (`Spawned.md`).
- **A `Links:` view does not remember its site.** Reopened later, it runs on whichever site is
  active (Out of scope; captured in `Spawned.md`).
- **Paste from any window** relies on every text-owning widget reporting `io.WantTextInput`. The
  third-party code editor widget (Plan Docs, the Lua editor) is checked for this at the start of
  S5; if a read-only instance does not report it, that window is excluded from the gesture by
  name and the exclusion is recorded as a deviation.
- **Elevated session or failed registration:** no link drop; paste works.
- **Dual target.** `SmatchetUI.h`, `SmatchetUiSession.h`, `Views.h` and `SyncSessionStats.h`
  compile into the Unreal DX12 library; the new headers include no ImGui, GLFW or Windows header.
- **TU size.** Edits to files already over 1,200 lines (`SmatchetUI.cpp`,
  `SmatchetPreferencesUi.cpp`, `TicketSyncService.cpp`, `SmatchetLocalization.cpp`,
  `Source/Standalone/main.cpp`) are one- to ten-line call sites and table rows; all logic is in
  new TUs.
