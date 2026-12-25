#include "Ui/SmatchetNewIssueDraftFields.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=draw code split out of the grandfathered SmatchetNewIssueDraftUi.cpp to keep it under the line ceiling, reading the same catalog, label list and background-task accessors; owner=grid-engine; revisit=2027-11-30)
#include "AppController.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "FilterDropdown.h"
#include "IssueDraft.h"
#include "Logger.h"
#include "RecentSelections.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "StringUtil.h"
#include "Tracker/TrackerLabelsEditor.h"
#include "Tracker/TrackerLabelsPure.h"
#include "TrackerOptionDropdown.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

namespace SmatchetNewIssueDraft {

void MaybeRefetchCatalogForProjectChange(AppController& app, UiDrawSession& d, const TrackerConfig& cfg) {
    if (!d.newIssueDraft.ProjectKey.empty() && d.newIssueDraft.ProjectKey != d.newIssueDraftLastFetchedProjectKey) {
        d.newIssueDraftLastFetchedProjectKey = d.newIssueDraft.ProjectKey;
        // Project is plumbed as an explicit per-call argument; no global cfg.ProjectKey /
        // cfg.PlaneProjectId exist.
        const TrackerConfig refetchCfg = cfg;
        const std::string projectKey = d.newIssueDraft.ProjectKey;
        // Fire-and-forget on the joined pool (not a raw detached thread — forbidden by the
        // no-detach lint). Joined at shutdown, so the by-ref `&app` capture stays valid for the
        // task's whole life. AppController serializes catalog writes via its own mutex.
        app.LaunchBackgroundTask([&app, refetchCfg, projectKey]() {
            try {
                app.RefreshFieldCatalog(refetchCfg, projectKey);
            } catch (...) {
                // RefreshFieldCatalog / SetFieldCatalog log internally; this catch-all only guards
                // against an unexpected escape so it never crosses the worker boundary.
                LOG_DEBUG("SmatchetNewIssueDraftUi: catalog refresh worker caught exception");
            }
        });
    }
}

std::unordered_set<std::string> BuildDraftRequiredFieldIds(AppController& app, const UiDrawSession& d) {
    std::unordered_set<std::string> requiredIds;
    for (const auto& meta : app.GetTrackerIssueTypeCreateMeta()) {
        const bool projectMatch = meta.ProjectKey.empty() || d.newIssueDraft.ProjectKey.empty() ||
                                  meta.ProjectKey == d.newIssueDraft.ProjectKey;
        if (!projectMatch) {
            continue;
        }
        const bool idMatch = !d.newIssueDraft.IssueTypeId.empty() && meta.IssueTypeId == d.newIssueDraft.IssueTypeId;
        const bool nameMatch =
            !d.newIssueDraft.IssueTypeName.empty() && meta.IssueTypeName == d.newIssueDraft.IssueTypeName;
        if (idMatch || nameMatch) {
            for (const auto& id : meta.RequiredFieldIds) {
                requiredIds.insert(id);
            }
            break;
        }
    }
    return requiredIds;
}

bool DrawDraftOptionCombo(const AppController& app, UiDrawSession& d, const TrackerField* field,
                          const std::string& fieldId, const std::string& current) {
    std::string preview = current;
    if (fieldId == "project" && preview.empty())
        preview = d.newIssueDraft.ProjectKey;
    if (fieldId == "issuetype" && preview.empty())
        preview = d.newIssueDraft.IssueTypeName;
    if (field && !field->AllowedValueOptions.empty()) {
        auto optIt = std::find_if(field->AllowedValueOptions.begin(), field->AllowedValueOptions.end(),
                                  [&](const auto& opt) { return opt.HasId(current) || opt.HasName(current); });
        if (optIt != field->AllowedValueOptions.end()) {
            preview = optIt->Value;
        }
    }
    if (!ImGui::BeginCombo("##combo", preview.empty() ? "(choose)" : preview.c_str(), ImGuiComboFlags_HeightLargest)) {
        return false;
    }
    std::vector<smatchet::dropdown::Item> items;
    if (field) {
        items.reserve(field->AllowedValueOptions.size());
        for (const auto& opt : field->AllowedValueOptions) {
            smatchet::dropdown::Item item = smatchet::dropdown::ItemForOption(opt);
            item.Checked = opt.HasId(current) || opt.HasName(current);
            items.push_back(item);
        }
    }
    const std::string recentsScope = smatchet::recents::MakeScopeKey(app.FocusedCacheBackendKey(), fieldId);
    const smatchet::dropdown::Event ev =
        smatchet::dropdown::DrawBody(items, smatchet::dropdown::SingleSelect(recentsScope));
    bool picked = false;
    if (ev.Kind == smatchet::dropdown::EventKind::Picked && field && ev.ItemIndex >= 0) {
        const TrackerFieldOption& opt = field->AllowedValueOptions[static_cast<size_t>(ev.ItemIndex)];
        d.newIssueQueueFallbackVisible = false;
        d.newIssueQueueFallbackError.clear();
        if (fieldId == "issuetype") {
            d.newIssueDraft.IssueTypeId = opt.Id;
            d.newIssueDraft.IssueTypeName = opt.Value;
            // Keep FieldValues in sync: combo preview/selection read `current` from here.
            d.newIssueDraft.FieldValues[fieldId] = ev.Id;
        } else if (fieldId == "project") {
            d.newIssueDraft.ProjectKey = ev.Id;
            d.newIssueDraft.FieldValues[fieldId] = d.newIssueDraft.ProjectKey;
        } else {
            // Store option id (e.g. accountId for users) so create payload matches grid edits.
            d.newIssueDraft.FieldValues[fieldId] = ev.Id;
        }
        picked = true;
    }
    ImGui::EndCombo();
    return picked;
}

bool DrawDraftLabelsCombo(const AppController& app, const UiDrawSession& d, const TrackerField* field,
                          const std::string& fieldId, std::string& csv) {
    if (!ImGui::BeginCombo("##labels", csv.c_str(), ImGuiComboFlags_HeightLargest)) {
        return false;
    }
    TrackerField plain; // a tracker whose catalog has not loaded yet
    plain.Id = fieldId;
    const std::string backendKey = app.FocusedCacheBackendKey();
    const TrackerLabelsEditor::LabelOffer offer = TrackerLabelsEditor::LabelSuggestions(
        app, {field ? *field : plain, app.GetActiveTicketsSnapshot(), {d.newIssueDraft.ProjectKey}, csv, backendKey});
    std::vector<std::string> updated;
    const bool changed = TrackerLabelsEditor::DrawLabelsList(
        TrackerLabelsPure::ParseCsv(csv), offer, smatchet::recents::MakeScopeKey(backendKey, fieldId), updated);
    if (changed) {
        csv = JoinStrings(updated, ", ");
    }
    ImGui::EndCombo();
    return changed;
}

void ReportCreatedWithAttachmentFailures(UiDrawSession& d, const IssueCreateResult& r) {
    if (!r.Ok || r.AttachmentFailures.empty()) {
        return;
    }
    d.gridEditSuccess.clear();
    d.gridEditError = "Created " + r.IssueKey + ", but " + AttachmentFailureSummary(r);
}

void DrawCreateAnotherCheckbox(UiDrawSession& d) {
    bool changed = ImGui::Checkbox("##create_another", &d.cfg.CreateAnotherIssue);
    bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    // The words are their own item: a tick box does not wrap its label, and the row's first column is narrower.
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(SmatchetLocalization::T("newissue.create_another", "Create another"));
    ImGui::PopTextWrapPos();
    hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || hovered;
    if (ImGui::IsItemClicked()) {
        d.cfg.CreateAnotherIssue = !d.cfg.CreateAnotherIssue;
        changed = true;
    }
    if (changed) {
        smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    }
    if (hovered) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T(
                                    "newissue.create_another_tooltip",
                                    "After Create, keep the form open for the next issue: the project, the type and "
                                    "the other fields stay, the summary and the description are emptied."));
    }
}

NextIssueCaret CaretForNextIssue() {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy)) {
        return NextIssueCaret::Leave;
    }
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.ActiveId == 0) {
        return NextIssueCaret::Take;
    }
    return g.InputTextState.ID == g.ActiveId ? NextIssueCaret::Leave : NextIssueCaret::Wait;
}

} // namespace SmatchetNewIssueDraft
