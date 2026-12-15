# Deferred

`DEF-NN` — scope cuts and review leftovers that fall out **during work items**. Already approved
(the item's process vetted the cut); **trigger-gated** — each entry says *when* to take it on.
Lifecycle and citation rules: [work-items.md → Tracking](../../agent-layer/docs/agent-rules/work-items.md#tracking).

Entry shape: `- **DEF-NN — <title>** — <one-liner>; deferred from NN-slug; **trigger:** <when to
take this on>`. This ledger holds only **open** and **`Promoted → NN-slug`** entries — resolved ones
are deleted.

- **DEF-01 — CLI-level `--spawn --timeout` wiring assertion** — the `ScenarioWaitMs` doctests pin
  the budget arithmetic only; nothing end-to-end asserts the `--spawn` driver passes `pa.timeoutMs`
  into the wait loop (regressing a call site to `ScenarioWaitMs(0, frames)` stays green). Add a
  launch-smoke assertion that `--spawn --timeout=<small>` fails fast, per the in-repo pattern
  (`scripts/dev/test-spawn-mcp-default-auth.sh`); deferred from
  [01-spawn-honors-timeout](closed/01-spawn-honors-timeout.md); **trigger:** the next substantive
  bucket-E or spawn-smoke change after PR #1982 (the comment-only rewrite that shipped alongside
  this deferral does not count).
- **DEF-02 — Windows link drag through the OLE drop target** — widen the attachments plan's S6b target (`Win32FileDropTarget`) to accept `UniformResourceLocatorW` / `CF_UNICODETEXT`, add the `Text`, `Blocked` and `TextBlocked` sink members, and connect the standalone host sink to the link-gesture seam (`ui::PostLinkTextDrop` / `OsDropAcceptable` / `LinkTextDropAcceptable`), with the Windows unit tests, a `Windows drag` manual-QA scenario and the drag acceptance case; the design is in the closed summary; deferred from [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (the plan lock `att-w3-s6b-drop-target` held the target's files); **trigger:** the attachments plan's S6b drop target has merged — **fired 2026-12-14** (#2738); ready to take up.
- **DEF-03 — A `Links:` view that remembers its Jira site** — a reopened view runs on whichever site is active; deferred from [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md); **trigger:** #2445 (panes on two Jira sites) is taken up.
- **DEF-04 — Read dropped `.url` / `.webloc` / `.desktop` shortcut files as links** — deferred from [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md); **trigger:** a user asks.
- **DEF-05 — An in-process `DoDragDrop` source for the Windows UI test lane** — makes a real OLE drag automatable; deferred from [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md); **trigger:** DEF-02 is taken up.
- **DEF-06 — A drop consumer that uploads a dropped path must show it and ask first** — on X11 the drag source chooses the paths (a web page can name any local file) and on Windows a UNC path can leak NTLM credentials when opened; deferred from [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (security review of S4); **trigger:** the attachments plan's drop zones (S7a/S7b) land.
