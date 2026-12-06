- 2026-11-20 · input-ux-w2-action-keys · [debt] · P3 — The shortcut-guide row for Enter in the views search is still to land

Details:
`docs/plans/shipped/input-ux-w2-action-keys.md` (Wave 2 piece 4.4, PR #2443) shipped with two items left out
because another branch held their files. The plan-locks are gone; the lock-deferrals PR (branch
`claude/vigorous-khayyam-8e2d16`) landed the views sidebar Enter and the view-switch key tooltips. One item is
left (the Quick-create Create button hint and the fr-FR rows for the Wave 2 key strings have landed):

- **Shortcut guide row.** `docs/guides/keyboard-shortcuts.md` has no row for the views search's Enter yet;
  open PR #2439 (Tab order) edits that file. The row to add after the "Report a bug" row:
  `| Views dashboard | \`Enter\` in the views search box | Open the first view listed (the best match). Its
  tooltip and the grid header's view selector name the \`view.next\` / \`view.previous\` keys |`.

Concrete next action:
Add the shortcut guide row above (the plan-locks that held `keyboard-shortcuts.md` are released; check that open PR
#2439 has not already touched the file). Archive the entry when it lands.

Status: open
Last-reviewed: 2026-11-20
