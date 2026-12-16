# Plan — Input UX: File > Exit and the standard Edit menu (#159)
<!-- plan-date: 2026-12-15 -->

> **Slug**: `input-ux-menu-edit-items` (matches this file's basename without `.md`).
>
> **Status**: `shipped`
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

`docs/audits/INPUT_UX_AUDIT.md` #159: the File menu has no Exit, the Edit menu holds only Copy (with a literal
"Ctrl+C"), and Select All and a duplicate Copy Selection sit under Selection. The grid keys that Undo, Redo, Cut and
Paste stand for now exist (#154 redo, #155 Delete / Ctrl+X, PR #2751), but none has a menu entry, so a user cannot
find them from a menu.

After this lands: File ends with **Exit** (hint Alt+F4, dispatches `app.quit`); Edit holds **Undo, Redo, Cut, Copy,
Paste, Select All**, each greyed out when it does not apply to the focused grid pane and each running the same code
as its key; Selection holds Clear Selection only (the duplicate Copy Selection item is gone).

Out of this PR (waits for another session): **New Issue** and **Save** menu items. Their commands (`issue.new_draft`,
`view.save_*`, #148 / #149) are in the `global-action-keys` plan-lock (owner
session `global-keys`; its plan is still on that session's branch), which lists `SmatchetUI_MainMenu.cpp` for those items itself. #159 stays partly open for
them: the audit row names them as remaining.

## Approach

One PR, all in `SmatchetUI_MainMenu.cpp` plus the grid code the items route into.

- **Exit.** Last item of File, after a separator, `MenuItem("Exit", "Alt+F4")` → `DispatchMenuCommand(ctx,
  "app.quit")` (Palette source: not an automation source, so the destructive-confirm gate does not apply, like a
  palette click). Not drawn in the Unreal-embedded build (`SMATCHET_EMBEDDED_IN_UNREAL`): the overlay has its own Close
  button and must not quit the engine.
- **Edit menu order**: Undo, Redo | Cut, Copy, Paste | Select All. All act on `d.focusedPane()` (ADR-0018).
  - **Undo / Redo** call `UndoNewestGridEntry` / `RedoNewestGridEntry` with the focused pane id, the functions the
    keys call (`ApplyUndoRedoKeys`). No second write path; the "field changed meanwhile" conflict check, the target
    latch and the read-only block come with them. When an undo toast is live, the key defers to the toast; the menu
    click undoes directly and the toast's own undo then finds its entry gone (`UndoGridEntryById` checks `Contains`).
  - **Cut / Paste** leave `gs.BulkCommand` on the focused pane's `SpreadsheetState`; `RunGridBulkCommand` (run at the
    top of `drawActiveProjectGridCursorKeys`, whatever has the focus) consumes it the same frame, the same way an
    editor's Ctrl+Enter and the cell menu do. Cut becomes a new `GridBulkCommand::Cut` value whose case in
    `RunGridBulkCommand` does the key's two steps (copy the selection, or the active cell when nothing is selected,
    then `RunClear`); `BulkCommandFromKeys` returns `Cut` for Ctrl+X, so the key and the menu share the copy half
    (`CopyForCut` moves from `SmatchetActiveProjectGridKeys.cpp` to the Paste TU beside `RunClear`).
  - **Copy** keeps its `CopyGridRectAsTsv` call; **Select All** moves from Selection, still `selectAllGridRows`.
  - **Enabled state** is a pure function, `ComputeEditMenuState` in new `Ui/EditMenuPure.h`: inputs are "grid has
    rows and columns", "has a selection or an active cell", "read-only mode", "pane has an undo entry", "pane has a
    redo entry"; outputs one bool per item. Undo / Redo / Cut / Paste are off in read-only mode (the keys show a
    read-only toast; a greyed menu item is the menu's way to say the same). `History` gains `Has(paneId, Stack)`
    (pure, doctested) for the two entry flags.
- **Hints are fixed strings, not `MenuShortcut` lookups.** The task text asks for `MenuShortcut` on every new item so
  the hint follows a rebind. That works only for a registry command, and none of these has one: Ctrl+Z / Ctrl+Y /
  Ctrl+Shift+Z / Ctrl+X / Ctrl+C / Ctrl+V / Ctrl+A are fixed grid chords (`ApplyGridChords`, `GridSelectAllRows`) that
  the rebinding editor cannot move (audit #153 owns the table of fixed chords). Registering them as commands would
  fire every press twice (the registry dispatch and the grid handler) and widen the change into the key table
  other sessions hold. So each hint is a named constant that states it is fixed; Exit's Alt+F4 is the OS's. Only
  where a registry binding exists (none here) does `MenuShortcut` apply. Recorded under § Deviations.
- **Selection menu** drops Select All and Copy Selection and keeps Clear Selection (still `MenuShortcut`). The grid's
  Ctrl+C test (`SmatchetActiveProjectGridCells.cpp:804`) is not touched: Ctrl+Shift+C keeps working by accident, and
  no menu item names it any more.
- **Localization.** New labels go through the label wrapper (English source → table): add `menu.undo`, `menu.redo`,
  `menu.cut`, `menu.exit` (Copy and Paste already have source-keyed entries); delete `menu.copy_selection` (no caller left).
- **Docs.** `docs/guides/keyboard-shortcuts.md` gets an "Edit and File menu" note (items, that the keys are fixed and
  which sit where); audit § 7.14 #159 text, § 9 row and totals.

## Interface contracts

No tracker / command / MCP / Lua / save-format change; no new command id; no config key. C++ surface:

- `smatchet::grid::undo::History::Has(const std::string& paneId, Stack) const` (`Ui/GridUndoPure.h`).
- `GridBulkCommand::Cut` in `SpreadsheetState.h` (the enum's switch sites: `RunGridBulkCommand` only; checked).
- `smatchet::ui::EditMenuInputs` / `EditMenuState` / `ComputeEditMenuState(const EditMenuInputs&)` in new header-only
  `Source/Core/include/Ui/EditMenuPure.h`.

## Files to modify

1. `Source/Core/src/Ui/SmatchetUI_MainMenu.cpp` — Exit; Edit menu rebuild; Selection trimmed. File menu gets one
   appended block only (the `global-action-keys` slice adds its items at the top: keep hunks apart).
2. `Source/Core/include/Ui/EditMenuPure.h` (new) — enabled-state rules.
3. `Source/Core/include/Ui/GridUndoPure.h` — `History::Has`.
4. `Source/Core/include/SpreadsheetState.h` — `GridBulkCommand::Cut`.
5. `Source/Core/src/Ui/SmatchetActiveProjectGridPaste.cpp` — `Cut` case and `CopyForCut` (moved).
6. `Source/Core/src/Ui/SmatchetActiveProjectGridKeys.cpp` — Ctrl+X returns `Cut`; `CopyForCut` removed.
7. `Source/Core/src/SmatchetLocalization.cpp` — the labels above.
8. `docs/guides/keyboard-shortcuts.md`, `docs/audits/INPUT_UX_AUDIT.md`, the shortcut-parity debt entry.
9. Tests: `tests/Core/EditMenuPure.test.cpp` (new) and `tests/CMakeLists.txt` (two list entries, as `GridUndoPure`),
   `tests/Core/GridUndoPure.test.cpp` (cases for `Has`), `tests/ui/grid_spreadsheet_keys.test.cpp` (menu cases; same
   fixture and script as the key cases).

## Existing utilities reused

- `UndoNewestGridEntry` / `RedoNewestGridEntry` (`SmatchetGridUiSupport.h`) — the key path for undo / redo.
- `SpreadsheetState::BulkCommand` + `RunGridBulkCommand` — the single entry of the bulk writes (`Source/Core/src/Ui/AGENTS.md` § Grid).
- `DispatchMenuCommand`, `GridSelectAllRows`, `CopyGridRectAsTsv` (`SmatchetUI_MainMenu.cpp` today).
- `AppController::SetRequestAppQuitHandler` — the test's quit probe.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — one helper (`CopyForCut`) moves between two TUs; no file is split.

## UX Pillar callouts

- **Pillar 1**: the Edit items read a few flags and one `History::Has` (a linear scan of at most 50 entries) only
  while the Edit menu is open (`BeginMenu` returns true).
- **Pillar 2**: no new blocking call; writes go through the existing edit pipeline.
- **Pillar 3**: Cut / Paste leave a request on the pane's `SpreadsheetState` that is consumed the same frame or
  cleared by `ClearBulkCommand` when the grid has no rows; no pointer is kept.
- **Pillar 4**: every item is a menu entry with its key shown; nothing is mouse-only.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI** — fires; the menu and the grid key handler are not in a perf scenario's hot path.
2. **Pillar 2 static scanner** — no new blocking call.
3. **Dispatcher drain** — N/A, not touched.
4. **Visible-cue bucket-E harness** — N/A, no new stall path.
5. **Marker inventory** — N/A, no `SMATCHET_UI_PERF_SCOPE` added.

**Pre-push local check**: build + `scripts/dev/test-all.sh` once, plus the DX12 dual-target build (`Source/Core` is touched).

## Risks / non-goals

- **Collision with `global-action-keys`** on `SmatchetUI_MainMenu.cpp` and `docs/guides/keyboard-shortcuts.md`: this
  slice touches the File menu's tail and the Edit / Selection functions only; the session was told. Whichever PR lands
  second rebases.
- **Open PR #2746** edits the grid copy / paste files: `SmatchetActiveProjectGridPaste.cpp` may need a rebase.
- `GridBulkCommand::Cut` runs `RunClear` after the copy: a clear that is refused (required field) has still copied,
  as Ctrl+X does today.
- Hints cannot follow a rebind because the keys are fixed (above); #153 revisits when it adds the fixed-chord table.
- Non-goals: New Issue / Save items (`global-action-keys`); making the grid chords rebindable (#153); removing the
  accidental Ctrl+Shift+C; a Delete item (not in the finding).

## Implementation handoff

Single slice, owner `Source/Core/src/Ui` (grid + main menu).

- **Write set**: the files in § Files to modify; nothing else.
- **Pre-resolved decisions**: fixed hints, not `MenuShortcut` (above); `Cut` as a `GridBulkCommand` value rather than
  a menu-side copy-then-clear; Exit hidden in the Unreal-embedded build.
- **Inline inventory**: menus `SmatchetUI_MainMenu.cpp:294-353`; Ctrl+X `SmatchetActiveProjectGridKeys.cpp:276-308`;
  `RunGridBulkCommand` `SmatchetActiveProjectGridPaste.cpp:370`; `app.quit` `BuiltinCommands_App.cpp:109`.
- **Order**: characterization (the existing Ctrl+X test stays green after the `Cut` move), then product code, docs last.

## Verification

- **Test-first (keep this bullet)**: the Ctrl+X, Ctrl+Z and Ctrl+Y cases in `grid_spreadsheet_keys.test.cpp` pin the
  key paths the menu now shares; they stay green on unmodified code and after the `Cut` move.
- **Bucket A**: `EditMenuPure.test.cpp` — each item's enabled flag over the input truth table (no rows, no cell,
  selection only, active cell only, read-only, undo / redo availability); `GridUndoPure.test.cpp` — `Has` per pane and
  stack, redo cleared by a new edit.
- **Bucket E** (`scripts/dev/test-ui-grid-spreadsheet.sh`, filter `GridSpreadsheet`): menu cases — Edit lists the
  items in order with their hints and Select All is gone from Selection; Undo is off until an edit exists, then undoes
  the cell; Redo puts it back; Paste writes the clipboard value onto the active cell; Cut copies the cell and clears
  it, one Undo restores it; Copy fills the clipboard; Select All selects every row; read-only greys the write
  items; File > Exit calls the quit handler (a counting handler installed by the test).
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12`, then
  `scripts/dev/test-all.sh` once.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: the canonical `scripts/dev/test-docs.sh` suite green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: stress-test this plan against the domain model before
  finalising; outcome recorded in § Deviations.
- **Manual residue**: none planned.

## Open questions

None — the fixed-hint decision follows from the keys having no registry command; the coordinator is told in the
hand-over note and can overrule it before merge.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and
`docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- New Issue and Save menu items: follow-up inside `global-action-keys` (#148, #149).
- Rebindable / table-listed fixed chords: #153. Guide table completeness: #152. Help > Keyboard Shortcuts: #158.

## Implementation log
- **One PR (#159, partly).** File > Exit (`app.quit` through `DispatchMenuCommand`, hidden in the Unreal-embedded build); Edit =
  Undo, Redo, Cut, Copy, Paste, Select All on the focused pane; Selection keeps Clear Selection. Undo / Redo call
  `UndoNewestGridEntry` / `RedoNewestGridEntry`; Cut / Paste leave a `GridBulkCommand` (new `Cut` value: copy, then
  `RunClear`; `CopyForCut` moved into the Paste TU, Ctrl+X returns `Cut`). Enabled state is `ComputeEditMenuState`
  (`Ui/EditMenuPure.h`); `History::Has` feeds the Undo / Redo flags. `menu.copy_selection` dropped from the table;
  `menu.undo`, `menu.redo`, `menu.cut`, `menu.exit` added (Copy and Paste use the source-keyed entries at `Source/Core/src/SmatchetLocalization.cpp:44` and `:1628`).

## Deviations from plan
- **#159 is Partly, not Done.** The audit's own definition of Done ("the change the finding asks for is in the code")
  is not met until the New Issue and Save items exist; `global-action-keys` adds their commands and menu items. The
  § 9 row says so and the totals were recounted from the rows (Done 93, Partly 18, Open 48).
- **Fixed hints, not `MenuShortcut` lookups** (as the plan decided): the Edit keys are fixed grid chords with no registry
  command, so the hint cannot follow a rebind; `MenuShortcut` would only ever return its fallback.
- **Bucket E does not click Exit.** The harness ends its run through the same `app.quit` handler, and the test engine has
  no way to put the host's handler back after replacing it. The test checks Exit is drawn and on; the dispatch is the
  one line `DispatchMenuCommand(ctx, "app.quit")`, and the registry command is covered by `BuiltinFacetCommands.test.cpp`.
- A move already makes the active cell the selection (guide: "so `Ctrl+C` copies it"), so Copy is on with an active cell
  and goes off only after Esc; the plan's "Copy needs a selection" is tested that way.
- **Code-review finding (High) fixed before the commit.** A Cut or Paste clicked while the focused grid pane sits behind
  another dock tab would stay queued (the pane skips its body) and run when the tab is shown, writing whatever the
  clipboard then holds. The pane's early return for a hidden window now clears the request, and `EditMenuInputs::PaneDrawn`
  (the pane window's `Hidden` / `SkipItems` state from last frame) greys Cut and Paste out. Covered by a bucket-A case;
  bucket E has no dock-over-the-grid primitive in this fixture, so the hidden-tab click itself is untested (residue).
- Reviewer nit kept as is: the menu's Undo acts while an undo toast is up (Ctrl+Z defers to the toast); a later click on
  the toast's Undo finds the entry gone and says "Nothing to undo". File > Exit sits in the first-run-locked block; Alt+F4 still works.
- `grill-with-docs` stress-test: no `CONTEXT*.md`, ADR or leaf `AGENTS.md` names the Edit menu, Copy Selection or the
  Exit item, so no domain doc changed; `Source/Core/src/Ui/AGENTS.md` § Grid already says the bulk writes' "menu items"
  leave a `BulkCommand`, which is what Cut and Paste now do. The one stale mention of Copy Selection outside frozen
  plans is the audit text of #152 / #159 (history of the finding).

## Verification (actual)
- Bucket A: `EditMenuPure.test.cpp` (5 cases) and the new `History::Has` case pass (`-tc="EditMenu*,History*"`, 19 cases).
- Bucket E: `scripts/dev/test-ui-grid-spreadsheet.sh` 24 of 24 pass, including the new
  `Menu_EditItemsRunTheSamePathsAsTheKeys` and every earlier key case (Ctrl+X / Ctrl+Z / Ctrl+Y paths unchanged). One
  solo run of the new case ended in a child crash code after its "Success" line; two more solo runs and the group run
  were clean (not reproduced).
- Build: `ninja-test-msvc` (unit rig), `ninja-ui-test-msvc` SmatchetStandalone, `ninja-iter-msvc` SmatchetStandalone and
  SmatchetCore_DX12 all build. `scripts/dev/test-docs.sh` red only on a dangling plan reference, fixed.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
3. *regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.*
