- 2026-08-07 · claude-code · [debt] · P2 — one follow-up left open by the `EnsureDockSlotAlive` audit ([PR #1984](https://github.com/alexandrosk0/Smatchet/pull/1984))

  **`kSecondarySideBar` (0x10) names a slot that does not exist.** No
  `DockBuilderSplitNode` / `DockBuilderAddNode` call anywhere in `Source/` creates it — the
  only DockBuilder use is `SmatchetMobileShellUi.cpp:388-395`, which cuts mobile-only ids —
  and the embedded default ini (`ConfigManager.cpp:167-175`) contains only
  `0x08BD597D / 0x09 / 0x01 / 0x02 / 0x08 / 0x04 / 0x0A`. The assistant "Right →" swap
  feature was built entirely on the orphan-minting behaviour this branch removes, so with the
  guard in place that id now correctly resolves to nothing. The swap does not silently
  no-op — [`SmatchetAiAssistantUi.cpp:1484-1498`](../../../../Source/Core/src/Ui/SmatchetAiAssistantUi.cpp)
  falls back to the side that *does* exist and rewrites `AssistantPanelOnSecondarySide` +
  `ScheduleConfigSaveDetached` so the button label, tooltip, and persisted config describe
  where the panel actually went. That is correct degradation, but it means the user asks for
  "right" and durably gets "left" with no explanation. Decide explicitly: either cut a real
  node for it in the default layout, or delete the constant and the feature that depends on
  it. Leaving a constant that names no slot is how the original bug got written.

  The constant is allow-listed in `tests/bats/dock_node_ids.bats`; that entry turns the gate red once the
  default ini cuts the node.

Re-scoped 2026-12-22: the other follow-up is done. `SmatchetDockNodeIds::DockNextWindow` takes the condition
and reports whether the slot was live, and the hand-rolled liveness guards go through it. The one left is the
extra grid panes' (`SmatchetActiveProjectGridUi.cpp`), whose target can be another pane's node instead of a slot.
Needs a human: whether the assistant's right-hand dock gets a real node in the default layout, or the
constant and the "Right" button go, is a product decision that also changes what users see.
Status: open
Last-reviewed: 2026-12-22
