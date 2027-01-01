# Plan — Android phone: ticket list fits, Back closes one layer, small phone faults
<!-- plan-date: 2026-12-31 -->

> **Slug**: `android-phone-shell-polish`
>
> **Status**: `active`

Planned by the architect agent on Opus from reading the code at b4f3a89a6; pixel and row numbers are calculated until the implementation log says measured.

## Context
After this lands, a 1080x1920, 420 dpi phone shows at least 8 full ticket rows right after the first connect. Android Back closes one layer at a time. The first-run form, Settings, toasts and tooltips fit the screen. Desktop and Unreal DX12 stay pixel-identical.

### Causes found
Phone scale: density 2.625 x Comfortable touch 1.6, so text is about 67 px.

| Symptom | Cause |
|---|---|
| Empty strips in the bands | `SmatchetMobileShellUi.cpp:106-107,141`: heights are `base(40/48/40) * touch * density` = 168/201/168 px, but a button is about 115 px. |
| Empty strips between bands, nav pushed down | `:142` subtracts the band heights but not the `ItemSpacing.y` (about 24 px) between children. |
| Details holds 40% with no selection | `:438-441` always submits `Details###MobileGridDetail`. The seed splits 0.40 at `:462`. The empty text is at `:478-481`. |
| One more lost band per pane | The DockSpace has no flags (`:156`), so each pane draws a tab bar of about 115 px. |
| "Su…", "ass…", cut keys | Column widths are raw px: 90 for id, 180 for the rest (`ViewColumnsPure.h:33`), used at `SmatchetActiveProjectGridTable.cpp:1092-1098`. The text is 4.2 times larger than those widths assume. |
| "De ▾" view combo | `SetNextItemWidth(180.0f)` raw px at `SmatchetGridHeaderUi.cpp:824`, minus an arrow of about 115 px. It also duplicates the view strip (`SmatchetViewsDashboardUi_mobile.cpp:44-88`). |
| New Issue off the right edge | `SmatchetGridHeaderUi.cpp:1142-1146`: `targetX` only moves right. Search is raw 260 px (`:686`), and the spacing is raw 30 px (`:887,892`). |
| Chips run off the edge | `SmatchetGridFacetChipsUi.cpp:612`: always `SameLine`, no wrap or scroll. |
| Swipe on a text field does not scroll | `TouchInputRouter.cpp:423-425`: `IsResizeOrTextCursor` returns `DragThrough` for `ImGuiMouseCursor_TextInput`. |
| Settings has no side padding | The shell pushes `WindowPadding` 0 (`:126`), and `##MobilePage` (`:158`) is a child without padding. |
| "Long-press de…" | ImGui draws the label right of the field (`SmatchetPreferencesUi_Local.cpp:140,152`). The label-above helper `PhoneFieldLabel` (`SmatchetPreferencesUi.cpp:520-527`) is used only for credentials. |
| Narrow toasts over the nav | `SmatchetToast.cpp:499-501`: raw `padding 20`, `width 320` (about 122 dp), bottom at the work-area bottom. |
| Tooltip cut | One-line text wider than the screen, e.g. Refresh (`SmatchetGridHeaderUi.cpp:771-777`). `SmatchetLocalizedImGui.h:278-290` passes it to ImGui unwrapped. |
| Back leaves the app | ImGui's Android backend maps `AKEYCODE_ESCAPE` but not `AKEYCODE_BACK`, and returns 0 for keys. `OnInputEvent` (`android_main.cpp:1054-1076`) passes that on, so Android's default Back runs. |

Height budget today: 1920 minus system bars is about 1731. Minus the bands leaves 1194 for the dock. The list gets 60%, about 713. Minus tab bar, padding, toolbar, chips and separators leaves about 163 px: the header plus about one row. This matches the report.

## Approach
1. **Bands.** Height = `max(GetFrameHeight(), base * density)`, with the nav at least 48 dp. Push `ItemSpacing.y = 0` around the band children only, and restore it inside each child.
2. **Tab bars.** Call `SetNextWindowClass` before each of the two mobile windows with `DockNodeFlagsOverrideSet = ImGuiDockNodeFlags_NoTabBar`, only while that window's node holds one window.
   - It is a per-frame override (`LocalFlagsInWindows`, imgui.cpp:18862-18890), so it is not written to the ini.
   - Do not use `AutoHideTabBar`. It toggles `HiddenTabBar` in `LocalFlags` (imgui.cpp:18908), which is saved (imgui_internal.h:2010). `SmatchetUI.cpp:302-304` also records that HiddenTabBar fought the layout.
3. **Details on demand.** Do not submit the window until it is wanted.
   - It opens when a press on the **key cell** makes that ticket active (`ApplyKeyCellClick`, `SmatchetActiveProjectGridCells.cpp:607-613`; the active field id is `"id"`, `SmatchetActiveProjectGridIds.h:31-41`).
   - It appears after the release, never while an editor is open. The active row is scrolled into view.
   - Once open it follows the active ticket. The X button, Back, or no active ticket closes it.
   - Opening it on any cell tap is wrong: the pane would cover the cell between the two taps that edit it.
   - The dock slot survives. When a window goes inactive, imgui.cpp:18880 passes `node->ID` as `save_dock_id`, so the delete at `:18704` does not run, and `DockContextBindNodeToWindow` (`:21103`) finds the node again. At load, pruning counts window settings (`:18135-18142`), so the node also survives a restart while Details is closed. Pin this with a test.
4. **Column widths.** Stored widths stay logical px, because the views file is shared with desktop. A pure helper converts at setup and back at capture, with scale `GetFontSize()/16` in the mobile shell and exactly 1.0 elsewhere. A column still at its default gets a phone default: id 90 logical, Summary = the rest of the screen (at least 160 logical), others 120 logical. The view's column list does not change.
5. **Toolbar when `embedded`.** No view combo, search takes the leftover width, compact Sort / Refresh / New Issue are measured to end inside the edge. The chips row goes in a horizontally scrolling child.
6. **Back.** Input and UI run on one thread, so the decision is made at key-down from last frame's state. Core consumes the key or returns false. False means "return 0", which is today's Android default, so leaving the app does not change. Order: top popup or modal → active text field or cell editor → drawer → Details → non-Grid page to Grid → not consumed.
   - A popup or modal gets an injected Esc, so each dialog keeps its own Esc rule, including "discard?".
   - An editor is **blurred, not Esc'd**: Esc reverts the text, a click away commits it, and a phone user has no visible key for "keep".
   - A Back that hides the keyboard is taken by the IME and never arrives (`SmatchetActivity.java:218-223`).
   - `targetSdk` is 34 with no `enableOnBackInvokedCallback`, so key events still arrive. A later targetSdk needs this rechecked.
7. **4a.** The host passes the keyboard height to Core. The first-run page's bottom `Dummy` (`SmatchetMobileFirstRunUi.cpp`) grows by it, so Connect scrolls above the keyboard. The layout itself does not shrink; PR 2's plan records why.
8. **4b.** A router flag set only by the Android host: a text field that is **not** the active item is classified by the normal pan rules. An active field stays `DragThrough`, so text selection works.
9. **4c / 4d / 4e.**
   - Padded child for non-Grid pages, and `PhoneFieldLabel` shared with the label-right rows.
   - Toast width = work width minus margins, font-relative sizes, bottom above the nav.
   - Tooltip text wider than the viewport gets line breaks, then the same `SetTooltipV`, which keeps the override-previous behaviour (imgui.cpp:12769-12775).

## Interface contracts
No tracker, command, Lua, MCP, config, view-file or SQLite change. `imgui_mobile.ini` keeps its format. Additions:

| Symbol | Where | Shape |
|---|---|---|
| `smatchet::ui::BackLayer DecideBack(const BackState&)` | new `Source/Core/include/Ui/MobileBackPure.h` | `BackState { bool popupOpen, textActive, drawerOpen, detailsOpen, homePage; }` → `{ Popup, TextField, Drawer, Details, Page, Leave }` |
| `bool SmatchetUI::HandleBack()` | `Ui/SmatchetUI.h`; body in `SmatchetMobileShellUi.cpp` | UI thread, between frames. True = consumed. False when not in the mobile shell. |
| `SmatchetUiTestRequestBack()` / `SmatchetUiTestBackResult()` | `Commands/Scenarios/UiTestScenario.h:119-123` pattern | No test holds the live `SmatchetUI` (`SmatchetUI_Layout.cpp:622-637`), so the request is served at the top of Draw. |
| `void SmatchetSetHostKeyboardHeight(float px)` | next to `SmatchetSetHostPrefersDesktopUi` | Default 0. Hops: `s.ime.PollKeyboardInset()` → `RenderOneFrame` (`android_main.cpp:718-725`) → setter → first-run page. |
| `ColumnWidthOnScreen(stored, scale)`, `ColumnWidthToStore(px, scale)`, `PhoneColumnWidth(key, stored, availLogical)` | `ViewColumnsPure.h` | Pure. Scale 1.0 returns the input bit for bit. |
| `void TouchInputRouter::SetPanFromIdleTextFields(bool)` | `Ui/TouchInputRouter.h` | Default false. Called at `android_main.cpp:554`. |
| `float TooltipWrapWidth(float desktopWidth)`, `SetWrappedTooltipV` | declared in `SmatchetLocalizedImGui.h` | The desktop width as given; on the phone, the smaller of it and the room on the screen. |
| `SmatchetToastManager::SetPhoneLayout(bool, float bottomInset)` | `SmatchetToast.h` | Set each frame by `SmatchetUI::Draw`: true from the mobile shell, false otherwise. |

**Width hops, all three must use the same scale or widths drift on every drag:** setup `SmatchetActiveProjectGridTable.cpp:1092-1105` → capture `:1496-1505` (`it->Width = given`) → `ApplyGridColumnRequest` `:649-651`. `ShouldCaptureColumnWidth` must compare on-screen px with on-screen px. Carry the scale in `ActiveProjectDrawCtx` (built at `SmatchetActiveProjectGridUi.cpp:422-436`).

## Files to modify
1. `Source/Core/src/Ui/SmatchetMobileShellUi.cpp`: `drawMobileShell`, `drawMobileGridDockWindows`, `drawMobileGridDetail` (X button), `HandleBack`
2. `Source/Core/include/Ui/SmatchetUI.h`; `Ui/SmatchetUiSession.h` near `:522` (`mobileDetailsOpen`, last seen active pair)
3. `Source/Core/include/Ui/MobileBackPure.h` (new)
4. `ViewColumnsPure.h`; `SmatchetActiveProjectGridTable.cpp`; `SmatchetActiveProjectGridUi.cpp`; `SmatchetActiveProjectGridUi_Internal.h`
5. `SmatchetGridHeaderUi.cpp` (`DrawGridHeaderToolbar` 1248-1286, right cluster 1133-1223); `SmatchetGridFacetChipsUi.cpp:583-663`
6. `SmatchetMobileFirstRunUi.cpp`; `SmatchetPreferencesUi.cpp`; `SmatchetPreferencesUi_detail.h`; `SmatchetPreferencesUi_Local.cpp`; then the fixed-width rows in `_Keybindings.cpp:560`, `_Templates.cpp:223,317,464,473,482`, `_Shell.cpp:266`, `_QuickCreate.cpp:77`
7. `SmatchetToast.{h,cpp}` (`Render` 468+, undo layout 323-339); `SmatchetLocalizedImGui.h`
8. `TouchInputRouter.{h,cpp}`
9. `Source/Mobile/Android/android_main.cpp`: `OnInputEvent`, `InitImGuiFirstTime`, `RenderOneFrame`
10. `SmatchetUI_Layout.cpp`, `UiTestScenario.h` (test hook); `SmatchetLocalization.cpp` (Details "Close" text)
11. Tests: new `tests/Core/MobileBackPure.test.cpp` and `tests/ui/mobile_ticket_list.test.cpp`, both wired in `tests/CMakeLists.txt` and `ui_tests_registry.cpp`

## Existing utilities reused
- `TouchRoutePure.h` as the pattern for a pure host decision
- `PhoneFieldLabel`
- `SmatchetTheme::HostDensityScale` (`SmatchetTheme.h:125`)
- `RequestScenarioCaptureWindowResize` (`ScenarioCaptureSizing.h:43`)
- `GridTable()` / `CellRect()` from `tests/ui/grid_spreadsheet_keys.test.cpp:125-177`

## The row-count test
- **Name:** suite `MobileTicketList`, test `FullRowsVisibleAtPhoneSize`. Put it in the new file, because it needs the Jira fixture and the mobile first-run driver does not set one.
- **Window:** `411 x 659` times `SmatchetTheme::HostDensityScale()`. That is 1080/2.625 by (1920 minus about 189 px of system bars)/2.625. The resize clamp is 320x240 (`StandaloneAppBootstrap.cpp:257-258`), so this size is allowed. Fail with a clear message if `DisplaySize` does not reach it. Restore the size in a guard.
- **Font scale:** `FontSizePt` 16 and `MobileTouchDensity` Comfortable (1.6), giving 25.6 px text at density 1. `UiMode` Mobile, `TouchInput` On, page Grid. Layout scales linearly with density, so the row count matches the phone.
- **Seed:** the `grid-spreadsheet.json` fixture, 60 issues. Sync, clear the active cell, scroll to the top, leave Details closed. This is the state right after connecting.
- **Counting:**
  1. Find the live `TicketGrid` table whose `InnerWindow` name starts with `Issues###MobileGridList`.
  2. For each drawn row take the key-cell item's `RectFull` and grow it by `CellPadding.y` up and down.
  3. Count it when `Min.y >= InnerClipRect.Min.y + frozen header height` and `Max.y <= InnerClipRect.Max.y`.
- **Pin:** `>= 8`. Estimates: 0 to 1 today, 9 after. Run it once on unmodified code and record that number. If the first green run gives another value, pin that value minus one and never below 8.
- **Limit:** at density 1 the test does not show the density part of the width bug. The doctest at 2.625 x 1.6 covers that.

## Test-first list
**Bucket A**
- `MobileBackPure`: one case per layer, one for several layers open at once, one for Leave.
- `ViewColumnsPure`:
  - "a width at scale 1 is unchanged"
  - "a width survives the phone round trip at 2.625 x 1.6"
  - "a default column gets the phone default, a dragged one keeps its width"
  - "no capture without a drag at phone scale"

**Bucket E, characterization, green before any product commit**
- The existing `MobileFirstRun`, `MobileViewQuickSwitcher`, `MobileDesktopLayout` and `TouchGestures` suites.
- New `TouchGestures/TextFieldDragStaysADragWithoutTheAndroidFlag`.

**Bucket E, new**
- `MobileTicketList`:
  - `FullRowsVisibleAtPhoneSize`
  - `KeyAndSummaryHeadersFit`
  - `ToolbarEndsInsideTheScreen`
  - `DetailsOpensOnKeyTapAndKeepsItsSlot`
  - `ValueCellTapDoesNotOpenDetails`
  - `DragWidthIsStoredInDesktopPixels`
- `MobileBack`:
  - `ClosesPopupBeforeAnythingElse`
  - `EndsCellEditAndKeepsTheText`
  - `ClosesDrawerThenDetailsThenPage`
  - `NotConsumedAtTheTop`
  - `NotConsumedOnDesktop`
- `MobileFirstRun/Connect_ReachableAboveTheKeyboard`
- `MobileSettings/LabelsAndPaddingFit`
- `MobileToast/FitsTheScreenAboveTheNav`
- `MobileTooltip/LongTextWraps`
- `TouchGestures/SwipeFromIdleTextFieldScrolls` and `…/ActiveTextFieldStillSelects`

**Must change:** `MobileFirstRun/TicketPanes_DockWhenTheSavedLayoutHasNone` (`mobile_first_run.test.cpp:226-259`) asserts that Details is docked with no ticket selected. It becomes: the list alone fills the dock; after a key-cell selection both are docked and the list is taller.

## UX Pillar callouts
- **1:** width scaling is per column per frame, never per cell. No new per-row work.
- **2:** no I/O.
- **3:** Back reads only live ImGui state and is guarded by `imguiReady`.
- **4:** targets stay at least 48 dp in the nav and at least the frame height elsewhere.

## Perf-review-system gates
1. PR-fast fires: `priority-grid-scroll`, `cell-edit-burst` (`perf-scenario-map.json:7-14`).
2. Static scanner: N/A, no sync I/O.
3. Dispatcher drain: N/A.
4. Visible-cue harness: N/A.
5. Markers: none added.

## Risks / non-goals
- **Shared views file.** A wrong unit conversion would write 4x widths to desktop. This is the most serious risk in this plan; the round-trip doctest and `DragWidthIsStoredInDesktopPixels` guard it.
- **Existing phone users** have captured raw-px widths. After the change those columns get wider on screen. Accepted.
- **A saved mobile layout with both panes tabbed in one node** keeps its tab bar (one-window condition above).
- **Conflict area:** #3551 recently changed `SmatchetToast*`. Rebase before starting slice 5.
- **DX12:** the edited Core files compile there too; build `SmatchetCore_DX12`.
- **Visual change:** no goldens. Capture emulator screenshots and list them as "not checked by a human".
- **Non-goals:** a full list-then-detail navigation, changing the default view's columns, predictive back.

## Implementation handoff
Each slice is its own commit, in this order. Owner is `Source/Core/src/Ui/AGENTS.md` unless noted.

| # | Slice | Write set | Pre-resolved decisions |
|---|---|---|---|
| 1 | Characterization tests and phone-size rig | `tests/` only | Record today's row count. |
| 2 | Bands, tab bars, Details | shell files, session fields | Hiding Details is a visibility override; its dock id is kept by ImGui, see Approach 3. |
| 3 | Widths, toolbar, chips | grid files, `ViewColumnsPure.h` | Widths still come from the view, never from cell contents. |
| 4 | Back | `MobileBackPure.h`, `HandleBack`, then `android_main.cpp` | Core first, host second. Consume key-down and its key-up together; ignore repeats. `android_main.cpp` is outside every leaf. |
| 5 | Settings, toasts, tooltips, first run | Preferences, toast and tooltip files | Enumerate label-right rows before editing. |
| 6 | Router flag | router files, one host line | `TouchGesturePure` is not touched. |

The implementer appends `## Implementation log`, `## Deviations from plan` and `## Verification (actual)` to this plan (`process-rules.md` § Plan-doc family).

## Verification
- **Test-first:** as listed. Characterization tests land before any product commit.
- **A:** the doctests above.
- **E:** extend the filter in `test-ui-mobile-first-run.sh`. Run `MobileTicketList` in the fixture run of `test-ui-grid-spreadsheet.sh`, which is already in CI (`ui-fixture-suite.sh:37`).
- **Build:** `SmatchetStandalone SmatchetCore_DX12`, plus the Android debug APK.
- **Docs:** `scripts/dev/test-docs.sh`. **Stress-test:** `grill-with-docs`.
- **Residue, bucket E on device:** AKEYCODE_BACK delivery and the real keyboard inset have no automated host test. Done by an agent on the emulator with `adb shell input keyevent 4`; automating it is part of the emulator driver in `docs/self-improvement/categories/test/2026-12-30-android-kill-and-link-checks-are-manual.md`.

## Open questions (defaults apply)
1. What opens Details? **The key cell and the hold menu of every cell.** The key is underlined as a link and takes a tap over the whole height of its row; "Open details" is the first item of the hold menu, so the pane is found without knowing about the key. A tap on another cell only selects it, because a second tap edits it. Alternative: a chevron button per row.
2. Does Back in a cell editor keep or drop the text? **Keep**: Back saves the text as Enter does. One exception: a time that cannot be read is not saved; Enter stays in the field, Back leaves it and a toast says why. A tap elsewhere still does not save on a touch build (`ShouldCommitInlineFieldEdit`), so the editor is told which of the two it was.
3. Leave the app from the top level how? **Return unhandled, as today.**
4. Do Views / Log / AI pages get the same padding as Settings? **Yes**, one padded child.
5. Does the unsaved-view strip stay on the phone? **Yes**, only when there is something unsaved.

## Implementation log
Measured at 411x659 (one pixel per dp, 25.6 px text), the size of a 1080x1920, 420 dpi phone:

| | Before | After |
|---|---|---|
| Full ticket rows right after the first connect | 1 | 8 |
| Share of the screen Details takes | 40% of the dock, always, also empty | about 30% of the screen, only once a ticket is opened |
| Full rows that stay visible with Details open | 0 | 3 |

- Details takes 38% of the area below the view tabs, the list the rest. An even split showed only two full rows on the emulator: the test had counted a row that was scrolled under the fixed header. The count now starts below the header.
- A row is 38 dp high and the key column about 130 dp wide.
- `TouchGestures/TextFieldDragStaysADragWithoutTheAndroidFlag` passed on the router before it changed; `SwipeFromIdleTextFieldScrolls` failed on it and passes now.

## Deviations from plan
- Back on a menu or list closes it directly, as a tap beside it does. Only a modal dialog gets the injected Esc.
- Back closes Details before it changes the page even when the user's home page is not the ticket list.
- Tooltips wrap inside one function, `SetWrappedTooltipV`, instead of a wrap width each caller reads.
- The search field's mode glyph is not drawn on the phone; Clear and Sort are single glyphs there. The toolbar did not fit otherwise.
- "Open details" in the hold menu was added after the plan was reviewed.
- **Icons.** The APK carried no icon font, so buttons fell back to letters and boxes. It now packs `fa-solid-900.ttf` from `assets/fonts/`, and the host hands the bytes to Core (`SmatchetSetInjectedIconFontBytes`). Desktop keeps its own path.
- **Filter row.** Chips, their crosses and "+ Filter" are one frame high on the phone, in one line that scrolls sideways.
- **Settings.** Looking at every page showed more cuts than the plan listed. On the phone a field's label stands above it, notes and long checkbox labels wrap, list buttons no longer cover the text, and a page opens at its top. `MobileSettings/FieldsStayInsideTheScreen` walks the pages and fails on an item that ends past the edge.
- **Tooltips** that lay out their own text take their width from one function, `TooltipWrapWidth`.
- The Views page keeps its desktop layout (list beside editor) and is still cramped. It is a separate piece of work.

## Verification (actual)
- **UI tests on Windows, phone-sized window:** the new groups `MobileTicketList`, `MobileBack`, `MobileSettings`, `MobileToast`, `MobileTooltip` and `MobileFont` (23), `TouchGestures` (15), the first-run suite (24), and the desktop suites `OfflineFirst` (64, and once more without issues), `TouchCellEditor` (5), `test-ui-grid-spreadsheet.sh` (81) and `test-ui-bulk-field-edit.sh` (71): no failures.
- **Emulator, 1080x1920 at 420 dpi, against a fake Jira on the same machine:** first run and sign-in with the keyboard open (a swipe that starts on the Email field scrolls to Connect), the list right after connecting, tap on a key, hold menu, cell edit, New Issue, toasts, all Settings pages, Back one layer at a time, and Back out of the app and in again.
- **Details opened by a tap on the key** (picture `after-02-details.png`, sent with the PR): the pane takes about 30% of the screen, and three full rows stay in view above it.
- **Found by that look:** after Back had left the app, the next start showed the ticket list as a loose window on an empty screen. The new ImGui context had no dock layout while the session still said it was in place. The layout is now built again for each context; `MobileBack/ListIsDockedWhenTheAppIsStartedAgain` failed before the fix.
- **Not checked:** a physical phone, stylus or mouse on Android, the keyboard's height on Android 7 to 10, French on a phone, and Windows touch side by side.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
*The `git mv` is the step that reliably gets dropped (empirically ~62% of post-ship plans drifted stale-in-place). Bind it to the impl-log write: in the SAME PR that populates the three sections above —*
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
   > **Keep the literal `<slug>` placeholder in this committed step — do NOT
   > expand it to this plan's real filename.** Writing the actual basename here
   > manufactures a `docs/plans/shipped/<name>.md` path that points at a file
   > still living in `active/` (the move hasn't happened yet), which
   > `test-plan-ref-integrity.sh` reports as a dangling self-reference. The gate
   > carves out the *placeholder* form on the Archive `git mv` line; the
   > expanded form defeats that carve-out. Run the literal command with your
   > slug substituted at the shell — never bake the expansion into the file.
3. *regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.*

*No ref-sweep — references use the tier-less form `docs/plans/<slug>.md` (the gates resolve it against any tier; PR #890), so the move can't break them. Write new plan references tier-less.*

*(Delete this `## Archive` block as part of step 2 — once moved to `shipped/`, the file is reference material and the checklist has served its purpose.)*
