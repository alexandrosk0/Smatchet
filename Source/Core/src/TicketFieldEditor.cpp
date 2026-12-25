#include "TicketFieldEditor.h"
#include "TicketFieldEditor_detail.h"
#include "TicketFieldEditor_Worklog.h"

#include "AppController.h"
#include "ComponentOptionsPickPure.h"
#include "DataFreshnessCue.h"
#include "IssueTransitionsCacheService.h"
#include "StatusComboOptionsPure.h"
#include "Ui/BulkFieldEditPure.h"
#include "TrackerDateTimeFieldEditor.h"
#include "TrackerGridFieldDisplay.h"
#include "TrackerLabelsEditor.h"
#include "CppSyntaxHighlight.h"
#include "SmatchetFieldIconRender.h"
#include "SmatchetFieldRender.h"
#include "SmatchetThemedTextEditorPalette.h"
#include "TrackerFieldValueUtils.h"
#include "TrackerFieldValueParser.h"
#include "ProjectResolver.h"
#include "RecentSelections.h"
#include "TrackerFieldPayload.h"
#include "DictationInsertionRouter.h"
#include "FilterDropdown.h"
#include "GridListEdit.h"
#include "TrackerOptionDropdown.h"
#include "MarkdownConvert.h"
#include "TicketFieldEditorLongTextPure.h"
#include "TicketFieldEditorDescriptionPure.h"
#include "TicketFieldEditorCommitPolicyPure.h"
#include "TicketFieldEditorDurationPopupPure.h"
#include "Ui/FieldPreviewLinePure.h"
#include "Ui/SmatchetInlineError.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetRequiredMark.h"
#include "Ui/SmatchetToast.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "TouchCellEditGesture.h"
#include "Ui/SmatchetGridUiSupport.h"
#include "Types/ProjectComponentsTypes.h"
#include "TextEditor.h"
#include "Logger.h"
#include "JiraClient.h"
#include "SmatchetLocalization.h"
#include "StringUtil.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>
#include <fstream>
#include <sstream>

namespace {

using namespace TrackerFieldValueUtils;
using TicketFieldEditorCommitPolicyPure::InlineEditLoadedTruncated;
using TicketFieldEditorCommitPolicyPure::ShouldCommitInlineFieldEdit;
using TicketFieldEditorCommitPolicyPure::ShouldEndInlineEdit;

// P1.3 mobile interaction model (#1018 item 23): the cell-editor open gesture (long-press on the
// touch build, click / double-click on desktop) lives in TouchCellEditGesture.h so all five cell
// editors share one rule — the inline text cell here plus the SingleSelect / MultiSelect / Cascading
// combos, and the Labels / DateTime editors in their own TUs. Pulled in unqualified for the call
// sites below; desktop codegen stays byte-identical (TouchBuild() is constexpr-false there, outside UI-test builds).
using SmatchetTouchEdit::ArmThenPopupCellGate;
using SmatchetTouchEdit::ShouldOpenCellEditorOnGesture;

struct EditCbUser {
    SpreadsheetState* state;
};

/** Collapse ImGui's initial select-all when a grid text cell opens. `EventActivated` can arrive the frame after
 *  `EditJustStarted` is cleared; use `PendingGridInputTextDeselect` until we see activation or full-range selection. */
static int InputTextCallback_ClearSelectOnEditOpen(ImGuiInputTextCallbackData* data) {
    auto* u = static_cast<EditCbUser*>(data->UserData);
    if (!u || !u->state) {
        return 0;
    }
    SpreadsheetState* st = u->state;
    if (data->EventFlag != ImGuiInputTextFlags_CallbackAlways) {
        return 0;
    }
    if (st->PendingGridInputTextSelectAll) {
        // Enter opened the editor: the value is selected, so typing replaces it. Only once ImGui reports the field
        // activated (before that its own activation would reset the selection).
        if (data->EventActivated) {
            data->SelectAll();
            st->PendingGridInputTextSelectAll = false;
        }
        return 0;
    }
    if (!st->PendingGridInputTextDeselect) {
        return 0;
    }
    const bool fullRange = data->BufTextLen > 0 && data->SelectionStart == 0 && data->SelectionEnd == data->BufTextLen;
    if (!data->EventActivated && !fullRange) {
        return 0;
    }
    const int end = data->BufTextLen;
    data->SetSelection(end, end);
    st->PendingGridInputTextDeselect = false;
    return 0;
}

struct DurationCallbackWrapperData {
    ImGuiInputTextCallback OriginalCallback;
    void* OriginalUserData;
    bool* NeedRepositionAndFocus;
};

static int DurationInputTextCallback(ImGuiInputTextCallbackData* data) {
    auto* wrapper = static_cast<DurationCallbackWrapperData*>(data->UserData);
    if (!wrapper)
        return 0;

    if (wrapper->NeedRepositionAndFocus && *(wrapper->NeedRepositionAndFocus)) {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways) {
            data->CursorPos = data->BufTextLen;
            data->SelectionStart = data->BufTextLen;
            data->SelectionEnd = data->BufTextLen;
            *(wrapper->NeedRepositionAndFocus) = false;
        }
    }

    if (wrapper->OriginalCallback) {
        data->UserData = wrapper->OriginalUserData;
        int res = wrapper->OriginalCallback(data);
        data->UserData = wrapper;
        return res;
    }
    return 0;
}

// Decide whether the duration-suggestions popup should open this frame (down-arrow while active,
// or first activation with an empty buffer). Updates lastActiveId tracking. Call right after the
// InputText so the IsItemActive queries refer to it.
bool ComputeDurationPopupShouldOpen(const char* buf, ImGuiID currentId, ImGuiID& lastActiveId) {
    bool shouldOpen = false;
    if (ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
        shouldOpen = true;
    }
    if (ImGui::IsItemActive()) {
        if (lastActiveId != currentId) {
            lastActiveId = currentId;
            if (buf[0] == '\0') {
                shouldOpen = true;
            }
        }
    } else {
        if (lastActiveId == currentId) {
            lastActiveId = 0;
        }
    }
    return shouldOpen;
}

// Render the duration-suggestions selectable popup (BeginPopup/EndPopup whole). On a pick,
// copies the value into buf and arms the reposition/selected-from-popup flags.
void DrawDurationSuggestionsPopup(char* buf, size_t bufSize, bool* outManuallyEdited, bool& needRepositionAndFocus,
                                  bool& valueSelectedFromPopup, bool requestClose) {
    if (ImGui::BeginPopup("duration_suggestions")) {
        if (requestClose) {
            // Type-to-edit fired: the user is editing the text directly, so close the suggestions.
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        std::vector<std::string> suggestions = LoadDurationSuggestions();

        for (size_t i = 0; i < suggestions.size(); ++i) {
            const auto& item = suggestions[i];
            if (ImGui::Selectable(item.c_str())) {
                std::strncpy(buf, item.c_str(), bufSize - 1);
                buf[bufSize - 1] = '\0';
                if (outManuallyEdited) {
                    *outManuallyEdited = true;
                }
                needRepositionAndFocus = true;
                valueSelectedFromPopup = true;
                ImGui::CloseCurrentPopup();
            }
        }

        ImGui::EndPopup();
    }
}

} // namespace

// External linkage: the worklog dialog TU uses it too (declared, with its defaults, in TicketFieldEditor_detail.h).
bool DrawDurationFieldWithSuggestions(const char* label, char* buf, size_t bufSize, ImGuiInputTextFlags flags,
                                      ImGuiInputTextCallback callback, void* callbackUserData, bool* outManuallyEdited,
                                      bool forceOpenPopup, bool* outExplicitSubmit, bool typeToEditFocus) {
    bool submitted = false;
    ImGui::PushID(label);

    // Resolve per-widget state using ImGuiStorage
    ImGuiStorage* storage = ImGui::GetStateStorage();
    ImGuiID needFocusKey = ImGui::GetID("##needRepositionAndFocus");
    ImGuiID lastActiveIdKey = ImGui::GetID("##lastActiveId");

    bool needRepositionAndFocus = storage->GetInt(needFocusKey, 0) != 0;
    ImGuiID lastActiveId = static_cast<ImGuiID>(storage->GetInt(lastActiveIdKey, 0));
    ImGuiID selectedFromPopupKey = ImGui::GetID("##valueSelectedFromPopup");
    bool valueSelectedFromPopup = storage->GetInt(selectedFromPopupKey, 0) != 0;
    ImGuiID popupOpenKey = ImGui::GetID("##popupWasOpen");
    bool popupWasOpen = storage->GetInt(popupOpenKey, 0) != 0;

    float totalWidth = ImGui::GetContentRegionAvail().x;
    float inputWidth = totalWidth - 26.0f;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 0.0f));
    ImGui::SetNextItemWidth(inputWidth);

    if (forceOpenPopup) {
        // New edit session for this cell: drop the per-cell flags a previous session may have left
        // armed (e.g. Escape after a suggestion pick) so a stale focus-return or a spurious
        // popupJustClosed cannot leak into this session's first frame.
        needRepositionAndFocus = false;
        valueSelectedFromPopup = false;
        popupWasOpen = false;
        ImGui::OpenPopup("duration_suggestions");
    }

    if (needRepositionAndFocus) {
        ImGui::SetKeyboardFocusHere();
    }

    // Type-to-edit (estimate-edit-ux): when this editor is the grid's active edit target but the
    // suggestions popup holds keyboard focus (popup focus clears the parent ActiveId), a printable
    // keystroke would be dropped. SetKeyboardFocusHere() alone cannot save it: it is a nav-move
    // applied NEXT frame, io.InputQueueCharacters is cleared at EndFrame, and on the activation
    // frame the nav-requested activation makes InputText skip insertion and clear the queue. So
    // splice the queued printable chars straight into buf now (the focus request is for focus
    // only) and arm needRepositionAndFocus so the existing CallbackAlways caret-to-end machinery
    // places the cursor once the input activates.
    bool typeToEditClosePopup = false;
    if (typeToEditFocus) {
        ImGuiIO& io = ImGui::GetIO();
        bool hasPrintableQueuedChar = false;
        for (int i = 0; i < io.InputQueueCharacters.Size; ++i) {
            if (TicketFieldEditorDurationPopupPure::IsPrintableTypedChar(
                    static_cast<unsigned int>(io.InputQueueCharacters[i]))) {
                hasPrintableQueuedChar = true;
                break;
            }
        }
        if (TicketFieldEditorDurationPopupPure::ShouldPullFocusForTypedChar(
                ImGui::GetActiveID() != 0, needRepositionAndFocus, hasPrintableQueuedChar)) {
            if (TicketFieldEditorDurationPopupPure::SpliceTypedCharsIntoBuf(
                    io.InputQueueCharacters.Data, io.InputQueueCharacters.Size, buf, bufSize)) {
                if (outManuallyEdited) {
                    *outManuallyEdited = true;
                }
                needRepositionAndFocus = true;
                typeToEditClosePopup = true;       // user is typing into the field → close the suggestions dropdown
                io.InputQueueCharacters.resize(0); // consumed — nothing else may double-insert them
            }
            ImGui::SetKeyboardFocusHere();
        }
    }

    DurationCallbackWrapperData wrapperData;
    wrapperData.OriginalCallback = callback;
    wrapperData.OriginalUserData = callbackUserData;
    wrapperData.NeedRepositionAndFocus = &needRepositionAndFocus;

    bool deactivated = false;
    if (ImGui::InputText("##duration_input", buf, bufSize,
                         flags | ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways,
                         DurationInputTextCallback, &wrapperData)) {
        submitted = true;
        if (outManuallyEdited) {
            *outManuallyEdited = true;
        }
    }
    // IsItemDeactivated (not ...AfterEdit): a focus-loss must END the edit session even when the
    // value was not modified — otherwise opening an existing duration value and clicking a DIFFERENT
    // cell without changing it leaves the editor stuck open (...AfterEdit fires only after a real
    // edit). The popupIsOpen guard on finalDeactivated below keeps the popup-open frame (where the
    // input deactivates as the popup takes focus) from being treated as an edit-end; the dirty check
    // in the caller keeps an unchanged value from PUTing.
    deactivated = ImGui::IsItemDeactivated();
    if (deactivated && valueSelectedFromPopup) {
        valueSelectedFromPopup = false;
    }
    // Captured here so the queries refer to the InputText (the ▼ button redefines "last item"
    // below). Used by the popup-close refocus-vs-commit decision after the popup is drawn.
    const bool inputActiveNow = ImGui::IsItemActive();
    const bool inputHoveredNow = ImGui::IsItemHovered();
    // IsItemHovered() reads false on the popup-close frame even when the mouse is over the input
    // (the closing popup suppresses parent-window hover that frame), so the popup-close decision
    // below additionally uses a GEOMETRIC mouse-over-rect test. Capture the input's rect now,
    // before the ▼ button redefines "last item".
    const ImVec2 inputRectMin = ImGui::GetItemRectMin();
    const ImVec2 inputRectMax = ImGui::GetItemRectMax();

    ImGuiID currentId = ImGui::GetID("##duration_input");

    if (ComputeDurationPopupShouldOpen(buf, currentId, lastActiveId)) {
        ImGui::OpenPopup("duration_suggestions");
    }

    ImGui::SameLine();
    bool buttonClicked = ImGui::Button("▼", ImVec2(24.0f, 0.0f));
    bool buttonHovered = ImGui::IsItemHovered();
    if (buttonClicked) {
        ImGui::OpenPopup("duration_suggestions");
    }
    ImGui::PopStyleVar();

    bool popupIsOpen = ImGui::IsPopupOpen("duration_suggestions");

    // Suggestions popup
    DrawDurationSuggestionsPopup(buf, bufSize, outManuallyEdited, needRepositionAndFocus, valueSelectedFromPopup,
                                 typeToEditClosePopup);

    bool popupJustClosed = popupWasOpen && !popupIsOpen;

    bool finalDeactivated = false;
    if (deactivated) {
        if (!buttonHovered && !popupIsOpen) {
            finalDeactivated = true;
        }
    }
    // A popup-close caused by a click landing back on the input itself is a refocus-for-editing
    // (empty buffer: keep editing — no spurious empty-value commit; existing value: caret into the
    // text), never a commit-deactivation. When the popup-close ate the click (input hovered but
    // not re-activated), arm the focus-return so the input regains keyboard focus next frame.
    // Geometric mouse-over-input test — reliable on the popup-close frame where IsItemHovered() is
    // suppressed by the closing popup. clip=false so the popup's clip rect can't hide the input.
    const bool mouseOverInput = inputHoveredNow || ImGui::IsMouseHoveringRect(inputRectMin, inputRectMax, false);
    if (TicketFieldEditorDurationPopupPure::ShouldFinalizeOnPopupClose(popupJustClosed, needRepositionAndFocus,
                                                                       inputActiveNow, mouseOverInput)) {
        finalDeactivated = true;
    } else if (TicketFieldEditorDurationPopupPure::ShouldRearmFocusOnPopupClose(popupJustClosed, needRepositionAndFocus,
                                                                                mouseOverInput, inputActiveNow)) {
        needRepositionAndFocus = true;
    }

    storage->SetInt(popupOpenKey, popupIsOpen ? 1 : 0);
    storage->SetInt(selectedFromPopupKey, valueSelectedFromPopup ? 1 : 0);
    // Store updated state back to ImGuiStorage
    storage->SetInt(needFocusKey, needRepositionAndFocus ? 1 : 0);
    storage->SetInt(lastActiveIdKey, static_cast<int>(lastActiveId));

    ImGui::PopID();
    // Report the explicit-Enter submit separately from the combined return so callers can
    // distinguish a true submit from a focus-loss deactivation (mobile commit policy, WS4 item 16).
    if (outExplicitSubmit) {
        *outExplicitSubmit = submitted;
    }
    return submitted || finalDeactivated;
}

void RequestDurationFieldRefocus(const char* label) {
    ImGui::PushID(label);
    ImGui::GetStateStorage()->SetInt(ImGui::GetID("##needRepositionAndFocus"), 1);
    ImGui::PopID();
}

smatchet::components::ComponentOptionsPick
smatchet::components::PickProjectComponents(AppController& app, const std::string& projectKey,
                                            const TrackerField& field, const std::string& catalogProjectKey,
                                            ProjectComponentsLookup& holder) {
    holder = app.GetComponentOptionsForProject(projectKey);
    if (holder.freshness != smatchet::offline::DataFreshness::Fresh && app.EnsureProjectComponentsLoaded(projectKey)) {
        holder = app.GetComponentOptionsForProject(projectKey); // report the fetch this frame, not the next
    }
    // `catalogProjectKey` was read with the catalog `field` came from (resolved once per pane per frame by the grid,
    // captured with the field by the popup): no lookup or lock per cell, and never another catalog's scope.
    const bool catalogIsRowProject =
        !holder.options && smatchet::components::CatalogIsRowProject(catalogProjectKey, projectKey);
    return PickComponentOptions(holder, catalogIsRowProject, field.AllowedValueOptions,
                                app.GetLastTrackerConnectivityState());
}

TransitionsQuery smatchet::statuscombo::BuildStatusTransitionsQuery(const AppController& app,
                                                                    const CachedTicket& ticket,
                                                                    const TrackerField& field,
                                                                    const std::string& currentValue) {
    TransitionsQuery query;
    query.IssueId = ticket.id;
    query.ProjectKey = smatchet::ExtractIssueKeyPrefix(ticket.id);
    query.IssueTypeKey = ToLowerAsciiCopy(TrimCopy(ticket.GetFieldValue("issuetype")));
    query.FromStatusKey = TrackerFieldValueUtils::ResolveOptionId(field, currentValue);
    query.FromStatusName = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
    return query;
}

smatchet::statuscombo::TicketStatusOptions
smatchet::statuscombo::PickTicketStatusOptions(const TransitionsLookup& lookup, const TransitionsQuery& query,
                                               const TrackerField& field) {
    TicketStatusOptions result;
    if (!lookup.applicable) {
        return result;
    }
    result.Applicable = true;
    result.Freshness = lookup.freshness;
    TrackerFieldOption current;
    current.Id = query.FromStatusKey;
    current.Value = query.FromStatusName;
    if (current.Value.empty()) {
        current.Value = query.FromStatusKey;
    }
    // Live = the options came from this session's fetch, not "the tracker is reachable now": a live but empty
    // list (no valid move) must not fall back to every status once offline.
    result.Pick = PickStatusComboOptions(lookup.options, lookup.fromLive, field.AllowedValueOptions, current);
    return result;
}

// First combo row when the status list is not the live transition set (Pillar 6 freshness cue). A live list is still
// cached data once offline or stale, so it only goes without a cue while it is fresh.
void smatchet::statuscombo::DrawStatusOptionsCue(StatusOptionsSource from, smatchet::offline::DataFreshness freshness) {
    if (from == StatusOptionsSource::Live && freshness == smatchet::offline::DataFreshness::Fresh) {
        return;
    }
    const char* text = nullptr;
    if (freshness == smatchet::offline::DataFreshness::Refreshing ||
        freshness == smatchet::offline::DataFreshness::LoadingNoCache) {
        text = SmatchetLocalization::T("status.cue.checking", "Checking valid transitions\xE2\x80\xA6");
    } else if (from == StatusOptionsSource::Learned) {
        text = SmatchetLocalization::T("status.cue.cached_workflow", "Saved workflow (last seen online)");
    } else if (from == StatusOptionsSource::Live) {
        // This session's fetched moves, shown while the tracker is unreachable or its last check failed.
        text = freshness == smatchet::offline::DataFreshness::CachedOffline
                   ? SmatchetLocalization::T("status.cue.live_offline", "Valid moves as last fetched (offline)")
                   : SmatchetLocalization::T("status.cue.live_stale",
                                             "Valid moves as last fetched (the last check failed)");
    } else {
        text = SmatchetLocalization::T("status.cue.all_statuses_offline",
                                       "All statuses shown \xE2\x80\x94 an invalid move is rejected when it syncs");
    }
    ImGui::TextDisabled("%s", text);
    ImGui::Separator();
}

namespace {

PendingFieldEdit MakeEdit(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values,
                          const std::string& originalValue) {
    PendingFieldEdit edit;
    edit.IssueId = issueId;
    edit.Field = field;
    edit.Values = values;
    // Scalar conflict base (ADR-0016): the pre-edit display value, captured at the single
    // MakeEdit choke point so every scalar grid/cell editor path records a base uniformly.
    // Rich (long-text modal) edits set OriginalRichValue instead and never reach here.
    smatchet::grid::bulk::CaptureScalarBase(originalValue, edit); // shared with the bulk edit (BulkFieldEditPure.h)
    return edit;
}

void QueueEdit(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values,
               std::vector<PendingFieldEdit>& pendingEdits, const std::string& originalValue) {
    pendingEdits.push_back(MakeEdit(issueId, field, values, originalValue));
}

// A tick in a cell's open tick-box dropdown: collected until it closes (GridListEdit.h). The pane is latched here,
// because the edit may leave after the pane switched its tracker.
void CollectListEdit(const AppController& app, SpreadsheetState& state, const std::string& issueId,
                     const TrackerField& field, const std::vector<std::string>& values,
                     const std::string& originalValue) {
    PendingFieldEdit edit = MakeEdit(issueId, field, values, originalValue);
    edit.Target = LatchDrawingPaneTarget(app);
    smatchet::gridlist::Collect(state, std::move(edit));
}

std::string EncodeCascadingSelection(const std::string& parentId, const std::string& childId) {
    return parentId + "\x1f" + childId;
}

// Draws the inline field-value icon (status/priority sprite) centred-vertically inside the
// [rectMin, rectMax] cell rect at frame height. Shared verbatim by the single-select preview
// and combo paths, which previously inlined identical scale-and-blit blocks.
void DrawInlineFieldIconOverlay(const SmatchetLoadedIconTexture& icon, const ImVec2& rectMin, const ImVec2& rectMax) {
    if (icon.Texture == nullptr || icon.Width <= 0 || icon.Height <= 0) {
        return;
    }
    const float maxEdge = ImGui::GetFrameHeight();
    const float iw = static_cast<float>(icon.Width);
    const float ih = static_cast<float>(icon.Height);
    const float scale = maxEdge / (std::max)(iw, ih);
    const float dw = iw * scale;
    const float dh = ih * scale;
    const float rowH = rectMax.y - rectMin.y;
    const ImVec2 overlayP0(rectMin.x + 4.0f, rectMin.y + ((rowH - dh) * 0.5f));
    const ImVec2 overlayP1(overlayP0.x + dw, overlayP0.y + dh);
    ImGui::GetWindowDrawList()->AddImage(icon.Texture->GetTexRef(), overlayP0, overlayP1, ImVec2(0.0f, 0.0f),
                                         ImVec2(1.0f, 1.0f));
}

// Shows the standard hover tooltip for a select-cell preview when its text is clipped by the
// available cell width. Caller must invoke this immediately after the Selectable/combo so
// IsItemHovered() refers to it. Shared by the single/multi/cascading editors.
void DrawClippedPreviewTooltip(bool tooltipsEnabled, const char* previewCStr, float availWidth) {
    if (!tooltipsEnabled || !ImGui::IsItemHovered()) {
        return;
    }
    const ImVec2 psz = ImGui::CalcTextSize(previewCStr);
    const bool previewClipped = (availWidth > 0.0f && psz.x > availWidth + 1.0f);
    if (!previewClipped) {
        return;
    }
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 48.0f);
    ImGui::TextUnformatted(previewCStr);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// Where the active cell goes after an inline editor ended on a key: Enter down, Shift+Enter up, Tab right, Shift+Tab
// left. Ctrl+Enter is the apply-to-selection chord, so it moves nothing.
GridEditExit EditExitForKey(bool tabPressed) {
    const bool shift = ImGuiEffectiveKeyShift();
    if (tabPressed) {
        return shift ? GridEditExit::Left : GridEditExit::Right;
    }
    if (ImGuiEffectiveKeyCtrl()) {
        return GridEditExit::None;
    }
    return shift ? GridEditExit::Up : GridEditExit::Down;
}

// Tab in the active single-line editor ends the edit like Enter does (the cell moves right, Shift+Tab left). The
// editor claims Tab while it is the active item, so ImGui's own nav does not tab focus out of the cell first. Call it
// right after the editor's item.
bool InlineEditTabPressed(bool editJustStarted) {
    const bool pressed = !editJustStarted && ImGui::IsItemActive() && !ImGui::GetIO().KeyCtrl &&
                         ImGui::IsKeyPressed(ImGuiKey_Tab, false);
    ImGui::SetItemKeyOwner(ImGuiKey_Tab);
    return pressed;
}

// The last save of this cell was rejected: the editor opens on the value the user typed, with the tracker's message
// under it, so the value is fixed rather than retyped (#31). A typed character that opened the editor (type-to-edit)
// is the user's newer input and is kept. A rejected duration too long for its fixed buffer is not seeded cut short
// (committing it would drop the end of the text, #2600): the editor keeps the live value and still shows the message.
void SeedFromRejectedValue(const CachedTicket& ticket, const TrackerField& field, SpreadsheetState& state,
                           bool editJustStarted, bool isDuration) {
    if (!editJustStarted || state.CellRejectedValue == nullptr || state.EditInitialValue != state.EditText) {
        return;
    }
    const std::string& rejected = *state.CellRejectedValue;
    if (!isDuration) {
        state.EditText = rejected;
        state.EditRejectedSeed = rejected;
    } else if (!TicketFieldEditorCommitPolicyPure::SeedRejectedValueIfFits(
                   rejected.data(), rejected.size(), state.EditBuffer, sizeof(state.EditBuffer))) {
        LOG_DEBUG("Rejected value for field %s (%zu bytes) exceeds the inline editor buffer; keeping the live value",
                  field.Id.c_str(), rejected.size());
    } else {
        state.EditRejectedSeed = rejected;
    }
    state.EditRejectedMessage = state.CellRejectedMessage != nullptr ? *state.CellRejectedMessage : std::string();
    state.EditRejectedIssueId = ticket.id;
    state.EditRejectedFieldId = field.Id;
}

// The tracker's reason for the rejected value, under the field (the duration widget draws its own box).
void DrawRejectedMessage(const SpreadsheetState& state, bool escapePressed, bool isDuration, const ImVec2& durationMin,
                         const ImVec2& durationMax) {
    if (state.EditRejectedMessage.empty() || escapePressed) {
        return;
    }
    const ImVec2 inputMin = isDuration ? durationMin : ImGui::GetItemRectMin();
    const ImVec2 inputMax = isDuration ? durationMax : ImGui::GetItemRectMax();
    smatchet::ui::DrawInlineTextErrorBelowRect(state.EditRejectedMessage, inputMin, inputMax);
}

// How the inline editor's frame ended, as the key and focus handling above read it.
struct InlineEditEnd {
    bool ExplicitSubmit = false;
    bool Deactivated = false;
    bool ValueChanged = false;
    bool Escape = false;
    bool LoadedTruncated = false;
    bool ApplyToSelection = false; ///< Ctrl+Enter
    bool JustStarted = false;
    GridEditExit ExitAfter = GridEditExit::None;
    std::string Text; ///< what the editor holds
};

// Commits, cancels or ends the edit. Ctrl+Enter writes nothing here: it leaves the value as a bulk command, which the
// grid runs for the selected rows (the edited one included), so an unchanged value is applied to them too.
void ConcludeInlineEdit(const std::string& issueId, const TrackerField& field, SpreadsheetState& state,
                        std::vector<PendingFieldEdit>& pendingEdits, const std::string& liveValue,
                        const InlineEditEnd& end) {
    if (end.Escape) {
        state.ClearEditing(); // cancel — never PUT
    } else if (end.ApplyToSelection && !end.LoadedTruncated) {
        state.BulkCommand = GridBulkCommand::ApplyValue;
        state.BulkIssueId = issueId;
        state.BulkFieldId = field.Id;
        state.BulkValue = end.Text;
        state.ClearEditing();
    } else if (!end.LoadedTruncated && ShouldCommitInlineFieldEdit(end.ExplicitSubmit, end.Deactivated,
                                                                   SmatchetTouchEdit::TouchBuild(), end.ValueChanged)) {
        // The base is what the edit opened on, so an offline replay asks about a value that arrived under the open
        // editor (also when it is the user's own earlier save). An undo puts that newer value back.
        PendingFieldEdit edit = MakeEdit(issueId, field, {end.Text}, state.EditInitialValue);
        if (liveValue != state.EditInitialValue) {
            edit.ReplacedValue = liveValue;
            edit.HasReplacedValue = true;
        }
        pendingEdits.push_back(std::move(edit));
        state.ClearEditing();
        state.PendingEditExit = end.ExitAfter;
    } else if (ShouldEndInlineEdit(end.Escape, end.ExplicitSubmit, end.Deactivated)) {
        state.ClearEditing(); // ended without a PUT (unchanged value, a too-long value, or mobile focus-loss)
        state.PendingEditExit = end.ExitAfter;
    } else if (end.JustStarted) {
        state.EditJustStarted = false;
    }
}

// A text field discards the queued characters on the frame it activates, so those typed before then would be lost: the
// frame the cell opens, and the next one when a focus request lands. They go into the value instead. Over an
// Enter-opened value, which is about to be selected whole, they replace it as they would a selection.
void TakeCharactersBeforeActivation(SpreadsheetState& state) {
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::GetActiveID() != 0 || io.KeyCtrl != io.KeyAlt) {
        return;
    }
    const auto printable = [](ImWchar c) {
        return TicketFieldEditorDurationPopupPure::IsPrintableTypedChar(static_cast<unsigned int>(c));
    };
    if (std::none_of(io.InputQueueCharacters.begin(), io.InputQueueCharacters.end(), printable)) {
        return;
    }
    if (state.PendingGridInputTextSelectAll) {
        state.EditText.clear();
        state.PendingGridInputTextSelectAll = false;
    }
    TicketFieldEditorDurationPopupPure::AppendTypedChars(io.InputQueueCharacters.Data, io.InputQueueCharacters.Size,
                                                         state.EditText);
    state.PendingGridInputTextDeselect = true; // the caret goes to the end, after what was typed
    io.InputQueueCharacters.resize(0);         // taken: nothing else may insert them a second time
}

// What the open duration editor holds. A typed duration is read the tolerant way ("1.5h", "90 m", "1:30"); one that
// does not read is explained under the field while the user types and is never committed (#38). An untouched value is
// left alone: a tracker figure this reader cannot parse is not the user's typo.
struct DurationEditRead {
    /// DR23: the stored value was longer than the fixed buffer and was cut short on seed. Committing the cut copy would
    /// overwrite the field and lose the rest, so it is neither read nor committed.
    bool LoadedTruncated = false;
    bool Unreadable = false;
    TrackerParseExplain::DurationParse Typed;
};

DurationEditRead ReadDurationEdit(const SpreadsheetState& state) {
    DurationEditRead read;
    read.LoadedTruncated = InlineEditLoadedTruncated(state.EditInitialValue.size(), sizeof(state.EditBuffer));
    if (!read.LoadedTruncated && state.EditInitialValue != state.EditBuffer) {
        read.Typed =
            TrackerParseExplain::ParseDurationInput(state.EditBuffer, TrackerParseExplain::BareNumberUnit::Minutes);
        read.Unreadable = !read.Typed.Ok && !read.Typed.Empty;
    }
    return read;
}

// The edit of a duration that does not read ends or was submitted: nothing is saved.
void RefuseUnreadableDuration(const TrackerField& field, SpreadsheetState& state,
                              const TrackerParseExplain::ParseMessage& message, bool explicitSubmit) {
    if (explicitSubmit) {
        // Enter on text that does not read: stay in the field with the explanation under it.
        RequestDurationFieldRefocus("##textedit_duration");
        return;
    }
    // Focus left the cell: the caret cannot be kept, so say why nothing was saved.
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("field_editor.duration_not_saved", "Time not saved"),
                                          (field.Name.empty() ? field.Id : field.Name) + ": " +
                                              TrackerParseExplain::DescribeParseMessage(message),
                                          ToastType::Warning);
    state.ClearEditing();
}

// Draws the active inline single-line text editor for a non-ADF text cell and commits / cancels
// the edit. Duration fields route through the suggestion widget, plain fields through SmatchetInput::Text. Caller has
// already verified state.IsEditingField(ticket.id, field.Id) for a non-ADF field.
void RenderTextInlineEdit(const CachedTicket& ticket, const TrackerField& field, SpreadsheetState& state,
                          std::vector<PendingFieldEdit>& pendingEdits) {
    const bool editJustStarted = state.EditJustStarted;
    const bool isDuration = IsTimeDurationField(field.Id);
    SeedFromRejectedValue(ticket, field, state, editJustStarted, isDuration);
    bool explicitSubmit = false;
    bool deactivated = false;
    bool tabPressed = false;

    // The duration field's own rectangle: the widget ends in a "▼" button, so the error is placed from this.
    ImVec2 durationRectMin(0.0f, 0.0f);
    ImVec2 durationRectMax(0.0f, 0.0f);

    if (isDuration) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (editJustStarted) {
            ImGui::SetKeyboardFocusHere();
        }
        durationRectMin = ImGui::GetCursorScreenPos();
        durationRectMax =
            ImVec2(durationRectMin.x + ImGui::GetContentRegionAvail().x, durationRectMin.y + ImGui::GetFrameHeight());
        EditCbUser cbUser{&state};
        const bool committedOrDeactivated = DrawDurationFieldWithSuggestions(
            "##textedit_duration", state.EditBuffer, sizeof(state.EditBuffer), ImGuiInputTextFlags_CallbackAlways,
            InputTextCallback_ClearSelectOnEditOpen, static_cast<void*>(&cbUser), nullptr, editJustStarted,
            &explicitSubmit, /*typeToEditFocus=*/true);
        // The duration widget folds explicit-Enter and its internal focus-loss (finalDeactivated)
        // into one return and reports the Enter separately via outExplicitSubmit; the residual is
        // the focus-loss. The widget's last sub-item is the popup/button, so a top-level
        // IsItemDeactivated() here would not refer to the duration field — derive it.
        deactivated = committedOrDeactivated && !explicitSubmit;
    } else {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (editJustStarted) {
            ImGui::SetKeyboardFocusHere();
        }
        TakeCharactersBeforeActivation(state);
        EditCbUser cbUser{&state};
        SmatchetInput::TextOptions opts;
        opts.flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways;
        opts.callback = InputTextCallback_ClearSelectOnEditOpen;
        opts.callbackUserData = &cbUser;
        explicitSubmit = SmatchetInput::Text("##textedit", state.EditText, opts).enterPressed;
        // IsItemDeactivated (not ...AfterEdit): a focus-loss ENDS the edit session even when the
        // value was not modified, so clicking another cell after merely refocusing closes the
        // editor. The dirty check below ensures an unchanged value still never PUTs.
        deactivated = !editJustStarted && ImGui::IsItemDeactivated();
        tabPressed = InlineEditTabPressed(editJustStarted);
        explicitSubmit = explicitSubmit || tabPressed;
        if (tabPressed) {
            // The edit ends while the field is still the active item, so no later draw would take it off the router.
            g_dictationRouter.UnregisterStringTarget(ImGui::GetItemID());
        }
    }
    const GridEditExit exitAfter = explicitSubmit ? EditExitForKey(tabPressed) : GridEditExit::None;

    const bool escapePressed = ImGui::IsKeyPressed(ImGuiKey_Escape);
    DrawRejectedMessage(state, escapePressed, isDuration, durationRectMin, durationRectMax);
    const DurationEditRead duration = isDuration ? ReadDurationEdit(state) : DurationEditRead();
    if (duration.Unreadable) {
        smatchet::ui::DrawInlineParseErrorBelowRect(duration.Typed.Message, durationRectMin, durationRectMax);
    }
    std::string text = isDuration ? std::string(state.EditBuffer) : state.EditText;
    // Dirty check against the editor's start content (state.EditInitialValue) — the value as loaded
    // when the edit opened — NOT the live field value. They are the same today (both GetFieldValue),
    // but a background grid refresh / sync can mutate the field's stored value mid-edit; comparing
    // the text against the live value would then read an untouched edit as dirty and fire a
    // spurious PUT. EditInitialValue is captured once at edit-start, so the dirty verdict reflects
    // only what the USER typed, never an out-of-band store change.
    // A reseeded rejected value differs from that baseline without a keystroke: a click away does not send it again,
    // Enter and Tab do.
    const bool untouchedRejected = !explicitSubmit && !state.EditRejectedSeed.empty() && state.EditRejectedSeed == text;
    bool valueChanged = !untouchedRejected && state.EditInitialValue != text;
    if (isDuration && !escapePressed && (explicitSubmit || deactivated) && valueChanged) {
        if (duration.Unreadable) {
            RefuseUnreadableDuration(field, state, duration.Typed.Message, explicitSubmit);
            return;
        }
        if (duration.Typed.Ok) {
            // Commit the spelling the tracker and the sort already understand: "90 m" becomes "1h 30m".
            text = duration.Typed.Canonical;
            valueChanged = state.EditInitialValue != text;
        }
    }
    if (duration.LoadedTruncated && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T("field_editor.inline_too_long",
                                                        "Value too long to edit inline — the change will not be "
                                                        "saved (it would truncate the field). Edit it elsewhere."));
    }
    InlineEditEnd end;
    end.ExplicitSubmit = explicitSubmit;
    end.Deactivated = deactivated;
    end.ValueChanged = valueChanged;
    end.Escape = escapePressed;
    end.LoadedTruncated = duration.LoadedTruncated;
    end.ApplyToSelection = explicitSubmit && !tabPressed && ImGuiEffectiveKeyCtrl();
    end.JustStarted = editJustStarted;
    end.ExitAfter = exitAfter;
    end.Text = std::move(text);
    ConcludeInlineEdit(ticket.id, field, state, pendingEdits, ticket.GetFieldValue(field.Id), end);
}

// Draws the hover preview tooltip for a display-mode text cell. Description-like fields render
// markdown (ADF rich value to markdown), callstack fields use the semantic tokenizer, and other
// fields fall back to plain wrapped text. Lifted verbatim from the text editor's tooltip block.
// The caller has already gated on tooltips-enabled plus clip / newline / description plus hover.
void DrawTextCellTooltip(const CachedTicket& ticket, const TrackerField& field, const std::string& currentValue,
                         const std::string& valueForDisplay, bool isDescriptionLike) {
    const std::string* rawTip = IsTrackerDateOrDateTimeField(field.Id, &field) ? &currentValue : nullptr;
    // Convert ADF rich value → markdown so paragraph breaks (\n\n) render as
    // separate paragraphs. Plain text currentValue uses single \n (soft break in
    // markdown) which would join paragraphs into one line.
    std::string descMd;
    if (isDescriptionLike) {
        descMd =
            TicketFieldEditorLongTextPure::RichValueToTooltipMarkdown(ticket.GetFieldRichValue(field.Id), currentValue);
    }
    const std::string& tipSource =
        isDescriptionLike ? descMd : ((rawTip && !rawTip->empty()) ? *rawTip : valueForDisplay);
    // Slice 7 of code-syntax-coloring-and-tooltips — when the field is
    // the configured callstack field, colour the tooltip via the semantic callstack tokenizer
    // (same as the cell + RenderClippedFieldText path). Without this branch the callstack
    // tooltip fell through to plain TextUnformatted while the cell was coloured.
    const bool isCallstack = IsCallstackFieldId(field.Id);
    if (tipSource.empty()) {
        return;
    }
    if (isDescriptionLike) {
        RenderMarkdownTooltip(tipSource);
        return;
    }
    ImGui::BeginTooltip();
    if (isCallstack) {
        // No wrap-pos: callstack source lines are per-line semantic tokens
        // (Module!Class::Method() [File:Line]); word-wrapping them mid-line
        // mangles the layout. Render each line full-width like the cell path.
        DrawColoredCallstackText(tipSource.c_str());
    } else {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 48.0f);
        ImGui::TextUnformatted(tipSource.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndTooltip();
}

void RenderTextEditor(AppController& app, const CachedTicket& ticket, const TrackerField& field,
                      const std::string& currentValue, SpreadsheetState& state,
                      std::vector<PendingFieldEdit>& pendingEdits, bool tooltipsEnabled, float availWidth,
                      bool singleClickToEdit) {
    // Widget-cell unique ID is provided by the CellIdScope pushed in RenderFieldCell
    // (ticket.id + field.Id on the ImGui ID stack). Literal short labels below stay collision-free.

    // ADF / long-text fields (Jira description/environment, Plane description, custom textarea/wiki-renderer
    // fields) are too constrained by the inline single-line field. Route them through the modal
    // editor singleton: the cell stays in display mode, the modal owns the lifecycle. v1: plain-text round-trip.
    // v2 (see docs/plans/rich-text-editing-v2-remaining.md) layers Markdown <-> ADF/HTML fidelity on top.
    if (TrackerFieldPayload::FieldUsesAdfDocument(field)) {
        if (state.IsEditingField(ticket.id, field.Id)) {
            if (state.EditJustStarted) {
                const std::string& label = !field.Name.empty() ? field.Name : field.Id;
                const std::string richValue = ticket.GetFieldRichValue(field.Id);
                // Latched once per open: the editor's draft and its Save belong to this cell's pane (#2504).
                OpenLongTextEditor(app, LatchDrawingPaneTarget(app), app.LiveCacheBackendKeys(), ticket.id, field,
                                   label, currentValue, richValue);
                // Do NOT call ImGui::OpenPopup here — we are inside a table cell.
                // ImGui requires OpenPopup and BeginPopupModal at the same window depth.
                // RenderLongTextModal (called after EndTable) sees JustOpened=true and
                // calls OpenPopup from the stable top-level location.
            }
            // Hand the lifecycle to the modal singleton; the cell falls through to the read-only preview below.
            state.ClearEditing();
        }
        // fall through to the display branch
    } else if (state.IsEditingField(ticket.id, field.Id)) {
        RenderTextInlineEdit(ticket, field, state, pendingEdits);
        return;
    }

    const std::string valueForDisplay = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
    // First line with VISIBLE content, not literally the first line: a value opening with a
    // blank line (GitHub issue bodies routinely do) otherwise drew an empty cell for a ticket
    // that has full text. Same helper — and same rule — the read-only grid cells use in
    // RenderClippedFieldText; the tooltip below still shows the untouched value.
    const smatchet::field_preview::PreviewLine preview = smatchet::field_preview::FirstVisibleLine(valueForDisplay);
    const std::string& display = preview.Text;
    const bool hasNewlineInValue = preview.HasMoreLines;
    const float regionAvail = (availWidth > 0.0f) ? availWidth : ImGui::GetContentRegionAvail().x;
    const bool textCellClicked = ImGui::SelectableRaw(display.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick);
    if (ShouldOpenCellEditorOnGesture(textCellClicked, singleClickToEdit)) {
        state.StartEditingField(ticket.id, field.Id, currentValue);
    }
    const ImVec2 textSize = ImGui::CalcTextSize(display.c_str());
    const bool horizontallyClipped = (regionAvail > 0.0f && textSize.x > regionAvail + 1.0f);
    // GitHub body + Jira description carry markdown — render preview tooltip on
    // hover even when the cell fits in one line (no clip / no newline). Other
    // text fields keep the clip-gate so plain values don't tooltip noisily.
    const bool isDescriptionLike = IsDescriptionLikeFieldId(field.Id);
    if (tooltipsEnabled && (hasNewlineInValue || horizontallyClipped || isDescriptionLike) && ImGui::IsItemHovered()) {
        DrawTextCellTooltip(ticket, field, currentValue, valueForDisplay, isDescriptionLike);
    }
}

// The sentence shown under "No options" when the catalog was fetched without a project scope (#2146):
// it tells the user WHY the list is empty and what to change. Without it an unscoped default view
// ("assignee=currentUser()") produced silently empty version / custom-option dropdowns while the log
// said the catalog had loaded fine. Null when the catalog is scoped.
const char* UnscopedCatalogHint(bool catalogUnscoped) {
    if (!catalogUnscoped) {
        return nullptr;
    }
    return SmatchetLocalization::T("field.no_options.unscoped_hint",
                                   "This view has no single project, so project-scoped options were not loaded. "
                                   "Add `project = KEY` to the view's JQL to load them.");
}

// Draws the open single-select combo body through the shared dropdown (filter, recent picks, keyboard):
// the caller owns the begin / end combo pair and anything drawn above (the status cue).
void RenderSingleSelectComboBody(const CachedTicket& ticket, const TrackerField& field, const std::string& currentValue,
                                 std::vector<PendingFieldEdit>& pendingEdits, const std::string& recentsScope,
                                 bool catalogUnscoped, const std::vector<TrackerFieldOption>* opts = nullptr) {
    if (!opts) {
        opts = &field.AllowedValueOptions;
    }
    const std::string currentId = ResolveOptionId(field, currentValue);
    std::vector<smatchet::dropdown::Item> items;
    items.reserve(opts->size());
    for (const auto& option : *opts) {
        smatchet::dropdown::Item item = smatchet::dropdown::ItemForOption(option);
        item.Checked = !currentId.empty() && currentId == item.Id;
        items.push_back(item);
    }
    smatchet::dropdown::Options options = smatchet::dropdown::SingleSelect(recentsScope);
    options.ClearLabel = SmatchetLocalization::T("field.clear", "<clear>");
    options.EmptyHint = UnscopedCatalogHint(catalogUnscoped);
    const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, options);
    if (ev.Kind == smatchet::dropdown::EventKind::Cleared) {
        QueueEdit(ticket.id, field, {}, pendingEdits, ticket.GetFieldValue(field.Id));
    } else if (ev.Kind == smatchet::dropdown::EventKind::Picked) {
        // Guard against re-selecting the current value for status field — Jira's /transitions
        // response omits the current status, so resubmitting it would have no matching transition.
        // ev.Id is the Id-or-Value fallback (OptionPickId), so an id-less option queues its Value and
        // never {""} (a field clear) — CPP_CODE_AUDIT.md #33.
        if (!(field.Id == "status" && ev.Id == currentId && !currentId.empty())) {
            QueueEdit(ticket.id, field, {ev.Id}, pendingEdits, ticket.GetFieldValue(field.Id));
        }
    }
}

void RenderSingleSelectEditor(const AppController& app, const CachedTicket& ticket, const TrackerField& field,
                              const std::string& currentValue, SpreadsheetState& state,
                              std::vector<PendingFieldEdit>& pendingEdits, bool tooltipsEnabled, bool singleClickToEdit,
                              const std::string& cacheBackendKey) {
    const float cellAvail = ImGui::GetContentRegionAvail().x;
    SmatchetLoadedIconTexture overlayIcon{};
    std::string overlayLoadErr;
    const bool haveOverlayIcon =
        SmatchetFieldIconRender::TryGetInlineFieldIconTexture(app, field, currentValue, overlayIcon, overlayLoadErr);
    (void)overlayLoadErr;

    // Hot path: ResolveOptionId + ResolveDisplayValue both parse / linear-scan against the raw JSON
    // value blob. They're only needed when the combo opens (currentId for the selected-row check)
    // or when the visible preview text actually shows (haveOverlayIcon = false). For a 100-row
    // priority column they fired ~100×/frame and the result was discarded.
    std::string preview;
    const char* previewCStr;
    if (haveOverlayIcon) {
        previewCStr = " ";
    } else {
        preview = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
        previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
    }
    // Combo cells always render as a flat Selectable preview (no BeginCombo's blue framed
    // background). Click threshold depends on `singleClickToEdit`: single-click mode arms on
    // any click; double-click mode arms only on double-click. Once armed, the next frame
    // force-opens the combo popup via OpenPopupEx + IsPopupOpen probe; on dismiss the arm
    // clears and the cell falls back to the Selectable preview.
    const std::string editorKey = ticket.id + "::" + field.Id;
    if (!ArmThenPopupCellGate(state.EditArmedKey, state.EditArmedJustOpened, editorKey, "##singleselect", previewCStr,
                              cellAvail, singleClickToEdit)) {
        const ImVec2 selMin = ImGui::GetItemRectMin();
        const ImVec2 selMax = ImGui::GetItemRectMax();
        if (haveOverlayIcon) {
            DrawInlineFieldIconOverlay(overlayIcon, selMin, selMax);
        }
        if (tooltipsEnabled && ImGui::IsItemHovered()) {
            if (haveOverlayIcon && preview.empty()) {
                preview = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
                previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
            }
            DrawClippedPreviewTooltip(tooltipsEnabled, previewCStr, cellAvail);
        }
        return;
    }
    // ID uniqueness comes from RenderFieldCell's CellIdScope (ticket.id + field.Id on stack).
    const float comboAvailBefore = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(cellAvail);
    const bool comboOpened =
        ImGui::BeginCombo("##singleselect", previewCStr, ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_HeightLargest);
    const ImVec2 comboMin = ImGui::GetItemRectMin();
    const ImVec2 comboMax = ImGui::GetItemRectMax();
    if (comboOpened) {
        const std::vector<TrackerFieldOption>* opts = &field.AllowedValueOptions;
        std::vector<TrackerFieldOption> statusOptions;
        if (field.Id == "status") {
            // Pillar 6: never block on the live transitions fetch. Live transitions, else the workflow
            // remembered from earlier online use, else every status; the current status always shows.
            // Asked of the tracker of the pane drawing this cell, not the focused one (#2489).
            const PendingActionTarget pane = LatchDrawingPaneTarget(app);
            const TransitionsQuery query =
                smatchet::statuscombo::BuildStatusTransitionsQuery(app, ticket, field, currentValue);
            app.EnsureIssueTransitionsLoaded(query, pane);
            const TransitionsLookup lookup = app.GetAvailableTransitionsForIssue(query, pane);
            smatchet::statuscombo::TicketStatusOptions status =
                smatchet::statuscombo::PickTicketStatusOptions(lookup, query, field);
            if (status.Applicable) {
                statusOptions = std::move(status.Pick.Options);
                opts = &statusOptions;
                smatchet::statuscombo::DrawStatusOptionsCue(status.Pick.From, status.Freshness);
            }
        }
        RenderSingleSelectComboBody(ticket, field, currentValue, pendingEdits,
                                    smatchet::recents::MakeScopeKey(cacheBackendKey, field.Id),
                                    opts->empty() && app.FieldCatalogLacksProjectScope(), opts);
        ImGui::EndCombo();
    }

    if (haveOverlayIcon) {
        DrawInlineFieldIconOverlay(overlayIcon, comboMin, comboMax);
    }
    // Tooltip only fires when the combo is actually hovered — defer the clip-test text measurement
    // (and resolve the preview lazily for the icon-overlay branch where preview was skipped).
    if (tooltipsEnabled && ImGui::IsItemHovered()) {
        if (haveOverlayIcon && preview.empty()) {
            preview = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
            previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
        }
        DrawClippedPreviewTooltip(tooltipsEnabled, previewCStr, comboAvailBefore);
    }
}

// Draws the open multi-select combo body: a freshness cue when the list is not live, then the shared
// dropdown in tick-box mode (clear-all, filter, recent picks; ticked options stay listed while a filter
// hides them). The caller owns BeginCombo/EndCombo and the effective-option resolution. `selectedSet`
// is mutated as the user toggles options, and each change is collected for the edit sent on close.
void RenderMultiSelectComboBody(const AppController& app, const CachedTicket& ticket, const TrackerField& field,
                                SpreadsheetState& state, const std::string& recentsScope,
                                const std::vector<TrackerFieldOption>* opts, smatchet::offline::DataFreshness freshness,
                                const std::string& freshnessDetail, std::unordered_set<std::string>& selectedSet,
                                bool catalogUnscoped, AppController* refreshApp = nullptr,
                                const std::string& refreshProjectKey = std::string()) {
    // Pillar 6: say when the list is saved, refreshing or not available yet instead of spinning.
    if (freshness != smatchet::offline::DataFreshness::Fresh) {
        DataFreshnessCue::Draw(freshness, freshnessDetail.empty() ? nullptr : freshnessDetail.c_str());
        // A saved list served inside its lifetime looks complete but may be out of date; a failed fetch is
        // retried at once. Not while offline (nothing to ask) or while the fetch runs.
        if (refreshApp != nullptr && !refreshProjectKey.empty() &&
            freshness == smatchet::offline::DataFreshness::CachedStale) {
            ImGui::SameLine();
            if (ImGui::SmallButton(SmatchetLocalization::T("common.refresh", "Refresh"))) {
                refreshApp->RefreshProjectComponents(refreshProjectKey);
            }
        }
        ImGui::Separator();
    }

    // SecondaryValue (a component's description) is matched by the filter, shown beside the label
    // when it fits, and always available as the tooltip.
    const std::vector<smatchet::dropdown::Item> items = smatchet::dropdown::ItemsForOptions(
        *opts, true, [&selectedSet](const char* id) { return selectedSet.find(id) != selectedSet.end(); });
    smatchet::dropdown::Options options =
        smatchet::dropdown::TickBoxes(recentsScope, SmatchetLocalization::T("field.clear_all", "<clear all>"));
    // With nothing cached the cue above already says why the list is empty. A successful fetch that
    // returned zero components is Fresh, so a genuinely empty project shows the no-options text.
    if (!smatchet::offline::ShouldRenderContent(freshness)) {
        options.EmptyText = "";
    }
    options.EmptyHint = UnscopedCatalogHint(catalogUnscoped);
    const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, options);
    if (ev.Kind == smatchet::dropdown::EventKind::Cleared) {
        if (!selectedSet.empty()) {
            selectedSet.clear();
            CollectListEdit(app, state, ticket.id, field, {}, ticket.GetFieldValue(field.Id));
        }
    } else if (ev.Kind == smatchet::dropdown::EventKind::Picked) {
        if (selectedSet.erase(ev.Id) == 0) {
            selectedSet.insert(ev.Id);
        }
        std::vector<std::string> updated(selectedSet.begin(), selectedSet.end());
        std::sort(updated.begin(), updated.end());
        CollectListEdit(app, state, ticket.id, field, updated, ticket.GetFieldValue(field.Id));
    }
}

// The option list a components editor or cell uses for its row: PickProjectComponents on the row's project.
smatchet::components::ComponentOptionsPick PickRowComponents(AppController& app, const CachedTicket& ticket,
                                                             const TrackerField& field,
                                                             const std::string& catalogProjectKey,
                                                             ProjectComponentsLookup& holder) {
    return smatchet::components::PickProjectComponents(app, smatchet::ExtractIssueKeyPrefix(ticket.id), field,
                                                       catalogProjectKey, holder);
}

void RenderMultiSelectEditor(AppController& app, const CachedTicket& ticket, const TrackerField& field,
                             const std::string& currentValue, SpreadsheetState& state,
                             std::vector<PendingFieldEdit>& pendingEdits, bool tooltipsEnabled, bool singleClickToEdit,
                             const std::string& catalogProjectKey, const std::string& cacheBackendKey) {
    // The grid components MultiSelect is scoped to THIS row's own Jira project, as PickProjectComponents
    // (TicketFieldEditor.h) explains. Every other field keeps the global AllowedValueOptions.
    const std::vector<TrackerFieldOption>* opts = &field.AllowedValueOptions;
    ProjectComponentsLookup rowComponents;
    smatchet::offline::DataFreshness optionsFreshness = smatchet::offline::DataFreshness::Fresh;
    if (field.Id == "components") {
        const smatchet::components::ComponentOptionsPick pick =
            PickRowComponents(app, ticket, field, catalogProjectKey, rowComponents);
        opts = pick.Options;
        optionsFreshness = pick.Freshness;
    }
    // Resolve current selection ids against the effective option set (matters when a row's project
    // uses a per-project list distinct from the global catalog).
    TrackerField effectiveField = field;
    effectiveField.AllowedValueOptions = *opts;
    // Resolve the collapsed-cell preview against the same per-project option set as the dropdown
    // list (effectiveField). Passing the global &field here made cross-project component ids fall
    // through ResolveDisplayValueForSubmittedSelection's allowed-value scan and render the raw id.
    const std::string preview = ResolveDrawingPaneDisplayValue(app, field.Id, &effectiveField, currentValue);
    const float cellAvail = ImGui::GetContentRegionAvail().x;
    // Arm-then-popup: see RenderSingleSelectEditor. Shared scaffold in ArmThenPopupCellGate.
    const std::string editorKey = ticket.id + "::" + field.Id;
    // Match RenderSingleSelectEditor: an empty preview becomes the EmptySelectPreviewLabel placeholder
    // so the collapsed Selectable keeps a tappable width on touch (an empty cell otherwise collapses
    // to a zero-width long-press target).
    const char* previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
    if (!ArmThenPopupCellGate(state.EditArmedKey, state.EditArmedJustOpened, editorKey, "##multiselect", previewCStr,
                              cellAvail, singleClickToEdit)) {
        DrawClippedPreviewTooltip(tooltipsEnabled, previewCStr, cellAvail);
        return;
    }
    // ID uniqueness comes from RenderFieldCell's CellIdScope (ticket.id + field.Id on stack).
    const float comboAvailBefore = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##multiselect", preview.c_str(),
                          ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_HeightLargest)) {
        const std::vector<std::string> selectedIds =
            smatchet::gridlist::OpenValues(state, editorKey, ResolveCurrentSelectionIds(effectiveField, currentValue),
                                           ImGui::GetFrameCount(), pendingEdits);
        std::unordered_set<std::string> selectedSet(selectedIds.begin(), selectedIds.end());
        // Components have their own per-project lazy path, so the unscoped-catalog hint would
        // mislead there; every other project-scoped multi-select (versions, custom options) gets it.
        const bool catalogUnscoped = field.Id != "components" && opts->empty() && app.FieldCatalogLacksProjectScope();
        RenderMultiSelectComboBody(
            app, ticket, field, state, smatchet::recents::MakeScopeKey(cacheBackendKey, field.Id), opts,
            optionsFreshness, rowComponents.lastError, selectedSet, catalogUnscoped,
            field.Id == "components" ? &app : nullptr,
            field.Id == "components" ? smatchet::ExtractIssueKeyPrefix(ticket.id) : std::string());
        ImGui::EndCombo();
    }
    DrawClippedPreviewTooltip(tooltipsEnabled, preview.c_str(), comboAvailBefore);
}

void RenderCascadingSelectEditor(const AppController& app, const CachedTicket& ticket, const TrackerField& field,
                                 const std::string& currentValue, std::vector<PendingFieldEdit>& pendingEdits,
                                 bool tooltipsEnabled, SpreadsheetState& state, bool singleClickToEdit) {
    std::string parentId;
    std::string childId;
    TryResolveCascadingSelection(field, currentValue, parentId, childId);
    const std::string preview = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);

    const float cellAvail = ImGui::GetContentRegionAvail().x;
    // Arm-then-popup: see RenderSingleSelectEditor. Shared scaffold in ArmThenPopupCellGate.
    const std::string editorKey = ticket.id + "::" + field.Id;
    // Match RenderSingleSelectEditor: an empty preview becomes the EmptySelectPreviewLabel placeholder
    // so the collapsed Selectable keeps a tappable width on touch (an empty cell otherwise collapses
    // to a zero-width long-press target).
    const char* previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
    if (!ArmThenPopupCellGate(state.EditArmedKey, state.EditArmedJustOpened, editorKey, "##cascadeselect", previewCStr,
                              cellAvail, singleClickToEdit)) {
        DrawClippedPreviewTooltip(tooltipsEnabled, previewCStr, cellAvail);
        return;
    }
    // ID uniqueness comes from RenderFieldCell's CellIdScope (ticket.id + field.Id on stack).
    const float comboAvailBefore = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##cascadeselect", preview.c_str(), ImGuiComboFlags_NoArrowButton)) {
        if (ImGui::Selectable("<clear>", parentId.empty() && childId.empty())) {
            QueueEdit(ticket.id, field, {}, pendingEdits, ticket.GetFieldValue(field.Id));
        }
        ImGui::Separator();
        for (const auto& parent : field.AllowedValueOptions) {
            if (parent.Children.empty()) {
                const bool selected = (parent.Id == parentId && childId.empty());
                if (ImGui::Selectable(parent.Value.c_str(), selected)) {
                    QueueEdit(ticket.id, field, {EncodeCascadingSelection(parent.Id, std::string())}, pendingEdits,
                              ticket.GetFieldValue(field.Id));
                }
                continue;
            }

            if (ImGui::BeginMenu(parent.Value.c_str())) {
                const bool parentOnlySelected = (parent.Id == parentId && childId.empty());
                if (ImGui::Selectable("<parent only>", parentOnlySelected)) {
                    QueueEdit(ticket.id, field, {EncodeCascadingSelection(parent.Id, std::string())}, pendingEdits,
                              ticket.GetFieldValue(field.Id));
                }
                ImGui::Separator();
                for (const auto& child : parent.Children) {
                    const bool selected = (parent.Id == parentId && child.Id == childId);
                    if (ImGui::Selectable(child.Value.c_str(), selected)) {
                        QueueEdit(ticket.id, field, {EncodeCascadingSelection(parent.Id, child.Id)}, pendingEdits,
                                  ticket.GetFieldValue(field.Id));
                    }
                }
                ImGui::EndMenu();
            }
        }
        ImGui::EndCombo();
    }
    DrawClippedPreviewTooltip(tooltipsEnabled, preview.c_str(), comboAvailBefore);
}

} // namespace

#if defined(SMATCHET_BUILD_UI_TESTS)
// Test-only external-linkage forwarder for the bucket-E inline-edit commit/cancel test
// (tests/ui/duration_inline_edit_commit.test.cpp). RenderTextInlineEdit lives in the anonymous
// namespace above (its helpers — QueueEdit, DrawDurationFieldWithSuggestions, the Should* policy
// calls — are all anon-scoped), so the engine test cannot call it directly. Anon-namespace names
// are still visible at file scope in the rest of this TU, so this file-scope forwarder can reach
// it. Declared in TicketFieldEditor_detail.h; compiled only in the SMATCHET_BUILD_UI_TESTS build.
void SmatchetTest_RenderTextInlineEdit(const CachedTicket& ticket, const TrackerField& field, SpreadsheetState& state,
                                       std::vector<PendingFieldEdit>& pendingEdits) {
    RenderTextInlineEdit(ticket, field, state, pendingEdits);
}
#endif // SMATCHET_BUILD_UI_TESTS

namespace {
/// RAII helper that pushes ticket.id + field-id onto the ImGui ID stack at cell entry, popping on
/// scope exit. Every widget inside RenderFieldCell (and the editors it dispatches to) inherits a
/// cell-unique ID without each call site re-allocating a "##TextCell_<ticket>_<field>" string.
/// Saves an estimated 4-6 std::string allocations per cell per frame across ~200 visible rows ×
/// ~30 columns.
struct CellIdScope {
    // Pushes ticket.id then fieldId — or the column index when fieldId is empty.
    // PushID("") hashes to the same value for every empty-FieldId column, which
    // would collapse synthetic / errored-catalog rows onto a single ImGui ID
    // and leak edit-state and popups between cells. The columnIndex fallback
    // keeps each cell distinct.
    CellIdScope(const char* ticketId, const char* fieldId, int columnIndex) {
        ImGui::PushID(ticketId);
        if (fieldId != nullptr && fieldId[0] != '\0') {
            ImGui::PushID(fieldId);
        } else {
            ImGui::PushID(columnIndex);
        }
    }
    ~CellIdScope() {
        ImGui::PopID();
        ImGui::PopID();
    }
    CellIdScope(const CellIdScope&) = delete;
    CellIdScope& operator=(const CellIdScope&) = delete;
};

// Opens the editor of this cell when a key asked for it (F2, Enter, a typed character on the active cell: the grid's
// cursor keys leave the request on `state` and the cell consumes it on its next draw). Each editor kind opens through
// the code that already owns it, so a keyboard open and a click open reach the same state:
// Text cells start the inline editor: F2 puts the caret at the end, Enter selects the value, and a typed character
// replaces it; a typed seed on an F2 request (F2, then a character before the cell was drawn) is appended to the
// value. Dropdown cells (single / multi select, cascading, labels) arm the popup, which opens on its next draw, and a
// typed character is handed to the dropdown's filter. Date cells open their picker.
// A typed seed counts as newer input than a value the tracker rejected: the editor opens on the live value plus the
// seed, not on the rejected value (SeedFromRejectedValue reseeds only an untouched edit). When a duration plus the
// seed does not fit its 511-byte edit buffer, the seed is dropped and F2 opens on the value alone; that limit is
// accepted.
// A request for another cell stays for it; the caller drops what no cell took.
void StartEditFromKey(const CachedTicket& ticket, const TicketGridColumn& column, const TrackerField& field,
                      const std::string& currentValue, SpreadsheetState& state) {
    if (state.KeyEditIssueId != ticket.id || state.KeyEditFieldId != column.FieldId) {
        return;
    }
    const GridEditStart kind = state.KeyEditKind;
    const std::string seed = state.KeyEditSeed;
    state.ClearKeyEdit();
    switch (column.Plan) {
    case TicketGridColumn::RenderPlan::TextEditor:
        if (kind == GridEditStart::Typed && !TrackerFieldPayload::FieldUsesAdfDocument(field)) {
            state.StartEditingFieldWithText(ticket.id, field.Id, currentValue, seed);
        } else if (kind == GridEditStart::CaretAtEnd && !seed.empty() &&
                   (!IsTimeDurationField(field.Id) || currentValue.size() + seed.size() < sizeof(state.EditBuffer)) &&
                   !TrackerFieldPayload::FieldUsesAdfDocument(field)) {
            // F2 then a typed character: the text is appended and the caret stays at the end. For a duration only when
            // the whole result fits its buffer, so a cut never splits a UTF-8 sequence of the seed.
            state.StartEditingFieldWithText(ticket.id, field.Id, currentValue, currentValue + seed);
            state.PendingGridInputTextDeselect = true;
            state.PendingGridInputTextSelectAll = false;
        } else {
            state.StartEditingField(ticket.id, field.Id, currentValue);
            // StartEditingField puts the caret at the end (F2); Enter keeps ImGui's select-all instead.
            state.PendingGridInputTextDeselect = kind != GridEditStart::SelectAll;
            state.PendingGridInputTextSelectAll = kind == GridEditStart::SelectAll;
        }
        break;
    case TicketGridColumn::RenderPlan::DateTimeEditor:
        state.StartEditingField(ticket.id, field.Id, currentValue);
        break;
    case TicketGridColumn::RenderPlan::SingleSelect:
    case TicketGridColumn::RenderPlan::MultiSelect:
    case TicketGridColumn::RenderPlan::Cascading:
    case TicketGridColumn::RenderPlan::Labels:
        state.EditArmedKey = ticket.id + "::" + field.Id;
        state.EditArmedJustOpened = true;
        if (!seed.empty()) { // a Typed seed, or one an F2 request picked up while it waited
            smatchet::dropdown::TypeIntoNextOpen(seed);
        }
        break;
    default:
        break;
    }
}

// Dispatches the "special" column render plans (attachments, watchers, votes, worklog, progress,
// issue-restriction) to their grid-field-display renderers. Returns true when the cell was drawn.
// A false result means the plan's guard did not match, so the caller falls through to its original
// break path — the worklog modal tail. The time-spent plan is intentionally NOT routed here, since
// it always draws and then falls through to the modal; the worklog plan owns its modal inline
// because it consumes the cell.
bool TryRenderSpecialColumnPlan(AppController& app, const CachedTicket& ticket, const TicketGridColumn& column,
                                const TrackerField* field, const std::string& currentValue, float availWidth,
                                bool tooltipsEnabled, TrackerGridFieldAsyncState& trackerGridAsync) {
    switch (column.Plan) {
    case TicketGridColumn::RenderPlan::SpecialAttachment:
        if (field == nullptr || IsAttachmentFieldId(field->Id)) {
            TrackerGridFieldDisplay::RenderAttachmentsField(app, currentValue, availWidth, tooltipsEnabled);
            return true;
        }
        return false;
    case TicketGridColumn::RenderPlan::SpecialWatchers:
        if (field == nullptr || TrackerGridFieldDisplay::IsWatchersColumnId(field->Id)) {
            TrackerGridFieldDisplay::RenderWatchersField(app, ticket.id, currentValue, availWidth, tooltipsEnabled,
                                                         trackerGridAsync);
            return true;
        }
        return false;
    case TicketGridColumn::RenderPlan::SpecialVotes:
        if (field == nullptr || TrackerGridFieldDisplay::IsVotesColumnId(field->Id)) {
            TrackerGridFieldDisplay::RenderVotesField(app, ticket.id, currentValue, availWidth, tooltipsEnabled,
                                                      trackerGridAsync);
            return true;
        }
        return false;
    case TicketGridColumn::RenderPlan::SpecialWorklog:
        if (field == nullptr || TrackerGridFieldDisplay::IsWorklogColumnId(field->Id)) {
            // Jira's "Log Work" column is the name users look for when they want to log hours, so
            // the cell is an action, not a read-out: clicking it opens the same time-tracking
            // dialog the `timespent` cell does (#2083). The modal is drawn here rather than via
            // RenderFieldCell's tail because this branch consumes the cell (returns true).
            if (TrackerGridFieldDisplay::RenderWorklogField(currentValue, availWidth, tooltipsEnabled)) {
                TicketFieldEditorWorklog::OpenWorklogDialog(ticket, column.FieldId);
            }
            TicketFieldEditorWorklog::RenderTimeTrackingModal(app, app, ticket, column.FieldId);
            return true;
        }
        return false;
    case TicketGridColumn::RenderPlan::SpecialProgress:
        return TrackerGridFieldDisplay::TryRenderProgressJsonField(currentValue, availWidth);
    case TicketGridColumn::RenderPlan::SpecialIssueRestriction:
        return TrackerGridFieldDisplay::TryRenderIssueRestrictionField(currentValue, availWidth, tooltipsEnabled);
    default:
        return false;
    }
}

// Renders a read-only / display-mode cell value (the fall-through for every non-editable column
// plan, and the editable plans when allowEdits is false). Date-like columns format via the date
// helper; components cells resolve names against the row's own project options; description-like
// fields get a lazy markdown hover tooltip. Extracted verbatim from RenderFieldCell's
// renderPlainText lambda; behaviour byte-identical.
void RenderPlainTextCell(AppController& app, const CachedTicket& ticket, const TicketGridColumn& column,
                         const TrackerField* field, const std::string& currentValue, float availWidth,
                         bool tooltipsEnabled, const std::string& dateFormatOption, int thresholdDays, bool disabled,
                         const std::string& catalogProjectKey) {
    std::string display;
    if (column.IsDateLike) {
        display = DisplayValueForTrackerDateField(column.FieldId, field, currentValue, dateFormatOption, thresholdDays);
    } else {
        // Components cells on cross-project views resolve their display name against this row's
        // own project options (PickRowComponents, as in RenderMultiSelectEditor). The global
        // components field has empty/wrong AllowedValueOptions cross-project, so without this the
        // collapsed cell rendered the raw numeric component id instead of its name.
        const TrackerField* displayField = field;
        TrackerField effectiveField;
        if (field != nullptr && column.FieldId == "components") {
            ProjectComponentsLookup rowComponents;
            const smatchet::components::ComponentOptionsPick pick =
                PickRowComponents(app, ticket, *field, catalogProjectKey, rowComponents);
            effectiveField = *field;
            effectiveField.AllowedValueOptions = *pick.Options;
            displayField = &effectiveField;
        }
        display = ResolveDrawingPaneDisplayValue(app, column.FieldId, displayField, currentValue);
    }
    if (disabled && display.empty()) {
        display = "-";
    }
    const bool isDescriptionField = IsDescriptionLikeFieldId(column.FieldId);
    if (isDescriptionField) {
        // Lazy: parse ADF → markdown only on actual hover, not per-cell per-frame.
        RenderClippedFieldText(display, availWidth, false, disabled, nullptr, false, &column.FieldId);
        if (tooltipsEnabled && ImGui::IsItemHovered()) {
            RenderMarkdownTooltip(TicketFieldEditorLongTextPure::RichValueToTooltipMarkdown(
                ticket.GetFieldRichValue(column.FieldId), currentValue));
        }
    } else {
        const std::string* tip = column.IsDateLike ? &currentValue : nullptr;
        RenderClippedFieldText(display, availWidth, tooltipsEnabled, disabled, tip, false, &column.FieldId);
    }
}
} // namespace

void TicketFieldEditor::RenderFieldCell(AppController& app, const CachedTicket& ticket, const TicketGridColumn& column,
                                        int columnIndex, const TrackerField* field, const std::string& currentValue,
                                        float availWidth, bool tooltipsEnabled, bool allowEdits,
                                        SpreadsheetState& state, std::vector<PendingFieldEdit>& pendingEdits,
                                        TrackerGridFieldAsyncState& trackerGridAsync,
                                        const std::string& dateFormatOption, int thresholdDays, bool singleClickToEdit,
                                        const std::string& catalogProjectKey, const std::string& cacheBackendKey) {
    SMATCHET_UI_PERF_SCOPE("RenderFieldCell");
    CellIdScope cellIds(ticket.id.c_str(), column.FieldId.c_str(), columnIndex);
    // Cached recorded-cmd-list dispatch: cache hit replays in ~5 µs / cell; miss invokes
    // the Lua provider on a recorder which builds an opcode list we cache. See
    // docs/plans/shipped/lua-recorded-cmd-list.md and AppController::TryRenderCachedLuaField.
    // Passing `allowEdits` through means draw:input_text can't bypass grid-level edit-
    // disabled states — read-only folds catalog + allowEdits, which holds the editmeta answer.
    const bool handledByLua =
        app.TryRenderCachedLuaField(column.FieldId, ticket, currentValue, availWidth, field, allowEdits);
    if (handledByLua) {
        return;
    }

    if (SmatchetFieldIconRender::TryDrawFieldValueIcon(app, column.FieldId, field, currentValue, availWidth,
                                                       tooltipsEnabled, allowEdits)) {
        return;
    }

    if (TryRenderSpecialColumnPlan(app, ticket, column, field, currentValue, availWidth, tooltipsEnabled,
                                   trackerGridAsync)) {
        return;
    }

    if (state.KeyEditKind != GridEditStart::None && allowEdits && field != nullptr) {
        StartEditFromKey(ticket, column, *field, currentValue, state);
    }

    if (DispatchEditorByPlan(app, ticket, column, field, currentValue, availWidth, tooltipsEnabled, allowEdits, state,
                             pendingEdits, dateFormatOption, thresholdDays, singleClickToEdit, catalogProjectKey,
                             cacheBackendKey)) {
        return;
    }

    TicketFieldEditorWorklog::RenderTimeTrackingModal(app, app, ticket, column.FieldId);
}

bool TicketFieldEditor::DispatchEditorByPlan(
    AppController& app, const CachedTicket& ticket, const TicketGridColumn& column, const TrackerField* field,
    const std::string& currentValue, float availWidth, bool tooltipsEnabled, bool allowEdits, SpreadsheetState& state,
    std::vector<PendingFieldEdit>& pendingEdits, const std::string& dateFormatOption, int thresholdDays,
    bool singleClickToEdit, const std::string& catalogProjectKey, const std::string& cacheBackendKey) {
    auto renderPlainText = [&](bool disabled) {
        RenderPlainTextCell(app, ticket, column, field, currentValue, availWidth, tooltipsEnabled, dateFormatOption,
                            thresholdDays, disabled, catalogProjectKey);
    };

    // A column can resolve its field to nullptr transiently when the active field catalog is
    // swapped out from under the grid — e.g. rapidly switching the focused pane between panes
    // bound to different backends (Jira<->GitHub): the column keeps its old RenderPlan but the
    // field id no longer exists in the just-activated backend's catalog. Every interactive
    // editor case below dereferences *field (RenderSingleSelectEditor -> TryGetInlineFieldIcon-
    // Texture read field.Id through the null pointer -> AV in std::hash). Fall back to a
    // read-only plain-text cell for that frame instead of crashing; the next frame resolves the
    // field against the new catalog. RenderPlainTextCell is null-field-safe.
    if (field == nullptr) {
        renderPlainText(true);
        return true;
    }

    // The armed key is empty while no cell is edited, so the string is built for the frames of an edit only.
    if (allowEdits && field->IsRequired &&
        (state.IsEditingField(ticket.id, field->Id) ||
         (!state.EditArmedKey.empty() && state.EditArmedKey == ticket.id + "::" + field->Id))) {
        smatchet::ui::DrawRequiredMark();
        ImGui::SameLine(0.0f, 4.0f);
    }

    switch (column.Plan) {
    case TicketGridColumn::RenderPlan::SpecialTimeSpent:
        TicketFieldEditorWorklog::RenderTimeSpentButton(ticket, column.FieldId, currentValue, availWidth,
                                                        tooltipsEnabled);
        return false;
    case TicketGridColumn::RenderPlan::PlainText:
        renderPlainText(column.CatalogReadOnly);
        return true;
    case TicketGridColumn::RenderPlan::Labels:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        TrackerLabelsEditor::RenderLabelsFieldEditor(
            app, ticket, *field, currentValue, ResolveDrawingPaneDisplayValue(app, field->Id, field, currentValue),
            [&](const std::string& issueId, const TrackerField& fld, const std::vector<std::string>& values) {
                CollectListEdit(app, state, issueId, fld, values, currentValue);
            },
            state, pendingEdits, cacheBackendKey, singleClickToEdit);
        return true;
    case TicketGridColumn::RenderPlan::Cascading:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        RenderCascadingSelectEditor(app, ticket, *field, currentValue, pendingEdits, tooltipsEnabled, state,
                                    singleClickToEdit);
        return true;
    case TicketGridColumn::RenderPlan::MultiSelect:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        RenderMultiSelectEditor(app, ticket, *field, currentValue, state, pendingEdits, tooltipsEnabled,
                                singleClickToEdit, catalogProjectKey, cacheBackendKey);
        return true;
    case TicketGridColumn::RenderPlan::SingleSelect:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        RenderSingleSelectEditor(app, ticket, *field, currentValue, state, pendingEdits, tooltipsEnabled,
                                 singleClickToEdit, cacheBackendKey);
        return true;
    case TicketGridColumn::RenderPlan::DateTimeEditor:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        TrackerDateTimeFieldEditor::RenderDateTimeFieldEditor(
            ticket, *field, currentValue, state,
            [&](const std::string& issueId, const TrackerField& fld, const std::vector<std::string>& values) {
                QueueEdit(issueId, fld, values, pendingEdits, currentValue);
            },
            dateFormatOption, thresholdDays, singleClickToEdit);
        return true;
    case TicketGridColumn::RenderPlan::TextEditor:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        RenderTextEditor(app, ticket, *field, currentValue, state, pendingEdits, tooltipsEnabled, availWidth,
                         singleClickToEdit);
        return true;
    default:
        // The remaining special-column plans get dispatched earlier by
        // TryRenderSpecialColumnPlan and never reach this switch. Falling through
        // to the time-tracking modal preserves the prior unhandled-case behaviour.
        break;
    }
    return false;
}
