- 2026-12-11 · input-ux-prefs-remainders · [debt] · P3 — After "Skip for now", tracker hotkeys still fire although their menu items are greyed out

Details:
"Skip for now (read-only)" (INPUT_UX_AUDIT #83) lifts the first-run menu lock for the session but leaves
`BackendHasBeenReachable` false, so `SmatchetUI_MainMenu.cpp` greys out Open Project View, Import Issues,
Bulk Import and MCP Server. Their shortcuts (Ctrl+O, Ctrl+Shift+I, Ctrl+Shift+K) still go through
`dispatchKeybindings` in `SmatchetUI.cpp` to the registry commands, which do not check reachability; only
`ui.command_palette` gates itself. Before the skip the gap existed too, but the forced Preferences window hid it.

Fix: gate the same commands in the dispatcher (or in the commands' own enable predicate) on the reachability flag
the menu reads, so a hotkey and its menu item agree. Found by the code review of the first-run PR.
