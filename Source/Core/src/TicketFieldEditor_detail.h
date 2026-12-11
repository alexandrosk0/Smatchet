#pragma once

// Private header for TicketFieldEditor split TUs. Not installed — included only by
// TicketFieldEditor.cpp, TicketFieldEditor_Modal.cpp and TicketFieldEditor_Worklog.cpp.

#include "TrackerFieldSchema.h"
#include "imgui.h" // ImGuiInputTextFlags / ImGuiInputTextCallback
#include <string>
#include <vector>

class IAppThreading; // fan-in Phase 6 T4: the long-text modal only launches a seed worker + posts back
class IAppTicketMutations;
struct CachedTicket;
struct SpreadsheetState;
struct PendingFieldEdit;
struct PendingActionTarget;

// Defined in TicketFieldEditor.cpp: the duration input with its suggestions popup (inline grid cells
// and the worklog dialog, TicketFieldEditor_Worklog.cpp).
bool DrawDurationFieldWithSuggestions(const char* label, char* buf, size_t bufSize, ImGuiInputTextFlags flags = 0,
                                      ImGuiInputTextCallback callback = nullptr, void* callbackUserData = nullptr,
                                      bool* outManuallyEdited = nullptr, bool forceOpenPopup = false,
                                      bool* outExplicitSubmit = nullptr, bool typeToEditFocus = false);

// Defined in TicketFieldEditor_Modal.cpp with external linkage.
// `owner` is the pane this open acts for (LatchDrawingPaneTarget), latched once here: the kept draft is
// scoped by its tracker site and Save is sent to it, whichever pane hosts the modal (#2504). `liveSiteKeys`
// is IAppPendingActions::LiveCacheBackendKeys at the open; it decides whether a draft kept before drafts named
// their site may come back (TicketFieldEditorLongTextPure::LegacyLongTextDraftAdoptable).
void OpenLongTextEditor(IAppThreading& app, const PendingActionTarget& owner,
                        const std::vector<std::string>& liveSiteKeys, const std::string& issueId,
                        const TrackerField& field, const std::string& label, const std::string& currentStrippedValue,
                        const std::string& currentRichValue);
void CloseLongTextEditor();
/// The pane whose cell is drawing (g_ui.activePaneForDraw), else the focused pane: the pane a cell's editor acts for
/// (the long-text modal's owner, the status combo's tracker). UI thread.
PendingActionTarget LatchDrawingPaneTarget(const IAppTicketMutations& mutations);

#if defined(SMATCHET_BUILD_UI_TESTS)
// Test-only seam: external-linkage forwarder onto the anonymous-namespace RenderTextInlineEdit in
// TicketFieldEditor.cpp. Lets the bucket-E ImGui Test Engine test
// (tests/ui/duration_inline_edit_commit.test.cpp) drive the REAL inline-cell editor (duration path
// = DrawDurationFieldWithSuggestions, dirty-check + IsItemDeactivated + Escape glue) and observe the
// queued PendingFieldEdit. Compiled only under the ninja-ui-test build.
void SmatchetTest_RenderTextInlineEdit(const CachedTicket& ticket, const TrackerField& field, SpreadsheetState& state,
                                       std::vector<PendingFieldEdit>& pendingEdits);

// Test-only view of the long-text editor (TicketFieldEditor_Modal.cpp), as of its last draw. The
// bucket-E tests open it with OpenLongTextEditor and drive it through the real keys and buttons.
struct LongTextEditorTestSnapshot {
    bool Active = false;
    /// Closing now would lose typed text (the same test the close paths use).
    bool Dirty = false;
    /// The "discard your changes?" confirm was up at the end of the last draw.
    bool DiscardConfirmOpen = false;
    /// The buffer was filled from an unsaved edit kept by an earlier open.
    bool DraftRestored = false;
    /// That kept edit started from text other than this open's seed.
    bool DraftBaseChanged = false;
    std::string Buffer;
    /// The draft-store scope of this open (empty: nothing is kept).
    std::string DraftScope;
    /// The target of the last edit the editor handed to the grid pipeline (latched at Save; reset per open).
    std::string LastCommitTargetBackendKey;
    std::string LastCommitTargetPaneId;
};
LongTextEditorTestSnapshot SmatchetTest_GetLongTextEditorSnapshot();
#endif // SMATCHET_BUILD_UI_TESTS
