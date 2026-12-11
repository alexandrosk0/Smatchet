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
existing grid cell paste and the existing file drops keep working unchanged.

## Decisions the user has made

Asked and answered before this spec was drafted (2026-12-11):

| Question | Answer |
|---|---|
| What does "set it up as additional and point to the api key" do? | A confirm dialog asks to add the host as a Jira site that **reuses the existing API key**. Nothing is sent to the new host before the user confirms. If the key is rejected there, the user is sent to Preferences > Tracker on that site's row to enter a different one. |
| What is the "new view"? | A **saved view** in the Views list, opened in a **new grid pane**. |
| When does Ctrl+V open it? | Only when **no text field is active and the grid has no cell selection**. Otherwise Ctrl+V keeps its present meaning (text paste, grid cell paste). Text needs to *contain* a Jira link; it need not be links only. |
| Dragging a link from a browser on Windows? | This item builds the Windows OLE drop target for dragged text and URLs. |

## Terms

- **Jira link** — an `https` URL whose path or query names one issue in a form Smatchet already
  reads: `/browse/KEY-1`, `/issues/KEY-1`, `?selectedIssue=KEY-1`, and the Jira Service Management
  queue and portal forms. The existing reader is `TrackerParseExplain::ParseIssueReference`.
- **Jira site** — one entry of `TrackerConfig::JiraBackends`, named by its host. The **first site**
  is entry 0; the others are **additional sites**. One site is **active** at a time, for every Jira
  pane (`ActiveJiraDomain`); two sites side by side is issue #2445 and is not part of this item.
- **Known site** — a Jira link's host equals a configured site's host
  (`jira_backends::HostsMatch`).
- **Atlassian Cloud host** — a host of the exact shape `<label>.atlassian.net`: lower-case ASCII
  letters, digits and hyphens in one label, then the literal suffix; no port, no user-info, no IP
  address, no non-ASCII or punycode label.
- **Link gesture** — one drop or one paste that carries at least one Jira link.

## Behaviour

### B1. Input

1. **Drop.** Text or a URL dragged from another application and released anywhere over the Smatchet
   window is a candidate link gesture. Supported hosts for the drop itself: the standalone app on
   Windows (new OLE text drop) and on Linux/X11 (GLFW already delivers a dragged URL through the
   file-drop callback). Not supported in this item: the Unreal plugin (Slate owns drops there) and
   macOS.
2. **Paste.** Ctrl+V or Shift+Insert is a candidate link gesture when all of these hold: no text
   field is active; no modal dialog is open; the focused grid has no active cell, no cell range and
   no selected rows. Paste works in every host, the Unreal plugin included.
3. A candidate that holds **no** Jira link is not a link gesture and changes nothing: a paste does
   what it does today, and a dropped file goes where it goes today (drop zones, then Plan Docs).
   A dropped text with no Jira link is ignored without a message.
4. Only the first **64 KiB** of the text is read. From it, at most **200 URLs** are examined, and at
   most as many distinct issue keys are kept as fit the view's query in **511 bytes** (the Views
   editor's query buffer; about 35 keys). Keys are de-duplicated and kept in first-seen order.
   What was left out is said in the result message (B5), never dropped silently.
5. Links that are not Jira links (another tracker, any other URL), and Jira-looking links whose
   scheme is not `https`, are ignored. They are counted in the result message only when the gesture
   also held at least one Jira link.

### B2. Which site

1. Each Jira link belongs to the site named by its host. One gesture opens **one** view on **one**
   site, because only one site can be active:
   - if any link is on the **active** site, that site wins;
   - otherwise the site of the **first** Jira link in the text wins.
   Links on other sites are not opened; the result message names how many and on which hosts, so
   the user can paste them again by themselves.
2. **Known site, active:** go to B4.
3. **Known site, not active:** Smatchet switches the active site (the same switch the grid's
   "+ ▾" picker and the Views site combo already do, with the same effects on the other Jira
   panes), then goes to B4. The result message says the site changed.
4. **Unknown site:** B3.
5. When the Jira tracker has no first site at all (no domain, e-mail and API token saved), there is
   no key to reuse: the dialog of B3 offers only **Open Preferences** and **Cancel**.

### B3. Unknown site: consent, then reuse the key

1. A modal dialog names the host exactly as it will be contacted and asks whether to add it as an
   additional Jira site using the account and API key of the first site. Buttons: **Add site**,
   **Open Preferences**, **Cancel**. Cancel is the safe default (Esc, and the focused button).
2. **Add site is offered only for an Atlassian Cloud host.** For any other host (a self-hosted Jira,
   or anything that merely looks like one) the dialog explains that Smatchet does not send the
   saved API key to a site it cannot recognise as Atlassian's, and offers only **Open Preferences**
   and **Cancel**. The user can still add such a site by hand in Preferences > Tracker, with
   credentials they type there.
3. Before the user chooses **Add site**, Smatchet sends nothing to the host: no probe, no DNS
   lookup made for it, no icon fetch.
4. **Add site** appends the host as an additional site with empty e-mail and token (so it inherits
   the first site's, the existing rule), saves the configuration, makes it the active site and goes
   to B4. No secret is copied, displayed or logged.
5. **Open Preferences** opens Preferences > Tracker. Where the site already exists the row for it
   is the one brought into view.
6. **Cancel** changes nothing: no site, no view, no pane.
7. A second link gesture while this dialog is open is ignored (the dialog is modal; B1.2 already
   excludes paste, and a drop is refused the same way).

### B4. The view and the pane

1. Smatchet creates a saved view in the Jira views list whose query is
   `key in ("K-1", "K-2", …)` over the gesture's keys, with the columns, widths and sort of the
   view the focused Jira pane shows (else the Jira default view). Its name is generated:
   `Links: K-1, K-2 +N` (the first two keys, then how many more), made unique the way new views
   already are.
2. If a saved view with exactly that query already exists, it is reused: no second view is made.
3. The view opens in a **new grid pane** on the Jira tracker, focused. The pane shows the grid's
   normal loading cue until the first answer, and rows it already has in the local cache for those
   keys appear with the normal freshness cue.
4. Offline, or when the fetch fails for a transport reason, the view and pane still exist, show
   whatever is cached, and refresh on reconnect: the existing behaviour of any view.
5. Keys the site does not have, or that the account may not see, simply do not appear. The result
   message (B5) says how many of the asked-for issues were found once the first answer is in.

### B5. Result messages and the key that does not work

1. Every completed link gesture ends in one toast that states what happened: how many issues were
   opened and on which host; whether the active site changed; what was left out (other sites, over
   the cap, not Jira).
2. When the first fetch of a pane opened by a link gesture is rejected for authentication (HTTP 401
   or 403), Smatchet says so in a dialog that names the host and offers **Open Preferences** (to
   the Tracker tab, that site's row) and **Close**. For a site added in B3 the dialog also says the
   reused key was not accepted there and that the row takes its own e-mail and token. This dialog
   is the "point to the API key" of the request.
3. Neither message ever contains an e-mail address or any part of a token.

## Out of scope

- Two Jira sites visible side by side, and therefore one gesture opening links from two sites
  (#2445).
- Links to Plane, GitHub, Linear or any non-Jira tracker.
- Dropping onto the Unreal plugin; dropping on macOS.
- Dropping a `.url` / `.webloc` / `.desktop` shortcut **file**.
- Reusing the saved key for a self-hosted Jira host, in any flow started from a link.
- A temporary (unsaved) view kind; pruning old `Links:` views.
- Bare issue keys with no URL (`PROJ-12` typed or pasted): the grid's search box already jumps to a
  key.
- New file-drop behaviour. A window with a registered OLE drop target no longer receives
  `WM_DROPFILES`, so the drop target this item registers must itself hand dropped files to the
  existing file-drop seam: every file drop that works today keeps working, with the same result.
  The seam's file contract is the one plan `input-ux-w3-attachments-drop-paste` already wrote for
  its slice S6b (contract 20); this item implements that contract's registration and drop, and S6b
  keeps whatever it does not need here (the design says exactly what is left for it).

## Acceptance criteria

Each is checkable; the plan maps each to a test bucket.

- **A1** Pasting text that contains two `https://<first-site>/browse/…` links, with no text field
  active and no grid selection, creates one saved view with the `key in (…)` query for both keys and
  opens it in a new focused pane.
- **A2** The same text pasted while a grid cell is active performs today's cell paste and creates
  no view; pasted while a text field is active it is inserted as text and creates no view.
- **A3** Text with no Jira link changes nothing in either gesture; a dropped `.md` file still opens
  in Plan Docs and a file dropped on an attachment zone is still staged.
- **A4** A link on an unknown Atlassian Cloud host opens the consent dialog; no request reaches that
  host before **Add site**; after **Add site** the site is saved as an additional site with empty
  e-mail and token, is active, and the view opens.
- **A5** A link on an unknown host that is not an Atlassian Cloud host (including
  `https://acme.atlassian.net@evil.example/browse/X-1`, `https://acme.atlassian.net.evil.example/…`,
  `https://atlassian.net/…`, an IP address, a host with a port, a punycode label, and `http://…`)
  is never offered **Add site**, and no configuration is written for it.
- **A6** A gesture with links on two sites opens one view for the site chosen by B2.1 and reports
  the others.
- **A7** Input over the caps (text over 64 KiB, more than 200 URLs, more keys than fit) is cut at the
  cap, opens the view for what fitted, and says what was left out; no input makes the app hang or
  crash (fuzzed).
- **A8** A second gesture with the same keys reuses the existing view.
- **A9** An authentication failure on the first fetch of a link-opened pane shows the dialog of
  B5.2; no e-mail or token text appears in any dialog, toast or log line of this feature.
- **A10** On Windows, a link dragged from a browser onto the standalone window is a link gesture
  (manual QA; the drop target's parsing and limits are unit-tested through its data-object seam).
- **A11** Steady-state frame cost is unchanged with no gesture pending (one flag read per frame).

## Open questions handed to design

1. How the pane opened by a gesture learns that its first fetch failed for authentication: today a
   pane's last-session stats carry an error string and a transient flag, not the error kind.
2. How Preferences is opened on the Tracker tab at a given site row.
3. Whether the drop target accepts a drop while a modal is open (refuse at `DragOver`, or accept and
   ignore).
4. Whether the Linux/X11 path needs any host change, or the existing file-drop callback already
   delivers the URL (to be proved by a spike, not assumed).
5. Where the new pure parser lives so that the paste path, the drop path and the tests share it.
