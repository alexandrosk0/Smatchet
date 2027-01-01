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
- **DEF-03 — A `Links:` view that remembers its Jira site** — a reopened view runs on whichever site is active; deferred from [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md); **trigger:** #2445 (panes on two Jira sites) is taken up.
- **DEF-04 — Read dropped `.url` / `.webloc` / `.desktop` shortcut files as links** — deferred from [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md); **trigger:** a user asks.
- **DEF-05 — An in-process `DoDragDrop` source for the Windows UI test lane** — makes a real OLE drag automatable; deferred from [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md); **trigger:** the Windows link drag is taken up — **fired** ([03-windows-link-drag](closed/03-windows-link-drag.md)); ready to take up.
- **DEF-06 — A drop consumer that uploads a dropped path must show it and ask first** — on X11 the drag source chooses the paths (a web page can name any local file) and on Windows a UNC path can leak NTLM credentials when opened; deferred from [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (security review of S4); **trigger:** the attachments plan's drop zones (S7a/S7b) land.
- **DEF-07 — Add the dragging sentence to the keyboard guide** — one sentence in `docs/guides/keyboard-shortcuts.md` § Pasting issue links: on Windows the same gesture works by dragging a link, or selected text holding links or issue keys, onto the window, and the cursor shows "no drop" while a dialog is open or the gesture is running; held back from the PR because another branch held the plan lock `grid-undo-claims-ctrl-z` on that file; deferred from [03-windows-link-drag](closed/03-windows-link-drag.md); **trigger:** that lock is released (or its PR has merged).
- **DEF-08 — Find saved GitHub issues when Preferences spell the repository in another case than GitHub** — offline, a pasted link then opens an empty pane, because saved rows are looked up by exact id; the first online answer puts it right; deferred from [04-tracker-links-new-view](closed/04-tracker-links-new-view.md); **trigger:** a user meets it, or the lookup of saved rows by id changes.
