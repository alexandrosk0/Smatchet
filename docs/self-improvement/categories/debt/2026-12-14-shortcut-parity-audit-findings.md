- 2026-12-14 · shortcut-audit · [debt] · P3 — Shortcut parity with Chrome and other apps: tab, refresh, new, save and redo keys, Ctrl+Shift+V, fixed-key blind spots

Details:
`docs/audits/INPUT_UX_AUDIT.md` § 7.14 (findings #143 to #159, none High; #143 to #146, the tab keys, are Done; #154 to #156 shipped with `docs/plans/shipped/input-ux-grid-edit-keys.md`) compares Smatchet's keys with Chrome,
VS Code, Linear and Jira, Excel and Sheets, Gmail and Slack. No plan owns the rest yet. Grouped by the file each PR would touch:

- **Defaults on commands that exist:** #147 F5 / Ctrl+R refresh (the Scripts window's own F5 must claim the key), #157 Ctrl+K
  palette alias, #158 F1 and Help, Keyboard Shortcuts, #150 drop Ctrl+Shift+V from `ui.open_view` so it pastes.
- **New commands for buttons with none:** #148 `issue.new_draft` on Ctrl+N, #149 `view.save_active` on Ctrl+S.
- **Fixed keys:** #151 exact-modifier match for the Views dashboard's Ctrl+N and Ctrl+Enter, #153 one fixed-chord table for
  the conflict check and the System shortcuts list, #152 guide table (eight defaults missing), #159 File and Edit menu items (File > Exit and the Edit menu's Undo, Redo,
  Cut, Copy, Paste and Select All shipped with `docs/plans/input-ux-menu-edit-items.md`; the New Issue and Save items
  wait for the `global-action-keys` plan, which adds the commands).

Concrete next action:
Pick the next PR from the groups above. Delete each bullet as its PR lands, and update the Open rows in
`docs/audits/INPUT_UX_AUDIT.md` § 9. The tab keys (#143 to #146) shipped from `docs/plans/active/tab-keys-wave.md`.

Status: open
Last-reviewed: 2026-12-14
