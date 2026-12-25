- 2026-11-22 · input-ux-w2-dialog-contract · [debt] · P3 — Dialog contract leftovers: Zen-mode Esc and review lows

Details:
`docs/plans/input-ux-w2-dialog-contract.md` (Wave 2 piece 4.1) shipped in PRs #2437, #2468 and #2469. These items
were left out, each for a reason the plan records:

- **Esc Esc leaving Zen mode while a popup is open (#93).** In the cross-cutting surface (`SmatchetUI.cpp`, the
  Zen-mode Esc handler); the popup should take the first Esc.
- **Annotate assignee modal** calls `ConfigManager::Load()` every frame (a Pillar 2 smell found in passing): load
  once on open.
- **Review lows (slice 3):** the caret is not returned to an outer modal's field when a nested modal closes, and
  Update Available can still be dismissed by a stray Enter (Later is the safe choice there).

Concrete next action:
#93 gets its own Esc rule, with a bucket-E check. Delete each bullet as it lands.

Status: open
Last-reviewed: 2026-12-25
