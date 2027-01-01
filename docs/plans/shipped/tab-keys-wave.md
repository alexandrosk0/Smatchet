# Plan — tab keys wave (Ctrl+W, Ctrl+T, Ctrl+Tab, Ctrl+1..9, pane.reopen)
<!-- plan-date: 2026-12-16 -->

> **Slug**: `tab-keys-wave` (matches this file's basename without `.md`).
>
> **Status**: `shipped`
>
> **Plan-link convention**: other plans are linked tier-less (`docs/plans/<slug>.md`).

## Context

[`docs/audits/INPUT_UX_AUDIT.md`](../../audits/INPUT_UX_AUDIT.md) § 7.14 found that the grid tabs (panes) cannot be driven from the keyboard the way every browser tab strip can: #143 Ctrl+W does nothing, #144 Ctrl+T does nothing, #145 no key switches tabs in tab order and Ctrl+Tab is Dear ImGui's raw window cycler, #146 a closed tab cannot be reopened. The audit calls these one wave (§ 5.4). After this lands: Ctrl+W (and Ctrl+F4) closes the focused tab, Ctrl+T opens one, Ctrl+Tab / Ctrl+Shift+Tab and Ctrl+1..9 move between tabs, and `pane.reopen` brings back a closed tab. Ctrl+PageUp / Ctrl+PageDown keep stepping saved views (#65, `view.next` / `view.previous`); this plan does not reopen #65.

"Close view" is settled in #143: it closes the focused grid **pane** (what the tab X does). The saved view stays in the view list. Ctrl+W must never reach `view.delete`.

## Approach

Bind the keys as ordinary registry rows in `KeybindingsConfig::Defaults()` and seed them into older configs once (`migrated_tab_keys_v1`, same shape as `migrated_action_keys_v1`). Put the new dispatch rules in one pure header, `Ui/PaneKeysPure.h`, beside `GestureKeysPure.h` / `DialogKeysPure.h`, so they are doctest-able without ImGui: (a) a "not while a text field is active" set keyed by command id, (b) a focus scope (the key acts only when a grid pane window held ImGui focus last frame, `UiDrawSession::lastPaneFocusReport`), (c) the Ctrl+1..9 index resolution. `SmatchetUI::dispatchKeybindings` calls them next to `GlobalShortcutAllowedUnderModal`; commands stay ungated when called from CLI / MCP / Lua.

`pane.focus` gains `index` (1-based) and `last` args and `id` stops being required. `pane.reopen` is new: the host's close sweep records each erased pane (backend, view, title) on a bounded stack of five in `UiDrawSession`, and the command pops it and arms the same `paneAddRequest` latch `pane.new` uses. Ctrl+Tab is claimed by zeroing `ImGuiContext::ConfigNavWindowingKeyNext` / `Prev` at host init (`Ui/NavWindowingKeys.cpp`, called from `SmatchetImGuiHost.cpp`, `StandaloneAppBootstrap.cpp` and `main.cpp`), which turns ImGui's windowing switcher off so the key reaches the registry. Trade-off: the Dear ImGui window-cycler is gone; panes, the palette and docking cover its uses.

## Interface contracts

- **`pane.focus`**: `id` becomes optional (was Required). New params: `index` (integer, 1-based tab order) and `last` (boolean). Exactly one of `id` / `index` / `last` is needed; none, or an out-of-range `index`, returns the existing `NotFound` / `ValidationError` envelope. MCP schema and `docs/guides/cli.md` change accordingly. Existing `id` calls are unchanged.
- **`pane.reopen`** (new, `Category = "pane"`, no params): pops the newest closed-pane descriptor and arms `d.paneAddRequest` with its backend and view; Failure `HandlerError` "No closed tab to reopen." when the stack is empty. Not bound by default (Ctrl+Shift+T stays Quick Create).
- **`pane.close`**: unchanged envelope (still fails on the only pane). The "This is the only tab" toast comes from the key dispatch, not the command, so CLI / MCP callers keep the error.
- **Plumbing, hop by hop**: key chord → `dispatchKeybindings` (`SmatchetUI.cpp:1174`) → `PaneKeysPure` checks → `DispatchCommandWithArgsText` → `CommandRegistry::Dispatch` → handler → UI-thread latch (`target->open = false`, `d.focusedPaneId` + `gridPaneFocusReassigned`, `d.paneAddRequest`). Close sweep: `ApplyPaneAddAndCloseRequestsCore` → `PaneRequestApplyOutcome::Closed` (new, `std::vector<ClosedPaneDescriptor>`) → `ApplyPaneAddAndCloseRequests` pushes onto `UiDrawSession::closedPaneStack`.
- **New types**: `ClosedPaneDescriptor { std::string backendKey, viewId, title; bool titleOverridden; }` in `GridPane.h`. `PaneAddRequest` gains `std::string targetTitle` (empty = derive from the view) so a reopened pane keeps a renamed label.
- **Config**: `TrackerConfig::MigratedTabKeysV1` persisted as `migrated_tab_keys_v1` (additive-only).

### File-level changes

| Symbol | CMake variable |
|---|---|
| `KeybindingsConfig::Defaults` | — |
| `MigrateActionKeysV1` | — |
| `RegisterPaneFocusCommand` | — |
| `RegisterPaneCloseCommand` | — |
| `ApplyPaneAddAndCloseRequestsCore` | — |
| `GlobalShortcutAllowedUnderModal` | — |
| `lastPaneFocusReport` | — |
| `ConfigNavWindowingKeyNext` | — |

## Files to modify

Config + defaults
1. [`Source/Core/src/Config/KeybindingsConfig.cpp`](../../../Source/Core/src/Config/KeybindingsConfig.cpp) — add rows: `Ctrl+W`+`Ctrl+F4` → `pane.close`; `Ctrl+T` → `pane.new`; `Ctrl+Tab` → `pane.next`; `Ctrl+Shift+Tab` → `pane.prev`; `Ctrl+1`..`Ctrl+8` → `pane.focus {"index":N}`; `Ctrl+9` → `pane.focus {"last":true}`.
2. [`Source/Core/src/Config/ConfigManager_Load.cpp`](../../../Source/Core/src/Config/ConfigManager_Load.cpp) — `MigrateTabKeysV1` + `kTabKeyIds` row in `kSeededCommandIds`; mark applied for a fresh profile (`MarkKeybindingMigrationsAppliedForFreshProfile`). Identity is (command id, args), so the nine `pane.focus` rows seed independently.
3. [`Source/Core/include/Config/ConfigManager.h`](../../../Source/Core/include/Config/ConfigManager.h) + [`ConfigManager_Save.cpp`](../../../Source/Core/src/Config/ConfigManager_Save.cpp) — `MigratedTabKeysV1` field and `migrated_tab_keys_v1` key.

Dispatch (Ui, light zone)
4. `Source/Core/include/Ui/PaneKeysPure.h` (new, header-only) — `BlockedWhileTyping(commandId)`, `RequiresPaneWindowFocus(commandId)`, `ResolvePaneIndex(count, index, last)`.
5. [`Source/Core/src/Ui/SmatchetUI.cpp`](../../../Source/Core/src/Ui/SmatchetUI.cpp) — in `dispatchKeybindings` apply the two gates; for `pane.close` with one pane push the "This is the only tab" toast instead of dispatching.
6. [`Source/Core/src/Ui/SmatchetImGuiHost.cpp`](../../../Source/Core/src/Ui/SmatchetImGuiHost.cpp) — zero `ConfigNavWindowingKeyNext` / `Prev` after `CreateContext`.
7. [`Source/Core/src/Ui/SmatchetGridPaneWindows.cpp`](../../../Source/Core/src/Ui/SmatchetGridPaneWindows.cpp) — push `outcome.Closed` onto `closedPaneStack` (cap 5) after `ApplyPaneAddAndCloseRequests`.
8. [`Source/Core/src/Ui/SmatchetGridPaneWindows_detail.cpp`](../../../Source/Core/src/Ui/SmatchetGridPaneWindows_detail.cpp) — close sweep fills `outcome.Closed`; the add path honours `targetTitle`.
9. [`Source/Core/include/Ui/SmatchetUiSession.h`](../../../Source/Core/include/Ui/SmatchetUiSession.h) + [`GridPane.h`](../../../Source/Core/include/GridPane.h) — `closedPaneStack`, `ClosedPaneDescriptor`, `PaneAddRequest::targetTitle`, `PaneRequestApplyOutcome::Closed`.
10. Tab tooltips: the "+" button tooltip in [`SmatchetGridHeaderUi.cpp`](../../../Source/Core/src/Ui/SmatchetGridHeaderUi.cpp) shows the bound key.

Commands (strict zone)
11. [`Source/Core/src/Commands/PaneCommands.cpp`](../../../Source/Core/src/Commands/PaneCommands.cpp) — `pane.focus` params, new `RegisterPaneReopenCommand`.

Docs + tests
12. [`docs/guides/keyboard-shortcuts.md`](../../guides/keyboard-shortcuts.md) (rows + the Ctrl+PageUp/Down vs Ctrl+Tab split), [`docs/guides/cli.md`](../../guides/cli.md) (`pane.focus`, `pane.reopen`), [`docs/audits/INPUT_UX_AUDIT.md`](../../audits/INPUT_UX_AUDIT.md) § 9 rows #143-#146 → Done.
13. Tests: `tests/Core/PaneKeysPure.test.cpp` (new, add to `add_executable(SmatchetTests …)` in `tests/CMakeLists.txt`), `tests/Core/KeybindingsConfig.test.cpp`, `tests/Core/ConfigMigration.test.cpp`, `tests/Core/GridPaneRequests.test.cpp`, `tests/Core/DialogKeysPure.test.cpp`.

## Existing utilities reused

- `IsFocusScopedGestureCommand` (`Ui/GestureKeysPure.h:84`) and `GlobalShortcutAllowedUnderModal` (`Ui/DialogKeysPure.h:107`) — the pattern for a command-id keyed dispatch rule.
- `SmatchetGridPaneWindows::NextPaneId` / `PrevPaneId` — tab order for `pane.next` / `pane.prev` and for index resolution.
- `MigrateActionKeysV1` + `SeedDefaultRowSkippingHeldChords` (`ConfigManager_Load.cpp`) — one-shot seeding that keeps user bindings and skips held chords.
- `DecidePaneAddRequest` (`PaneCommands.h`) — credential / validation check for the reopen request.
- `SmatchetToastManager::Push` + `SmatchetLocalization::T` — the only-tab toast.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — extracts nothing. `Ui/PaneKeysPure.h` is a small new header; `SmatchetUI.cpp` grows by a few lines.

## UX Pillar callouts

- **Pillar 1 (perf)**: no impact — the gates add two string compares per matched key press, not per frame.
- **Pillar 2 (UI never freezes)**: no impact — no I/O; reopen reuses the deferred add latch.
- **Pillar 3 (never crash)**: the close sweep keeps the min-1-pane invariant; `pane.reopen` on an empty stack and `pane.focus` with a bad index return envelopes. Ctrl+W can never reach `view.delete` (a test asserts no default binding names a destructive command).
- **Pillar 4 (accessibility)**: improves keyboard-only use; ImGui's Ctrl+Tab window switcher is removed (see Risks).

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI** — the `pane-*` / grid-open scenario in `scripts/dev/perf-scenario-map.json`; no per-frame work is added, so expected unchanged.
2. **Pillar 2 static scanner** — N/A, no sync I/O added.
3. **Dispatcher drain** — N/A, `MainThreadDispatcher::Drain()` untouched.
4. **Visible-cue bucket-E harness** — N/A, no stall path.
5. **Marker inventory** — N/A, no `SMATCHET_UI_PERF_SCOPE` added.

## Risks / non-goals

- **Typing and Ctrl+W**: a binding that fires in a text field would close a tab mid-edit. Mitigation: `BlockedWhileTyping("pane.close")`, tested; a user rebinding keeps the gate because it keys on the command id.
- **Focus scope**: `lastPaneFocusReport` is last frame's pane focus. With Preferences / Log / Assistant focused, Ctrl+W does nothing. Accepted: one frame of lag.
- **Ctrl+Tab claim removes ImGui's window switcher** for everyone (recommended in #145; not run-verified before this change). Bucket E asserts the switcher overlay no longer opens.
- **Ctrl+PageUp/Down vs Ctrl+Tab**: two chord pairs now move "next/previous", one over tabs and one over saved views. The guide states the split. Non-goal: moving views to Alt+PageUp/Down.
- **Existing user bindings**: migration keeps a user's own binding on Ctrl+W/T/Tab/digits and skips held chords.
- **`pane.focus` schema change** (`id` no longer required): MCP clients that read the schema see a looser requirement; existing calls still pass.
- **Reopen fidelity**: a reopened tab restores backend, view and a renamed title, not scroll position or selection. A view deleted since the close falls back to the backend default.
- **Unsaved view edits on close**: open question below; not changed here.
- **Localization**: one new string (`tabs.only_one`), fallback in the call and the table in step. **Unreal/DX12**: `ConfigNavWindowingKey*` is released through one shared helper (`Ui/NavWindowingKeys.cpp`) called from all four ImGui hosts (standalone `main.cpp` and `StandaloneAppBootstrap.cpp`, `SmatchetImGuiHost.cpp` for DX12, Android); the commands and defaults are shared and compile in both.
- **Non-goals**: #65 chord changes, Ctrl+Shift+T reopen binding, tab drag-reorder, Alt+Left/Right.

## Implementation handoff

Single slice, owner: Commands + Ui + Config (three leaf `AGENTS.md`: `Source/Core/src/Commands`, `Source/Core/src/Ui`, `Source/Core/src/Config`). It stays together because the defaults, the commands they bind and the dispatch gates must land in one change or Ctrl+W would ship ungated.

- **Write set**: items 1-13 above; nothing else.
- **Pre-resolved decisions**: Ctrl+W closes the focused pane, never a saved view. Only pane: no-op + toast. Non-pane window focused: nothing. Reopen: unbound. Ctrl+9 means last via `{"last":true}`, not `index:9`. The Ctrl+Tab claim is `ConfigNavWindowingKey* = 0`.
- **Inline inventory**: `PaneCommands.cpp:83-118` focus, `:120-143` cycle, `:223-255` close; `KeybindingsConfig.cpp:269-339` defaults; `ConfigManager_Load.cpp:300` seeded-id table, `:699-729` action-keys seed; `SmatchetUI.cpp:1208` modal mute, `:1222-1228` typing gate; `SmatchetGridPaneWindows_detail.cpp:83-96` close sweep; `SmatchetImGuiHost.cpp:509` `NavEnableKeyboard`.
- **Order**: test-first characterization tests (see Verification), then pure header + tests, commands, close-stack plumbing, defaults + migration, dispatch gates, host claim, docs.

## Verification

- **Test-first (keep this bullet)**: characterization tests land before any product commit and pass on unmodified code: `pane.close` refuses the only pane, the close sweep keeps one pane and reassigns focus (`GridPaneRequests.test.cpp` already pins both), and `Defaults()` has no `pane.*` binding. They become the pre-change baseline the new tests extend.
- **Bucket A (pure-logic doctest)**: `PaneKeysPure` (typing set contains `pane.close` only; scope set; `ResolvePaneIndex` 1..8, last, out of range); `Defaults()` has the nine new rows, none names `view.delete` or another destructive command, and no combo is held twice; `ConfigMigration` seeds once, keeps a user's own Ctrl+W binding, is idempotent, and skips a held chord; close sweep fills `Closed`, bounded stack of five; `pane.focus` / `pane.reopen` argument validation through the registry.
- **Bucket E (ImGui Test Engine, `cmake --build --preset ninja-ui-test-msvc`)**: with two panes, Ctrl+W closes the focused one and `pane.reopen` restores it; Ctrl+W with the caret in a text field does nothing; Ctrl+W with Preferences focused does nothing; Ctrl+Tab cycles panes and no ImGui windowing overlay opens; Ctrl+3 with two tabs does nothing; Ctrl+9 focuses the last.
- **Bash-driver scenario / screenshot / sanitizer**: `bash scripts/dev/test-command-contract.sh` (error-envelope sweep over every command, includes the two changed commands).
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target; the `PaneCommands.cpp`, `GridPane.h` and `SmatchetUiSession.h` edits are in `Source/Core/`).
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: the canonical `scripts/dev/test-docs.sh` suite green (anchors, agent-contract, plan-index, ref-integrity, portable-purity, md_lint; defer to the script).
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: stress-test this plan against the domain model and sharpen terms (pane vs view vs tab) before finalising; record the outcome here.
- **Manual residue**: none. The Ctrl+Tab overlay check is automated (`NavWindowingTarget` stays null). At the merge, two behaviours had only indirect coverage (the first has a test now), filed as [`2026-12-14-tab-keys-test-gaps`](../../self-improvement/categories/tooling/2026-12-14-tab-keys-test-gaps.md): Ctrl+W with Preferences focused (pure gate test only, no bucket-E step) and the registry-level `pane.focus` / `pane.reopen` argument handling.

## Open questions

- **Unsaved view edits on close** (answered by a static read, corrected by #2918): closing a pane whose view has an unsaved query ends that query, as a click on another tab does (#2918). The strip's state is session-wide (`UiDrawSession::viewsDirty`) and the edit sits on the live `ViewDefinition`, so before the next pane's view becomes active the saved query is put back. Two panes on the same view share the query, so closing one keeps it. Ctrl+W and the tab X behave the same.
- **Reopen of a pane whose view was deleted** (owner: user): fall back to the backend default (planned) or refuse with a toast?
- **Ctrl+F4 alias** (owner: user): keep (planned, Windows habit) or drop to keep the guide shorter?

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- Binding `pane.reopen` by default / moving Quick Create (#146 design question) — follow-up if the owner wants Chrome's chord.
- Moving saved-view stepping to Alt+PageUp/Down (#145 alternative) — no action.
- Restoring a closed tab's scroll position and selection — follow-up.

## Implementation log

- `ce7f52c6a` · #2767 (merged 2026-12-17): the whole wave in one pull request.

## Deviations from plan

- Two of the open questions shipped as planned: `Ctrl+F4` stays an alias, and a reopened tab whose view was deleted falls back to the backend's default view.
- Item 10, the bound key in the tooltip of the "+" button, was left out of #2767 and came with the change that archived this plan.
- The characterization tests were written after the feature, then checked against the code without it and placed before it in the history.
- Closing a pane with an unsaved query was corrected later (issue #2918, fixed in #3395).

## Verification (actual)

From the description of #2767, on Windows:

- Unit tests: 5,383 passed, 1 skipped.
- UI tests: `GridPanes` 7 of 7, grid search 15 of 15, inline edit 22 of 22, grid spreadsheet 24 of 24.
- Both build targets, the lint rules, the documentation suite and the command contract check passed.
- Not run: `test-all.sh` and the `grill-with-docs` pass on this plan.
- Four behaviours had only indirect tests or none at the merge; two are still open: `docs/self-improvement/categories/tooling/2026-12-14-tab-keys-test-gaps.md`.
