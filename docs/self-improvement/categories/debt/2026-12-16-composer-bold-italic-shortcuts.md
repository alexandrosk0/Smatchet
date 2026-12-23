- 2026-12-16 · templates-s4 · [debt] · P3 — Ctrl+B and Ctrl+I do nothing in the description and comment boxes

Details:
Audit #55 phase 3 asks for formatting shortcuts. `docs/plans/input-ux-w3-description-templates.md` left them out: a focused
text field would have to own its Ctrl chords, and today the keybinding dispatcher may run a command bound to the same chord.

Concrete next action:
Plan the dispatcher rule first (a focused text field keeps its Ctrl chords), then wrap the selection in `**` / `*` from the
composer's existing input callback in `SmatchetComposerAssist.cpp`.

Status: open
Last-reviewed: 2026-12-22 (not started: `Ctrl+B` toggles the primary side bar by default, so the rule goes in `BindingYields`
(`SmatchetUI.cpp`); the two keys also need rows in `Config/FixedShortcuts.h` and `docs/guides/keyboard-shortcuts.md`, both
under the `att-w3-s7b-comments` plan-lock)
