- 2026-12-14 · shortcut-audit · [debt] · P3 — Shortcut parity with Chrome and other apps: tab, refresh, new, save and redo keys, Ctrl+Shift+V, fixed-key blind spots

Details:
`docs/audits/INPUT_UX_AUDIT.md` § 7.14 (findings #143 to #159, none High; #143 to #146, the tab keys, are Done; #147 to #151, #157 and #159 with the `global-action-keys` plan; #154 to #156 with `docs/plans/shipped/input-ux-grid-edit-keys.md`) compares Smatchet's keys with Chrome,
VS Code, Linear and Jira, Excel and Sheets, Gmail and Slack. No plan owns the rest yet. Grouped by the file each PR would touch:

- **Guide and help:** #158 F1 and Help, Keyboard Shortcuts, and #152 the guide table.
- **Fixed keys:** #153 one fixed-chord table for the conflict check and the System shortcuts list.

- **New-issue gate:** `issue.new_draft` checks only the Read-only preference, not a tracker-error banner, which
  hides the **+ New Issue** button.

#147 to #151, #157 and #159 shipped with the `global-action-keys` plan.

Concrete next action:
Pick the next PR from the groups above. Delete each bullet as its PR lands, and update the Open rows in
`docs/audits/INPUT_UX_AUDIT.md` § 9. The tab keys (#143 to #146) shipped from `docs/plans/active/tab-keys-wave.md`.

Status: open
Last-reviewed: 2026-12-17
