- 2026-12-17 · shortcut-parity · [debt] · P3 — the fixed-key texts and the Help menu item have no French entry

Details:
`docs/plans/shipped/shortcut-fixed-keys-help.md` added user-facing text that goes through `SmatchetLocalization::T`
with an English fallback, but its French entries were not added: `Source/Core/src/SmatchetLocalization.cpp` was under
another branch's plan-lock (`att-w3-s7a-draft-chips`) while the PR merged. Under fr-FR these texts show in English:

- `menu.keyboard_shortcuts` ("Keyboard Shortcuts...", Help menu; French "Raccourcis clavier...").
- `keybindings.editor.fixedClash` ("is also used by", the editor and quick-bind warning).
- `keybindings.fixed.<id>`: one per row of `Config/FixedShortcuts.h` (the action names in System shortcuts and the warning).
- `keybindings.scope.<key>`: the 14 place headings, keys in `FixedShortcutScopeText` (`Ui/SmatchetHotkeyCapture.cpp`).

The old `keybindings.system.zenToggle`, `zenExit` and `paletteNav` entries lost their only callers; their French moves to
the new `keybindings.fixed.*` keys and the three rows are deleted.

Concrete next action:
Once the lock is free, add the rows above to the table with French text and delete the three unused ones. A test that
every `keybindings.fixed.<id>` and `keybindings.scope.*` key resolves under fr-FR would stop this recurring when a fixed
key is added.

Status: open
Last-reviewed: 2026-12-22 (needs `SmatchetLocalization.cpp`, under the `att-w3-s7b-comments` plan-lock)
