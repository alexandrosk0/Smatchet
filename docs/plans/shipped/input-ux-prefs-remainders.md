# Plan — Input UX: remaining Preferences findings (#76, #78, #81, #82, #83)
<!-- plan-date: 2026-12-12 -->

> **Slug**: `input-ux-prefs-remainders` (matches this file's basename without `.md`).
>
> **Status**: `shipped`
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

`docs/audits/INPUT_UX_AUDIT.md` still has five open Preferences findings after #2681 (Save & Sync feedback, quick-bind
keys, bounded number fields). They are listed in
`docs/self-improvement/categories/debt/2026-12-06-input-ux-audit-ownerless-remainders.md` (#76, #78, #83),
`debt/2026-11-22-dialog-contract-deferred.md` (#81) and `debt/2026-11-22-tolerant-parsing-deferred.md` (#82).

After this lands: a new user connects with one **Connect** click (or skips into a read-only app), a taken shortcut is
caught before it is written, the push-to-talk capture behaves like every other shortcut capture, and the p4 path
fields say whether the file exists and whether `p4` runs.

## Approach

Three PRs along the seams the findings share, each off fresh `origin/develop`:

1. **First run (#76 + #83)** — `SmatchetPreferencesUi.cpp`, `SmatchetUI_MainMenu.cpp`, `TrackerSetupPure`.
   - **#76 Connect.** While `TrackerSetupPure::NeedsSetup(d.cfg)`, the probe row draws a primary **Connect** button
     before **Test connection**. Connect runs the same worker probe as Test (`DrawTrackerTestConnection`) with a
     `connectAfterProbe` latch. On `AuthenticatedReachable` the posted callback sets
     `d.trackerPrefsConnectSavePending`; `drawPreferencesWindow` consumes it after the body has drawn (the same spot
     Ctrl+S saves) and calls `SavePrefsStagedEdits` only if the buffers still digest to the pinned fingerprint, so
     `ApplyVerifiedSaveUnlock` fires through the existing Save & Sync path. A failed probe does not save.
     Both buttons are disabled when the buffers lack a required field, with a tooltip naming it: new pure
     `TrackerSetupPure::FirstMissingCredentialField(cfg)` returns a stable field id (`"domain"`, `"api_token"`,
     `"plane_url"`, ...) mapped to the on-screen label in the UI TU; it agrees with `CredentialFieldsComplete`
     (empty ⇔ complete, pinned by a test). Once a verdict is shown and the live buffers no longer digest to the
     fingerprint that was probed (`d.trackerPrefsTestProbedFingerprint`, set for every verdict, unlike the one-shot
     verified pin), a dim **Credentials changed since last test** line follows the verdict. The buffer → config copy
     that feeds the fingerprint is split out of `CopyTrackerBuffersToConfig` as `CopyTrackerCredentialBuffers` (fields,
     trim, site normalisation, base-URL defaults; no Jira extras), so the per-frame cost on the Tracker page is a few
     string copies and one FNV pass, not the extras rebuild.
     The explainer body is reworded to "Fill in the credentials, then press Connect."
   - **#83 Skip.** `DrawTrackerFirstRunExplainer` gains a secondary **Skip for now (read-only)** button, shown while
     `!BackendHasBeenReachable && !d.trackerSetupSkipped`. It latches the session-only
     `UiDrawSession::trackerSetupSkipped` (never persisted, never `BackendHasBeenReachable`) and pushes an info toast
     ("Read-only until you connect. Tools > Preferences > Tracker"). New pure
     `TrackerSetupPure::FirstRunMenuLocked(cfg, skipped)` = `!BackendHasBeenReachable && !skipped` drives the menu
     gate and the forced `showPreferences`, so X closes the window. What stays gated by the unchanged
     `!BackendHasBeenReachable` (new `MainMenuDrawCtx::trackerUnreachable`): the inline palette and Ctrl+Shift+P
     (they dispatch registry commands, some of them writes), File > Open Project View / Import Issues / the Read-Only
     Mode toggle, Tools > MCP Server, the Views & Queries window and the grid welcome panel. Writes stay blocked by the
     first-run `ReadOnlyMode=true` default (`ConfigManager_Load.cpp`), which the skip leaves on.
2. **Shortcut capture (#78 + #81)** — `SmatchetPreferencesUi_Keybindings.cpp`, `SmatchetHotkeyCapture`,
   `KeybindingsConfig`, `WhisperPreferencesPage.cpp`, `HotkeyParse`.
   - **#78.** In `DrawBindingCombosCell`, a captured combo is checked with `FindKeybindingConflict` before it is
     written. A hit parks it as a pending choice for that slot and draws an inline row
     "`<combo>` is used by `<X>`. **Replace** / **Keep both** / **Cancel`**: Replace writes the slot and calls
     `RemoveComboFromOtherActions`; Keep both writes it (today's behaviour, the table-wide conflict line still shows);
     Cancel drops it. A per-row **Reset** (`ICON` small button in the actions column) shows only when the row's
     combos differ from the row with the same `(CommandId, ArgsJson)` in `KeybindingsConfig::Defaults()` (user-added
     rows have no default and no Reset). **Clear** and **x** push an undoable toast ("Shortcut cleared" / "Undo")
     whose undo restores the removed combos into the row if it still exists. Pure helpers go in
     `KeybindingsConfig` (`FindDefaultBinding`, `HotkeysDifferFromDefault`, `RestoreRemovedHotkeys`) so bucket A
     covers them.
   - **#81.** The Whisper capture switches to the shared `CaptureImGuiHotkeyThisFrame` (the shared
     `BindableImGuiKeys` set) and maps the combo to the Win32 descriptor through `StringifyImGuiHotkey` +
     `whisper::hotkey::Parse`. A new pure `whisper::hotkey::IsAcceptableGlobalHotkey(hk)` requires Ctrl, Alt or Win
     (Shift alone does not count). A rejected or unmappable combo shows the error and **stays armed**. Capture stamps
     the shared armed frame (new `smatchet::ui::NoteHotkeyCaptureArmed()`) so in-app dispatch stands down while it is
     armed. After commit, `FindKeybindingConflict(cfg.Keybindings.Bindings, combo, "", "")` names a clashing in-app
     shortcut in a warning line ("Also bound to `<X>` in Shortcuts"); the global hook still registers (warn, not block).
3. **p4 paths (#82)** — `AnnotateAnalysisUi_Preferences.cpp`, `AnnotateAnalysisUi.cpp` / `_Internal.h`, the
   Preferences forwarder. Trim and quote stripping already ship (`NormaliseExecutablePath`, PR #2441). Remaining:
   a **Browse...** button beside each executable field through `AppController::RequestOpenFilePaths` (shown only
   when `openFileDialogAvailable`), committing the picked path through the same normalise-and-persist path; and a
   worker probe (`LaunchBackgroundTask` + `SubprocessCapture::Run`, 5 s timeout, `PostToMainThread` with the
   existing state-alive guard) run on the page's first draw and after each commit. It checks existence when the
   value has a directory part, and for the p4 field runs `p4 -V`. The result renders under the field: error colour
   "File not found: …" / "p4 did not run: …", success colour "p4 found: Rev. P4/…". p4vc gets the existence check
   only (`p4vc -V` can open a GUI). No file-system or process call on the UI thread.

## Interface contracts

No tracker / command / MCP / Lua / save-format change. New or changed C++ surface:

- `TrackerSetupPure`: `std::string FirstMissingCredentialField(const TrackerConfig&)`;
  `bool FirstRunMenuLocked(const TrackerConfig&, bool skippedThisSession)`.
- `UiDrawSession`: `bool trackerSetupSkipped`, `bool trackerPrefsConnectAfterProbe`,
  `bool trackerPrefsConnectSavePending`, `std::string trackerPrefsTestProbedFingerprint` (session only).
- `KeybindingsConfig` (`Source/Core/include/Config/KeybindingsConfig.h`): `const Keybinding* FindDefaultBinding(cmd,
  args)`, `bool HotkeysDifferFromDefault(const Keybinding&)`, `bool RestoreRemovedHotkeys(Keybinding&, removed)`.
- `smatchet::ui::NoteHotkeyCaptureArmed()` in `Ui/SmatchetHotkeyCapture.h`.
- `smatchet::whisper::hotkey::IsAcceptableGlobalHotkey(const Hotkey&)` in `HotkeyParse.h`.
- `AnnotateAnalysisUi::DrawAnnotatePrefsSection` gains the threading/app surface it needs for the probe and Browse
  (exact parameter decided in slice 3 against the forwarder in `SmatchetPreferencesUi.cpp`).

## Files to modify

**PR 1 — first run**
1. `Source/Core/src/Tracker/TrackerSetupPure.{h,cpp}` — two pure helpers.
2. `Source/Core/src/Ui/SmatchetPreferencesUi.cpp` — `CopyTrackerCredentialBuffers` split, Connect, disabled-with-tooltip,
   changed cue, Skip button, Connect save latch consumer in `drawPreferencesWindow`.
3. `Source/Core/include/Ui/SmatchetUiSession.h` — the session fields above.
4. `Source/Core/src/Ui/SmatchetUI_MainMenu.cpp` — `FirstRunMenuLocked` gate, `trackerUnreachable` for the kept gates.
5. `tests/Core/TrackerSetupPure.test.cpp` (bucket A), `tests/ui/tracker_first_run_setup.test.cpp` (bucket E).

**PR 2 — shortcut capture**
1. `Source/Core/src/Ui/SmatchetPreferencesUi_Keybindings.cpp` — conflict choice, per-row Reset, undo toasts.
2. `Source/Core/{include/Config/KeybindingsConfig.h,src/Config/KeybindingsConfig.cpp}` — pure helpers.
3. `Source/Core/{include/Ui,src/Ui}/SmatchetHotkeyCapture.{h,cpp}` — `NoteHotkeyCaptureArmed`.
4. `Source/Plugins/Whisper/WhisperPreferencesPage.cpp`, `Source/Plugins/Whisper/HotkeyParse.{h,cpp}`.
5. `tests/Core/KeybindingsConfig.test.cpp`, `tests/Plugins/**/HotkeyParse.test.cpp` (bucket A);
   `tests/ui/keybindings_editor_rebind.test.cpp` (bucket E, through the existing `DrawKeybindingCombosCellForTest` seam).

**PR 3 — p4 paths**
1. `Source/Core/src/Ui/AnnotateAnalysisUi_Preferences.cpp` — Browse, probe trigger, result line.
2. `Source/Core/src/Ui/AnnotateAnalysisUi_Internal.h`, `Source/Core/src/Ui/AnnotateAnalysisUi.cpp`,
   `Source/Core/include/Ui/AnnotateAnalysisUi.h` — probe state + the app surface.
3. `Source/Core/src/Ui/SmatchetPreferencesUi.cpp` — pass the app through the Perforce forwarder.
4. `Source/Core/{include/Tracker,src/Tracker}/TrackerInputNormalisePure` — pure `P4VersionLine(stdout)` /
   `PathHasDirectoryPart` helpers; `tests/Core/TrackerInputNormalisePure.test.cpp` (bucket A).

**Every PR** — `docs/audits/INPUT_UX_AUDIT.md` (mark the finding done) and the debt bullet it closes. No new test
file in `tests/CMakeLists.txt` (held by the templates plan): new cases go in the existing test files listed above.

## Existing utilities reused

- `TrackerSetupPure::CredentialFingerprint` / `ApplyVerifiedSaveUnlock` / `WouldApplyVerifiedSaveUnlock` — the pin.
- `SavePrefsStagedEdits` (`SmatchetPreferencesUi.cpp`) — the one save path Connect calls.
- `smatchet::ui::FindKeybindingConflict`, `RemoveComboFromOtherActions`, `CaptureImGuiHotkeyThisFrame`,
  `StringifyImGuiHotkey`, `BindableImGuiKeys` (`Ui/SmatchetHotkeyCapture.h`, `Ui/ImGuiHotkey.h`).
- `SmatchetToastManager::PushUndoable` — the Undo toast (as in `SmatchetAiAssistantUi.cpp` chat clear).
- `KeybindingsConfig::Defaults()` — per-row reset target.
- `whisper::hotkey::Parse` / `Stringify` — Win32 descriptor.
- `AppController::RequestOpenFilePaths` + `UiDrawSession::openFileDialogAvailable` — native picker.
- `SubprocessCapture::Run`, `AppController::LaunchBackgroundTask` / `PostToMainThread` and the annotate
  state-alive guard (`AnnotateAnalysisUi_Internal.h`) — the p4 probe.
- `TrackerInputNormalise::NormaliseExecutablePath` — trim + unquote (already shipped).

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — no file is split; `CopyTrackerCredentialBuffers` is a function split inside one TU.

## UX Pillar callouts

- **Pillar 1**: the Tracker page adds one credential-only buffer copy + FNV digest per frame (small strings, only
  while the page draws); the Keybindings table adds one `HotkeysDifferFromDefault` per visible row against a
  defaults table built once (function-local static).
- **Pillar 2**: the Connect probe and the p4 probe run on workers; existence and `p4 -V` never run on the UI thread.
  The native picker is the same modal call the plan-doc viewer already makes.
- **Pillar 3**: posted callbacks keep the generation / state-alive guards; the undo lambda re-finds the row by
  `(CommandId, ArgsJson)` and does nothing if it is gone.
- **Pillar 4**: Connect / Skip / Replace / Keep both / Cancel / Reset are ordinary buttons in the keyboard nav
  order; disabled Connect explains itself in a tooltip.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI** — fires; Preferences is not in a perf scenario's hot path (prefs-window scenarios from
   `perf-scenario-map.json` cover it if mapped).
2. **Pillar 2 static scanner** — fires; the new `SubprocessCapture::Run` and `ghc::filesystem::exists` calls live in
   worker lambdas only.
3. **Dispatcher drain** — N/A, not touched.
4. **Visible-cue bucket-E harness** — N/A, no new sync stall; the probes show "Checking..." while in flight.
5. **Marker inventory** — N/A, no `SMATCHET_UI_PERF_SCOPE` added.

**Pre-push local check**: build + `scripts/dev/test-all.sh` per PR.

## Risks / non-goals

- Connect saves every staged Preferences edit, not only the credentials — accepted: it is the Save & Sync the user
  would press next; the button says Connect only in first-run setup.
- Skip lifting menus that reach tracker-dependent windows — mitigated by keeping those items on the unreachable gate.
- Localization: new English source strings go through `SmatchetLocalization::T` with new keys; no key renames.
  `SmatchetLocalization.cpp` is held by the templates plan, so no catalogue edits.
- Whisper key set widens to `BindableImGuiKeys`; keys `whisper::hotkey::Parse` cannot express are rejected with an
  error and capture stays armed.
- Dual target: everything is `Source/Core` / Whisper plugin code already compiled for both targets.
- Non-goals: demo data for skipped users; blocking (not warning) a Whisper/in-app clash; `p4vc` run probe.

## Implementation handoff

- **Slice 1 (PR 1)** — owner `Source/Core/src/Ui` (Preferences) + `Tracker`; write set PR 1 list. Order: first.
- **Slice 2 (PR 2)** — owner `Source/Core/src/Ui` + Whisper plugin; write set PR 2 list. Independent of slice 1.
- **Slice 3 (PR 3)** — owner `Source/Core/src/Ui` (Annotate) ; write set PR 3 list. Independent.

Each slice rebases onto `origin/develop` if the attachments / templates sessions land first.

## Verification

- **Bucket A**: `TrackerSetupPure.test.cpp` — `FirstMissingCredentialField` per backend, empty ⇔
  `CredentialFieldsComplete`, `FirstRunMenuLocked` truth table. `KeybindingsConfig.test.cpp` — default lookup,
  differs-from-default, restore-removed. `HotkeyParse.test.cpp` — Shift-only rejected, Ctrl/Alt/Win accepted.
  `TrackerInputNormalisePure.test.cpp` — `p4 -V` version-line extraction, directory-part detection.
- **Bucket E**: `tracker_first_run_setup.test.cpp` — Connect disabled with blank token; Skip lifts the menu gate
  and the window closes on X. `keybindings_editor_rebind.test.cpp` — capturing a taken combo shows the choice row
  and Cancel leaves bindings unchanged. Push-to-talk and p4 rows: bucket-A only (the plugin page and the worker
  probe have no headless seam); named in the PR as residue with the follow-up below.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12`, then
  `scripts/dev/test-all.sh` once per PR.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: the canonical `scripts/dev/test-docs.sh` suite green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: stress-test this plan against the domain model before
  finalising; outcome recorded in § Deviations.
- **Manual residue**: none planned; any bucket-E gap is listed in the PR with a `tooling.md` entry.

## Open questions

None — the finding texts fix the behaviour; the warn-not-block choice for #81 follows the finding ("run
FindKeybindingConflict"), and the parent session relays any user objection.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`,
and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- #80 URL normalisation, #79 search keyboard flow, #84 numeric inputs — other findings, not in this task.
- Bare-number unit preference (#38) — stays in the tolerant-parsing debt entry.

## Implementation log
- **PR 1 — first-run (#76, #83).** `TrackerSetupPure::FirstMissingCredentialField` / `FirstRunMenuLocked`; Connect
  (probe flagged to save on green, consumed by `drawPreferencesWindow` only while the fields still digest to the
  verified pin and the close guard is not up), disabled Connect / Test connection with a tooltip naming the blank
  field, "Credentials changed since last test" line, "Skip for now (read-only)" session flag lifting the menu lock
  while tracker-backed menu items stay greyed out on `BackendHasBeenReachable`.
- **PR 2 — shortcut capture (#78, #81).** A captured combo another action uses is held with Replace / Keep both /
  Cancel before anything is written; a row that differs from its default gets its own Reset; Clear and a combo's "x"
  push an Undo toast (the undo drops the row's armed capture when it changes the row). The push-to-talk capture uses
  the shared capture: a bare key or Shift alone is refused with the reason while capture stays armed, and a combo a
  Shortcuts action uses is named. Ctrl+Z pressed while a capture is armed is captured, not sent to the toast Undo
  (`SmatchetToast::SetUndoShortcutBlocker`, set by the hotkey capture).
- **PR 3 — executable paths (#82, #128), #2726.** The p4 and p4vc rows get Browse; a path with a folder is checked
  for the file, and for p4 a worker runs `p4 -V` and shows "p4 found" with its version line or why it did not run.
  The check skips an unset row (empty, or the `p4` / `p4vc` defaults) and only runs `-V` on a file whose stem is p4.

## Deviations from plan
- `grill-with-docs` stress-test run at implementation time: no CONTEXT / ADR / leaf `AGENTS.md` names the first-run
  lock, `NeedsSetup` or `BackendHasBeenReachable`, so no domain doc needed a change; the plan's terms ("Connect",
  "Skip for now (read-only)", "first-run lock") match the audit's.
- Code review of PR 1: the Connect save is held back while the close guard ("Unsaved changes") is open, so its
  Discard still discards. The hotkeys of the greyed-out tracker items still fire after a skip (a gap that predates
  this plan); filed as `docs/self-improvement/categories/debt/2026-12-11-skip-setup-hotkeys-reach-tracker-commands.md`.
- `ConnectSavesOnlyTheVerifiedCredentials` reads the save off a staged inherit-list edit with reachability latched,
  instead of the first-run unlock: the unlock starts a backend re-sync, which wedged the suite with no tracker.
- PR 2: the toast Undo shortcut is blocked through a callback the hotkey capture registers, rather than the toast
  calling the capture, so the unit-test target links without the capture TU. Missing bucket-E cases (Ctrl+Z while
  armed, Undo dropping an armed capture, among others) are filed in
  `docs/self-improvement/categories/debt/2026-12-11-shortcut-capture-follow-ups.md`.
- PR 3: Browse side effects, the verdict-vs-field mismatch, the 120 s probe timeout and localization are filed in
  the backlog entry `2026-12-11-p4-path-row-follow-ups` (fixed 2026-12-22, archived in `applied.md`).

## Verification (actual)
- PR 1: unit rig `*FirstMissing*,*FirstRunMenu*,*NeedsSetup*,*Fingerprint*,*VerifiedSave*` 14 cases / 269 assertions
  pass; bucket-E `scripts/dev/test-ui-tracker-first-run-setup.sh` (see the PR body for the run).
- PR 2: unit rig 1578 assertions pass; Keybindings bucket-E 10/10 pass; UI build OK.
- PR 3: unit rig passes; AnnotatePrefs bucket-E 3/3 pass; UI build OK.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
3. *regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.*
