# Plan — Input UX: keyboard paths for the sort editor, the filter popups and the grid columns
<!-- plan-date: 2026-12-14 -->

> **Slug**: `input-ux-w4-keyboard-remainders` (matches this file's basename without `.md`).
>
> **Status**: `shipped`
>
> **Usage**: authored with the `author-plan-doc` skill from `_plan-template.md`.

## Context

[`docs/audits/INPUT_UX_AUDIT.md`](../../audits/INPUT_UX_AUDIT.md) § 4.6 shipped half of its findings (PR #2440). Three are left and have no owner: **#71** (editing a view's sort needs the mouse), **#119** (the toolbar command filter has no keyboard commit; the debt entry `2026-11-22-gesture-keys-deferred.md` adds the other filter + list popups) and the columns half of **#138** (grid columns cannot be moved or resized from the keyboard). The files that blocked them are free.

After this lands, each of those actions has a keyboard path, and each drag source in the grid names its command.

## Approach

**Columns (#138).** Four commands, `grid.column.move_left` / `move_right` / `narrow` / `widen`, act on the active cell's column in the focused grid pane, or on the column named by their `column` arg. A command only leaves a request on the pane; the grid applies it after the table layout, next to the header-drag capture, so it obeys the same rule that only the pane's own view is written and autosaved. Without a `column` arg the grid window must have the keyboard, so a key pressed in another panel moves nothing. A request is dropped while a cell editor is open.

**Sort (#71).** "+ Add Sort Rule" becomes a popup holding the shared `FilterDropdown` (type to find, Up / Down, Enter, Esc). The rule rows become a list: a row is selected by the keyboard cursor (not while Alt is held, so ImGui's own Alt+arrow navigation does not drag the selection), and `ui.list.move_up` / `move_down` / `remove` act on it. A new `grid.sort.edit` command opens the popup. The column headers get a tooltip naming click and Shift+click.

**Popups (#119).** The toolbar editor's command filter and list, and the Keybindings *Add shortcut* popup, move onto `FilterDropdown` (the user's 2026-11-16 decision: no second list-navigation helper). *Add command* opens the command popup with the caret in its filter.

**Icon picker.** It stays a glyph grid (user decision, 2026-12-14): the arrows highlight a cell while the caret stays in the search box, and Enter picks it.

## Interface contracts

- **Commands** (registered by `RegisterGestureKeyCommands`):

  | Command | Args | Default key |
  |---|---|---|
  | `grid.column.move_left` | `column` (string, default `""` = active cell's column) | `Alt+Left` |
  | `grid.column.move_right` | `column` | `Alt+Right` |
  | `grid.column.narrow` | `column` | `Alt+-` |
  | `grid.column.widen` | `column` | `Alt+=` |
  | `grid.sort.edit` | none | `Alt+Shift+S` |

  Each returns `{"requested": true}`. A `column` that the focused pane does not draw is a `ValidationError`.
- **`GridPane`** (`Source/Core/include/GridPane.h`) gains the pending column request and the pending sort-popup request, both frame-stamped, and the selected sort rule index.
- **`ViewColumnsPure.h`** gains pure helpers: move a column one place in the drawn order (the frozen first column never moves and nothing moves before it), step a column width, and move one sort rule.
- **Config:** `TrackerConfig::MigratedGridColumnKeysV1` (`migrated_grid_column_keys_v1`) seeds the five new default bindings once into an existing config, with the skip-if-bound contract of the earlier seeds.
- **No** change to view storage, cache or MCP wire shape beyond the new commands' schemas.

## Files to modify

1. `Source/Core/include/ViewColumnsPure.h` — the pure helpers.
2. `Source/Core/include/GridPane.h` — the pending requests and the sort-rule selection.
3. `Source/Core/src/Commands/GestureKeyCommands.cpp` — the five commands.
4. `Source/Core/src/Config/KeybindingsConfig.cpp` — the defaults.
5. `Source/Core/include/Config/ConfigManager.h`, `Source/Core/src/Config/ConfigManager_Load.cpp`, `Source/Core/src/Config/ConfigManager_Save.cpp` — the seed flag.
6. `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp` — apply the column request, the header tooltip, the `keyboard-equivalent` marker.
7. `Source/Core/src/Ui/SmatchetGridColumnInteraction.cpp` — the `keyboard-equivalent` marker.
8. `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp` — the sort popup (#71).
9. `Source/Core/src/Ui/SmatchetToolbarUi.cpp`, `Source/Core/include/Ui/SmatchetToolbarUi.h`, `Source/Core/src/Ui/SmatchetToolbarUi_detail.h` — the command popup (#119); drop the matcher helpers it no longer uses.
10. `Source/Core/src/Ui/SmatchetPreferencesUi_Keybindings.cpp` — the Add shortcut popup (#119).
    `Source/Core/include/Ui/SmatchetIconPickerUi.h`, `Source/Core/src/Ui/SmatchetIconPickerUi.cpp` — arrow selection in the icon grid (tests in `tests/Core/IconCatalog.test.cpp`, `tests/ui/toolbar_append_cache_cue.test.cpp`).
11. `Source/Core/src/SmatchetLocalization.cpp` — French rows for the new strings.
12. `scripts/dev/test-drag-keyboard-equivalent.sh` — drop the two grid rows from the pending list.
13. `docs/guides/keyboard-shortcuts.md`, `docs/audits/INPUT_UX_AUDIT.md` § 9, `docs/self-improvement/categories/debt/2026-11-22-gesture-keys-deferred.md`, `Source/Core/src/Ui/AGENTS.md` if a grid invariant changes.
14. `tests/Core/ViewColumnsPure.test.cpp`, `tests/Core/ToolbarEditorPure.test.cpp`, `tests/Core/KeybindingsConfig.test.cpp`, `tests/Core/ConfigMigration.test.cpp`, `tests/ui/grid_header_drag.test.cpp`, `tests/ui/funcsize_main_ui_smoke.test.cpp`, `tests/ui/dialog_contract_forms.test.cpp`, `tests/ui/keybindings_editor_rebind.test.cpp`.

No new source or test file, so no CMake list edit (`tests/CMakeLists.txt` is held by `att-w3-s2-staging-store`).

## Existing utilities reused

- `smatchet::dropdown::DrawBody` (`Source/Core/include/FilterDropdown.h`) — filter + highlight + Enter for all three lists.
- `smatchet::ui::TakeGestureKeyForCurrentWindow` (`Source/Core/include/Ui/GestureKeys.h`) — `ui.list.*` on the sort rules.
- `ReorderViewColumns`, `EffectiveColumnWidth`, `SanitizeViewColumnWidth` (`Source/Core/include/ViewColumnsPure.h`) — column order and width.
- `GridPane::gridSearchFocusFramesLeft` pattern — a command leaves a request, the draw consumes it.
- `MigrateGestureKeybindingsV1` (`ConfigManager_Load.cpp`) — the seed-once shape.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted or split.

## UX Pillar callouts

- **Pillar 1 (perf, 6.94 ms):** one integer compare per frame for a pending request. The popups build their item list only while open. Nothing is added to the per-cell path.
- **Pillar 2 (never freezes):** no I/O. Autosave stays on the existing debounced path.
- **Pillar 3 (never crash):** every column and rule index is bounds-checked in the pure helpers.
- **Pillar 4 (accessibility):** the point of the plan.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI:** fires on the standard set; the grid scroll scenarios cover the changed table code.
2. **Pillar 2 static scanner:** N/A — no sync I/O added.
3. **Dispatcher drain:** N/A — untouched.
4. **Visible-cue bucket-E harness:** N/A — no new stall path.
5. **Marker inventory:** N/A — no new markers.

## Risks / non-goals

- **Key conflicts.** `Alt+Left` / `Alt+Right` / `Alt+-` / `Alt+=` / `Alt+Shift+S` are unbound today. The grid's cursor keys ignore every Alt chord, and a character typed with Alt alone starts no cell edit. AltGr is Ctrl+Alt, so none of them collides with it.
- **Parallel work.** The tab-key and global-key sessions add their own seed flags beside this one, and PR #2741 edits the Keybindings tab outside the Add popup. Expected: a textual merge, resolved on rebase.
- **Popup under a modal.** The command popup opens inside the Customize Toolbar modal. Esc must close only the popup; the dialog tests pin it.
- **Non-goals.** The Views-dashboard row-reorder rebind, `--strict` for the drag check and column resize on read-only tables stay in their backlog entries.

## Implementation handoff

Single slice, orchestrator. Owner `Source/Core/src/Ui`, with Commands and Config touch points. Order: characterization tests; pure helpers and commands; grid; sort popup; the two popups; docs.

## Verification

- **Test-first:** the sort popup's add / remove, the toolbar command pick and the Keybindings Add popup get characterization tests before any product commit. The command filter's matching is covered by `funcsize_main_ui_smoke` and `ToolbarEditorPure.test.cpp`, the Add command caret by `dialog_contract_forms`, column order and width storage by `ViewColumnsPure.test.cpp` and `grid_header_drag`, the default bindings by `KeybindingsConfig.test.cpp`. The commands themselves are new behaviour.
- **Bucket A:** column move / width step / sort-rule move helpers, the new defaults, the seed migration.
- **Bucket E:** `JiraDeterministic` cases in `grid_header_drag.test.cpp` for the column keys (move, frozen column, resize) and the sort popup by keyboard alone; the toolbar and Keybindings popups by typing and Enter.
- **Bash:** `bash scripts/dev/test-drag-keyboard-equivalent.sh` and `--selftest`.
- **Build gate:** `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12`.
- **Doc validation (blocks plan-doc PRs — keep this bullet):** `scripts/dev/test-docs.sh`.
- **Plan stress-test — `grill-with-docs` (keep this bullet):** terms checked against the audit § 3 contract and the Ui leaf `AGENTS.md`; outcome in § Verification (actual).
- **Manual residue:** none planned.

## Open questions

None. **Icon picker:** decided by the user on 2026-12-14 (relayed by the coordinating session): keep the glyph grid and add arrow-key selection; do not move it onto `FilterDropdown`.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md` and `docs/self-improvement/categories/` for stray references to anything deferred here.

- Views-dashboard row reorder onto `ui.list.*` — stays in the gesture-keys debt entry.
- `--strict` on the drag check in CI — stays until that site is marked.
- Column resize on read-only tables — shipped later as `ui.table.column_grow` / `ui.table.column_shrink`.

## Implementation log
One PR. Characterization commit for the three pointer flows, then one product commit: pure helpers and the five commands, the grid column request, the sort popup, the two filter popups, docs and tests.

## Deviations from plan
- The bucket-E grid cases live in `grid_header_drag.test.cpp`, not `grid_spreadsheet_keys.test.cpp`: the `input-ux-grid-edit-keys` plan-lock claimed that file first. The sort-popup characterization case written there was replaced by `GridSortRules_ByKeyboard`, which also pins the rule's `X`.
- `ToolbarEditor_CommandFilterIsFuzzy` and the `RankCommandMatches` / `CommandNameMatchRanges` doctests are gone with the matcher they pinned; the command list now matches through `FilterDropdown`, which has its own cases.
- `grid.sort.edit` turns the keyboard cursor on. Without that, Enter did nothing in a popup opened by key after a mouse click (found by `GridSortRules_ByKeyboard`).

## Verification (actual)
*(populated post-ship)*

## Archive (post-ship — DO IN THIS PR, never a follow-up)
1. flip the § Status header to `shipped`,
2. `git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,
3. regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.
