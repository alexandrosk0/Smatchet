# Plan — Android: no lost edits, links that open, touch and first run like Windows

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

## Deviations from plan

- **Plan stress-test outcome** (architect agent on Opus, 2026-12-30; autonomous mode, `pause plan-grill` grant logged; not a human sign-off). 22 findings. Taken into the plan and code: posted completions are drained before the save; the save runs without an ImGui context; one summary toast in place of one per edit; an edit of a cell whose earlier edit is being sent stays in memory (this replaces the "hold the replay and discard the row" design, which needed a queue-id channel and a replay gate under three callers); the link launcher is thread-safe and the JNI bridge holds a mutex and detaches a thread it attached; Java also catches `SecurityException`; the touch findings (exclusive finger routing, a router cancel, install after `CreateContext`, the reversal of `docs/plans/shipped/touchscreen-support.md`) and the first-run findings (shared Connect save, buffers loaded first, filter neutralised, state reset, `requestPreferencesFocus`, gate on `FirstRunMenuLocked`) are part of PR 2. Not taken: writing a queue row for a request already in flight, because the task forbids queueing it twice; listed under Risks and Out of scope.

## Verification (actual)

## Archive (post-ship — DO IN THIS PR, never a follow-up)

1. flip the § Status header to `shipped`,
2. `git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,
3. regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.
