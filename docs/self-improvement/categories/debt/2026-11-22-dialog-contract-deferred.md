- 2026-11-22 · input-ux-w2-dialog-contract · [debt] · P3 — Dialog contract leftovers: shortcut-capture popups and Zen-mode Esc

Details:
`docs/plans/input-ux-w2-dialog-contract.md` (Wave 2 piece 4.1) shipped in PRs #2437, #2468 and #2469. These items
were left out, each for a reason the plan records:

- **Push-to-talk capture (#81).** The Keybindings *Set shortcut* popup (#77) was finished in #2681. The
  Whisper plugin's push-to-talk capture (`Source/Plugins/Whisper/WhisperPreferencesPage.cpp`) already shows an Esc
  hint and cancels on Esc, but a bare key still ends the capture instead of keeping it armed, Shift counts as a
  modifier, it keeps its own key set instead of the shared one, and it never calls `FindKeybindingConflict`.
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

Concrete next action:
#81 moves onto the shared capture (armed until a valid combo, the shared key set, a conflict check) and #93 gets its own Esc rule, each with a bucket-E check. Delete each bullet as it lands.

Status: open
Last-reviewed: 2026-12-09
