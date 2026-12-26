#include "TrackerLabelsEditor.h"
#include "DataFreshnessCue.h"
#include "FilterDropdown.h"
#include "GridListEdit.h"
#include "Interfaces/IAppTicketData.h"
#include "Interfaces/IAppTrackerLabels.h"
#include "LabelListCacheService.h"
#include "RecentSelections.h"
#include "StatusComboOptionsPure.h"
#include "StringUtil.h"
#include "TrackerOptionDropdown.h"
#include "TrackerLabelsPure.h"
#include "TouchCellEditGesture.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using TrackerLabelsPure::AppendCsvLabels;
using TrackerLabelsPure::ContainsLabelCaseInsensitive;
using TrackerLabelsPure::LabelsAfterComboEvent;
using TrackerLabelsPure::ParseCsv;
using TrackerLabelsPure::SortAndUniqueLabels;

namespace {

using LabelList = std::shared_ptr<const std::vector<std::string>>;

// The inputs the last suggestion list was built from. Only one labels list is open at a time and it is drawn every
// frame, so one remembered list is enough. A tracker can hold thousands of labels: sorting them each frame would not
// fit the frame budget.
struct SuggestionMemo {
    std::weak_ptr<const std::vector<CachedTicket>> tickets; // weak: a replaced snapshot must not stay alive for this
    std::vector<LabelList> trackerLists;
    std::vector<TrackerFieldOption> catalogOptions;
    std::string fieldId;
    std::string current;
    bool valid = false;
    std::vector<std::string> suggestions;
};

SuggestionMemo& Memo() {
    static SuggestionMemo s_memo; // UI thread only
    return s_memo;
}

// The memo's rows are the caller's rows. Compared by owner: a list that has since been freed never matches another one,
// nor the absence of one.
bool SameTickets(const std::weak_ptr<const std::vector<CachedTicket>>& held,
                 const std::shared_ptr<const std::vector<CachedTicket>>& now) {
    return !held.owner_before(now) && !now.owner_before(held);
}

bool SameOptions(const std::vector<TrackerFieldOption>& a, const std::vector<TrackerFieldOption>& b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(),
                      [](const TrackerFieldOption& x, const TrackerFieldOption& y) { return x.Value == y.Value; });
}

} // namespace

namespace TrackerLabelsEditor {

bool IsLabelsField(const std::string& fieldId) { return ToLowerAsciiCopy(fieldId) == "labels"; }

LabelOffer LabelSuggestions(const IAppTrackerLabels& lists, const SuggestionSources& sources) {
    std::vector<LabelList> trackerLists;
    smatchet::offline::DataFreshness freshness = smatchet::offline::DataFreshness::Fresh;
    std::string error;
    const bool focusedTracker = sources.BackendKey == lists.FocusedCacheBackendKey();
    for (const std::string& projectKey : focusedTracker ? sources.ProjectKeys : std::vector<std::string>()) {
        const LabelListLookup lookup = lists.TrackerLabelsForProject(projectKey);
        freshness = smatchet::statuscombo::LeastFresh(freshness, lookup.freshness);
        error = error.empty() ? lookup.lastError : error;
        const LabelList& list = lookup.labels;
        // A tracker with one list per site answers every project with the same list.
        if (list && std::find(trackerLists.begin(), trackerLists.end(), list) == trackerLists.end()) {
            trackerLists.push_back(list);
        }
    }
    SuggestionMemo& memo = Memo();
    if (memo.valid && SameTickets(memo.tickets, sources.Tickets) && memo.trackerLists == trackerLists &&
        memo.fieldId == sources.Field.Id && memo.current == sources.CurrentValue &&
        SameOptions(memo.catalogOptions, sources.Field.AllowedValueOptions)) {
        return LabelOffer{memo.suggestions, freshness, error};
    }
    std::vector<std::string> labels;
    AppendCsvLabels(labels, sources.CurrentValue);
    for (const TrackerFieldOption& option : sources.Field.AllowedValueOptions) {
        // The value is stored comma-separated, so a label with a comma would be sent as two.
        if (option.Value.find(',') == std::string::npos) {
            labels.push_back(option.Value);
        }
    }
    for (const LabelList& list : trackerLists) {
        labels.insert(labels.end(), list->begin(), list->end());
    }
    if (sources.Tickets) {
        for (const CachedTicket& ticket : *sources.Tickets) {
            AppendCsvLabels(labels, ticket.GetFieldValue(sources.Field.Id));
        }
    }
    memo.suggestions = SortAndUniqueLabels(std::move(labels));
    memo.tickets = sources.Tickets;
    memo.trackerLists = std::move(trackerLists);
    memo.catalogOptions = sources.Field.AllowedValueOptions;
    memo.fieldId = sources.Field.Id;
    memo.current = sources.CurrentValue;
    memo.valid = true;
    return LabelOffer{memo.suggestions, freshness, error};
}

bool DrawLabelsList(const std::vector<std::string>& selectedLabels, const LabelOffer& offer,
                    const std::string& recentsScope, std::vector<std::string>& out) {
    if (offer.Freshness != smatchet::offline::DataFreshness::Fresh) {
        DataFreshnessCue::Draw(offer.Freshness, offer.Error.c_str());
        ImGui::Separator();
    }
    const std::vector<smatchet::dropdown::Item> items = smatchet::dropdown::ItemsForLabels(
        offer.Labels, [&](const char* id) { return ContainsLabelCaseInsensitive(selectedLabels, id); });
    smatchet::dropdown::Options options = smatchet::dropdown::LabelsDropdownOptions(recentsScope);
    if (!smatchet::offline::ShouldRenderContent(offer.Freshness)) {
        options.EmptyText = ""; // the line above already says why the list is empty
    }
    return LabelsAfterComboEvent(selectedLabels, smatchet::dropdown::DrawBody(items, options), out);
}

void RenderLabelsFieldEditor(const IAppTrackerLabels& lists, const IAppTicketData& tickets, const CachedTicket& ticket,
                             const TrackerField& field, const std::string& currentValue, const std::string& preview,
                             const QueueLabelEditFn& queueEdit, SpreadsheetState& state,
                             std::vector<PendingFieldEdit>& pendingEdits, const std::string& cacheBackendKey,
                             bool singleClickToEdit) {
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
        // Built only while the list is open: a closed cell must not cost a pass over every ticket, nor a fetch.
        // Labels that an edit takes off stay offered: the ticket's stored ones, also for a pane whose tickets are not
        // the active ones, and those ticked since the list opened (a new one is on no ticket yet).
        std::string ownLabels = currentValue + "," + ticket.GetFieldValue(field.Id);
        for (const std::string& seen : state.ListEdit.Seen) {
            ownLabels += "," + seen;
        }
        const SuggestionSources sources{field,
                                        tickets.GetActiveTicketsSnapshot(),
                                        {TrackerLabelsPure::LabelProjectOfIssueKey(ticket.id)},
                                        ownLabels,
                                        cacheBackendKey};
        std::vector<std::string> updated;
        if (DrawLabelsList(selectedLabels, LabelSuggestions(lists, sources),
                           smatchet::recents::MakeScopeKey(cacheBackendKey, field.Id), updated)) {
            queueEdit(ticket.id, field, updated);
        }
        ImGui::EndCombo();
    }
}

} // namespace TrackerLabelsEditor
