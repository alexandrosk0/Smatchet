- 2026-12-06 · input-ux-audit · [debt] · P3 — Input UX audit findings that no plan or debt entry owned

Details:
A re-check of every finding in `docs/audits/INPUT_UX_AUDIT.md` against `origin/develop` on 2026-12-06 (§ 9 there) found these not done, or only partly done, with no plan or debt entry covering the rest (or the part named here). Each bullet says what is still missing and where. Findings owned elsewhere are listed in § 9 with their owner, not here.

**Text-entry primitives**

- **#2** (partly done, effort M): Worklog description and grid EditBuffer still clip silently; move to std::string / add counter + dropped-bytes toast in TicketFieldEditor_Worklog.cpp and SubmitMultilineInput.
- **#11** (open, effort M): Add lazy CJK font merge behind a preference in src/Ui/SmatchetImGuiFonts.cpp (+ IME position check in the platform backend).

**Grid**

- **#34** (partly done, effort M): Still one success toast per single edit and serial queue; edit PipelineCpp PushSavedToast to drop toast for SavedOnline (cell badge + Ctrl+Z remain), and coalesce/parallelise in FieldEditPipelineService.cpp.
- **#35** (open, effort S): No ImGuiMouseCursor_NotAllowed, no hover reason, no lock glyph on read-only headers; edit RenderPlainTextCell/RenderClippedFieldText (TicketFieldEditor.cpp:1302-1340) + SmatchetGridHeaderUi.cpp.

**Typed field editors**

- **#44** (partly done, effort S): Time still three DragInt fields labelled "Time (UTC wall)" (:492-500); swap for HH:MM text box like ##FriendlyTime (:828) in TrackerDateTimeFieldEditor.cpp.
- **#46** (open, effort M): Filter suggestions by typed text, open with ImGuiWindowFlags_NoFocusOnAppearing, in TicketFieldEditor.cpp (+ TicketFieldEditor_Worklog.cpp caller).
- **#47** (partly done, effort S): an empty date field opens on the local day; still no last-used duration/description chips in the worklog dialog (TicketFieldEditor_Worklog.cpp).

**Issue creation and composing**

- **#52** (open, effort S): "Create another" checkbox/chord: on r.Ok reseed via app.BuildDraftFromLastTicket, set newIssueFocusSummaryPending=true instead of closing (SmatchetNewIssueDraftUi.cpp ~:451, SmatchetQuickCreateIssueUi.cpp success path); persist flag in cfg.
- **#57** (open, effort M): Browse button via app.RequestOpenFilePaths and auto-call BulkImportRunParse after Load/Paste in SmatchetBulkTicketsUi.cpp.

**Search and filters**

- **#64** (open, effort M): Enter in Views JQL field should apply as unsaved edit via applyQueryToPaneView (SmatchetGridSearchUi.cpp path), Ctrl+Enter/button = save (SmatchetViewsDashboardUi.cpp:548, SmatchetAutocompleteUi.cpp:310,330 distinguish Enter vs Ctrl+Enter).
- **#70** (open, effort S): Clear/Esc should call the strip Discard path (restore snapshot + resync) when the last Enter applied a Jql; edit SmatchetGridHeaderUi.cpp:605 and :393, restore via SmatchetViewsDashboardUiDetail snapshot (SmatchetGridSearchUi.cpp:254).

**Preferences**

- **#75 longer term** (the finding is done; this is its optional follow-up): the Assistant page still has its own Save/Discard row (`RenderAssistantSaveDiscard`, SmatchetPreferencesUi_Assistant.cpp); move it onto the shared staged path.

**Cross-cutting keyboard and dialogs**

- **#85** (partly done, effort S): Ui/SmatchetBulkFieldEditPopup.cpp:645,665 still raw BeginPopupModal with no Esc handling (the "closed with Esc" comments are wrong, ImGui modals ignore Esc); migrate to BeginDialog/ConfirmFooter. (The QuickBind popup's Esc landed with #77 in #2681.)
- **#90** (partly done, effort L): Confirms were kept in front of undoable actions (view-delete confirm still says "This cannot be undone", SmatchetViewsDashboardUi.cpp:1082); queued-row discard (SmatchetOfflineQueueUi.cpp:1944, _Actions.cpp:218) and layout reset (SmatchetUI_MainMenu.cpp:509) have no Undo; needs a Sync/ archive-restore entry point.
- **#91** (partly done, effort M): Per-TU Esc reads remain: TicketFieldEditor.cpp:658 (repeat on), Ui/SmatchetUserInfoUi.cpp:87 (repeat on), SmatchetBugReportUi.cpp:352, SmatchetQuickCreateIssueUi.cpp:313, AnnotateAnalysisUi_Window.cpp:1219, Commands/CommandPaletteUi.cpp:367,510; route through DialogReadKeys or pass repeat=false.
- **#94** (partly done, effort S; waits for `SmatchetLocalization.cpp`, locked by `att-w3-s7b-comments` on 2026-12-22): Safe-button wording still varies: "Keep" (SmatchetOfflineQueueUi.cpp:1944, _Actions.cpp:218, SmatchetLeftViewHistoryUi.cpp:242, SmatchetNotificationCenterUi.cpp:74), "Keep my shortcuts" (SmatchetPreferencesUi_Keybindings.cpp:201), "Keep writing" (SmatchetCommentsModalUi.cpp:735); unify to Cancel or "Keep editing".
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
Last-reviewed: 2026-12-22
