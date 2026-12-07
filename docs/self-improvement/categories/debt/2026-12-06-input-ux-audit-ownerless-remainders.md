- 2026-12-06 · input-ux-audit · [debt] · P3 — Input UX audit findings that no plan or debt entry owned

Details:
A re-check of every finding in `docs/audits/INPUT_UX_AUDIT.md` against `origin/develop` on 2026-12-06 (§ 9 there) found these not done, or only partly done, with no plan or debt entry covering the rest (or the part named here). Each bullet says what is still missing and where. Findings owned elsewhere are listed in § 9 with their owner, not here.

**Text-entry primitives**

- **#2** (partly done, effort M): Worklog description and grid EditBuffer still clip silently; move to std::string / add counter + dropped-bytes toast in TicketFieldEditor_Worklog.cpp and SubmitMultilineInput.
- **#11** (open, effort M): Add lazy CJK font merge behind a preference in src/Ui/SmatchetImGuiFonts.cpp (+ IME position check in the platform backend).

**Command palette**

- **#17** (partly done, effort M): Arg form still plain InputText for every param (:334): no hints from ParamSpec.Description, no Enum combo, filter input still drawn, Esc/Cancel still Close() whole palette (:366-369) not back to list; edit drawArgForm in CommandPaletteUi.cpp.
- **#19** (open, effort S): Extend handleListNavigation in CommandPaletteUi.cpp (wrap, PgUp/PgDn by visible rows, Ctrl+Home/End) and update keyboard-shortcuts.md.
- **#21** (open, effort S): Draw TextDisabled "no commands match" (+ Show all when category scoped) and swap footer when filtered_.empty() in CommandPaletteUi.cpp.
- **#22** (open, effort S): On a blocked Enter or click of a destructive row without Shift, nothing happens beyond a passive footer hint; pulse it or ask "press again to confirm" (CommandPaletteUi.cpp).
- **#23** (partly done, effort S): Focus still hands off into the palette's own filter on first keystroke (two inputs with the same text); make menu-bar control a launcher in SmatchetUI_MainMenu.cpp.
- **#25** (open, effort S): Store recent count in rebuildFiltered and draw "Recent"/"All commands" SeparatorText in drawCommandList (CommandPaletteUi.cpp, include/Commands/CommandPaletteUi.h).

**Grid**

- **#34** (partly done, effort M): Still one success toast per single edit and serial queue; edit PipelineCpp PushSavedToast to drop toast for SavedOnline (cell badge + Ctrl+Z remain), and coalesce/parallelise in FieldEditPipelineService.cpp.
- **#35** (open, effort S): No ImGuiMouseCursor_NotAllowed, no hover reason, no lock glyph on read-only headers; edit RenderPlainTextCell/RenderClippedFieldText (TicketFieldEditor.cpp:1302-1340) + SmatchetGridHeaderUi.cpp.

**Typed field editors**

- **#44** (partly done, effort S): Time still three DragInt fields labelled "Time (UTC wall)" (:492-500); swap for HH:MM text box like ##FriendlyTime (:828) in TrackerDateTimeFieldEditor.cpp.
- **#46** (open, effort M): Filter suggestions by typed text, open with ImGuiWindowFlags_NoFocusOnAppearing, in TicketFieldEditor.cpp (+ TicketFieldEditor_Worklog.cpp caller).
- **#47** (open, effort S): Seed empty picker from TodayLocalDate (TrackerDateTimeFieldEditor.cpp) and add last-used duration/description chips to worklog dialog (TicketFieldEditor_Worklog.cpp).

**Issue creation and composing**

- **#52** (open, effort S): "Create another" checkbox/chord: on r.Ok reseed via app.BuildDraftFromLastTicket, set newIssueFocusSummaryPending=true instead of closing (SmatchetNewIssueDraftUi.cpp ~:451, SmatchetQuickCreateIssueUi.cpp success path); persist flag in cfg.
- **#57** (open, effort M): Browse button via app.RequestOpenFilePaths and auto-call BulkImportRunParse after Load/Paste in SmatchetBulkTicketsUi.cpp.

**Search and filters**

- **#64** (open, effort M): Enter in Views JQL field should apply as unsaved edit via applyQueryToPaneView (SmatchetGridSearchUi.cpp path), Ctrl+Enter/button = save (SmatchetViewsDashboardUi.cpp:548, SmatchetAutocompleteUi.cpp:310,330 distinguish Enter vs Ctrl+Enter).
- **#65** (partly done, effort M): palette cannot pick a view by name: view.activate still takes raw id (ViewCommands.cpp:195-210); no view.switcher scope; sidebar has no Up/Down. Edit Commands/ViewCommands.cpp + palette scope.
- **#70** (open, effort S): Clear/Esc should call the strip Discard path (restore snapshot + resync) when the last Enter applied a Jql; edit SmatchetGridHeaderUi.cpp:605 and :393, restore via SmatchetViewsDashboardUiDetail snapshot (SmatchetGridSearchUi.cpp:254).

**Preferences**

- **#75** (open, effort M): Gate the button on PrefsHaveUncommittedEdits (tooltip "Nothing to save"), toast "Saved", skip SyncWithBackend when TrackerPrefsFieldsDiffer is false (SmatchetPreferencesUi_Shell.cpp, SmatchetPreferencesUi.cpp); Assistant still has its own Save/Discard row.
- **#76** (open, effort M): Gate Test on CredentialFieldsComplete(probeCfg) with a tooltip naming the blank field, add a combined Connect and a "credentials changed since last test" cue (SmatchetPreferencesUi.cpp).
- **#78** (open, effort M): Call FindKeybindingConflict before commit (Replace / Keep both / Cancel), per-row reset to KeybindingsConfig::Defaults(), PushUndoable on Clear and "x" (SmatchetPreferencesUi_Keybindings.cpp).
- **#83** (open, effort M): Add a session-scoped "Skip for now (read-only)" button in DrawTrackerFirstRunExplainer that lifts the menu gate (SmatchetPreferencesUi.cpp, SmatchetUI_MainMenu.cpp).
- **#84** (open, effort S): Switch to InputInt clamped on IsItemDeactivatedAfterEdit with a max and range hint (the three files).

**Cross-cutting keyboard and dialogs**

- **#85** (partly done, effort S): Ui/SmatchetBulkFieldEditPopup.cpp:645,665 still raw BeginPopupModal with no Esc handling (the "closed with Esc" comments are wrong, ImGui modals ignore Esc); migrate to BeginDialog/ConfirmFooter. QuickBind popup (SmatchetHotkeyCapture.cpp:248) is under #77.
- **#90** (partly done, effort L): Confirms were kept in front of undoable actions (view-delete confirm still says "This cannot be undone", SmatchetViewsDashboardUi.cpp:1082); queued-row discard (SmatchetOfflineQueueUi.cpp:1944, _Actions.cpp:218) and layout reset (SmatchetUI_MainMenu.cpp:509) have no Undo; needs a Sync/ archive-restore entry point.
- **#91** (partly done, effort M): Per-TU Esc reads remain: TicketFieldEditor.cpp:658 (repeat on), Ui/SmatchetUserInfoUi.cpp:87 (repeat on), SmatchetBugReportUi.cpp:352, SmatchetQuickCreateIssueUi.cpp:313, AnnotateAnalysisUi_Window.cpp:1219, Commands/CommandPaletteUi.cpp:367,510; route through DialogReadKeys or pass repeat=false.
- **#94** (partly done, effort S): Safe-button wording still varies: "Keep" (SmatchetOfflineQueueUi.cpp:1944, _Actions.cpp:218, SmatchetLeftViewHistoryUi.cpp:242, SmatchetNotificationCenterUi.cpp:74), "Keep my shortcuts" (SmatchetPreferencesUi_Keybindings.cpp:201), "Keep writing" (SmatchetCommentsModalUi.cpp:735); unify to Cancel or "Keep editing".
- **#95** (partly done, effort S): ConfirmFooter buttons (SmatchetDialogScope.cpp:140-175) print no Esc/Enter hint; use KeyHintButton there.

**AI composer, dictation, Lua console**

- **#100** (open, effort M): Add pending-send slot drained when assistantInFlight clears, or 'Stop' hint/Send-as-Stop in DrawInputAndButtons ({A}).
- **#101** (open, effort M): Add history ring + ImGuiInputTextFlags_CallbackHistory on empty buffer in Source/Core/src/Ui/SmatchetAiAssistantUi.cpp.
- **#102** (open, effort M): Auto-grow inputH by line count + near-cap counter in DrawInputAndButtons (Source/Core/src/Ui/SmatchetAiAssistantUi.cpp).
- **#103** (partly done, effort S): Dictation with panel closed has no target (open panel + insert) in Source/Core/src/DictationInsertionRouter_Whisper.cpp / Source/Core/src/Ui/SmatchetAiAssistantUi.cpp.
- **#104** (open, effort M): Add WhisperToggleMode tap-latch + 'Sending... (Esc to undo)' delay in Source/Plugins/Whisper/WhisperPlugin.cpp (+ TrackerConfig).
- **#105** (partly done, effort M): Auto-open popup after 2+ ident chars, fuzzy rank, Up/Down/Tab/Esc in Source/Plugins/LuaConsole/LuaConsolePlugin.cpp DrawAutocompletePopup.
- **#106** (open, effort L): Placeholder overlay + /clear,/model completion callback in Source/Core/src/Ui/SmatchetAiAssistantUi.cpp.
- **#107** (partly done, effort S): Live recognised-frame count while pasting (only 'Callstack Frames' after process, :142) in AnnotateAnalysisUi_Window.cpp.

**Offline conflict resolver**

- **#112** (open, effort S): Switch ##CRResolved to std::string+CallbackResize or add size warning/seed-fit in Source/Core/src/Ui/SmatchetOfflineQueueUi.cpp.
- **#113** (open, effort S): Check all 3 markers, add Accept both + tooltip on disabled Save in Source/Core/src/Ui/SmatchetOfflineQueueUi.cpp DrawConflictPaneText.
- **#114** (open, effort M): Line diff child + Copy to resolved buttons in Source/Core/src/Ui/SmatchetOfflineQueueUi.cpp DrawConflictPaneText.

**Toolbar editor**

- **#122** (partly done, effort S): No undo for Delete (RemoveSelectedButton erases at once); push PushUndoable toast or one-slot stash in TB.
- **#123** (open, effort S): Hint text/example and per-command arg metadata line under Args; edit TB (+ SmatchetInput hint variant).
- **#124** (open, effort S): 'Unknown command' line + optional Save warn in DrawEditorCommandPicker (TB).
- **#126** (open, effort S): Insert at selected_+1, T() the defaults, fill Tooltip from picked command (TB:~796); edit TB.

**Annotate settings and path remaps**

- **#129** (open, effort S): Placeholder legend + example hint under Changelist field (AP), optional token-insert buttons.
- **#130** (partly done, effort S): Remove (AP:309, erase AP:~320) still immediate, no Undo link/toast; edit AP.
- **#133** (open, effort S): InputTextWithHint, red on empty/duplicate From, defer persist until From non-empty (AP).
- **#134** (open, effort S): TextDisabled match-semantics line + sample hint in AP; optional 'N of M hidden'.
- **#135** (open, effort S): DelayShort tooltip 'clamped 1..500' in AP.

**File drop and drag gestures**

- **#139** (open, effort S): Defer focus request when io.WantTextInput and toast with Open action (PD:PlanDocViewerOpenExternalFiles).
- **#140** (open, effort S): Always-visible 2-3 px cue while collapsed and append MenuShortcut(view.panel.bottom, Ctrl+J) to tooltip (BP).
- **#142** (open, effort S): On async load failure of a dropped path, toast + erase from s.droppedFiles (PD, on load-result handler).

Concrete next action:
One PR per surface, each with a bucket-E case beside the surface's existing tests. Delete each bullet as its finding lands and move the finding to Done in § 9 of the audit; archive this entry when it is empty.

Status: open
Last-reviewed: 2026-12-06
