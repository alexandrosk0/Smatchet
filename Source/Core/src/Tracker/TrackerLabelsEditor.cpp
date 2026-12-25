#include "TrackerLabelsEditor.h"
#include "FilterDropdown.h"
#include "GridListEdit.h"
#include "Interfaces/IAppTicketData.h"
#include "RecentSelections.h"
#include "StringUtil.h"
#include "TrackerOptionDropdown.h"
#include "TrackerLabelsPure.h"
#include "TouchCellEditGesture.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <functional>
#include <string>
#include <vector>

using TrackerLabelsPure::AppendCsvLabels;
using TrackerLabelsPure::ContainsLabelCaseInsensitive;
using TrackerLabelsPure::LabelsAfterComboEvent;
using TrackerLabelsPure::ParseCsv;
using TrackerLabelsPure::SortAndUniqueLabels;

namespace {

// Every label to list: the field's own and those of the loaded tickets, plus `seenLabels`, the ones ticked since the
// dropdown opened: one made in this opening is on no ticket yet, and keeps its row when it is unticked.
std::vector<std::string> CollectLabelSuggestions(const IAppTicketData& tickets, const CachedTicket& ticket,
                                                 const TrackerField& field, const std::string& currentValue,
                                                 const std::vector<std::string>& seenLabels) {
    std::vector<std::string> labels = seenLabels;
    AppendCsvLabels(labels, currentValue);
    const auto ticketsSnap = tickets.GetActiveTicketsSnapshot();
    for (const auto& candidate : *ticketsSnap) {
        AppendCsvLabels(labels, candidate.GetFieldValue("labels"));
    }
    AppendCsvLabels(labels, ticket.GetFieldValue("labels"));
    return TrackerLabelsPure::SuggestedLabels(field, std::move(labels));
}

// Draws the open labels-combo body through the shared dropdown in tick-box mode: clear-all, filter,
// recent picks, and an 'Add "<text>"' row for a label that does not exist yet. `queue` applies the
// intended full label set (set-replace).
void DrawLabelsComboBody(const std::vector<std::string>& selectedLabels, const std::vector<std::string>& suggestions,
                         const std::string& recentsScope,
                         const std::function<void(const std::vector<std::string>&)>& queue) {
    const std::vector<smatchet::dropdown::Item> items = smatchet::dropdown::ItemsForLabels(
        suggestions, [&](const char* id) { return ContainsLabelCaseInsensitive(selectedLabels, id); });
    const smatchet::dropdown::Options options = smatchet::dropdown::LabelsDropdownOptions(recentsScope);
    const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, options);
    std::vector<std::string> updated;
    if (LabelsAfterComboEvent(selectedLabels, ev, updated)) {
        queue(updated);
    }
}

} // namespace

namespace TrackerLabelsEditor {

bool IsLabelsField(const std::string& fieldId) { return ToLowerAsciiCopy(fieldId) == "labels"; }

void RenderLabelsFieldEditor(const IAppTicketData& tickets, const CachedTicket& ticket, const TrackerField& field,
                             const std::string& currentValue, const std::string& preview,
                             const QueueLabelEditFn& queueEdit, SpreadsheetState& state,
                             std::vector<PendingFieldEdit>& pendingEdits, const std::string& cacheBackendKey,
                             bool singleClickToEdit) {
    const auto queue = [&queueEdit, &ticket, &field](const std::vector<std::string>& values) {
        queueEdit(ticket.id, field, values);
    };

    const std::string comboId = "##LabelsMultiSelect_" + ticket.id + "_" + field.Id;
    const std::string editorKey = ticket.id + "::" + field.Id;
    const float cellAvail = ImGui::GetContentRegionAvail().x;
    // Arm-then-popup: see TicketFieldEditor::RenderSingleSelectEditor for the contract.
    const char* previewCStr = preview.empty() ? "" : preview.c_str();
    const std::string selLabel = std::string(previewCStr) + "##LabelsPreview_" + ticket.id + "_" + field.Id;
    if (!SmatchetTouchEdit::ArmThenPopupCellGate(state.EditArmedKey, state.EditArmedJustOpened, editorKey,
                                                 comboId.c_str(), selLabel.c_str(), cellAvail, singleClickToEdit)) {
        return;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo(comboId.c_str(), preview.c_str(),
                          ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_HeightLargest)) {
        const std::vector<std::string> selectedLabels = smatchet::gridlist::OpenValues(
            state, editorKey, SortAndUniqueLabels(ParseCsv(currentValue)), ImGui::GetFrameCount(), pendingEdits);
        const std::vector<std::string> suggestions =
            CollectLabelSuggestions(tickets, ticket, field, currentValue, state.ListEdit.Seen);
        DrawLabelsComboBody(selectedLabels, suggestions, smatchet::recents::MakeScopeKey(cacheBackendKey, field.Id),
                            queue);
        ImGui::EndCombo();
    }
}

} // namespace TrackerLabelsEditor
