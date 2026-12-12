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

- (none)

## Ideas

- **Prune or cap auto-created `Links:` views.** Source: threat model open question.
- **A lint that fails when the Preferences add-site buffer (`extraJiraAddDomainBuf`,
  `extraJiraRows`) is written outside the Preferences TUs.** Source: security critique.
- **One strict authority parser shared with the field-icon origin check** (`ParseHttpOrigin`).
  Source: threat model open question.

## Bugs

- (none)
