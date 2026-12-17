# Plan — global action keys (refresh, new issue, save view, paste, palette)
<!-- plan-date: 2026-12-16 -->
<!-- index-summary: App-wide refresh, new-issue, save-view, palette and paste-as-plain-text keys (INPUT_UX_AUDIT #147-#151, #157). -->

> **Slug**: `global-action-keys` (matches this file's basename without `.md`).
>
> **Status**: `shipped`

## Context

`docs/audits/INPUT_UX_AUDIT.md` § 7.14 compares Smatchet's keys with Chrome and other apps. Six findings are
about app-wide action keys: #147 (no refresh key), #148 (no new-issue key), #149 (no save key for the unsaved
view), #150 (Ctrl+Shift+V opens the palette over a text field), #151 (the Views dashboard's Ctrl+N also fires
on Ctrl+Shift+N), #157 (no Ctrl+K). After this lands, each of those keys does what a browser or spreadsheet
user expects, every one of them is a rebindable registry command, and no user's own binding is changed.

Starts after the tab-key wave (`docs/plans/tab-keys-wave.md`, #143-#146) merges: both edit the default
bindings, the config migration, the dispatch loop and the shortcut guide.

## Approach

Each key is a registry command with a default binding. Older configs are seeded once
(`migrated_global_keys_v1`), with the same skip-held-chord contract the earlier seeds use. Where a key must
act only in one place (save strip, Views dashboard), the rule is applied to the key press in
`SmatchetUI::dispatchKeybindings`, never to the command: CLI, MCP, Lua and the palette run it from anywhere.
The rules are pure functions in a new header, beside the tab keys' `Ui/PaneKeysPure.h`.

| Command id | Default | Key press acts when |
|---|---|---|
| `view.refresh_active` | F5, Ctrl+R | any window, except plain F5 while Scripts & Actions has the keyboard |
| `view.refresh_active {"full":true}` | Ctrl+Shift+R, Ctrl+F5 | any window |
| `issue.new_draft` (new) | Ctrl+N | any window; not in read-only mode |
| `view.save_active` (new) | Ctrl+S | a grid pane has the keyboard and the unsaved strip shows |
| `view.save_as_new` (new) | Ctrl+Shift+S | same |
| `view.dashboard.new_view` (new) | Alt+N | the Views dashboard has the keyboard and no text field has the caret |
| `view.dashboard.apply` (new) | Ctrl+Enter | the Views dashboard has the keyboard |
| `ui.command_palette` | adds Ctrl+K | as Ctrl+Shift+P |
| `ui.open_view` | Ctrl+Shift+V removed | n/a |

All of them stay muted under a modal dialog (`GlobalShortcutAllowedUnderModal` is not widened).

Ctrl+Shift+V while a text field has the caret becomes a paste: no binding on that chord is dispatched, and
after the binding loop, on every frame the chord is down (key repeat too), both `io.KeyMods` and `io.KeyShift`
are reduced so Dear ImGui's `InputText` (reads `KeyMods`) and `TextEditor` (reads `KeyShift`) see Ctrl+V.
"A text field has the caret" is `io.WantTextInput` **or** the Scripts window holding the keyboard:
`TextEditor` sets `WantTextInput` during the frame and `NewFrame` overwrites it before dispatch runs.
Shift+Insert already pastes in both (`imgui_widgets.cpp:5116`, `TextEditor.cpp:651`).

`view.refresh_active` and the Refresh button call one shared function (the button's body: copy the active
view's query and fields into the config, then `SyncWithCurrentView`, which pushes nav history). The command's
old path, `SyncWithBackend(nullptr, ...)`, re-reads the config from disk and could run the previous query.

The save keys need the desktop layout and `lastPaneFocusReport == focusedPaneId`: the report is written only
by the desktop pane host, so in the mobile shell it is stale.

State rules live in the command, so every front-end obeys them: `issue.new_draft` fails in read-only mode,
`view.save_*` fail with no unsaved change, `view.dashboard.*` fail while the dashboard is closed. The save
goes through the config-save worker (`EnqueueTrackerConfig`), not `ConfigManager::Save` on the UI thread.
The dashboard's fixed `IsKeyPressed` reads are deleted.

Choices the audit left open: the dashboard's "new view" moves to **Alt+N** (Ctrl+N is now "new issue";
Ctrl+Shift+N is Annotate; Ctrl+Alt is AltGr on European layouts). Bare `c` is not bound: in the grid a typed
letter starts editing the active cell. Ctrl+L is not added (optional in #157).

## Interface contracts

- **Commands** (`CommandRegistry`): the four new ids above. `view.refresh_active` gains an optional boolean
  param `full` (default false) and passes `SyncMode::Full` / `Delta` to `AppController::SyncWithBackendMode`.
- **Config**: new flag `migrated_global_keys_v1` (`TrackerConfig::MigratedGlobalKeysV1`), saved and loaded like
  `migrated_tab_keys_v1`; marked applied for a fresh profile. Rows are matched by (command id, args), the pass
  runs after the tab-key pass and before the collision repair, and Ctrl+K is added only to a palette row that
  still holds exactly Ctrl+Shift+P.
- **UI session**: latches `viewSaveRequested`, `viewSaveAsRequested`, the dashboard new / apply requests
  (frame-counted, so a request never fires long after the key) and a "dashboard had the keyboard" frame stamp.
  `issue.new_draft` reuses `paneDeferredActionKind = NewIssueDraft` for the focused pane.
- **Plugin → Core**: the Scripts window reports that it had the keyboard, through a function in Core.
- `ITrackerBackend`, Lua bindings, MCP wire format, SQLite: unchanged.

## Files to modify

1. `Source/Core/include/Ui/ActionKeysPure.h` (new) — per-press rules, paste-alias rule.
2. `Source/Core/src/Ui/SmatchetUI.cpp` — apply the rules in `dispatchKeybindings`; paste alias; consume save latches.
3. `Source/Core/src/Config/KeybindingsConfig.cpp` — defaults.
4. `Source/Core/src/Config/ConfigManager_Load.cpp`, `ConfigManager_Save.cpp`, `Source/Core/include/Config/ConfigManager.h` — migration and flag.
5. `Source/Core/src/Commands/AppViewCommands.cpp` — `issue.new_draft`, `view.save_*`, `view.dashboard.*`.
6. `Source/Core/src/Commands/ViewCommands.cpp` — `full` on `view.refresh_active`.
7. `Source/Core/src/Ui/SmatchetActiveProjectGridUi.cpp` — one save path for button and command; key on the buttons.
8. `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp` — the fixed Ctrl+N / Ctrl+Enter handler consumes the requests.
9. `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp` — keys in the Refresh and New Issue tooltips.
10. `Source/Core/src/Ui/SmatchetUI_MainMenu.cpp` — New Issue, Save View, Save View as New, Refresh View items; drop the Ctrl+Shift+V hint fallback.
11. `Source/Core/src/Ui/SmatchetPreferencesUi_Keybindings.cpp` — tell the two refresh rows apart.
12. `Source/Plugins/LuaConsole/LuaConsolePlugin.cpp` — report keyboard focus.
13. `Source/Core/include/Ui/SmatchetUiSession.h`, `Source/Core/include/Ui/SmatchetUI.h` — latches and declarations.
14. Docs: `docs/guides/keyboard-shortcuts.md`, `cli.md`, `lua.md`, `mcp.md`; `docs/audits/INPUT_UX_AUDIT.md` § 9; the `2026-12-14-shortcut-parity-audit-findings` debt entry.
15. Tests: `tests/Core/ActionKeysPure.test.cpp` (new), `tests/Core/KeybindingsConfig.test.cpp`, `tests/Core/ConfigMigration.test.cpp`, `tests/ui/global_action_keys.test.cpp` (new), `tests/CMakeLists.txt`, `tests/ui/CMakeLists.txt`.

## Existing utilities reused

- `SeedDefaultRowSkippingHeldChords`, `AppendDefaultCombosNotHeld` (`ConfigManager_Load.cpp`) — never take a chord the user gave another command.
- `StartNewIssueDraft` and `drainPaneDeferredActions` — the button's own path.
- `smatchet::ui::KeyHintButton` (`Ui/SmatchetSubmitKeys.h`) — the key on a button.
- `MenuShortcut` / `MenuShortcutArgs` (`SmatchetUI_MainMenu.cpp`) — live menu hints.
- `UiDrawSession::lastPaneFocusReport` — which pane window had the keyboard.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted or split.

## UX Pillar callouts

- **Pillar 1**: no impact (a few comparisons per matched key press).
- **Pillar 2**: refresh stays the existing asynchronous sync; the view save moves its config write to the config-save worker.
- **Pillar 3**: latches expire; no new pointers held across frames.
- **Pillar 4**: adds keyboard routes to mouse-only actions.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI**: N/A — no render or grid path changes shape.
2. **Pillar 2 static scanner**: fires — the save path is touched; its config write moves to the worker.
3. **Dispatcher drain**: N/A.
4. **Visible-cue bucket-E harness**: N/A — no new stall path.
5. **Marker inventory**: N/A — no markers added.

## Risks / non-goals

- A user's own binding on a new chord: the seed skips that combo, so the user's command keeps it.
- F5 and Ctrl+R fire while typing (as a browser reload does). Refresh never drops typed text.
- A config whose `ui.open_view` row was changed keeps it; only the untouched shipped row is removed.
- Ctrl+N in the Views dashboard changes meaning (saved view → issue draft). Stated in the guide.
- Android and Unreal share the dispatch code; save keys need a grid pane window, so they do nothing in the mobile shell.
- Non-goals: #152, #153, #158, #159 (guide gaps, conflict check, cheat sheet, full menu pass) — a later session.

## Implementation handoff

One slice, one PR, `Source/Core` plus one LuaConsole line. Order: characterization tests, then product code, then docs.

## Verification

- **Test-first**: the dashboard's Ctrl+Enter / Ctrl+N and the unsaved strip's buttons have no test today, so a
  bucket-E characterization commit comes first. Default bindings and the v1 menu seed are pinned by
  `KeybindingsConfig.test.cpp` and `ConfigMigration.test.cpp`.
- **Bucket A**: `ActionKeysPure.test.cpp` (every gate), defaults and `migrated_global_keys_v1` cases.
- **Bucket E**: `global_action_keys.test.cpp` presses the real keys: each new key, each place it must do nothing,
  and Ctrl+Shift+V pasting into a field.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12`.
- **Doc validation**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs`**: run before product edits; outcome recorded here.
- **Manual residue**: none planned.

## Open questions

None.

Stress test (architect pass, before product edits): eight findings, all folded into § Approach and
§ Interface contracts above — refresh path, paste in the Scripts editor, save-key gate in mobile, silent
success of latched commands, read-only bypass, migration matching, the dashboard's fixed key reads, and the
synchronous config write on save. No new chord collides with a default binding.

## Out of scope (flagged, not designed)

**Deferral residue-sweep** — before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md` and
`docs/self-improvement/categories/` for stale references.

- Redo, cut, clear, Ctrl+Arrow (#154-#156): the grid editing keys session.
- Guide gaps, conflict check, cheat sheet, menus (#152, #153, #158, #159): a later session.

## Implementation log

- Characterization commit first: `tests/ui/views_editor_header.test.cpp` pins the Views dashboard's Ctrl+Enter /
  Ctrl+N and the unsaved strip's Save button. The product commit changes only the new-view chord in it (Alt+N).
- `Ui/ActionKeysPure.h` holds the per-press rules; `dispatchKeybindings` applies them and the paste alias.
- Seven default rows, `Ctrl+K` on the palette, the shipped `Ctrl+Shift+V` row removed, all behind
  `migrated_global_keys_v1`.
- Commands `issue.new_draft`, `view.save_active`, `view.save_as_new`, `view.dashboard.new_view`,
  `view.dashboard.apply`; `view.refresh_active` gained `full`.
- Menu items (File: New Issue, Save View, Save View as New; View: Refresh View, full download), keys on the
  unsaved strip's buttons and in the Refresh and New Issue tooltips, guides, audit § 9 rows.

## Deviations from plan

- **Tooltips landed last.** `SmatchetGridHeaderUi.cpp` was plan-locked by `input-ux-w4-keyboard-remainders` while
  the keys were built; the **Refresh** and **+ New Issue** tooltips were added after that plan merged, through
  `WithKeyLine` and `BoundHotkeyDisplayAll`.
- **No shared refresh function:** the command repeats the button's body (copy the view's query and fields,
  `SyncWithCurrentView`), written while that file was locked; only the button's tooltip changed.
- **Read-only:** `issue.new_draft` checks the Read-only preference only; a tracker-error banner, which also hides
  the button, is not consulted.
- **Latches** are frame counters (`viewSaveRequestFrames`, `viewSaveAsRequestFrames`, the two dashboard ones) and
  two `KeyboardStamp`s; `Ui/SmatchetUI.h` did not change. The save latches are read by the strip itself. The
  Scripts report lives in a new `Ui/SmatchetScriptsKeyboard.h`.
- **Strip hints** drop to plain buttons when the pane is too narrow for them, so Discard stays visible.
- **Stress test:** an architect pass stood in for `grill-with-docs`, which needs a user to question.

## Verification (actual)

- **Test-first:** the `ViewsEditorHeader` group was green (5/5) on unmodified product code before the change.
- **Bucket A:** 5414 test cases passed, 1 skipped, with `ActionKeysPure.test.cpp` and the new config cases.
- **Bucket E:** `global_action_keys.test.cpp` 8/8 (one case on the mobile Views page); the other groups that press the affected keys passed, the
  `TrackerFirstRun` / `TextField` pair through `test-ui-tracker-first-run-setup.sh` (it needs an unseeded profile).
- **Build gate:** `SmatchetStandalone` and `SmatchetCore_DX12` built with `ninja-iter-msvc`.
- **Manual residue:** none.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
1. flip the § Status header to `shipped`,
2. `git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,
3. regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.
