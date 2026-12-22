- 2026-11-22 · input-ux-w2-dialog-contract · [debt] · P3 — Dialog contract leftovers: Zen-mode Esc and review lows

Details:
`docs/plans/input-ux-w2-dialog-contract.md` (Wave 2 piece 4.1) shipped in PRs #2437, #2468 and #2469. These items
were left out, each for a reason the plan records:

- **Esc Esc leaving Zen mode while a popup is open (#93).** In the cross-cutting surface (`SmatchetUI.cpp`, the
  Zen-mode Esc handler); the popup should take the first Esc.
- **Annotate assignee modal** calls `ConfigManager::Load()` every frame (a Pillar 2 smell found in passing): load
  once on open.
- **Stale comments in `tests/CMakeLists.txt`.** The comments above `Core/SmatchetWorklogSubmitPure.test.cpp` (the
  tsan list, "the shared dialog keys") and above `Core/DialogKeysPure.test.cpp` (both lists, "caret return") predate
  the move of the dialog-key cases into `DialogKeysPure.test.cpp`. Reword them when `tests/CMakeLists.txt` is free
  (plan-lock `input-ux-w3-grid-s4` holds it).
- **Review lows (slice 3):** the caret is not returned to an outer modal's field when a nested modal closes, and
  Update Available can still be dismissed by a stray Enter (Later is the safe choice there).
- **Two draft discard confirms draw their own buttons** (`DrawDraftDiscardConfirm` in `SmatchetNewIssueDraftUi.cpp`, the
  quick-create one in `SmatchetQuickCreateIssueUi.cpp`) instead of `BeginDialog` / `ConfirmFooter`.

Concrete next action:
#93 gets its own Esc rule, with a bucket-E check. Delete each bullet as it lands.

Status: open
Last-reviewed: 2026-12-09
