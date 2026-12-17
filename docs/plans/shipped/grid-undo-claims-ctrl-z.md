# Plan — the focused grid owns Ctrl+Z
<!-- plan-date: 2026-12-15 -->

> **Slug**: `grid-undo-claims-ctrl-z` (matches this file's basename without `.md`).
>
> **Status**: `shipped`
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

While an undo toast is up, Ctrl+Z on a focused grid does not undo that pane's newest edit. `ApplyUndoRedoKeys` (`SmatchetActiveProjectGridKeys.cpp`) returns false when `SmatchetToastManager::LiveUndoableCount() != 0`, and the toast's own end-of-frame `ResolveUndoShortcut` then runs `UndoNewest()`, which takes the newest undoable toast of **any** surface. For the 6 s a toast lives, Ctrl+Z in pane A can therefore undo pane B's cell edit, an AI-chat clear, an offline-queue action or a view delete. The defect is recorded in the debt entry `2026-11-25-grid-undo-review-leftovers` (first bullet) and in the grid-undo handover note; it was held back by a plan-lock that has since been released. After this lands, a focused grid with the keyboard owns Ctrl+Z and a toast from another pane or surface is never undone by it.

The other half of the handover (taking the Undo button off a toast whose entry is undone from the history) already shipped: `RunInverse` calls `CommitUndo(context.ToastUndoId)` (PR #2751).

## Approach

Add `SmatchetToastManager::ClaimUndoShortcut()`: it sets a flag the grid raises during its draw when it handles Ctrl+Z. `ResolveUndoShortcut` (the RenderPre hook, after every window has drawn) reads and clears the flag first and returns without `UndoNewest()` when it is set. The flag is also cleared in `ForgetUndoHookContext`. `ApplyUndoRedoKeys` drops its `LiveUndoableCount() != 0` guard, claims, then calls `UndoNewestGridEntry`, which undoes the pane's own newest entry and removes that entry's toast button. The claim is read at frame end, so the order of the toast pass and the grid draw does not matter. A grid that has nothing to undo still claims and says "Nothing to undo": a focused grid owns the chord, and another surface's toast keeps its Undo button.

## Interface contracts

`SmatchetToastManager` gains one public method, `void ClaimUndoShortcut()`, and one private `bool m_undoKeyClaimed`. No other shared interface, command, config or storage format changes.

## Files to modify

1. [`Source/Core/include/Ui/SmatchetToast.h`](../../../Source/Core/include/Ui/SmatchetToast.h): declare `ClaimUndoShortcut`, add the flag, update the Ctrl+Z comment.
2. [`Source/Core/src/Ui/SmatchetToast.cpp`](../../../Source/Core/src/Ui/SmatchetToast.cpp): set it; `ResolveUndoShortcut` reads and clears it; `ForgetUndoHookContext` clears it.
3. [`Source/Core/src/Ui/SmatchetActiveProjectGridKeys.cpp`](../../../Source/Core/src/Ui/SmatchetActiveProjectGridKeys.cpp): `ApplyUndoRedoKeys` claims instead of deferring.
4. [`Source/Core/src/Ui/AGENTS.md`](../../../Source/Core/src/Ui/AGENTS.md): the Grid invariant that says grid Ctrl+Z acts only when `LiveUndoableCount() == 0`.
5. [`docs/guides/keyboard-shortcuts.md`](../../guides/keyboard-shortcuts.md): only if it states the old rule.
6. `docs/self-improvement/categories/debt/2026-11-25-grid-undo-review-leftovers.md`: drop the first bullet.
7. [`tests/ui/grid_spreadsheet_keys.test.cpp`](../../../tests/ui/grid_spreadsheet_keys.test.cpp): one new bucket-E case.

### File-level changes

| File | Symbol |
|---|---|
| `Source/Core/include/Ui/SmatchetToast.h` | `SmatchetToastManager::ResolveUndoShortcut` |
| `Source/Core/src/Ui/SmatchetActiveProjectGridKeys.cpp` | `ApplyUndoRedoKeys` |

## Existing utilities reused

- `SmatchetToastManager::PushUndoable` / `CommitUndo` (`SmatchetToast.cpp`): the toast's undo and commit contract, unchanged.
- `UndoNewestGridEntry` (`SmatchetGridFieldEditPipeline.cpp`): the pane's own newest entry; `RunInverse` already takes the entry's toast button off.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted or split.

## UX Pillar callouts

- **Pillar 1 (perf)**: no impact; one bool write per Ctrl+Z press.
- **Pillar 2 (UI never freezes)**: no impact; no I/O.
- **Pillar 3 (never crash)**: no impact; the flag is plain UI-thread state, cleared when the ImGui context goes away.
- **Pillar 4 (accessibility)**: improves keyboard behaviour: Ctrl+Z does what the focused pane says it does.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI**: fires (`priority-grid-scroll`); no per-cell path changes.
2. **Pillar 2 static scanner**: N/A, no new sync I/O.
3. **Dispatcher drain**: N/A, `MainThreadDispatcher::Drain()` untouched.
4. **Visible-cue bucket-E harness**: N/A, no stall path.
5. **Marker inventory**: N/A, no `SMATCHET_UI_PERF_SCOPE` markers.

## Risks / non-goals

- A focused grid with nothing to undo now swallows Ctrl+Z, so a toast from another surface is undone only with its button. Accepted: the focused pane owns the chord, and the toast's button is the visible way.
- A stale claim must not block a later toast undo. The RenderPre hook clears it on every frame it runs; the hook is installed by the first toast `Render()` that has a toast, so a claim made before that lives until then. A grid claim always pushes a toast ("Nothing to undo", "Still saving", the read-only notice) or undoes an entry, so the hook is installed the next frame, and nobody reacts to a toast in the frame it appears. Accepted.
- Non-goals: the Edit-menu Undo / Redo items (audit #159, its own PR); changing which toast `UndoNewest` picks.

## Implementation handoff

N/A — single slice, grid-engine (Ui). Write set: the files above. Order: toast API, then the grid key, then the test and docs.

## Verification

- **Test-first**: `Undo_CtrlZRestoresASavedCellThroughTheToastAndTheGrid` pins Ctrl+Z with and without a live toast and must stay green (the pane's newest entry is the toast's entry). The new case pins the foreign-toast path, which no existing test covers.
- **Bucket A**: N/A, the claim needs an ImGui context; covered in bucket E.
- **Bucket E (`grid-spreadsheet` lane)**: save an edit, push a foreign `PushUndoable` toast so it is the newest, Ctrl+Z on the focused grid: the cell is restored, the foreign `undo` callback did not run, the foreign toast is still live.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12`.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: the canonical `scripts/dev/test-docs.sh` suite green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: outcome recorded in § Deviations.
- **Manual residue**: none.

## Open questions

None.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- Edit-menu Undo / Redo / Cut (audit #159): its own session and PR.
- A two-pane variant of the new test (pane A and pane B grids): needs a second grid pane in the fixture; the foreign-toast case covers the same code path.

## Implementation log

- One PR: `ClaimUndoShortcut` on the toast manager, `ApplyUndoRedoKeys` claims instead of deferring to `LiveUndoableCount`, the new bucket-E case `Undo_CtrlZOnTheGridNeverRunsAnotherSurfacesToast`, and the rule text in the Ui `AGENTS.md` and the debt entry.

## Deviations from plan

- The shortcut-guide edits (the general toast paragraph and the grid's "Saved" toast paragraph) came last: sibling plan-locks held `docs/guides/keyboard-shortcuts.md`, so they were added after the gesture follow-up (PR #2777) merged.
- The Edit menu's Undo (audit #159, merged before this) needs no claim: a menu click presses no Ctrl+Z, and it runs `UndoNewestGridEntry` as the key now does.
- Review follow-ups applied: stale comments and by-value shared flags in the new test. Not done: the toast still paints a "Ctrl+Z" hint on another surface's toast while a grid has the keyboard (cosmetic); installing the hook before `Render()`'s empty-list return (it would call ImGui from tests that render an empty list without a context).
- `grill-with-docs` stress-test: no domain-term or ADR conflicts found; the Ui `AGENTS.md` Grid invariant was the one rule that stated the old behaviour and is updated.

## Verification (actual)

- `grid-spreadsheet` lane: 25 of 25 passed locally, including the new case.
- Unit tests (`SmatchetTests`): 5403 passed, 0 failed, 1 skipped.
- Dual-target build (`SmatchetStandalone`, `SmatchetCore_DX12`): passed.
- `test-lint-rules.sh --diff origin/develop`: passed; one advisory `tu-line-ceiling` warning on the grid keys test file.
