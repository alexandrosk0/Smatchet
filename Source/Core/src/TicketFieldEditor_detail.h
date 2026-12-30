#pragma once

// Private header for TicketFieldEditor split TUs. Not installed — included only by
// TicketFieldEditor.cpp, TicketFieldEditor_InlineText.cpp, TicketFieldEditor_Modal.cpp and
// TicketFieldEditor_Worklog.cpp, and by Ui/SmatchetCommentsModalUi.cpp for LatchDrawingPaneTarget.

#include "Tracker/TrackerFieldValueParseExplain.h"
#include "TrackerFieldSchema.h"
#include "Ui/DurationFieldInput.h"
#include "imgui.h" // ImGuiInputTextFlags / ImGuiInputTextCallback
#include <string>
#include <vector>

class IAppThreading; // fan-in Phase 6 T4: the long-text modal only launches a seed worker + posts back
class IAppTicketMutations;
struct CachedTicket;
struct SpreadsheetState;
struct PendingFieldEdit;
struct PendingActionTarget;

// DrawDurationFieldWithSuggestions (inline grid cells, the worklog dialog and the bulk-edit popup) is declared in
// Ui/DurationFieldInput.h.

// Defined in TicketFieldEditor.cpp: queues one cell's edit for the pipeline, with the value it started from as the
// conflict base.
void QueueEdit(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values,
               std::vector<PendingFieldEdit>& pendingEdits, const std::string& originalValue);

// Defined in TicketFieldEditor.cpp: queues the edit of a cell editor that stayed open over frames. The base is the
// value it opened on (SpreadsheetState::EditInitialValue), so an offline replay asks about a value that arrived
// meanwhile; `liveValue`, what the cell holds now, is recorded as the value the edit replaces, which an undo puts back.
// Call it before ClearEditing.
void QueueOpenedEdit(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values,
                     std::vector<PendingFieldEdit>& pendingEdits, const SpreadsheetState& state,
                     const std::string& liveValue);

// Defined in TicketFieldEditor_InlineText.cpp: draws the editor of the text or duration cell being edited, and commits,
// cancels or ends the edit.
void RenderTextInlineEdit(const CachedTicket& ticket, const TrackerField& field, SpreadsheetState& state,
                          std::vector<PendingFieldEdit>& pendingEdits);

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
/// What a typed duration with no unit means in the editors: the live TrackerConfig::BareDurationIsHours. UI thread.
TrackerParseExplain::BareNumberUnit TypedDurationBareUnit();
/// The pane whose cell is drawing (g_ui.activePaneForDraw), else the focused pane: the pane a cell's editor acts for
/// (the long-text modal's owner, the status combo's tracker). UI thread.
PendingActionTarget LatchDrawingPaneTarget(const IAppTicketMutations& mutations);
/// The text a cell shows for a stored value, asked of the tracker of the pane that draws it: two panes can be on two
/// trackers, and only a value's own tracker knows the names of its users, states and cycles. A status or sprint id left
/// unnamed (that client fetched no lists, or the pane has no tracker yet) is named from `field`'s options, else the
/// value is shown as stored. A description over 4 KB is shown as stored too. Called for every cell of every frame. UI
/// thread.
std::string ResolveDrawingPaneDisplayValue(const IAppTicketMutations& mutations, const std::string& fieldId,
                                           const TrackerField* field, const std::string& value);

#if defined(SMATCHET_BUILD_UI_TESTS)
// Test-only seam onto RenderTextInlineEdit. Lets the bucket-E ImGui Test Engine test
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
    bool RawMode = false;
    /// Save waits for "I understand": it would remove something the editor does not show.
    bool NeedsLossAck = false;
    std::string Buffer;
    /// The draft-store scope of this open (empty: nothing is kept).
    std::string DraftScope;
    /// The target of the last edit the editor handed to the grid pipeline (latched at Save; reset per open).
    std::string LastCommitTargetBackendKey;
    std::string LastCommitTargetPaneId;
    /// How often this open converted the text for the preview and the formatting check.
    int RoundTripRuns = 0;
};
LongTextEditorTestSnapshot SmatchetTest_GetLongTextEditorSnapshot();
#endif // SMATCHET_BUILD_UI_TESTS
