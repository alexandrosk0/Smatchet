# Plan — fixed-key table, shortcut guide and Help entry
<!-- plan-date: 2026-12-17 -->

> **Slug**: `shortcut-fixed-keys-help`
>
> **Status**: `shipped`

## Context

`docs/audits/INPUT_UX_AUDIT.md` findings #152, #153 and #158, the last Open shortcut findings (debt entry
`docs/self-improvement/categories/debt/2026-12-14-shortcut-parity-audit-findings.md`). The rebinding editor warns only
about clashes between rebindable commands, the guide omits default and fixed keys while saying every key is rebindable,
and the app has no way to open the list of keys (F1 and `?` do nothing). After this lands, one table of fixed keys
feeds the editor's warning, its System shortcuts section and the guide, and Help, Keyboard Shortcuts / F1 / `?` opens
the editor.

## Approach

A header-only table (`Config/FixedShortcuts.h`) lists every key the app reads directly: where it acts, what it does,
which chords, and whether the place is modal. A pure matcher (`Ui/FixedShortcutsPure.h`) answers "which fixed key does
this row's combo also trigger". A combo that the row's own built-in default holds never warns (Ctrl+S, F5, Delete and
Ctrl+Enter are shipped on purpose and are told apart by focus). A modal place only counts for the commands that run
under a modal (`GlobalShortcutAllowedUnderModal`). The guide's Fixed keys table is checked against the header by a
doctest, so it cannot drift. `app.shortcuts.open` reuses the `preferences.search.focus` hand-off, aimed at the
shortcut page's filter box, and is seeded into older configs once (`migrated_shortcuts_help_v1`).

## Interface contracts

- New command `app.shortcuts.open` (no args), registered in `BuiltinCommands_Ui.cpp`; runs from palette, CLI, MCP, Lua.
- Config: new bool `migrated_shortcuts_help_v1` (additive), in `ConfigManager` load / save / fresh-profile marking.
- Defaults: one new row, `app.shortcuts.open` = `F1`, `Shift+/`.
- `SmatchetPrefsSearchFocus.h`: add `OpenShortcutEditor(UiDrawSession&)`, `ShortcutFilterFocusPending()` and
  `TakeShortcutFilterFocusRequest()` beside `RequestPrefsSearchFocus()`.
- `PreferencesSectionChrome.h`: add `ExpandPrefsSection(UiDrawSession&, const char* sectionId)`.

## Files to modify

1. `Source/Core/include/Config/FixedShortcuts.h` (new) — the table.
2. `Source/Core/include/Ui/FixedShortcutsPure.h` (new) — the clash matcher.
3. `Source/Core/src/Ui/SmatchetPreferencesUi_Keybindings.cpp` — warning line, System shortcuts rows from the table,
   filter-focus request. (PR 2741 edits this file; after it merges.)
4. `Source/Core/src/Ui/SmatchetHotkeyCapture.cpp` — the same warning in the quick-bind popup. (After 2741.)
5. `Source/Core/src/Config/KeybindingsConfig.cpp` — default row. (After 2741.)
6. `Source/Core/include/Config/ConfigManager.h`, `src/Config/ConfigManager_Load.cpp`, `ConfigManager_Save.cpp` — flag
   and one-shot seed.
7. `Source/Core/src/Commands/Builtin/BuiltinCommands_Ui.cpp`, `include/Ui/SmatchetPrefsSearchFocus.h` — command.
8. `Source/Core/src/Ui/SmatchetUI_MainMenu.cpp` — Help, Keyboard Shortcuts.
9. `Source/Core/src/Ui/SmatchetUI.cpp` — a bare or Shift-only combo also stays out of the Scripts editor.
10. `Source/Core/src/SmatchetLocalization.cpp` — new strings (not done: see Deviations).
    Also `Source/Core/src/Ui/SmatchetPreferencesUi.cpp` (the focus hand-off), `SmatchetPreferencesUi_Shell.cpp` and
    `include/Ui/PreferencesSectionChrome.h` (open the collapsed shortcut section), and `src/Ui/AGENTS.md`.
11. `docs/guides/keyboard-shortcuts.md` — intro, complete default table, Fixed keys table.
12. `tests/Core/KeybindingsConfig.test.cpp`, `tests/Core/ConfigMigration.test.cpp`, `tests/ui/` — tests (existing files;
    no `tests/CMakeLists.txt` edit).
13. Audit § 9 rows and counts; debt entry.

## Existing utilities reused

- `ParseImGuiHotkey` / `FindShortcutConflict` grammar (`Ui/ImGuiHotkey.h`) for chord comparison.
- `GlobalShortcutAllowedUnderModal` (`Ui/DialogKeysPure.h`).
- `SeedDefaultRowSkippingHeldChords` (`ConfigManager_Load.cpp`) for the seed.
- `RequestPrefsSearchFocus` hand-off shape (`Ui/SmatchetPrefsSearchFocus.h`).
- `SMATCHET_TESTS_REPO_ROOT` for the guide doctest.

## Extraction sizing

N/A — nothing is extracted.

## UX Pillar callouts

- **Pillar 1**: the clash pass parses the fixed table once; per frame it compares POD structs only.
- **Pillar 2**: no I/O added.
- **Pillar 3**: table is constant data; an unparseable chord is skipped, and a doctest fails on one.
- **Pillar 4**: adds a keyboard path (F1, `?`) to the shortcut list.

## Perf-review-system gates

1. PR-fast CI — no scenario draws Preferences; N/A.
2. Pillar 2 static scanner — N/A, no sync I/O.
3. Dispatcher drain — N/A.
4. Visible-cue harness — N/A.
5. Marker inventory — N/A.

## Risks / non-goals

- The table is hand-kept: a new fixed key that nobody adds is missed. Accepted; the header says so, and
  `Source/Core/src/Ui/AGENTS.md` gets one line.
- `?` is `Shift+/` on a US layout only. Accepted; F1 and the Help item work on every layout.
- Non-goal: a separate cheat-sheet overlay; making any fixed key rebindable.

## Implementation handoff

N/A — single slice, orchestrator. Order: table and matcher, command and menu, then (after PR 2741) editor and default
row, then guide, audit, debt entry.

## Verification

- **Test-first**: covered — `tests/Core/KeybindingsConfig.test.cpp` (defaults), `tests/Core/ConfigMigration.test.cpp`
  (seeds), `tests/ui/keybindings_editor_rebind.test.cpp`, `tests/ui/keybindings_editor_table.test.cpp` (editor),
  `tests/ui/prefs_search_filter.test.cpp` (shortcut page).
- **Bucket A**: every table chord parses; matcher (default combo exempt, modal scope, clash); seed migration; the
  guide's Fixed keys and Default bindings tables against the header and `Defaults()`.
- **Bucket E**: F1 opens Preferences on Shortcuts with the filter focused; a rebind onto a fixed key shows the warning.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12`.
- **Doc validation**: `scripts/dev/test-docs.sh`.
- **Plan stress-test**: self-check against the audit rows; recorded in the PR.
- **Manual residue**: none.

## Open questions

None.

## Out of scope (flagged, not designed)

- `issue.new_draft` checks only the Read-only preference, not a tracker-error banner (the other bullet in the debt
  entry): moves to its own debt entry, not fixed here.

## Implementation log

- Table (`Config/FixedShortcuts.h`), matcher (`Ui/FixedShortcutsPure.h`), command `app.shortcuts.open`, Help entry,
  one-shot seed (`migrated_shortcuts_help_v1`), guide with Default bindings and Fixed keys tables.
- After PR 2741: warning in the editor row and the quick-bind popup, System shortcuts drawn from the table, filter
  caret, default row `F1` / `Shift+/`.

## Deviations from plan

- `Ui/SmatchetInput.{h,cpp}` gained `ClearSearch` (review finding: F1 from inside the settings search box would have
  had its query written back). Claim both files with the re-claim before the first push.
- Plan-lock narrowed while PR #2741 and templates S4 go first; their shared files are re-claimed after both merge.
- The French entries for the new texts were not added: `SmatchetLocalization.cpp` stayed under another branch's plan-lock for
  the whole effort. The texts fall back to English; debt entry `2026-12-17-fixed-key-strings-not-translated.md`.
- `app.shortcuts.open` drops any settings search query, and leaves the caret alone on the touch layout.
- The `issue.new_draft` bullet moved to `docs/self-improvement/categories/debt/2026-12-17-new-draft-ignores-tracker-banner.md`.
- Guide and table tests are in `tests/Core/KeybindingsConfig.test.cpp`; seed tests in `ConfigMigration.test.cpp`.
- The keybindings-table UI test collapses System shortcuts in its replica window: the longer section makes it
  scroll, and the test engine's lookup of a gone item then leaves the table off screen.

## Verification (actual)

- **Bucket A**: unit suite 5525 / 5525 on the final head (every table chord parses; matcher cases; seed migration; the
  guide's Fixed keys and Default bindings tables against the header and `Defaults()`).
- **Bucket E** (throwaway profile): PrefsSearchFilter 13/13 (F1 lands in the filter, expands a collapsed section, `?`
  waits for no caret, Help menu item, touch layout without the caret, System shortcuts lists every table row),
  KeybindingsTable 6/6 (fixed-key warning), Keybinding* 20/20 (quick-bind popup warning), GlobalActionKeys 8/8.
- **Build gate**: `ninja-iter-msvc` SmatchetStandalone + SmatchetCore_DX12 rc=0; `test-docs.sh` 19/19;
  `test-lint-rules.sh --diff origin/develop` clean (advisory `tu-line-ceiling` and comment-ratio only).
- **Review**: four rounds of the code-review agent; each High was a missing test and was fixed before push.
- **Manual residue**: none.

## Archive

1. flip § Status to `shipped`; 2. `git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`; 3. regen the index.
