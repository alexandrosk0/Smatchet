# 02 · Open dragged or pasted Jira links as a view — Specification

## Goal

When the user drags one or more Jira issue links onto the Smatchet window, or pastes them, a new
view opens showing exactly those issues. When a link points at a Jira site Smatchet is not set up
for, Smatchet offers to add that site as an additional Jira site that reuses the API key the user
already entered, and points the user at the key when it does not work.

The user's request, verbatim: *"When one or more jira links are dragged in the application or
pasted, a new view opens showing the jiras. If the jira isn't in the tracker, setup the jira as
additional if one exists and point to the api key."*

## Priorities

Inherits the quality-pillar baseline. This item's emphasis, highest first:

1. **The user's credentials never leave for a host the user did not approve, and never for a host
   that is not Atlassian's.** Dragged and pasted text is written by someone else (a chat message, an
   e-mail, a web page). A link is enough to *name* a host; it is never enough to *send* anything
   to it. This outranks convenience everywhere below.
2. **Untrusted input is bounded and parsed strictly** (Pillar 3): size, link count, host shape, key
   shape.
3. **The gesture never blocks the UI thread and never loses the user's data** (Pillars 2 and 6).
4. Convenience: as few clicks as the first three allow.

Hard constraints: C++14; no secret is typed into, shown in, or logged from the new surfaces; the
existing grid cell paste and the existing file drops keep working.

## Decisions the user has made

Asked and answered before this spec was drafted (2026-12-11):

| Question | Answer |
|---|---|
| What does "set it up as additional and point to the api key" do? | A confirm dialog asks to add the host as a Jira site that **reuses the existing API key**. Nothing is sent to the new host before the user confirms. If the key is rejected there, the user is sent to Preferences > Tracker on that site's row to enter a different one. |
| What is the "new view"? | A **saved view** in the Views list, opened in a **new grid pane**. |
| When does Ctrl+V open it? | Only when **no text field is active and the grid has no cell selection**. Otherwise Ctrl+V keeps its present meaning (text paste, grid cell paste). Text needs to *contain* a Jira link; it need not be links only. |
| Dragging a link from a browser on Windows? | This item builds the Windows OLE drop target for dragged text and URLs. **Changed 2026-12-11:** another session is building the attachments plan's file drop target (slice S6b, plan lock `att-w3-s6b-drop-target`) in the same files, so the user moved the Windows link drag to a follow-up that widens that target once it has merged. This item delivers paste, the Linux/X11 drop and the text-drop seam the follow-up will feed. |
| Should a bare issue key such as `BLOOP-109` work too? *(asked 2026-12-12, after the first QA pass)* | **Yes**, by paste and through the text-drop seam (the Windows follow-up feeds it; GLFW on X11 delivers no dragged text, B6.8). A bare key has no host, so it opens on a site the user **already has**, the one **whose projects include it** (B6). It counts only for a project that site is **known to have**, so ordinary text such as `UTF-8` or `SHA-256` does nothing. In text that also holds a Jira link, the bare keys **join the site the links chose**. |

## Decisions proposed by the design, signed off

These narrow or complete the answers above. Each came out of the design and its security review.
**Signed off by the user at the pre-implementation gate (2026-12-11):** P1–P4 and P6–P10 as
written; P5 was changed by the user and reads as decided below.

| # | Proposal | Why |
|---|---|---|
| P1 | **Add site** is offered only when the link's host **and the first site's host** are Atlassian Cloud hosts. | A pasted link can name any host. If the first site is a company server, its saved e-mail and token may be a server password; "reusing" it would send that to a third party. |
| P2 | A link never makes Smatchet switch to a known site that would **inherit** the first site's e-mail and token (it has none of its own) unless that site **and the first site** are both Atlassian Cloud hosts. *(Extended at implementation review: the first version covered only a non-Cloud target; a Cloud target inheriting a company server's account is the same leak in the other direction, the one P1 already blocks for unknown sites.)* | An inheriting row is sent the first site's key, so a link would send it somewhere it does not belong. |
| P3 | **Open Preferences** never fills in the add-site box and never creates a row. | A pre-filled box is one Enter away from a row that inherits the key. The dialog shows the host and offers **Copy host** instead. |
| P4 | A gesture that needs to change the active site waits for unsent grid edits to go out, and gives up with a message if they have not after two seconds. | The Jira client reads the saved site per request, so an edit still queued for site A would be written to site B. |
| P5 | Paste opens links from **any window**, as long as no text field is active; when the focused window is a grid pane, that grid must also have no cell selection. *(The design proposed requiring grid focus; the user chose any window.)* | The user's decision. A viewer that owns the keyboard as a text widget (it reports text input) still keeps its own Ctrl+V. |
| P6 | One gesture opens **one site**: the active site if any link is on it, else the first link's site. | Only one Jira site can be active (#2445). |
| P7 | The view's query lists its keys **sorted**, so the same set of links reuses the same view in any order. | Otherwise the same links pasted in another order make a second view. |
| P8 | The message that says what happened appears **when the pane opens**; a second one follows only if Jira returned fewer issues than were asked for. | Waiting for the answer would mean no message for up to 90 s offline. |
| P9 | *(Moves with the Windows follow-up; not built in this item.)* On Windows, a drop of **more than 256 files** at once is refused, and a file list in the pre-Unicode form is refused. | The drop target must read the file list itself; 256 is the limit the attachments plan already set. No current source is known to use the old form. |
| P11 | *(added 2026-12-12)* Bare keys are matched **upper case only**, between the byte sets of B6.1, and a key never counts inside a word, a path or a longer dashed token. | Lower-case or embedded matches would turn ordinary text (`e-mail-12`, `foo/ABC-1`) into opened views. The project check is the second guard, not the first. |
| P12 | *(added 2026-12-12)* A live project list is asked **only** for the active site, online, from a Jira pane, and only for a text of bare keys only. | Prose that mentions `UTF-8` must never cost a request or show a cue; a site the user has not made active is not contacted because of a key. |
| P13 | *(added 2026-12-12)* Limits: 200 bare keys examined (the lookup returns only the asked-for projects, so its answer is bounded by that), a 5 s wait, a 0.3 s cue. | Same order of bounds as the link caps; a lookup that is slow degrades to "could not be checked", never a stall. |
| P10 | A link to a configured site is not followed when **two configured sites share its host and differ only by port**; the dialog offers Open Preferences. | The existing site switch selects by host without the port, so it could pick the wrong one of the two. |

## Terms

- **Jira link** — an `https` URL whose path or query names one issue in a form Smatchet already
  reads: `/browse/KEY-1`, `/issues/KEY-1`, `?selectedIssue=KEY-1`, and the Jira Service Management
  queue and portal forms (the reader is `TrackerParseExplain::ParseIssueReference`). A key has at
  most 64 characters before the dash and at most 10 digits after it.
- **Authority** — the host of a link, lower-cased, with its port when it has one. A link whose
  authority has user-info (`user@`), a `%`, a backslash, a bracket, a non-ASCII byte, an empty
  label or a trailing dot is not a Jira link at all.
- **Jira site** — one entry of `TrackerConfig::JiraBackends`, named by its host. The **first site**
  is entry 0; the others are **additional sites**. One site is **active** at a time, for every Jira
  pane (`ActiveJiraDomain`); two sites side by side is issue #2445 and is not part of this item.
- **Known site** — the link's authority equals exactly one configured site's authority.
- **Atlassian Cloud host** — an authority of the exact shape `<label>.atlassian.net`: one label of
  lower-case ASCII letters, digits and hyphens (not starting `xn--`), then the literal suffix; no
  port.
- **Link gesture** — one drop or one paste that carries at least one Jira link or, since B6, at
  least one bare issue key of a project a configured site is known to have.
- **Bare key** — an upper-case issue key written without a link, `BLOOP-109` (B6.1).
- **Known project** — a project key a configured site is known to have (B6.3).

## Behaviour

### B1. Input

1. **Drop.** Text or a URL dragged from another application and released anywhere over the Smatchet
   window is a candidate link gesture. Supported in this item: the standalone app on Linux/X11
   (GLFW already delivers a dragged URL through the file-drop callback). Windows follows in the
   follow-up (see Out of scope); any host can already hand dropped text to Core through the seam
   this item adds. Not supported: the Unreal plugin (Slate owns drops there) and macOS.
2. **Paste.** Ctrl+V or Shift+Insert is a candidate link gesture when all of these hold: no text
   field (or other widget that takes text input) is active; no modal dialog is open; and, when the
   focused window is a grid pane, that grid has no active cell, no cell range and no selected rows.
   The focused window need not be a grid. Paste works in every host, the Unreal plugin included.
3. A candidate that holds **no** Jira link, no bare key of a known project, and is not a text of
   bare keys only (B6.6, the one case that shows a warning) is not a link gesture and changes
   nothing: a paste does
   what it does today, and a dropped file goes where it goes today (drop zones, then Plan Docs).
   A dropped item that is a URL (it has a `scheme://`) is never treated as a file; with no Jira
   link in it, it is ignored without a message. A dropped item that holds a control character is
   ignored whatever it is.
4. Only the first **64 KiB** of the text (as UTF-8) is read. From it, at most **200 URLs** are
   examined; a URL longer than 8192 bytes is not examined. At most as many distinct issue keys are
   kept as fit a complete query of **511 bytes** (the Views editor's query buffer; about 35 keys).
   Keys are de-duplicated. What was left out is said in the result message (B5), never dropped
   silently.
5. Links that are not Jira links (another tracker, any other URL, a Jira-looking link whose scheme
   is not `https`) are ignored. They are counted in the result message only when the gesture also
   held at least one Jira link.
6. While a link gesture is in progress (its dialog is open, or its view and pane are being made),
   another candidate is refused: a paste does nothing and a dragged text shows the no-drop cursor.

### B2. Which site

1. One gesture opens **one** view on **one** site: the **active** site if any link is on it,
   otherwise the site of the **first** Jira link in the text. Links on other sites are not opened;
   the result message names how many and on which hosts.
2. **Known site, active:** go to B4.
3. **Known site, not active:** Smatchet switches the active site (the same switch the grid's
   "+ ▾" picker and the Views site combo already do, with the same effects on the other Jira
   panes), then goes to B4. The result message says the site changed. Two exceptions:
   - a known site with no e-mail or token of its own is switched to only when it and the first
     site are both Atlassian Cloud hosts; otherwise the dialog of B3 explains and offers
     **Open Preferences** and **Cancel**;
   - a link whose host is configured, but not as exactly one site the link names (another port,
     or listed twice), is not followed; the dialog of B3 explains and offers **Open Preferences**
     and **Cancel**;
   - while grid edits are waiting to be sent, the switch waits for them; if they are still waiting
     after two seconds the gesture ends with a message and changes nothing. Edits already in the
     offline queue do not count: they are bound to their own site and are never replayed to
     another.
4. **Unknown site:** B3.
5. When the Jira tracker has no first site with a domain, e-mail and API token, there is no key to
   reuse: the dialog of B3 offers only **Open Preferences** and **Cancel**.

### B3. Unknown site: consent, then reuse the key

1. A modal dialog shows the host exactly as it will be contacted, on a line of its own, with the
   first site's host beside it for comparison, and asks whether to add it as an additional Jira
   site that signs in with the first site's account and API key. It says that anyone can create an
   Atlassian site, that all Jira panes will switch to this site and edits made there go to it, and
   that the site can be removed in Preferences > Tracker. Buttons: **Add site**,
   **Open Preferences**, **Cancel**. Cancel has the keyboard: Enter and Esc both cancel. **Add
   site** cannot be activated for the first quarter of a second after the dialog appears.
2. **Add site is offered only when the link's host and the first site's host are both Atlassian
   Cloud hosts.** Otherwise the dialog explains that Smatchet does not send the saved API key to a
   site it cannot recognise as Atlassian's, and offers only **Open Preferences** and **Cancel**.
   The user can still add such a site by hand in Preferences > Tracker.
3. Before the user chooses **Add site**, Smatchet makes no tracker call with that host and writes
   nothing about it to the configuration.
4. **Add site** appends the host as an additional site with empty e-mail and token (so it inherits
   the first site's, the existing rule), saves the configuration, makes it the active site and goes
   to B4. No secret is copied, displayed or logged.
5. **Open Preferences** opens Preferences > Tracker. A row that already exists for the host is
   brought into view. Nothing is filled in and no row is created; the dialog offers **Copy host**.
6. **Cancel**, or the dialog being closed any other way, changes nothing: no site, no view, no pane.

### B4. The view and the pane

1. Smatchet creates a saved view in the Jira views list whose query is
   `key in ("K-1", "K-2", …)` over the gesture's keys in sorted order, with the columns, widths and
   sort of the view the focused Jira pane shows (else the Jira views list's current view); it never
   hides parent issues, whatever that view does. Its name
   is generated: `Links: K-1, K-2 +N` (the first two keys as they appeared, then how many more).
   Its id is made unique the way a new view's id already is.
2. If a saved view with exactly that query and the same "hide parent issues" setting (off, as B4.1 makes it) already
   exists, it is reused: no second view is made. A view with that query that hides parents is left alone and a
   new view is made, so an epic pasted with its story is never hidden.
3. The view opens in a **new grid pane** on the Jira tracker, focused. The pane shows the grid's
   normal loading cue until the first answer, and rows it already has in the local cache for those
   keys appear with the normal freshness cue.
4. Offline, or when the fetch fails for a transport reason, the view and pane still exist, show
   whatever is cached, and refresh on reconnect: the existing behaviour of any view.
5. Keys the site does not have, or that the account may not see, simply do not appear (checked
   against Jira Cloud: a `key in (…)` query with a missing key returns the others). When the first
   answer holds fewer issues than were asked for, a message says how many were found; when it holds
   none, the message also points at the site's e-mail and API token in Preferences > Tracker. When
   the site rejects the query itself, a message says so.

### B5. Result messages and the key that does not work

1. Every completed link gesture produces one toast when its pane opens. It states how many issues
   were asked for and on which host; whether a view was reused; whether a site was added or the
   active site changed; and what was left out (other sites, over a cap, not Jira links).
2. When the first fetch of a pane opened by a link gesture is rejected for authentication (HTTP 401
   or 403), Smatchet says so in a dialog that names the host and offers **Open Preferences** (to
   the Tracker tab, that site's row) and **Close**. For a site added in B3 the dialog also says the
   reused key was not accepted there and that the row takes its own e-mail and token. This dialog
   is the "point to the API key" of the request.
3. No message, dialog or log line of this feature contains an e-mail address, any part of a token,
   the pasted or dropped text, or a host that failed the checks.

### B6. Bare issue keys *(added 2026-12-12)*

1. A **bare key** is a project key and a number written without a link, upper case: `BLOOP-109`. It
   counts only when it stands alone: the byte before it is the start of the text, white space or one
   of `( [ { < " ' , ; :`, and the byte after it is the end, white space or one of
   `) ] } > " ' , ; : ! ?`, or a `.` that ends the text or is followed by white space
   (`BLOOP-109.` counts, `BLOOP-109.txt` and `BLOOP-109.5` do not, and a `.` that is the last byte of a cut
   text does not count either). A key inside a word, after a `/` or `.` (`browse/BLOOP-109`,
   `host.BLOOP-109`), followed by more dash-and-letters (`ABC-123-456`) or inside any URL is not a
   bare key; the rest of the white-space-delimited word a URL sits in belongs to the URL. The key shape and caps are those of a link's key (project part 64 bytes, number 10
   digits; the project part must pass the same issue-key check).
2. With **no Jira site configured** a bare key has nothing to open on: the text is read for links
   only, with no lookup and no warning. A bare key names no host, so **nothing in the text can add a site, switch to a host the user has
   not configured, or send anything to a new host**. It opens only on a configured Jira site, and
   the site's account is the one already saved for it. No bare key ever offers **Add site**. B2.3's
   rules for switching to a known site apply unchanged, so the Preferences-only form of the B3 dialog
   (**Open Preferences** / **Cancel**) is still what a key on an inheriting or ambiguous row shows;
   B6.4 avoids choosing such a row when another usable one has the project.
3. **Known project.** A configured site is known to have a bare key's project (the part before the
   dash) when any of these holds, read without blocking the UI thread and without any request
   for the first two: (a) the project list that site's project picker last saved holds it; (b) a
   ticket of that project is in that site's local cache; (c) *the active site only*, and only when
   the tracker is online, the focused pane is a Jira pane, **and the text holds nothing but bare keys
   and separators** (B6.6): the site's live project list holds it (the list is saved for next
   time, like the picker's). So a sentence that merely mentions `UTF-8` is decided from (a) and
   (b) alone and never costs a request. A site other than the active one is never asked. Offline,
   (a) and (b) alone decide.
4. **Which site.** With **no Jira link** in the text: the active site if it is known to have the
   key's project, else the first configured site, in Preferences order, that is **and that a link
   could switch to** (B2.3: not an inheriting non-Cloud row, not an ambiguous host); a row that
   knows the project but could not be switched to is used only when no other row does. Keys that land
   on different sites follow B2.1: one site (the active one if any key is on it), the others
   reported. With **links** in the text: a bare key joins the site B2.1 chose for the links, if
   that site is configured and known to have the key's project; otherwise it is counted as not
   opened and the message says so (B6.6). A bare key is never what chooses an unknown site.
5. Bare keys and link keys share one query: both are de-duplicated together, links first in text
   order and then bare keys in text order, within the same 511-byte query cap. At most 200 bare keys
   are examined; when more are present the result message says only the first 200 were read.
   A key's row is re-checked when the gesture commits (the configuration may have changed during the
   wait): a bare key whose site is no longer exactly one configured site is dropped and counted as
   not opened. It never turns into an **Add site** offer.
6. **Messages.** The result toast of B5.1 also counts bare keys that were left out, with the reason
   in one word: no project known on this site. A text that holds **nothing but bare keys and
   separators** (white space, commas, semicolons, and the brackets, quotes and sentence punctuation that wrap
   or end a key, as in B6.1) and none is known on any site produces one
   warning toast naming the project key of the first (`BLOOP`). When every lookup answered, it
   says no Jira site you use is known to have it and points at opening a view of that project
   once. When the answer could not be had (the tracker is offline and the local data does not
   know it, or the lookup passed its wait), it says the project could not be checked and to try
   again online. Any other text with unknown keys, `UTF-8` in a sentence for instance, produces no
   message and changes nothing.
7. **The wait.** The lookup of B6.3 runs on a worker. The gesture waits for it without blocking a
   frame, and gives up after 5 s (the late answer is still saved, and the message is the "could not
   be checked" one of B6.6). Only a text of bare keys only can ask for a live list, so only it can
   wait long enough to need the cue: once the wait passes 0.3 s with a live list being asked for,
   one toast says the project is being looked up. A second gesture is refused while one waits, as
   in B1.6.
8. **Delivery.** In this item bare keys arrive by paste and through the `PostLinkTextDrop` seam
   (the text-drop seam the Windows follow-up feeds). GLFW on X11 delivers no dragged text, and a
   dropped entry that is not a URL stays a path, as in B1.3, so an X11 drop of the bare words
   `BLOOP-109` is not a bare key.

## Out of scope

- Two Jira sites visible side by side, and therefore one gesture opening links from two sites
  (#2445).
- Links to Plane, GitHub, Linear or any non-Jira tracker.
- Dropping onto the Unreal plugin; dropping on macOS or Wayland.
- Dropping a `.url` / `.webloc` / `.desktop` shortcut **file**.
- Reusing the saved key for a self-hosted Jira host, in any flow started from a link.
- A temporary (unsaved) view kind; pruning old `Links:` views; a view that remembers its site.
- Bare issue keys in lower case (`bloop-109`), keys of a project no configured site is known to have,
  and adding a site from a bare key. *(Bare upper-case keys of a known project are in scope since
  2026-12-12: B6.)*
- **The Windows link drag.** Windows refuses a link dragged from a browser until the window has an
  OLE drop target that accepts text. That target is being built now, for files only, by the
  attachments plan's slice S6b. Widening it to dragged text and URLs (the design's C8) is a
  follow-up to this item, taken up when S6b has merged; it is captured in `Spawned.md`. Until
  then a Windows user pastes.

## Acceptance criteria

Each is checkable; the plan maps each to a test bucket.

- **A1** Pasting text that contains two `https://<first-site>/browse/…` links, with no text field
  active and either a grid pane focused with no selection or another window focused, creates one
  saved view with the
  `key in (…)` query for both keys and opens it in a new focused pane.
- **A2** The same text pasted while a grid cell is active performs today's cell paste and creates
  no view; pasted while a text field is active it is inserted as text and creates no view.
- **A3** Text with no Jira link, no bare key of a known project and not a keys-only text (B6.6)
  changes nothing in either gesture; a dropped file is routed exactly
  as today (to a drop zone that claims it, else to Plan Docs, where a `.md` file opens).
- **A4** A link on an unknown Atlassian Cloud host opens the consent dialog. Before **Add site** no
  tracker call is made with that host as its domain (recorded by the deterministic backend) and the
  configuration is unchanged; after **Add site** the site is saved as an additional site with empty
  e-mail and token, is active, and the view opens.
- **A5** A link whose host is not an Atlassian Cloud host (`https://acme.atlassian.net.evil.example/…`,
  `https://atlassian.net/…`, an IP address, a host with a port, a punycode label) is never offered
  **Add site**; a link whose authority is malformed (`https://acme.atlassian.net@evil.example/…`, a
  trailing dot, a `%` or a backslash in the host) or whose scheme is `http` is not a Jira link; in
  both cases no configuration is written. **Add site** is also not offered when the first site is
  not an Atlassian Cloud host.
- **A6** A gesture with links on two sites opens one view for the site chosen by B2.1 and reports
  the others.
- **A7** Input over the caps (text over 64 KiB, more than 200 URLs, more keys than fit) is cut at the
  cap, opens the view for what fitted, and says what was left out; no input makes the parser hang
  or crash (fuzzed).
- **A8** A second gesture with the same keys, in any order, reuses the existing view.
- **A9** An authentication failure on the first fetch of a link-opened pane shows the dialog of
  B5.2. A run with sentinel credentials in the configuration leaves neither sentinel in the session
  log, and the dialog text holds neither.
- **A10** *(Deferred with the Windows follow-up.)* On Windows, a link dragged from a browser onto
  the standalone window is a link gesture. In this item: text handed to `PostLinkTextDrop` opens
  the view (the seam the follow-up feeds), and the UTF-16 block decoder and effect rules the
  follow-up needs are built and tested.
- **A11** Steady-state frame cost is unchanged with no gesture pending.
- **A12** From a link gesture, **Open Preferences** leaves the add-site box empty and the row count
  unchanged, and a known self-hosted site with empty credentials is not switched to.
- **A13** With grid edits waiting to be sent, a gesture that would change the active site does not
  switch before they are sent.
- **A14** *(B6)* Pasting `BLOOP-109`, with no text field active and no grid selection, where the active
  site's local cache holds a `BLOOP` ticket, creates one saved view whose query is
  `key in ("BLOOP-109")` and opens it in a new pane; the toast names the key count and the site's host.
  The same holds offline, for a project known from the saved project list, and when the text
  arrives through the text-drop seam.
- **A15** *(B6)* `Fixed UTF-8 handling, see SHA-256 and COVID-19.` pasted, where no site is known to have
  `UTF`, `SHA` or `COVID`, opens nothing and shows no message; `FOO-1` alone, unknown on every
  site, opens nothing and shows the warning of B6.6.
- **A16** *(B6)* No bare key makes a tracker call to a host that is not already configured, writes
  the configuration or offers **Add site**, including when the configuration changes while the
  gesture waits (recorded by the deterministic backend and a configuration compare).
- **A17** *(B6)* In text that holds a link and bare keys, a bare key of a project the chosen site is known
  to have joins that site's single view; one the chosen site is not known to have is counted
  as not opened. A bare key never picks the site.
- **A18** *(B6)* A bare key whose project only a configured, non-active site is known to have switches to
  that site by the same rules as a link (a site that would inherit the first site's account is
  not switched to unless both are Atlassian Cloud hosts); when a later configured site that has
  its own account also has the project, that one is chosen instead (B6.4).
- **A19** *(B6)* The bare-key scan is bounded and linear (fuzzed): 200 keys examined, a key touching the
  cut of a truncated text dropped, no input makes it hang or crash.
- **A20** *(B6)* The lookup never reads a database or sends a request on the UI thread; a lookup that has
  not answered after 5 s ends the gesture without a stalled frame, with the "could not be checked"
  message when the text was keys only and no message otherwise; the "looking up" toast shows only
  for a keys-only text with a live list being asked for, never for a sentence.

## Open questions handed to design

Answered in `2-design.md` § Answers to the spec's open questions.

1. How the pane opened by a gesture learns that its first fetch failed for authentication: today a
   pane's last-session stats carry an error string and a transient flag, not the error kind.
2. How Preferences is opened on the Tracker tab at a given site row.
3. Whether the drop target accepts a drop while a modal is open (refuse at `DragOver`, or accept and
   ignore).
4. Whether the Linux/X11 path needs any host change, or the existing file-drop callback already
   delivers the URL.
5. Where the new pure parser lives so that the paste path, the drop path and the tests share it.
