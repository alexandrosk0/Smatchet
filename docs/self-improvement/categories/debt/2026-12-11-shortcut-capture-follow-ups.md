- 2026-12-11 · input-ux-prefs-remainders · [debt] · P3 — Shortcut-capture follow-ups left by the #78 / #81 PR

Details:
The shortcut-capture PR (INPUT_UX_AUDIT #78 and #81) left these, found by its code review:

- **Catalog rows.** The new `keybindings.editor.conflict*`, `clearedToast*`, `resetRow*` and
  `whisper.preferences.hotkeyError*` / `hotkeyConflictTaken` keys, and the first-run PR's `tracker.setup.*` /
  `prefs.tracker.connect.*` / `prefs.tracker.test.changed` keys, have no rows in `SmatchetLocalization.cpp`
  `kEntries`, so French shows the English call-site text. The old `whisper.preferences.hotkeyErrorModifiersOnly`
  row (it says Shift counts as a modifier) is now unused. The Perforce path rows' "Browse..." and "Checking..."
  have none either.
- **Whisper conflict line** names the Shortcuts action by command id, not its label, and is computed only when a
  combo is captured: an existing collision is not shown when the page opens. For the nine `pane.focus` rows
  (#2767) the editor's table-wide "conflicts with" line and the quick-bind
  popup's "Already bound to" have the same gap (the capture-time question does name the tab).
- **Switching a row on can clash unasked.** The capture question checks the captured combo only. Capturing a free
  combo into a switched-off row also brings back its other combos, as the On checkbox does; only the table-wide
  line reports a clash among those.
- **Per-row Reset** writes the default combos without the capture-time conflict question, so a default combo the
  user moved to another action comes back as a conflict that only the table-wide line reports.
- **The conflict question does not know the grid's fixed keys.** `FindKeybindingConflict` sees only the bindings
  table. The grid's own chords (`SmatchetActiveProjectGridKeys.cpp`: Ctrl+X, Ctrl+Y, Ctrl+Space and others) are
  hard-coded, so a command can be bound to Ctrl+X with no question, and with the grid focused both run.
- **Whisper registration failure is untested.** The page names a displaced Shortcuts action only after
  `ReregisterHotkey` succeeded; making it fail in a test needs a hook in the plugin.
- **Bucket-E gaps.** Covered now (`tests/ui/keybindings_editor_table.test.cpp`, `tests/ui/whisper_hotkey_capture.test.cpp`):
  the Undo after Clear and "x", Ctrl+Z pressed into a capture while an undoable toast is live, and the Whisper
  capture refusing a bare key / Shift alone. Still uncovered: the per-row Reset button, Undo after Clear / "x"
  dropping an armed slot capture on that row, and the on-screen wording (the conflict question's action name, the
  Whisper refusal and clash lines): the test engine cannot read plain text.

Fixed 2026-12-22: the two Views dashboard rows read apart, a Whisper capture left armed is dropped when its page was
away, the Jira link paste ignores an armed capture, and the push-to-talk clash line carries the row suffix.

Last-reviewed: 2026-12-22 (the catalog rows wait for the `SmatchetLocalization.cpp` plan-lock; the rest is open)
