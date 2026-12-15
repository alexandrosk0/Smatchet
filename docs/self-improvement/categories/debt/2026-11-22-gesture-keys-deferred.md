- 2026-11-22 · input-ux-w2-gesture-keys · [debt] · P3 — Gesture keys leftovers: views row reorder, icon picker arrows, drag-check strict mode

Details:
`docs/plans/input-ux-w2-gesture-keys.md` (Wave 2 piece 4.6, PR #2440) gave drags and resizes a keyboard path.
These were deferred while #2432 and #2434 held their files; both have merged, so they are unblocked:

- **Views-dashboard row reorder:** rebind its hardcoded Alt+Up / Alt+Down to `ui.list.*`
  (`SmatchetViewsDashboardUi_widgets.cpp`).
- **Icon picker (left over from #119):** Enter picks only when exactly one icon matches and arrows do not move a
  selection (`SmatchetIconPickerUi.cpp`). It is a glyph grid, so decide between arrow-key selection in the grid
  and a `FilterDropdown` list.
- **`--strict` for the drag check:** `scripts/dev/test-drag-keyboard-equivalent.sh` still lists one unmarked
  drag source (the Views-dashboard rows) as WARN-only; mark it and turn `--strict` on in CI.
- **Bucket-E mutation check not run** for `tests/ui/gesture_keys.test.cpp`: revert a consumer's take, a command's
  post or a default binding on a scratch branch and confirm each case goes red.

Already tracked elsewhere: column resize on read-only tables
(`debt/2026-11-16-readonly-table-column-resize-keys.md`), the headless edge-panel gap
(`tooling/2026-11-17-bucket-e-headless-lane-realises-no-edge-panel.md`), the WindowExpand dock flake
(`tooling/2026-11-17-bucket-e-windowexpand-dock-flake`); #29 / #30 belong to Wave 3.

Concrete next action:
One PR per bullet, each with a `GestureKeys/*` bucket-E case. Run the mutation check on a scratch branch. Delete each bullet as it lands.

Status: open
Last-reviewed: 2026-12-14
