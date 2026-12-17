- 2026-12-11 · input-ux-prefs-remainders · [debt] · P3 — Shortcut-capture follow-ups left by the #78 / #81 PR

Details:
The shortcut-capture PR (INPUT_UX_AUDIT #78 and #81) left these, found by its code review:

- **Catalog rows.** The new `keybindings.editor.conflict*`, `clearedToast*`, `resetRow*` and
  `whisper.preferences.hotkeyError*` / `hotkeyConflictTaken` keys, and the first-run PR's `tracker.setup.*` /
  `prefs.tracker.connect.*` / `prefs.tracker.test.changed` keys, have no rows in `SmatchetLocalization.cpp`
  `kEntries`, so French shows the English call-site text. The old `whisper.preferences.hotkeyErrorModifiersOnly`
  row (it says Shift counts as a modifier) is now unused.
- **Whisper conflict line** names the Shortcuts action by command id, not its label, and is computed only when a
  combo is captured: an existing collision is not shown when the page opens. For the nine `pane.focus` rows
  (#2767) the id does not say which tab it is; the editor's table-wide "conflicts with" line and the quick-bind
  popup's "Already bound to" have the same gap (the capture-time question does name the tab).
- **Two "Open Project View" rows look alike.** `view.toggle.views_dashboard` ships twice with different args, and
  `PaneFocusRowSuffix` only covers `pane.focus`, so the table and the conflict question show one label for both.
- **Switching a row on can clash unasked.** The capture question checks the captured combo only. Capturing a free
  combo into a switched-off row also brings back its other combos, as the On checkbox does; only the table-wide
  line reports a clash among those.
- **Whisper capture state** (`state.capturing`) survives leaving the page and is armed again on return; the
  Keybindings editor has `ResetKeybindingsCaptureState` for this, the Whisper page has no counterpart.
- **Per-row Reset** writes the default combos without the capture-time conflict question, so a default combo the
  user moved to another action comes back as a conflict that only the table-wide line reports.
- **Jira link paste ignores an armed capture** (#2719, found by reading the code, not reproduced).
  `noteLinkGesturePasteChord` (`SmatchetLinkGestureUi.cpp`) does not check `HotkeyCaptureArmedRecently()`, so Ctrl+V
  pressed to bind it, with Jira links on the clipboard, can also open a "Links" view. Shift+Insert does the same.
- **The conflict question does not know the grid's fixed keys.** `FindKeybindingConflict` sees only the bindings
  table. The grid's own chords (`SmatchetActiveProjectGridKeys.cpp`: Ctrl+X, Ctrl+Y, Ctrl+Space and others) are
  hard-coded, so a command can be bound to Ctrl+X with no question, and with the grid focused both run.
- **Whisper registration failure is untested.** The page names a displaced Shortcuts action only after
  `ReregisterHotkey` succeeded; making it fail in a test needs a hook in the plugin.
- **Bucket-E gaps.** No UI test covers the Undo toast after Clear or "x", the per-row Reset button, or the Whisper
  capture refusing a bare key / Shift-only combo (only the pure `IsAcceptableGlobalHotkey` and
  `RestoreRemovedHotkeys` are unit-tested). Also uncovered: Ctrl+Z pressed to bind it while an undoable toast is
  live (expect the combo bound and the toast kept), and Undo after Clear / "x" dropping an armed slot capture on
  that row.
