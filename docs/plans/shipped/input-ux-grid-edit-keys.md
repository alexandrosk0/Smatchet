# Plan — grid edit keys: redo, clear / cut, edge jumps
<!-- plan-date: 2026-12-14 -->

> **Slug**: `input-ux-grid-edit-keys` (matches this file's basename without `.md`).
>
> **Status**: `shipped`
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

[`docs/audits/INPUT_UX_AUDIT.md`](../../audits/INPUT_UX_AUDIT.md) § 7.14 (shortcut parity) reports three gaps on the Active Project grid: **#154** no redo (Ctrl+Y and Ctrl+Shift+Z do nothing outside a text field), **#155** Delete clears nothing and Ctrl+X does not cut, **#156** Ctrl+Arrow does not jump to an edge and Ctrl+Space does not select the column. The cell cursor, the edit pipeline, the bulk request and the undo history these need shipped with [`docs/plans/shipped/input-ux-w3-grid-spreadsheet.md`](input-ux-w3-grid-spreadsheet.md), which listed redo as out of scope. After this lands the three keys behave as they do in a spreadsheet.

## Approach

**Redo mirrors undo.** `GridUndoPure.h` gets a second stack. Undoing an entry records its inverse (what the undo writes) as an entry on the redo stack, settled by the same commit results. Redo takes it and records that entry's inverse back on the undo stack. So both directions are one code path: same "still saving" answer, same "changed meanwhile" refusal, same tracker-switch drop, same 50-entry bound. A new edit in a pane clears that pane's redo stack. A redone edit raises the undoable "saved" toast, so Ctrl+Z still hits the newest change.

**Delete and Ctrl+X are one more bulk command.** `GridBulkCommand::Clear` picks the cells Ctrl+C would copy (selected rows: every column; else the cell range; else the active cell), and hands one column write per column to `RequestBulkFieldEdit`, the entry paste and fill-down use. Ctrl+X runs the copy and then that command. A required field (summary, status, issue type, project, or `IsRequired`) refuses with a toast naming it; read-only, rich-text and id cells are skipped and counted; cells already empty are left out silently. The entries one key press records share a group id, so one Ctrl+Z undoes them all (a paste over several columns gains the same).

**A clear must be restorable, or must ask.** A cleared date records its stored value, which is what the date editor writes. A cell whose old value cannot be written back (a user or other lazily filled list, a cascading select) is cleared only after a confirm that says it cannot be undone, whatever the cell count.

**Ctrl+Arrow** maps to two new cursor moves (column top / bottom) and the existing Home / End. **Ctrl+Space** makes the active column the cell range.

The keys are fixed grid keys, like Ctrl+Z, Ctrl+V and Ctrl+D. None of #154 to #156 asks for a rebindable command, and `KeybindingsConfig` is not touched.

## Interface contracts

No tracker interface, MCP schema, Lua binding, config key or storage format changes. In-memory and pure-header changes only:

- `smatchet::grid::undo`: `enum class Stack { Undo, Redo }`; `Entry::GroupId`; `History::Push(Entry, Stack = Stack::Undo)`; `History::BeginGroup()` / `EndGroup()`; `History::TakeNewest(paneId, Entry&, Stack)` (nothing while the entry or a group mate is pending); `History::TakeMate(groupId, Entry&, Stack)`, `GroupPending(groupId, Stack)`, `GroupOf(id)`; `History::Take(id, Entry&)` takes one entry; `History::ClearRedo(paneId)`. `Contains`, `MarkLanded`, `MarkFailed` and `DropIf` cover both stacks.
- `smatchet::grid::cursor::Move`: `ColumnTop`, `ColumnBottom`.
- `smatchet::grid::paste`: `enum class ClearVerdict { Clearable, Required, NotClearable }`; `ResolveCellClear(field, out)`; `CanRestore(field, shownValue)`.
- `PendingFieldEdit::IsRedo`, `BulkFieldEditJob::IsRedo`, `GridUndoContext::ToastUndoId`, `PendingBulkConfirm::NotUndoable`; `RequestBulkFieldEdit(..., int notUndoable = 0)`; `BulkInverseJob` (target, entry id, redo flag) replaces the undo-target pointer of the per-row `StartBulkFieldEdit`; `GridBulkCommand::Clear`; `RedoNewestGridEntry(app, d, paneId)`; `SpreadsheetState::DeleteKeyElsewhere`.

## Files to modify

1. `Source/Core/include/Ui/GridUndoPure.h`: redo stack, groups.
2. `Source/Core/include/Ui/GridCursorPure.h`: column top / bottom moves.
3. `Source/Core/include/Ui/GridPastePure.h`, `Source/Core/src/Ui/GridPastePure.cpp`: clear verdict and restore check.
4. `Source/Core/src/SmatchetGridFieldEditPipeline.cpp`: record the inverse of an undo / redo, clear the redo stack on a new edit, group undo, record a cleared date, dismiss the toast button of a taken entry.
5. `Source/Core/include/Ui/SmatchetUiSession.h`, `Source/Core/include/Ui/BulkFieldEditPure.h`, `Source/Core/include/Ui/SmatchetGridUiSupport.h`, `Source/Core/include/SpreadsheetState.h`: the members above.
6. `Source/Core/src/Ui/SmatchetActiveProjectGridKeys.cpp`: Ctrl+Y, Ctrl+Shift+Z, Delete, Ctrl+X, Ctrl+Arrow, Ctrl+Space.
7. `Source/Core/src/Ui/SmatchetActiveProjectGridPaste.cpp`: the clear command.
8. `Source/Core/src/Ui/SmatchetGridBulkRequest.cpp`: group the writes of one command; the cannot-be-undone confirm.
9. `Source/Core/src/Ui/SmatchetGridFacetChipsUi.cpp`: a focused chip keeps Delete.
10. `Source/Core/src/SmatchetLocalization.cpp`: new strings.
11. `tests/Core/GridUndoPure.test.cpp`, `tests/Core/GridCursorPure.test.cpp`, `tests/Core/GridPastePure.test.cpp`, `tests/ui/grid_spreadsheet_keys.test.cpp`.
12. `docs/guides/keyboard-shortcuts.md`, `Source/Core/src/Ui/AGENTS.md`, `docs/audits/INPUT_UX_AUDIT.md`, `docs/self-improvement/categories/debt/2026-12-14-shortcut-parity-audit-findings.md`.

No new translation unit or test file, so no CMake edit.

## Existing utilities reused

- `RequestBulkFieldEdit` (`SmatchetGridBulkRequest.cpp`): skips, confirm, single edit or bulk job.
- `CopyGridRectAsTsv` (`SmatchetGridUiSupport.cpp`): Ctrl+X copies exactly what Ctrl+C does.
- `RunInverse` / `FilterUndoConflicts` / `ReconcileUndoTargets` (pipeline): redo reuses all three.
- `SmatchetToastManager::CommitUndo`: takes the Undo button off a toast whose entry is already undone.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A. Nothing is split.

## UX Pillar callouts

- **Pillar 1 (perf)**: no per-cell work added; the commands run once per key press. A clear is capped at `cursor::kMaxPasteCells`, like a paste.
- **Pillar 2 (no UI-thread stall)**: all writes go through the existing worker pipeline.
- **Pillar 3 (never crash)**: row and column indices are bounds-checked as in the paste path.
- **Pillar 4 (keyboard access)**: this is keyboard access; a destructive clear that cannot be undone asks first.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI**: fires (`priority-grid-scroll`); no per-cell path changes.
2. **Pillar 2 static scanner**: N/A, no new sync I/O.
3. **Dispatcher drain**: N/A.
4. **Visible-cue bucket-E harness**: N/A.
5. **Marker inventory**: N/A, no new marker.

## Risks / non-goals

- **Accidental Delete over many rows.** More than 10 cells ask first; a clear that cannot be undone always asks; everything else is one Ctrl+Z.
- **Delete is also `ui.list.remove` and the facet-chip remove key.** The grid takes it only while it is focused with an active cell or selection, and not while a chip holds focus.
- **The tracker's own required fields** (Jira per-issue-type create fields) are not known to the grid; the tracker rejects the write and the cell shows its error, as for a normal edit.
- **Open PR #2746** edits the paste, pipeline and bulk-request files. Those files are left out of this plan-lock so its pushes are not refused; whichever merges second rebases.
- Non-goals: Edit-menu Undo / Redo / Cut items (#159); rebindable grid keys; a move-on-paste cut; a redo button on a toast.

## Implementation handoff

N/A — single slice, grid-engine (`Source/Core/src/Ui/AGENTS.md` § Grid), this session.

## Verification

- **Test-first**: undo semantics are pinned by `tests/Core/GridUndoPure.test.cpp` and the `Undo_*` cases of `grid_spreadsheet_keys.test.cpp`; cursor moves by `GridCursorPure.test.cpp` and the arrow cases; paste and bulk writes by `GridPastePure.test.cpp` and the `Bulk_*` cases. The new behaviour is additive: none of the new keys does anything today.
- **Bucket A**: redo stack, groups, redo clearing; column moves; clear verdicts and restore check.
- **Bucket E**: real Ctrl+Y / Ctrl+Shift+Z, Delete, Ctrl+X, Ctrl+Arrow, Ctrl+Space on the `grid-spreadsheet` lane.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12`.
- **Doc validation**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs`**: terms reused from the W3 plan (active cell, range, selection, entry); no new domain term.
- **Manual residue**: none.

## Open questions

None.

## Out of scope (flagged, not designed)

**Deferral residue-sweep**: run before finalising.

- #159 menu items for Undo, Redo, Cut: owned by the audit's debt entry.
- #153 fixed-key conflict table: the new keys join the fixed keys it lists.

## Implementation log

One PR, 2026-12-14, all of § Files to modify.

- Redo: second stack and groups in `GridUndoPure.h`; `RunTaken` in the pipeline serves both directions.
- Delete / Ctrl+X: `ClearCells` / `RunClear` in `SmatchetActiveProjectGridPaste.cpp`; `ResolveCellClear` / `CanRestore` in `GridPastePure.cpp`.
- Ctrl+Arrow / Ctrl+Space: `SmatchetActiveProjectGridKeys.cpp`, `GridCursorPure.h`.

## Deviations from plan

- **A recorded clear asks `CanRestore` first.** Review found that recording and the cannot-be-undone confirm used two different date predicates; both now answer from `CanRestore`.
- **Two more tests than listed**: a datetime round-trip in `tests/Core/TrackerFieldPayloadPure.test.cpp`, and a bucket-E case for a two-column paste undone, redone and undone again.
- **Not covered end to end**: the cannot-be-undone confirm (the `grid-spreadsheet` fixture has no user field) and the facet-chip exclusion for Delete. `GridPastePure.test.cpp` pins the restore check behind the first.

## Verification (actual)

- `ninja-test-msvc`: 5217 test cases passed, 0 failed, 1 skipped.
- `test-ui-grid-spreadsheet` (local): 23 of 23 passed.
- `ninja-iter-msvc` `SmatchetStandalone` and `SmatchetCore_DX12`: built.
- `test-lint-rules.sh --diff origin/develop`: passed; `tu-line-ceiling` advisory on three files.
- The grid UI tests read the physical Shift and Ctrl keys on Windows, so a key held while they run fails them.
