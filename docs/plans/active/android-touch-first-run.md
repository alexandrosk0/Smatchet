# Plan — Android: no lost edits, links that open, touch and first run like Windows
<!-- plan-date: 2026-12-30 -->

> **Slug**: `android-touch-first-run`
>
> **Status**: `active`

## Context

The user asked for three fixes in the Android app (2026-12-30): edits are lost when Android kills the app in the background, links do not open, and the experience, the first run above all, "should be closer to the windows touchscreen experience".

What the unchanged app does on a 1080x1920, 420 dpi emulator with no saved data:

- The Tickets page keeps its whole grid chrome (view switcher, toolbar, filter chips, an empty Details pane). The welcome text gets the one line that is left. Its **Open Preferences** button sets `showPreferences`, which the mobile shell never reads.
- A toast (*Missing tracker domain or API token*) covers a third of the screen and the Settings and AI tabs. A tap on a tab under it only dismisses the toast.
- A swipe scrolls nothing; the only way down is the scrollbar. A long press opens a cell editor, so the context menus are out of reach.
- The keyboard covers the field that raised it: the API token box is out of sight while the user types in it.
- The menu button and the help marks are drawn as a "?" glyph, because Roboto has no U+2630 or similar symbols.
- Tab labels are cut (*Tickets*, *Settings*).

After this lands: an edit made before a background kill is in the offline queue and, from the saved copy, visible in the grid after a restart (a sync that runs before the replay can show the tracker's older value until the queue is sent); a link opens the browser or says why it could not; a finger pans, flings, long-presses for the context menu and double-taps to edit, as on Windows; and a new user goes from the first screen to a connected tracker without looking for anything.

Debt closed: `docs/self-improvement/categories/debt/2026-12-25-android-background-kill-loses-unsent-grid-edits.md`.

## Approach

**PR 1: lost edits and links.** On `APP_CMD_SAVE_STATE` the host calls one new `SmatchetUI` method. It writes the attached ImGui layout, finishes open tick-box lists, and moves every edit still in `queuedFieldEdits` to a worker that puts each one in the offline queue without sending it. The host waits for that worker with a bound; if it finishes, its results are applied at once through the ordinary *queued* path (local value, badge, undo, job row), so the cache flush that follows also saves the new values. If it does not, the results arrive as an ordinary completion after a resume. An edit the queue refuses goes back to `queuedFieldEdits`. An edit whose request has started is left to its own worker.

Links: `ExternalUrlOpen` gets one installable system launcher. Every caller (AppController, Markdown preview, P4V fallback) keeps going through the same policy check and the same failure toast; the Android host installs a launcher that calls a new `SmatchetActivity.openExternalUrl` over JNI.

**PR 2: touch and first run.** The Android host installs the existing `TouchInputRouter` on its ImGui context and feeds it the first finger. The long-press-to-edit rule then applies only while touch gestures are off. The first run gets a page of its own in the mobile shell: choose a tracker, connect it, and what happens next. It draws the same credential fields and the same Connect action as Preferences, so there is one connect path. The keyboard's height joins the content insets, and a focused field is scrolled into view.

## Interface contracts

- `ExternalUrlOpen::SetSystemLauncher(std::function<bool(const std::string& checkedUrl)>)` — new. Installed from any thread, and called on whichever thread calls `Open` (the UI thread, a Lua or MCP worker): the function is copied under a lock and called outside it. An empty function restores the platform default. The launcher receives only a URL that passed `smatchet::urlpolicy::PrepareExternalUrlForLaunch`, and returns whether the system took it. A `false` gives the existing `openurl.failed.generic` toast.
- `SmatchetActivity.openExternalUrl(byte[] utf8Url) -> boolean` — new, called over JNI by the new `SmatchetAndroidLinkBridge` (`Init(JavaVM*, jobject)`, `Open(const std::string&)`, `Shutdown()`). It decodes the bytes as strict UTF-8, normalises and checks the scheme again (http, https, mailto), requires a host and no `user@` part for a web link, and builds `ACTION_VIEW` with `CATEGORY_BROWSABLE` (`ACTION_SENDTO` for mailto).
- `AppController::QueueFieldEditRequestWithoutSending(const FieldEditCommitRequest&) -> FieldEditCommitOutcome` — new, next to `CommitOrQueueFieldEdit`. Forwards to `FieldEditPipelineService::QueueWithoutSending`.
- `SaveUnsentGridFieldEditsBeforeSuspend(AppController&, UiDrawSession&, std::chrono::milliseconds budget) -> bool` in `Ui/SmatchetGridUiSupport.h` — new. UI thread. `false` when the worker had not finished in time, could not be started, or an edit stayed in memory because an earlier edit of its cell is still being sent.
- `SmatchetUI::SaveBeforeSuspend(AppController&, std::chrono::milliseconds budget) -> bool` — new host-facing method: layout file, then the edits.
- `SmatchetTouchEdit::SetGesturesRouted(bool)` — new per-frame setting in `TouchCellEditGesture.h`, written by `SmatchetUI` from the installed router, so the domain-side header never includes `Ui/`.
- No tracker interface, command, Lua binding, MCP schema, config key or cache schema changes.

## Files to modify

PR 1:

1. `Source/Core/src/SmatchetGridFieldEditPipeline.cpp`, `Source/Core/include/Ui/SmatchetGridUiSupport.h` — the save-before-suspend queueing, beside the shutdown stash it shares its helpers with; the pump waits while it runs.
2. `Source/Core/include/Ui/SmatchetUiSession.h` — the running save's state.
3. `Source/Core/include/AppController.h`, `Source/Core/src/AppController_CatalogAndFieldEdit.cpp` — the queue-only call.
4. `Source/Core/include/Ui/SmatchetUI.h`, `Source/Core/src/Ui/SmatchetUI_Layout.cpp`, `Source/Core/src/Ui/SmatchetUI.cpp` — `SaveBeforeSuspend`, the host's entry; it calls `SaveLayoutAndUnsentEditsBeforeSuspend` of item 1, which a test can call.
5. `Source/Core/src/Ui/ExternalUrlOpen.cpp`, `Source/Core/include/Ui/ExternalUrlOpen.h` — the launcher seam.
6. `Source/Mobile/Android/SmatchetAndroidLinkBridge.{h,cpp}` (new), `Source/Mobile/Android/android_main.cpp`, `SmatchetActivity.java`, the mobile CMake list, the manifest if package visibility needs it.
7. Tests: `tests/ui/bulk_field_edit.test.cpp`, `tests/Core/ExternalOpen.posix.test.cpp` (the launcher cases run on the Linux CI lanes only).
8. Docs: `docs/mobile/PHASE0_MANUAL_VERIFICATION.md`, the closed debt entry.

PR 2:

9. `Source/Mobile/Android/android_main.cpp` — install the router per context, route the first finger, merge the system symbol font.
10. `Source/Core/include/TouchCellEditGesture.h`, `TicketFieldEditorCommitPolicyPure.h` and their tests.
11. `Source/Core/src/Ui/SmatchetMobileShellUi.cpp` and a new `SmatchetMobileFirstRunUi.cpp` — the first-run page, Preferences requests, tab labels, the menu button drawn as lines.
12. `Source/Core/src/Ui/SmatchetPreferencesUi*.cpp` — the credential rows and the connect action callable from the first-run page; stacked labels on a phone.
13. `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp` — error-state sizes on a phone.
14. `SmatchetActivity.java` — the keyboard inset.
15. `Source/Core/src/SmatchetLocalization*.cpp` — English and French text.
16. Comments and guides that say Android has no touch router.

## Existing utilities reused

- `smatchet::gridlist::FinishNow`, `BuildGridCommitRequest`, `ApplyCommitResultOnUiThread`, `QueueLatestPerCell` (`SmatchetGridFieldEditPipeline.cpp`) — the save is a queue-only commit, not a second pipeline.
- `FieldEditPipelineService::QueueWithoutSending` — the shutdown path's queueing.
- `AppController::FlushPendingCacheWrites` — already waits for the saved ticket values.
- `smatchet::urlpolicy::PrepareExternalUrlForLaunch` — the one link policy.
- `TouchInputRouter`, `ApplyTouchTargetOverlay`, `DrawAppearanceTouchSection` — already run in shared code; only the host install is missing.
- `TrackerSetupPure::NeedsSetup`, `FirstMissingCredentialField`, `ApplyVerifiedSaveUnlock` — first-run state.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted; the first-run page is new code in its own file.

## UX Pillar callouts

- **Pillar 1 (perf, 144 Hz / 6.94 ms steady-state)**: no steady-state cost on desktop; the pump reads one more field. On Android the router adds the queue scan the desktop already runs.
- **Pillar 2 (UI-thread never blocks > 100 ms without visible cue)**: the save waits up to 1 s, but only inside `APP_CMD_SAVE_STATE`, when the app is not visible and Android expects the callback to save. SQLite stays on the worker.
- **Pillar 3 (never crash)**: JNI exceptions are cleared on every call; the worker is owned and joined by `AppController`; the router is owned by its ImGui context and installed right after `CreateContext`; an EGL recovery that keeps the ImGui context keeps the router.
- **Pillar 4 (accessibility — keyboard nav / font scaling / WCAG AA)**: touch targets grow to the Windows touch size; the page wraps and scrolls at the largest system font.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI** — fires; the existing grid scenarios cover the pump and the table states.
2. **Pillar 2 static scanner** — no new sync I/O reachable from a draw. The layout write in `SaveBeforeSuspend` is the write the host already does there.
3. **Dispatcher drain** — not changed; one completion per save.
4. **Visible-cue bucket-E harness** — N/A, no stall in a frame.
5. **Marker inventory** — N/A, no markers added.

## Risks / non-goals

- **Order of two edits of one cell.** A newer edit of a cell whose earlier edit is being sent is not written by the save: it stays in memory behind the started one, so the two can never replay out of order. The cost is in the next bullet.
- **A request in flight when the process is killed** is not written to the queue by the save (the task asks that a started request is not queued a second time). If the process dies before that request ends, the edit is lost; desktop differs, because its clean exit queues a cancelled send. A newer edit of the same cell also stays in memory until the request ends. Follow-up: `docs/self-improvement/categories/debt/2026-12-30-android-kill-loses-the-edit-being-sent.md`.
- **Not saved at suspend**: text still inside an open inline editor, ticket-write-lane jobs that have not started, and the last moments of drafts and settings (their workers have no flush).
- **Package visibility (Android 11+)**: `startActivity` is called without a query first; `ActivityNotFoundException` gives the failure toast.
- **Desktop behaviour must not change**: every new branch is behind the Android host, the installed launcher, or the mobile shell; the desktop suites run unchanged.
- Non-goals: opening attachments with other apps on Android, tablet layouts, multi-finger gestures, iOS.

## Implementation handoff

1. **Save before suspend** — `Source/Core/src/Ui` rules; write set items 1-4. Decision: only the Read-only preference drops edits; a tracker banner keeps them, and they are queued.
2. **Links** — items 5-6. Trust boundary, so `security-review` runs on it. Decision: the policy check stays in Core and is repeated in Java.
3. **PR 1 ships** — PR 2 builds on the host changes.
4. **Touch router** — items 9-10.
5. **First run** — items 11-15.

## Verification

- **Test-first (keep this bullet)**: the shutdown hand-off (`BulkFieldEdit` UI group) and the link policy (`ExternalUrlPolicyPure`, `ExternalOpen.posix`) are pinned already. New tests for the save are written first and seen failing. The long-press rule is pinned by `TicketFieldEditorCommitPolicyPure` and the `TouchCellEditor` UI group.
- **Bucket A (pure-logic doctest, `test-authoring` skill § Unit rig)**: the launcher seam (called once with the prepared URL, not called for a refused one, `false` reported); the edit gesture rule with gestures routed and not.
- **Bucket E (ImGui Test Engine, `cmake --build --preset ninja-ui-test-msvc`)**: the save queues waiting edits and open ticks, leaves a started edit alone, applies results, returns a refused edit, and a resume sends nothing twice; the mobile first-run page fits, chooses a tracker and reaches the credential fields; Open Preferences in the mobile shell from the error state.
- **Bash-driver scenario / screenshot / sanitizer**: on the emulator only (`-s emulator-5554`), against a fake Jira on the host: the kill check, a link, the gestures, the first run, with before and after screenshots.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target) and the Android `assembleDebug`.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: run before the code; the outcome is recorded below in § Deviations.
- **Manual residue**: the look of the phone screens has no golden image; screenshots are inspected by the agent and listed as not checked by a human. The emulator checks (VC-14b, VC-14c) are run by hand; automating them is tracked in `docs/self-improvement/categories/test/2026-12-30-android-kill-and-link-checks-are-manual.md`.

## Open questions

None.

## Out of scope (flagged, not designed)

- **An edit whose request is in flight at a background kill**, and a newer edit of the same cell: needs a queue row that is removed when the request ends, plus replay ordering. Follow-up.

- Attachments opened with another Android app (`AttachmentAppUpdateService.cpp` still calls `xdg-open`) — follow-up.
- Issue 3116 (pane rebind in the mobile layout) — taken only if it fits PR 2; otherwise it stays open.

## Implementation log

- **PR 1** (lost edits and links): `SaveLayoutAndUnsentEditsBeforeSuspend` queues waiting grid edits and open list ticks when Android suspends the app; `ExternalUrlOpen` gained a launcher seam and Android opens links through `SmatchetAndroidLinkBridge` and `SmatchetActivity.openExternalUrl`.
- **PR 2, touch**: `android_main.cpp` installs `TouchInputRouter` after `ImGui::CreateContext()` and gives it the first finger of every gesture (`TouchRoutePure.h` decides; mouse, stylus and further fingers stay with the ImGui backend). A system cancel, a lost focus and a pause end the gesture through the new `TouchInputRouter::CancelGesture`. The host calls `AssumeTouchFromStart`, so targets are touch-sized from the first frame. `CellEditorOpensByLongPress` makes the hold the editor gesture only where no router handles the finger; with the router a double tap edits and the hold is the context menu.
- **PR 2, keyboard**: the layout keeps its size when the keyboard opens. `SmatchetActivity` reports the keyboard height (`pollKeyboardInset`) and the host moves the drawn frame up by just enough to keep the caret above it (`KeyboardPan` in `TouchRoutePure.h`); finger positions are shifted by the same amount. `RaiseKeyboard` raises the keyboard for a tap only while a text field holds the caret, so a tap on a button no longer brings it back. The activity sets "keyboard hidden" as its start state in `onCreate`, so the app opens without a keyboard.
- **PR 2, saved layout**: the ticket list and detail panes are docked again when the saved mobile layout has no dock slot for the list (the app was closed on the first-run page before the list was ever shown).
- **PR 2, first run**: until the tracker has answered once or the user chose to look around, the mobile shell draws `drawMobileFirstRunPage` in place of its bands: three numbered steps (choose a tracker with four large buttons, sign-in fields with the label above each field, one full-width Connect that names the first blank field), a sentence on what Connect does, and "Look around first (read-only)". Connect runs the same probe and save as Preferences (`ApplyVerifiedConnectSave`).
- **PR 2, shell**: a Preferences request (`requestPreferencesFocus`, raised by the grid's welcome and error states) opens the Settings page; the menu button is drawn as three lines (the font has no U+2630); the bottom tab labels share one font size that fits the longest; the ticket list and detail split is seeded from the dockspace's own size; the grid's welcome and error blocks take the full width on a phone.

## Deviations from plan

- **First-run body lives in `SmatchetPreferencesUi.cpp`**, not in the new file: the credential rows and the probe helpers are local to that translation unit. `SmatchetMobileFirstRunUi.cpp` holds the page frame only.
- **No system symbol font is merged.** The one missing glyph was the menu icon, now drawn as lines, which costs no font atlas space.
- **The keyboard does not shrink the work area** (the plan counted it as bottom inset). On the emulator that pushed the grid cell under edit out of the smaller layout, ImGui dropped the field and the keyboard closed 0.2 s after it opened. The frame is moved up instead. Limit: content under the keyboard (the Connect button) is reached with Enter in a sign-in field or by closing the keyboard.
- **Code review round (code-review agent on Opus, 2 high, 2 medium, 6 low; all taken)**: positions from a mouse, a stylus or a finger with touch gestures Off are shifted by the keyboard pan too; the pan is held while any pointer is down; Android 7 to 10 report the keyboard apart from the bars as well (not run on such a device); a Chromebook keeps desktop sizes until a finger is used; only a touchscreen finger is routed; a Preferences request on the setup page is dropped; "Look around first" drops a running check; the scroll-into-view helper for phone fields was removed (the pan does its job); tests added for the cancelled gesture, the Connect latch on the page, the dropped request and the seeded split.
- **Left open (follow-up)**: with `SingleClickToEditGridCells` off, the pan can change between the two taps of a double tap on a low cell while another field is being typed in, and the second tap then lands on another cell. Fix: hold the pan for the router's double-tap window as well.
- **A single tap opens a text cell's editor**, not a double tap: `SingleClickToEditGridCells` is on by default and the touch build now follows the desktop rule, as Windows touch does. With the preference off, a double tap opens it.
- **No Test connection button on the first-run page.** Connect tests and then saves, so a second button would only repeat its first half.
- **Added while checking on the emulator** (not in the plan): touch-sized targets from the first frame (the layout used to grow under the first tap), the keyboard re-raise rule, the hidden keyboard at launch, the tab label size, the split seed and the re-dock of an older saved layout.
- **Issue #3116 (pane rebind in the mobile layout) is not part of this change**; it stays open.
- **Plan stress-test outcome** (architect agent on Opus, 2026-12-30; autonomous mode, `pause plan-grill` grant logged; not a human sign-off). 22 findings. Taken into the plan and code: posted completions are drained before the save; the save runs without an ImGui context; one summary toast in place of one per edit; an edit of a cell whose earlier edit is being sent stays in memory (this replaces the "hold the replay and discard the row" design, which needed a queue-id channel and a replay gate under three callers); the link launcher is thread-safe and the JNI bridge holds a mutex and detaches a thread it attached; Java also catches `SecurityException`; the touch findings (exclusive finger routing, a router cancel, install after `CreateContext`, the reversal of `docs/plans/shipped/touchscreen-support.md`) and the first-run findings (shared Connect save, buffers loaded first, filter neutralised, state reset, `requestPreferencesFocus`, gate on `FirstRunMenuLocked`) are part of PR 2. Not taken: writing a queue row for a request already in flight, because the task forbids queueing it twice; listed under Risks and Out of scope.

## Verification (actual)

- **Unit** (standalone doctest build of `AndroidTouchRoutePure.test.cpp` + `TicketFieldEditorCommitPolicyPure.test.cpp`): 39 cases, all passed. The full unit run is left to CI.
- **UI tests** (`ninja-ui-test-msvc`): `scripts/dev/test-ui-mobile-first-run.sh` (its default suites, `MobileFirstRun` among them) 27/27 (also in a window 1000 pixels wide and 700, 480 or 340 high), `TouchGestures` 12/12, `TouchCellEditor` 5/5.
- **Builds**: `ninja-ui-test-msvc` `SmatchetStandalone`, `ninja-iter-unreal-msvc` (DX12), Android debug APK (x86_64).
- **Emulator** (`emulator-5554`, fake Jira on the host; screenshots inspected by the agent, not checked by a human): first run opens without a keyboard and with finger-sized buttons; the field with the caret stays above the keyboard; Enter in the token field connects and the shell opens with the list and detail docked; a sideways swipe pans the grid; a tap opens a text cell with the keyboard and the typed value is saved to the tracker; a hold shows the ring and then the context menu; a tap on the search help icon shows its tooltip; Settings shows the Touchscreen section.
- **Not checked on the emulator**: "Open Preferences" from the grid's welcome and error states (covered by `MobileFirstRun/OpenPreferences_GoesToTheSettingsPage`), French text, a physical phone, a stylus, a mouse or a Chromebook on Android.

## Archive (post-ship — DO IN THIS PR, never a follow-up)

**Deferred.** The plan stays under `docs/plans/active` in the touch and first-run PR, because `docs/plans/INDEX.md` would conflict with another open PR. The session that coordinates the open PRs archives it with the shared log PR.

1. flip the § Status header to `shipped`,
2. `git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,
3. regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.
