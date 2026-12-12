# 02-jira-link-drop-paste-view — Spawned work

Ungated capture sheet; drained into the ledgers at close. No canonical ids here.

## Deferred

- **Windows link drag through the OLE drop target** — widen the attachments plan's S6b target
  (`Win32FileDropTarget`) to accept `UniformResourceLocatorW` / `CF_UNICODETEXT`, add the `Text`,
  `Blocked` and `TextBlocked` sink members, connect the standalone host sink to
  `ui::PostLinkTextDrop` / `OsDropAcceptable` / `LinkTextDropAcceptable`, with the Windows unit
  tests, the `Windows drag` QA scenario and acceptance A10. Design: `2-design.md` C8; plan rows
  marked *(follow-up)*. **Trigger:** S6b (plan lock `att-w3-s6b-drop-target`) has merged.
  Source: user decision 2026-12-11 after the lock overlap was found.
- **A `Links:` view that remembers its Jira site** — reopened later it runs on whichever site is
  active. Trigger: #2445 (panes on two Jira sites) is taken up. Source: design § Risks.
- **Reading dropped `.url` / `.webloc` / `.desktop` shortcut files as links.** Trigger: a user asks.
  Source: spec Out of scope.
- **An in-process `DoDragDrop` source for the Windows UI test lane**, so a real OLE drag is
  automatable. Trigger: the Windows follow-up above. Source: plan § Verification, manual residue.

- **A drop consumer that uploads a dropped path must show it and ask first** — on X11 the drag source
  chooses the paths (a web page can name any local file), and on Windows a UNC path can leak NTLM
  credentials when opened. Trigger: the attachments plan's drop zones (S7a/S7b) land. Source:
  security review of S4.

## Backlog

- **A session-level test of the bare-key stage, and bucket-E cases for its waits.** `StepProjects` / `FinishProjects` (a timeout, a late `Done`, the "looking up" cue, the could-not-check wording) are tested only through their pure helpers; the fixture backend answers at once, so no bucket-E case reaches the 5 s deadline or the live project list. A test seam that hands the stage a job it controls, and a fixture hold on the project list, would cover them. Source: post-implementation review round 3; plan § Deviations.

- **Five bucket-E cases of the plan's § Verification are not written:**
  `Paste_InCodeViewer_KeepsViewerPaste_NoView`, `Drop_FileOverTestZone_ZoneClaims`,
  `QueryRejectedOnFirstFetch_Toasts`, `OpenPreferences_KnownHost_RevealsRow`,
  `AddSite_WithPreferencesOpen_RowSurvivesSave`. Source: S5 implementation.
- **`link-gesture-basic.json` and `link-gesture-auth-reject.json` script no field catalog**, so their
  bucket-E cases run under a catalog Error banner with a read-only grid. Give them the catalog the
  hold fixture now has, and re-check the cases. Source: first bucket-E run of S5.

## Ideas

- **A bare key that would switch the active site could ask first.** Today a key whose project only an additional site (added earlier from a link, inheriting the first site's account) is known to have switches to that site with no dialog, as a link to it would. A key carries less intent than a link, and a project of the same name created by someone else on that site would draw it. A consent step for a switch caused by a bare key, or ranking rows with their own account first, would close it. Source: security review of S9; plan § Deviations.
- **Live project list for a non-active site.** A bare key whose project only a non-active site has, and that site has never been opened or listed, is "not known"; asking that site's list needs a Jira client bound to a site (#2445). Source: spec B6.3.

- **Prune or cap auto-created `Links:` views.** Source: threat model open question.
- **Ask before a link switches to an additional site that has no account of its own** (a lighter
  "Switch to X?" prompt), at least for sites a gesture added. Today the first consent covers later
  links to that host, per P2. Source: security review of S5.
- **A shared sentinel-scan helper in `scripts/dev/lib/ui-test-driver.sh`** (clear text, base64 form,
  child marker, debug level) for every bucket-E driver that seeds credentials. Source: security
  review of S5.
- **A lint that fails when the Preferences add-site buffer (`extraJiraAddDomainBuf`,
  `extraJiraRows`) is written outside the Preferences TUs.** Source: security critique.
- **One strict authority parser shared with the field-icon origin check** (`ParseHttpOrigin`).
  Source: threat model open question.

## Bugs

- **A new pane on a recycled pane id starts with the closed pane's rows.** Pane ids are recycled
  (`GenerateUniquePaneId` hands back the lowest unused id) and a closed pane's `GridLiveContext`
  lives on for the 30 s hidden grace, so a pane opened within that time on the same id shows the
  closed pane's issues until its first answer, and for as long as the tracker is offline. The link
  gesture resets the leftover context for its own panes (`resetLeftoverPaneContext_`); the "+"
  caret and `pane.add` do not. Fix: do the same reset at the pane-creation chokepoint
  (`ApplyPaneAddAndCloseRequests`) for every new pane whose view differs from the source's.
  Source: second bucket-E run of S5.

- **A change of the active Jira site redirects tracker writes that are still being sent.** The Jira
  client reads the saved site per request, so a comment, transition or attachment upload in flight
  or retrying when the site changes goes to the new site. Every site-switch caller has this: the
  "+" caret site row, the Views domain picker and the link gesture (which waits for grid edits,
  issue creates and a parked bulk confirm, but has no flag for the others). Fix: one predicate
  "a tracker write is in flight or retrying" shared by every caller of `switchActiveJiraSite`, or
  bind each write's requests to the site latched with its target. Source: security review of S5.
