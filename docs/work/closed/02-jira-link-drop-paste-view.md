# 02-jira-link-drop-paste-view — closed

> Status: Closed (2026-12-14)

**Item:** user-gated feature — *"When one or more Jira links are dragged in the application or pasted, a
new view opens showing the Jiras. If the Jira isn't in the tracker, set the Jira up as additional if one
exists and point to the API key."* Extended on 2026-12-12 to **bare issue keys** (`BLOOP-109`).
**Shipped in:** PR #2719 (branch `claude/jira-link-drop-paste-view`, last code head `01bc315`).
The spec / design / plan used labels (`B1–B6`, `A1–A20`, `P1–P13`, `C1–C10`, `S1–S9`) that source comments
and tests still cite. The sections below carry the decisions behind the ones that matter (`P`-numbers by
name, `B6`/`C10` bare keys, `C8` Windows follow-up); the full text of every label is in git history (the
folder `docs/work/items/02-jira-link-drop-paste-view/` at the commit before this close).

## Shipped

**Behaviour.** Ctrl+V with Jira issue links on the clipboard, from any window with no active text field and
(in a grid pane) no selected cell, or a link dropped on the standalone window under X11, opens a saved
`Links: …` view (one query, keys sorted, `HideParents` off) in a **new grid pane**, on the site the links
name, and says what happened in one toast (count, host, links left out, truncation). A link to a Jira site
Smatchet is not set up for opens a consent dialog: **Add site** appends the host as an additional Jira site
that reuses the first site's API key; if Jira then rejects the key (`TrackerErrorKind::Auth`) or finds none
of the issues, the toast or dialog sends the user to Preferences > Tracker on that site's row. Bare keys
(`BLOOP-109`) open on a site the user already has whose projects include the key's project, and never add a
site.

**Units** (all C++14, no ImGui/GLFW/Windows in Core headers):
- `Tracker/JiraLinkGesturePure.{h,cpp}` (`jira_links`): the strict authority/URL grammar, `ParseLinkText`,
  `PlanGesture`, the site decision table (`DecideKnownSite`, `KnownSiteVerdict`, `ChooseSiteAuthority`),
  `ResolveBareKeys`, and the bare-key scanner. Linear scan, no regex, fixed caps.
- `DroppedTextPure.{h,cpp}` (`droptext`): `SplitDroppedEntries` (X11 entries → files or link text, re-encoding
  token-breaking bytes via `Tracker/UrlTokenBreakPure.h`), `ChooseDropKind`, `ChooseDropEffect`,
  `DecodeUtf16TextBlock` (built and tested for the Windows follow-up).
- `KnownJiraProjects.{h,cpp}` (Core root, worker-only): which configured site knows which project, from the
  saved project list, the project part of cached ticket ids, and (active site, online, keys-only text) one
  live `LoadProjectList`. `AppController::SyncCacheShared()` is its only `AppController` addition.
- `Ui/SmatchetLinkGesture.h` (the text slot and seam `PostLinkTextDrop`), `Ui/LinkGestureSession.h` (session
  data and pure predicates: `StepProjectWait`, `ProjectCueDue`, `ChooseBareKeyWarning`),
  `SmatchetLinkGestureUi.cpp` (the stage machine: paste hook → plan → edit-drain → consent → commit →
  `AwaitProjects` for keys → result toast; two dialogs), `SmatchetViewsDashboardUi_LinkView.cpp`,
  `SmatchetGridPaneWindows.cpp` (site-switch guard, first-fetch watches, `startLinkGestureProjectLookup`),
  Preferences helpers (`OpenPreferencesAtJiraSite`, a one-shot row reveal), EN/FR `link_gesture.*` strings.
- `Views::AddOrFindInBucket` / `FindReusableView` (reuse only on equal `Jql` and `HideParents`);
  `SyncSessionStats` carries the fetch error kind (`sync::KindOfFetchError`); `AppController::
  SeedNewPaneOwnedTicketIds` seeds a link-opened pane with the gesture's keys and resets the context a closed
  pane left on a recycled id.
- Fixes found on the way: `JiraClient::ListProjectsTyped` keyed its in-memory list by neither site nor account
  (now `NormalizeBaseUrl(Domain) + '\n' + lower(Email)`; predates this item); a pane-cache seed dropped by the
  focus-switch sync of the same site.

**Verification.** Doctests (`JiraLinkGesturePure`, `DroppedTextPure`, `LinkGestureSession`, `KnownJiraProjects`
fakes and real-cache cases, `JiraClientHttp`, `ViewsAddOrFindInBucket`, pane-seed cases), two libFuzzer targets
(`fuzz_jira_link_gesture`, `fuzz_dropped_text`), bucket-E group `JiraLinkGesture` (38 cases, run once per
fixture: `link-gesture-basic`, `-auth-reject`, `-hold`, with a sentinel scan proving no credential reaches any
log) via `scripts/dev/test-ui-jira-link-gesture.sh`, perf-map rule, keyboard guide and `docs/CONTEXT.md` terms
(*link gesture*, *additional Jira site*, *bare key*, *known project*). CI settled green on `01bc315` except the
plan-lock gate and the aggregate that mirrors it (the PR waited for #2710 and #2731 to release their locks).

**Manual QA (user, 2026-12-14, Windows 11, commit `01bc315`): sign-off yes.** Paste 1–5 and the text-field
check passed (including three bare keys in one paste, the French wording, a view for only the user's site
with one left-out link, a new pane from the Views window, and offline: cached row, freshness cue, "TRACKER
OFFLINE" marker, UI responsive). The sheet's separate **Bare keys 1–4** were not reported one by one:
Paste 2 covered three bare keys online and Paste 5 a cached bare-key row offline; the never-opened-project
live lookup, the `UTF-8` / `SHA-256` sentence, `NOPE-1` and the offline bare key as written are untested by
hand (the bucket-E cases cover each against the fixture). **Not run:** Second site 1–4 (the user skipped
them), Linux drag, Unreal plugin. The open manual checks and the plan probes they settle (9: X11 delivers a
link as an `https://` entry; 10: the paste hook under the Unreal host; 12: a Cloud site's answer to the
first key for an account with no access) are tracked in
`docs/self-improvement/categories/test/2026-12-14-jira-link-gesture-manual-qa-residue.md`. Nothing on the
sheet was marked durable and no standing QA checklist exists, so no step drained.

**Not built here:** the Windows OLE link drag, the standalone host wiring, the attachments-plan edit
([DEF-02](03-windows-link-drag.md)).

## Key decisions & reasons

**User decisions (2026-12-11/12).** Add-site reuses the existing key behind a confirm dialog and sends
nothing to the new host before consent; the view is a saved view in a new pane; paste works from **any
window** outside a text field (user changed P5; a text-owning widget that reports `io.WantTextInput`,
including the read-only code viewer, keeps its own Ctrl+V — checked in `TextEditor::HandleKeyboardInputs`);
the Windows drag moved to a follow-up after the attachments plan's S6b target merges (plan lock
`att-w3-s6b-drop-target`); bare keys count **only for a project a configured site is known to have**, open on
the site whose projects include them, and **join the site the links chose** in mixed text.

**Trust model (links and keys are untrusted input).**
- One strict authority function decides every link-derived host; `https` only; Cloud is exactly
  `<label>.atlassian.net`; known sites match on full authority and ambiguity is refused. Caps: 64 KiB text,
  200 URLs, 8192-byte token, 64+10-byte key, 511-char query. Keys enter the JQL only via `QuoteLiteral` after
  `LooksLikeProjectIssueKey`; the view name is built from validated keys and integers only.
- **P1** Add site only when the host *and the first site* are Cloud (a company server's saved credentials
  may be a password); **P2** a link never switches to a known row that would inherit the first site's account
  unless both are Cloud; **P3** Open Preferences never pre-fills the add box or creates a row (a pre-filled
  box is one Enter from a credential-inheriting row; the dialog shows the host and offers Copy host);
  **P10** two configured sites that differ only by port → the link is not followed (`AmbiguousSite`).
- Consent dialog: keyboard starts on Cancel, Enter and Esc cancel, **Add site** arms after 250 ms, a second
  gesture is refused while it is up, consent is bound to the exact host (an offer for another host asks
  again), and the first-site-is-Cloud rule is re-checked at Commit. Auth is detected by
  `TrackerErrorKind::Auth`, never by text; logs and toasts never carry a secret.
- **P4 / site-switch guard:** the Jira client reads the saved site per request, so a switch waits (2.0 s on
  the clock, not frames) for unsent grid edits, an issue create being sent and a parked bulk confirm, and
  re-checks immediately before switching (`dropUnsafeLinkGestureSwitch`); offline-queue rows are namespaced
  by site key and need no wait. A comment, transition or upload in flight has no flag — see #2734.
- **No new command:** bucket E drives paste through the clipboard and drops through the seam; a
  `links.open --text` command would feed untrusted text into a consent flow from automation.
- **X11:** GLFW strips `file://` and percent-decodes, so a `scheme://` entry is never a file, control bytes
  skip an entry, and token-breaking bytes are re-encoded before the budget check; a drag source can name any
  local path ([DEF-06](../DEFERRED.md) before any consumer uploads one).

**Behaviour rules worth keeping.** **P6** one gesture opens one site (the active site if any link is on
it, else the first link's); **P7** keys sorted so the same set reuses the same view; **P8** the result toast
shows when the pane opens, a second only if Jira returned fewer issues than asked (a first-fetch watch with
a bounded count, `kMaxWatches = 4`, deliberately not extended); `HideParents` off in the new view; first-fetch
outcomes: `key in (…)` with a missing key returns the others without an error (probed against Jira Cloud),
a site that rejects the query gives `QueryRejected`, an empty answer points at the site's e-mail and token.
Offline-first (Pillar 6): the pane opens on cached rows of exactly the gesture's keys with the freshness cue
and no first-fetch report; a new `Links:` pane takes no whole-site cold-start seed.

**Bare keys (B6/C10).**
- Scanner: upper case only, `[A-Z][A-Z0-9_]*-[0-9]+` standing alone between fixed boundary byte sets; never
  inside a word, path or longer dashed token; the rest of a URL's whitespace-delimited word is closed to keys;
  a key touching a text cut, or a cut-final `.`, is dropped; at most 200 keys (`BareKeyCapHit` is reported).
  Brackets, quotes and sentence punctuation count as separators, so `UTF-8.` alone is a keys-only text (round-3
  R3: documents corrected to match the code).
- A key's site is always a **configured row's authority** (`JiraLink::FromBareKey`); `PlanGesture` drops
  bare-key rows whose authority is no longer a configured row, so a key can never become an Add-site offer or
  name a new host. Resolution: active site if it knows the project, else the first row a link could switch to
  (`KnownSiteVerdict`), else the first knowing row; with links, only the chosen site; unplaced keys are counted
  ("not opened").
- Project knowledge is read on a worker: saved list → cached ticket ids → (**P12**) a live list only for the
  **active** site, **online**, a **keys-only** text. Guards on the live list: the live Domain's authority and
  the focused pane's cache key both name the active row and `ConfigManager::Load()` still does on the worker;
  a process-wide single-flight latch; a failed live list is always "could not be checked", never "not known".
  Prose like `UTF-8` / `SHA-256` costs no request and shows no cue.
- **P13 limits:** 200 keys, 5 s wait, 0.3 s "looking up" cue; a slow lookup degrades to the "could not be
  checked" warning, never a stall. Warnings `keys_unknown_project` / `keys_unchecked_project` appear only for
  keys-only text; result clause `keys_not_opened`; a Commit re-plan that drops every bare-key row ends with a
  warning; no Jira site configured → bare keys ignored.
- The reader is a Core-root unit, not an `AppController` method, so the `AppController.h` fan-in set does not
  grow. Paste and the text-drop seam carry keys; X11 delivers no dragged text and a non-URL entry stays a path.
  P11–P13 were proposed by the author and confirmed by the user's QA sign-off.
- **Accepted residual:** a bare key can switch to an earlier-added additional site with no dialog when only
  that site is known to have the project ([IDEA-01](../IDEAS.md)).

**Windows follow-up design (C8, for [DEF-02](03-windows-link-drag.md)).** `Win32FileDropTarget` (an `IDropTarget`
with `std::make_unique` ownership, `Release` never deletes, revoke before window destruction, release
without deleting if OLE still holds it) gains sink members `Text(std::string, bool truncatedAtSource)`,
`Blocked()` (Core is inside a frame) and `TextBlocked()` (modal open / gesture in progress), wired in the
standalone host to `ui::PostLinkTextDrop`, `!ui::OsDropAcceptable()`, `!ui::LinkTextDropAcceptable()`.
`DragEnter` asks `QueryGetData` for `CF_HDROP`, then `UniformResourceLocatorW`, then `CF_UNICODETEXT` and
caches the kind (`GetData` never at hover); effect copy, else link, **never move**; one `GetData` at drop under
an RAII `STGMEDIUM`, `TYMED_HGLOBAL` and a non-null handle required, a bounded unaligned-safe read, strict
UTF-16, 65,536 units read and UTF-8 cut at 64 KiB; `CF_TEXT`, ANSI URL, `HTML Format` and
`FileGroupDescriptorW` never read; every method checks the registering thread; install declines when the
process is elevated; OLE-callback modal checks read a cached flag, not ImGui. `Win32PickFiles.cpp`'s
`needUninit = SUCCEEDED(coinit)` is required once OLE initialises the UI thread. The follow-up also carries P9 (refuse a drop of more than 256 files and
the pre-Unicode `DROPFILES` form) and a QA step that a browser link drag offers no `CF_HDROP`.

**Review conclusions (binding dispositions).**
- *Pre round 1* (13 findings, all `fix`): probed Jira's answer to missing keys (above); no attachment drop
  zones exist in the tree (A3 reworded: routed as today, E case with a test-registered zone); the edit-drain
  bound is 2.0 s; `HideParents` forced off; the added second toast, row reveal and Copy host got E cases; QA
  trimmed to what a test cannot do; a hold on the fixture's `updateIssueFields`; on a PR split the Windows
  parts ride with PR B; `AmbiguousSite` became P10; the Preferences-only dialog keeps the keyboard on Cancel.
- *Pre round 2* (bare keys; opus 11, sonnet 10, all `fix`): the live list only for the active site and only
  for keys-only text; `FromBareKey` + `BareKeysDropped` so a re-plan never offers Add site; reader moved to a
  Core-root unit; `KnownSiteVerdict`; paste and the seam only (B6.8); the warning's second wording ("could
  not be checked") on timeout or offline; P11–P13 added.
- *Post round 1* (`fix`): a URL touching a text cut is dropped but no longer counted as "not a Jira link";
  `SplitDroppedEntries` keeps one byte of the cap and ends a cut text with a newline so the last whole link is
  kept; the code-editor check recorded. *Round 2:* nothing actionable.
- *Post round 3* (S9): failed live list → unchecked (`fix`); the real-cache worker test was added and the
  stage-level test **deferred** ([BL-01](../BACKLOG.md)); separator-set wording corrected (`accept`);
  `ListProjectsTyped` loading config per call — no change (cached under a mutex, only worker callers);
  the accepted residual recorded as an idea.
- *Security review* (S5, S9) fixes: `SiteRow::IsCloud` removed (the unit decides from the authority);
  P2 extended to Cloud targets; positional Jira-route check; control-byte entries skipped always; the switch
  guard widened and re-checked before the switch; "open on the active site" checks the live domain, not the
  saved one; the live-list authority/cache-key/single-flight guards and the site-keyed project cache.
  *Code review* fixes: two offline bucket-E cases, positional route check, dialog draw order and the mobile
  layout closing a stranded modal, `KindOfFetchError`.
- *CodeRabbit (2026-12-14):* decoded spaces in X11 URLs — fixed (token-break re-encoding); keep pending
  first-fetch watches — not applied (the `kMaxWatches` bound is deliberate); guard edits until the switch —
  already closed in code, design text corrected; reuse a view that hides parents — fixed. All four threads
  resolved.
- *Panel limit:* both review legs of every round ran on the authoring harness (`claude`); no other harness
  was installed, so no independent score exists (presence-only acks).

**Tests not written (recorded):** the stage-level `StepProjects`/`FinishProjects` test and bucket-E cases for
the 5 s wait and the live list ([BL-01](../BACKLOG.md)); five older bucket-E cases ([BL-02](../BACKLOG.md));
the two older fixtures lack a field catalog ([BL-03](../BACKLOG.md)). Plan-lock overlaps were additions only
(`FakeTrackerClient.h`, `JiraFakeTrackerFixture.{h,cpp}`, `SmatchetLocalization.cpp`,
`SmatchetPreferencesUi_detail.h`, `docs/guides/keyboard-shortcuts.md`, `scripts/dev/perf-scenario-map.json`);
no plan lock was held for this item (pushing `refs/locks/*` is refused from these sessions) and the push
override was user-approved.

**QA environment note.** A configure that reuses a shared FetchContent cache fails when the cache lacks the
pinned httplib commit; the manual QA used a worktree-local cache.

## Spawned work

- Deferred: [DEF-02](03-windows-link-drag.md) Windows OLE link drag; [DEF-03](../DEFERRED.md) a `Links:` view that
  remembers its site; [DEF-04](../DEFERRED.md) `.url` / `.webloc` / `.desktop` shortcut files;
  [DEF-05](../DEFERRED.md) in-process `DoDragDrop` source for the Windows UI lane;
  [DEF-06](../DEFERRED.md) a drop consumer that uploads a path must show it and ask first.
- Backlog: [BL-01](../BACKLOG.md) bare-key stage test and bucket-E waits; [BL-02](../BACKLOG.md) five
  unwritten bucket-E cases; [BL-03](../BACKLOG.md) field catalog for the two older fixtures.
- Ideas: [IDEA-01](../IDEAS.md) consent for a bare-key site switch; [IDEA-02](../IDEAS.md) live list for a
  non-active site; [IDEA-03](../IDEAS.md) prune or cap `Links:` views; [IDEA-04](../IDEAS.md) ask before
  switching to an additional site without its own account; [IDEA-05](../IDEAS.md) shared sentinel-scan helper;
  [IDEA-06](../IDEAS.md) lint for the add-site buffer; [IDEA-07](../IDEAS.md) one shared authority parser;
  [IDEA-08](../IDEAS.md) focus the existing pane on a repeated paste; [IDEA-09](../IDEAS.md) say sooner when
  an offline first fetch fails.
- Bugs (GitHub Issues): #2733 a new pane on a recycled pane id starts with the closed pane's rows (the "+"
  caret and `pane.add` do not reset the leftover context); #2734 an active-Jira-site switch redirects tracker
  writes still being sent (comment, transition, upload have no in-flight flag).
