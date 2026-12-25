#include "TrackerLabelsEditor.h"
// SMATCHET_DEVIATION(rule=no-appcontroller-include-in-domain; reason=the labels editor reads the active-tickets snapshot, resolves display values and the backend key through the AppController it is handed, and no single narrower IApp* interface covers all three; owner=tracker; revisit=2027-05-28)
#include "AppController.h"
#include "FilterDropdown.h"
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

std::vector<std::string> CollectLabelSuggestions(const AppController& app, const CachedTicket& ticket,
                                                 const TrackerField& field, const std::string& currentValue) {
    std::vector<std::string> labels;
    AppendCsvLabels(labels, currentValue);
    const auto ticketsSnap = app.GetActiveTicketsSnapshot();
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

void RenderLabelsFieldEditor(const AppController& app, const CachedTicket& ticket, const TrackerField& field,
                             const std::string& currentValue, const QueueLabelEditFn& queueEdit,
                             SpreadsheetState& state, const std::string& cacheBackendKey, bool singleClickToEdit) {
    const auto queue = [&queueEdit, &ticket, &field](const std::vector<std::string>& values) {
        queueEdit(ticket.id, field, values);
    };

    std::vector<std::string> selectedLabels = SortAndUniqueLabels(ParseCsv(currentValue));

    const std::string preview = app.ResolveDisplayValue(field.Id, &field, currentValue);
    if (preview.empty() && !currentValue.empty()) {
        // Fallback if ResolveDisplayValue returns empty for non-empty value (should not happen with robust backends)
    }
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
        // Only while open: it walks every loaded row.
        const std::vector<std::string> suggestions = CollectLabelSuggestions(app, ticket, field, currentValue);
        DrawLabelsComboBody(selectedLabels, suggestions, smatchet::recents::MakeScopeKey(cacheBackendKey, field.Id),
                            queue);
        ImGui::EndCombo();
    }
}

} // namespace TrackerLabelsEditor
