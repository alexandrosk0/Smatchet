- 2026-12-06 · input-ux-audit · [debt] · P3 — Input UX audit findings that no plan or debt entry owned

Details:
A re-check of every finding in `docs/audits/INPUT_UX_AUDIT.md` against `origin/develop` on 2026-12-06 (§ 9 there) found these not done, or only partly done, with no plan or debt entry covering the rest (or the part named here). Each bullet says what is still missing and where. Findings owned elsewhere are listed in § 9 with their owner, not here.

**Text-entry primitives**

- **#11** (open, effort M): Add lazy CJK font merge behind a preference in src/Ui/SmatchetImGuiFonts.cpp (+ IME position check in the platform backend).

**Issue creation and composing**

- **#57** (open, effort M): Browse button via app.RequestOpenFilePaths and auto-call BulkImportRunParse after Load/Paste in SmatchetBulkTicketsUi.cpp.

**Search and filters**

- **#64** (open, effort M): Enter in Views JQL field should apply as unsaved edit via applyQueryToPaneView (SmatchetGridSearchUi.cpp path), Ctrl+Enter/button = save (SmatchetViewsDashboardUi.cpp:548, SmatchetAutocompleteUi.cpp:310,330 distinguish Enter vs Ctrl+Enter).
- **#70** (open, effort S): Clear/Esc should call the strip Discard path (restore snapshot + resync) when the last Enter applied a Jql; edit SmatchetGridHeaderUi.cpp:605 and :393, restore via SmatchetViewsDashboardUiDetail snapshot (SmatchetGridSearchUi.cpp:254).

**Preferences**

- **#75 longer term** (the finding is done; this is its optional follow-up): the Assistant page still has its own Save/Discard row (`RenderAssistantSaveDiscard`, SmatchetPreferencesUi_Assistant.cpp); move it onto the shared staged path.

**Cross-cutting keyboard and dialogs**

- **#90** (partly done, effort L): Confirms were kept in front of undoable actions (view-delete confirm still says "This cannot be undone", SmatchetViewsDashboardUi.cpp:1082); queued-row discard (SmatchetOfflineQueueUi.cpp:1944, _Actions.cpp:218) and layout reset (SmatchetUI_MainMenu.cpp:509) have no Undo; needs a Sync/ archive-restore entry point.
- **#94** (partly done, effort S): Safe-button wording still varies: "Keep" (SmatchetOfflineQueueUi.cpp:1944, _Actions.cpp:218, SmatchetLeftViewHistoryUi.cpp:242, SmatchetNotificationCenterUi.cpp:74), "Keep my shortcuts" (SmatchetPreferencesUi_Keybindings.cpp:201), "Keep writing" (SmatchetCommentsModalUi.cpp:735); unify to Cancel or "Keep editing".
- **#95** (partly done, effort S): ConfirmFooter buttons (SmatchetDialogScope.cpp:140-175) print no Esc/Enter hint; use KeyHintButton there.

**AI composer, dictation, Lua console**

- **#100** (open, effort M): Add pending-send slot drained when assistantInFlight clears, or 'Stop' hint/Send-as-Stop in DrawInputAndButtons ({A}).
- **#101** (open, effort M): Add history ring + ImGuiInputTextFlags_CallbackHistory on empty buffer in Source/Core/src/Ui/SmatchetAiAssistantUi.cpp.
- **#102** (open, effort M): Auto-grow inputH by line count + near-cap counter in DrawInputAndButtons (Source/Core/src/Ui/SmatchetAiAssistantUi.cpp).
- **#103** (partly done, effort S): Dictation with panel closed has no target (open panel + insert) in Source/Core/src/DictationInsertionRouter_Whisper.cpp / Source/Core/src/Ui/SmatchetAiAssistantUi.cpp.
- **#104** (open, effort M): Add WhisperToggleMode tap-latch + 'Sending... (Esc to undo)' delay in Source/Plugins/Whisper/WhisperPlugin.cpp (+ TrackerConfig).
- **#106** (open, effort L): Placeholder overlay + /clear,/model completion callback in Source/Core/src/Ui/SmatchetAiAssistantUi.cpp.
- **#107** (partly done, effort S): Live recognised-frame count while pasting (only 'Callstack Frames' after process, :142) in AnnotateAnalysisUi_Window.cpp.

**Offline conflict resolver**

- **#114** (open, effort M): Line diff child + Copy to resolved buttons in Source/Core/src/Ui/SmatchetOfflineQueueUi.cpp DrawConflictPaneText.

**File drop and drag gestures**

- **#140** (partly done, effort S): the tip names the shortcut now; still no resting 2-3 px cue while a panel is collapsed (`DrawRevealGrip`, SmatchetBottomPanelDrag.cpp). It changes what every collapsed layout looks like, so a person has to approve it and any golden image it touches.

Concrete next action:
One PR per surface, each with a bucket-E case beside the surface's existing tests. Delete each bullet as its finding lands and move the finding to Done in § 9 of the audit; archive this entry when it is empty.

Status: open
Last-reviewed: 2026-12-25
