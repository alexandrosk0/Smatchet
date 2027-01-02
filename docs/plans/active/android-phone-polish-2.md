# Plan — Android phone: Views page, swipe on the slider, key names, solid popups
<!-- plan-date: 2027-01-01 -->

> **Slug**: `android-phone-polish-2`
>
> **Status**: `active`

Follows `docs/plans/android-phone-shell-polish.md`, whose pictures still showed six faults.

## Context
After this lands the phone's Views page is as wide as the screen, a swipe scrolls wherever it starts, "+ Filter" stays in place right after a connect, no text names a key the phone does not have, popups are solid, and the bottom bar has the same margin on both sides. The desktop layout and the Unreal build do not change.

| Symptom | Cause |
|---|---|
| Views page is cramped | `drawViewsDashboardWindow` puts the desktop's list, splitter and editor side by side. At 411 dp the list takes a quarter of the width, and the editor cuts its tabs, buttons and hints. |
| A swipe on the "Long-press delay" slider changes it | The slider is marked as a drag surface, so the router gives every drag on it to ImGui, a vertical one too. |
| "TRACKER OK" pushes "+ Filter" off the row | `DrawPhoneFilterRow` draws the chip before the filters. It hides itself after about ten seconds. |
| "Paste (Ctrl+V)" in the hold menu | The key names are part of the texts. |
| Ticket text shows through a popup | The default theme keeps ImGui's `PopupBg` alpha of 0.94, the others use 0.98. |
| The last button touches the screen edge | `drawMobileBottomNav` divides the whole width among the buttons. |

## Approach
1. **Views page.** The band of view tabs above the ticket list is drawn on the Views page too; it picks the view and creates a new one. The page below holds only the editor, at full width. The view list with its search stays in the drawer. While the on-screen keyboard is open the editor ends above it. Long hints wrap, a button that does not fit goes to the next row, and small buttons get finger size. `ViewsSidebarWidth` is neither read nor written.
2. **Slider.** A drag surface can be limited to sideways drags. On the phone layout the slider is one: a mostly vertical drag scrolls the page, a sideways drag moves the slider. On the desktop layout it stays a full drag surface.
3. **Tracker chip.** The phone shows the chip only while something is wrong. "OK" and "checking" are left out; the desktop row is not touched.
4. **Key names.** The host says whether a hardware keyboard is there. The default is yes, so Windows, Unreal and a Chromebook keep every name. Android reads it from its configuration at the start and whenever that changes. Without a keyboard, menu shortcuts, key hints on buttons and key names in brackets are left out.
5. **Popups.** The phone layout sets the popup background's alpha to 1 when the style is rebuilt. The rebuild on the way back to the desktop layout restores the theme's value.
6. **Bottom bar.** One item spacing is kept free on both sides.

## Interface contracts
No tracker, command, Lua, MCP, config, view-file or SQLite change.

| Symbol | Where | Shape |
|---|---|---|
| `void SmatchetSetHostHasKeyboard(bool)`, `bool SmatchetHostHasKeyboard()` | `SmatchetUiModeIds.h` | Default true. UI thread. |
| `std::string WithoutKeyNames(const std::string&)` | new `Ui/KeyNamesPure.h` | Pure. Drops each bracket that starts with a key name, English or French. |
| `std::string KeyNamedText(const char*)`, `std::string ShownKeys(std::string)` | `Ui/SmatchetSubmitKeys.h` | The text or keys as given with a keyboard, without the names when there is none. |
| `MarkLastItemAsSidewaysDragSurface()` | `Ui/TouchInputRouter.h` | Beside `MarkLastItemAsTouchDragSurface()`. |
| `SmatchetTheme::MakePopupsOpaque()` | `Ui/SmatchetTheme.h` | Changes the live style only. |
| `boolean hasHardwareKeyboard()` | `SmatchetActivity.java` | Read over JNI at the start and on every configuration change. False when the method is missing or throws. |

## Files to modify
1. `SmatchetMobileShellUi.cpp`, `SmatchetViewsDashboardUi.cpp`, `SmatchetViewsDashboardUi_widgets.cpp`
2. `TouchInputRouter.{h,cpp}`, `SmatchetPreferencesUi_Local.cpp`
3. `SmatchetGridHeaderUi.cpp`
4. `SmatchetUiModeIds.h`, `Ui/KeyNamesPure.h` (new), `SmatchetSubmitKeys.{h,cpp}`, `SmatchetLocalizedImGui.h`, and the texts that name keys on a screen the phone shows
5. `SmatchetTheme.{h,cpp}`, `SmatchetUI.cpp`
6. `android_main.cpp`, `SmatchetActivity.java`, `AndroidManifest.xml` (`keyboard` in `configChanges`, or attaching one would restart the activity)
7. Tests: `tests/Core/KeyNamesPure.test.cpp` (new), `tests/ui/mobile_ticket_list.test.cpp`, `tests/ui/touch_gestures.test.cpp`, `tests/ui/mobile_first_run.test.cpp`, `tests/ui/mobile_view_quick_switcher.test.cpp`

## Existing utilities reused
- `drawMobileViewQuickSwitcher` for picking a view
- `PhoneStateGuard` and `ShowTicketListAtPhoneSize` for phone-sized tests
- `SmatchetHostKeyboardHeight` for the room above the keyboard

## UX Pillar callouts
- **1 Performance:** the key-name filter runs only for drawn menus and tooltips and for one placeholder.
- **2 Never freezes:** no I/O added.
- **3 Never crashes:** the view tabs run before the editor resolves the active view, so a switch cannot leave it a stale pointer.
- **4 Accessibility:** buttons on the Views page reach finger size.
- **6 Offline:** the chip still shows when the tracker cannot be reached.

## Perf-review-system gates
1. PR-fast fires for the grid header and shell files; no new per-row work.
2. Static scanner: N/A, no sync I/O.
3. Dispatcher drain: N/A.
4. Visible-cue harness: N/A.
5. Markers: none added.

## Risks / non-goals
- `Band_GatedToGridPage` pins that the view tabs are missing on the Views page. That is what changes, so the test moves to the Log page.
- The AI page is not built on Android; its texts are left alone.
- Non-goal: the drawer, the app bar, tablets.

## Implementation handoff
Plan commit, then characterization tests, then the failing phone tests with the change.

## Verification
- **Test-first, green before any product commit:** `TouchGestures/SliderTakesEveryDragOnADragSurface` (sideways and vertical drags both move a slider marked the old way) and `MobileTicketList/DesktopKeepsTheThemesPopupBackground`. The desktop's "Paste (Ctrl+V)" is pinned by `BulkFieldEdit`, its Views window by `ViewsEditorHeader`, the row-drag helper by `Views/ColumnsReorder_*`. The desktop's chip row is not touched.
- **A:** `KeyNamesPure` in both languages, and texts with other brackets left alone.
- **E:** one phone test per point.
- **Build:** `SmatchetStandalone`, `SmatchetCore_DX12`, the Android debug APK.
- **Docs:** `scripts/dev/test-docs.sh`. **Stress-test:** `grill-with-docs`.
- **Residue, bucket E on device:** the real keyboard flag has no host test. An agent checks on the emulator that the names are gone.

## Open questions (defaults apply)
1. Where does the phone pick a view while editing views? **In the tabs above the editor**, the same as above the ticket list.
2. Does a desktop window in the phone layout lose the key names? **No**, it has a keyboard.

## Implementation log
- Keyboard flag `SmatchetHostHasKeyboard()` (default true) in `SmatchetUiModeIds.h`; `KeyNamedText` / `ShownKeys` in `SmatchetSubmitKeys`, over the pure `WithoutKeyNames` in `Ui/KeyNamesPure.h`; the menu wrapper leaves its shortcut column out.
- Android asks `SmatchetActivity.hasHardwareKeyboard()` at start and on every configuration change; `keyboard` joined `configChanges`, so plugging one in no longer restarts the activity.
- `MarkLastItemAsSidewaysDragSurface()` for the phone's slider; `MakePopupsOpaque()` in the phone branch of the appearance gate; the phone's filter row shows the tracker chip only for trouble; equal ends on the bottom bar.
- Views page: `drawViewsEditorPage` draws only the editor, over the whole width, under the view tabs; buttons wrap and have full height.
- Last round: one scroller on the Views page (the editor, now with the banner and the site list in it, ends above the on-screen keyboard and scrolls, its lists keep up to five rows, the page around it stands still); "Delete" beside "Discard"; the Log page's level list ends at the page edge; full-height "Hide" buttons for the bottom-bar pages; "Tap to sort." as the column header tip without a keyboard.

## Deviations from plan
- The keyboard is read from the Activity, not from `AConfiguration`: on the emulator the NDK object still said "keyboard" when the change was reported.
- The covered part of the Views page is computed from the unscrolled page bottom. The first version used the cursor position, which moves with the scroll, so the page jumped back to its top; `ViewsPageFitsTheScreen` caught it.
- The second scrollbar was first hidden only. On the emulator a swipe then reached nothing below the editor's first rows, because a swipe moves the inner of two scrollers; the outer one is gone instead, and with it the computation above.
- A low field was then cut off when the keyboard opened, as the host lifts the picture by the caret's place and the editor had become shorter. The editor now scrolls to the caret once, before it is drawn: the review found that the search box of the Fields tab would otherwise lose the caret. On its side a phone has too little height above the keyboard: there the editor keeps its size and only the lift shows the field. Both seen on the emulator, both pinned in `ViewsPageKeepsTheCaretInSight`.
- Left as they are: the AI pages (not built on Android) and the key tips of the templates page.
- The review added: the filter popup's key row, the sidebar search tip and the refresh tip's "Shift+click" are left out without a keyboard; the undo entry loses only its last brackets, so a field name keeps its own; a drag is judged from the point that the gesture uses.

## Verification (actual)
- UI tests: `MobileTicketList` 17, `MobileBack` 8, `MobileSettings` 2, `MobileViewQuickSwitcher` 2, `TouchGestures` 17, `TouchCellEditor` 5, first run 28; `BulkFieldEdit` 79, `OfflineFirst` 67, `GridSpreadsheet` 59, `AiComposer` 43, `DescriptionComposer` 37, `FilterDropdown` 36, `Worklog` 30, `GridFacetChips` 14, all green. The phone groups also pass in a 700 px high window. There `TabTap_CleanSwitchDoesNotPrompt` failed now and then: toasts of earlier tests lay over the view tabs. It clears them now.
- Unit suite 7 of 7 ctest entries; the DX12 library and the APK build.
- Emulator: hold menu without key names after the keyboard is detached and with them after it is attached again, in one process; all four Views tabs; columns reordered by finger; a swipe from the slider scrolls and a sideways drag moves it. Again on the final code: sign-in from an empty app, Details, hold menu, and a cell edit saved with an injected Enter. Taps on the on-screen keyboard itself showed an older fault: letters stay hidden until the word is committed, and its Enter does not save. That needs its own change.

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
