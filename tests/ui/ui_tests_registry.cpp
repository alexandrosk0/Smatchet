// Aggregates per-feature ImGui Test Engine test-registration entry points.
// Called once from UiTestScenario::OnStart() after the engine context has
// been created. New per-feature test files declare their `RegisterX(engine)`
// here and prepend a call below.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "imgui.h"
#include "imgui_te_engine.h"

extern "C" void SmatchetRegisterViewsColumnsReorderTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterJiraDeterministicBackendTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterPreferencesTrackerSwitchTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterTrackerFirstRunSetupTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterTextFieldTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterLinearDeterministicBackendTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterCallstackTooltipHoverTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterHelpMarkerKeyboardFocusTests(ImGuiTestEngine* engine);
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
extern "C" void SmatchetRegisterMcpLuaFreshStateRaceTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterLuaScriptRunLimitsTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterLuaApproveClickTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAutomationReloadHooksRaceTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterScenarioLuaProviderBindTests(ImGuiTestEngine* engine);
#endif
#if defined(SMATCHET_WITH_MCP)
extern "C" void SmatchetRegisterMcpLiveHttpAuthTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterMcpResourcesTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterMcpPrefsCommitGateTests(ImGuiTestEngine* engine);
#endif
extern "C" void SmatchetRegisterSyncStallVisibleCueTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAnnotateBeforeClCueTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterToolbarAppendCacheCueTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterIconPickerTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAttachmentThumbnailLoadingCueTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterSelfDumpProviderTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterImageTextureCacheEvictionTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterPriorityIconBadBytesTests(ImGuiTestEngine* engine);
// nightly-monkey-tester Layer 2 — random-input UI monkey (self-gated on SMATCHET_UI_MONKEY=1).
extern "C" void SmatchetRegisterUiMonkeyTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterDescriptionTooltipMarkdownRenderTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterSpawnWarmupDeterministicGateTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAnnotatePrefsPersistFlowTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterDataDependentWindowsSmokeTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterDescriptionComposerTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAttachmentDraftRowTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAttachmentCommentsTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAttachmentEndToEndTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterPlanDocViewerExternalOpenTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterNotificationCenterTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterLocalCacheNoticeTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterStartupConfigToastTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterContractAppProfileTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterLeftViewHistoryTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterFuncSizeWindowRenderSmokeTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterFuncSizePreferencesTabsTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterPrefsSchemaCoverageTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterPrefsSearchFilterTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterPrefsTemplateListsTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAppUpdateCheckTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterToolbarEditorScopesTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterCommandDispatchNoticesTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterFuncSizeMainUiSmokeTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterFuncSizeGridRenderTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGridPaneWindowsTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterJiraLinkGestureTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterTrackerLinkGestureTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGridParentHierarchyTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGridHeaderDragTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGridWheelRouteOwnershipTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterResetLayoutDockingTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterDockSlotLivenessTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterWindowExpandTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterDockedTabFocusTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterDurationInlineEditCommitTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterTolerantParseInlineErrorTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterFilterDropdownTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterBulkFieldEditTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGridSpreadsheetKeysTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGridUndoWrongTargetTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterMobileViewsConfirmModalTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterMobileViewQuickSwitcherTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterMobileFirstRunTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterMobileTicketListTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterMobileDesktopLayoutRoundtripTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterViewsFieldSelectionTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterViewsEditorHeaderTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterDragCheckboxPaintTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterTouchGestureTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterUserInfoWindowTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterCjkGlyphsTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterWindowEscapeKeysTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterKeybindingsEditorRebindTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterKeybindingsEditorTableTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterCommandPaletteInlineTypingTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterCommandPaletteDeferredDispatchTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterCommandPaletteInputRecoveryTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterCommandPaletteCancelTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterDialogContractFormTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGestureKeysTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterDatePickerTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGlobalActionKeysTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGridFacetChipsTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGridTwoTrackersTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterGridSearchApplyTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterBulkImportSourceTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterOfflineConflictModalPanesTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterOfflineQueueAccountTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterOfflineFirstTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterFieldViewerModalTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterPluginSurfaceHostTests(ImGuiTestEngine* engine);
#if defined(SMATCHET_WITH_WHISPER)
extern "C" void SmatchetRegisterWhisperSetupBannerTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterWhisperHotkeyCaptureTests(ImGuiTestEngine* engine);
#endif
#if defined(SMATCHET_WITH_AI)
extern "C" void SmatchetRegisterAiAssistantPanelDockSwapTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiChatPanelTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiComposerTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiCommandsOffUiThreadTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiAssistantEnterSendTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiAssistantInputPasteOverflowTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiPrefsAutosaveFlowTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiAssistantPreferencesDockingTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiAssistantPreferencesEnterSendTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiAssistantPreferencesValidationBannerTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiAssistantPreferencesSaveDiscardTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiAssistantPreferencesTestConnectionTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiAssistantPreferencesVerifyOnSaveTests(ImGuiTestEngine* engine);
extern "C" void SmatchetRegisterAiAssistantModelChangeStripTests(ImGuiTestEngine* engine);
#endif
#if defined(SMATCHET_WITH_AI) && defined(SMATCHET_WITH_WHISPER)
extern "C" void SmatchetRegisterWhisperAiAssistantAutosendTests(ImGuiTestEngine* engine);
#endif

extern "C" void SmatchetRegisterAllUiTests(ImGuiTestEngine* engine) {
    SmatchetRegisterViewsColumnsReorderTests(engine);
    SmatchetRegisterJiraDeterministicBackendTests(engine);
    SmatchetRegisterPreferencesTrackerSwitchTests(engine);
    SmatchetRegisterTrackerFirstRunSetupTests(engine);
    SmatchetRegisterTextFieldTests(engine);
    SmatchetRegisterLinearDeterministicBackendTests(engine);
    SmatchetRegisterCallstackTooltipHoverTests(engine);
    SmatchetRegisterHelpMarkerKeyboardFocusTests(engine);
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    SmatchetRegisterMcpLuaFreshStateRaceTests(engine);
    SmatchetRegisterAutomationReloadHooksRaceTests(engine);
    SmatchetRegisterScenarioLuaProviderBindTests(engine);
#endif
#if defined(SMATCHET_WITH_MCP)
    SmatchetRegisterMcpLiveHttpAuthTests(engine);
    SmatchetRegisterMcpResourcesTests(engine);
    SmatchetRegisterMcpPrefsCommitGateTests(engine);
#endif
    SmatchetRegisterSyncStallVisibleCueTests(engine);
    SmatchetRegisterAnnotateBeforeClCueTests(engine);
    SmatchetRegisterToolbarAppendCacheCueTests(engine);
    SmatchetRegisterIconPickerTests(engine);
    SmatchetRegisterAttachmentThumbnailLoadingCueTests(engine);
    SmatchetRegisterSelfDumpProviderTests(engine);
    SmatchetRegisterImageTextureCacheEvictionTests(engine);
    SmatchetRegisterPriorityIconBadBytesTests(engine);
    SmatchetRegisterUiMonkeyTests(engine); // self-gated on SMATCHET_UI_MONKEY=1
    SmatchetRegisterDescriptionTooltipMarkdownRenderTests(engine);
    SmatchetRegisterSpawnWarmupDeterministicGateTests(engine);
    SmatchetRegisterAnnotatePrefsPersistFlowTests(engine);
    SmatchetRegisterDataDependentWindowsSmokeTests(engine);
    SmatchetRegisterDescriptionComposerTests(engine);
    SmatchetRegisterAttachmentDraftRowTests(engine);
    SmatchetRegisterAttachmentCommentsTests(engine);
    SmatchetRegisterAttachmentEndToEndTests(engine);
    SmatchetRegisterPlanDocViewerExternalOpenTests(engine);
    SmatchetRegisterNotificationCenterTests(engine);
    SmatchetRegisterLocalCacheNoticeTests(engine);
    SmatchetRegisterStartupConfigToastTests(engine);
    SmatchetRegisterContractAppProfileTests(engine);
    SmatchetRegisterLeftViewHistoryTests(engine);
    SmatchetRegisterFuncSizeWindowRenderSmokeTests(engine);
    SmatchetRegisterFuncSizePreferencesTabsTests(engine);
    SmatchetRegisterPrefsSchemaCoverageTests(engine);
    SmatchetRegisterPrefsSearchFilterTests(engine);
    SmatchetRegisterPrefsTemplateListsTests(engine);
    SmatchetRegisterAppUpdateCheckTests(engine);
    SmatchetRegisterToolbarEditorScopesTests(engine);
    SmatchetRegisterCommandDispatchNoticesTests(engine);
    SmatchetRegisterFuncSizeMainUiSmokeTests(engine);
    SmatchetRegisterFuncSizeGridRenderTests(engine);
    SmatchetRegisterGridPaneWindowsTests(engine);
    SmatchetRegisterJiraLinkGestureTests(engine);
    SmatchetRegisterTrackerLinkGestureTests(engine);
    SmatchetRegisterGridParentHierarchyTests(engine);
    SmatchetRegisterGridHeaderDragTests(engine);
    SmatchetRegisterGridWheelRouteOwnershipTests(engine);
    SmatchetRegisterResetLayoutDockingTests(engine);
    SmatchetRegisterDockSlotLivenessTests(engine);
    SmatchetRegisterWindowExpandTests(engine);
    SmatchetRegisterDockedTabFocusTests(engine);
    SmatchetRegisterDurationInlineEditCommitTests(engine);
    SmatchetRegisterTolerantParseInlineErrorTests(engine);
    SmatchetRegisterFilterDropdownTests(engine);
    SmatchetRegisterBulkFieldEditTests(engine);
    SmatchetRegisterGridSpreadsheetKeysTests(engine);
    SmatchetRegisterGridUndoWrongTargetTests(engine); // after the keys tests: it switches the tracker site
    SmatchetRegisterMobileViewsConfirmModalTests(engine);
    SmatchetRegisterMobileViewQuickSwitcherTests(engine);
    SmatchetRegisterMobileFirstRunTests(engine);
    SmatchetRegisterMobileTicketListTests(engine);
    SmatchetRegisterMobileDesktopLayoutRoundtripTests(engine);
    SmatchetRegisterViewsFieldSelectionTests(engine);
    SmatchetRegisterViewsEditorHeaderTests(engine);
    SmatchetRegisterDragCheckboxPaintTests(engine);
    SmatchetRegisterTouchGestureTests(engine);
    SmatchetRegisterUserInfoWindowTests(engine);
    SmatchetRegisterCjkGlyphsTests(engine);
    SmatchetRegisterWindowEscapeKeysTests(engine);
    SmatchetRegisterKeybindingsEditorRebindTests(engine);
    SmatchetRegisterKeybindingsEditorTableTests(engine);
    SmatchetRegisterCommandPaletteInlineTypingTests(engine);
    SmatchetRegisterCommandPaletteDeferredDispatchTests(engine);
    SmatchetRegisterCommandPaletteInputRecoveryTests(engine);
    SmatchetRegisterCommandPaletteCancelTests(engine);
    SmatchetRegisterDialogContractFormTests(engine);
    SmatchetRegisterGridSearchApplyTests(engine);
    SmatchetRegisterGridFacetChipsTests(engine);
    SmatchetRegisterGridTwoTrackersTests(engine);
    SmatchetRegisterBulkImportSourceTests(engine);
    SmatchetRegisterOfflineConflictModalPanesTests(engine);
    SmatchetRegisterOfflineQueueAccountTests(engine);
    SmatchetRegisterOfflineFirstTests(engine);
    SmatchetRegisterFieldViewerModalTests(engine);
    SmatchetRegisterPluginSurfaceHostTests(engine);
#if defined(SMATCHET_WITH_WHISPER)
    SmatchetRegisterWhisperSetupBannerTests(engine);
    SmatchetRegisterWhisperHotkeyCaptureTests(engine);
#endif
    SmatchetRegisterGestureKeysTests(engine);
    SmatchetRegisterDatePickerTests(engine);
    SmatchetRegisterGlobalActionKeysTests(engine);
#if defined(SMATCHET_WITH_AI)
    SmatchetRegisterAiAssistantPanelDockSwapTests(engine);
    SmatchetRegisterAiChatPanelTests(engine);
    SmatchetRegisterAiComposerTests(engine);
    SmatchetRegisterAiCommandsOffUiThreadTests(engine);
    SmatchetRegisterAiAssistantEnterSendTests(engine);
    SmatchetRegisterAiAssistantInputPasteOverflowTests(engine);
    SmatchetRegisterAiPrefsAutosaveFlowTests(engine);
    SmatchetRegisterAiAssistantPreferencesDockingTests(engine);
    SmatchetRegisterAiAssistantPreferencesEnterSendTests(engine);
    SmatchetRegisterAiAssistantPreferencesValidationBannerTests(engine);
    SmatchetRegisterAiAssistantPreferencesSaveDiscardTests(engine);
    SmatchetRegisterAiAssistantPreferencesTestConnectionTests(engine);
    SmatchetRegisterAiAssistantPreferencesVerifyOnSaveTests(engine);
    SmatchetRegisterAiAssistantModelChangeStripTests(engine);
#endif
#if defined(SMATCHET_WITH_AI) && defined(SMATCHET_WITH_WHISPER)
    SmatchetRegisterWhisperAiAssistantAutosendTests(engine);
#endif
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    // last: both leave setup scripts on the active list
    SmatchetRegisterLuaScriptRunLimitsTests(engine);
    SmatchetRegisterLuaApproveClickTests(engine);
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS
