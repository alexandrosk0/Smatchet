#include "Ui/SmatchetBulkFieldEditPopup.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=the popup calls seven AppController accessors (component options, connectivity, pane cache key, pane target latch, ticket snapshot) that no IApp* facet exposes together yet; owner=grid-engine; revisit=when the grid popups move onto a narrow IAppGrid facet per ADR-0020)
#include "AppController.h"
#include "ComponentOptionsPickPure.h"
#include "DataFreshnessCue.h"
#include "FilterDropdown.h"
#include "Logger.h"
#include "RecentSelections.h"
#include "SmatchetGridUiSupport.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "StringUtil.h"
#include "LearnedWorkflowPure.h"
#include "Tracker/ProjectResolver.h"
#include "Tracker/TrackerFieldValueUtils.h"
#include "Tracker/TrackerLabelsEditor.h"
#include "Tracker/TrackerLabelsPure.h"
#include "TicketFieldEditor.h"
#include "Tracker/TrackerDateTimeFieldEditor.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "TrackerOptionDropdown.h"
#include "Ui/BulkFieldEditPure.h"
#include "Ui/BulkPickDropdownPure.h"
#include "Ui/DurationFieldInput.h"
#include "Ui/GridPastePure.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetInlineError.h"
#include "Ui/SmatchetInput.h"

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using smatchet::grid::bulk::BulkFieldEditJob;
using smatchet::grid::bulk::BulkFieldKind;
using smatchet::grid::bulk::BulkMode;
using smatchet::grid::bulk::BulkRow;
using smatchet::grid::bulk::BulkRowState;

constexpr const char* kPickSuffix = "###bulk_edit_pick";
constexpr const char* kConfirmId = "###bulk_edit_confirm";
constexpr int kMaxSkipLinesShown = 8;

// Everything one frame of the popup needs; built on the stack, so nothing is kept between frames.
struct PopupEnv {
    AppController& App;
    UiDrawSession& D;
    GridPane& Pane;
    BulkEditPopupRequest& Req;
    bool ReadOnly;
};

// The option list the picker offers. Components are scoped to the clicked row's own Jira project (the same rule as the
// grid's components cell: PickProjectComponents); every other field uses the catalog's list.
struct OptionList {
    ProjectComponentsLookup Holder;                // keeps the project list alive
    std::vector<TrackerFieldOption> StatusOptions; // the status list: the moves every row allows
    // Never points at StatusOptions: the struct is returned by value, so a pointer to its own member would dangle.
    const std::vector<TrackerFieldOption>* Options = nullptr;
    smatchet::offline::DataFreshness Freshness = smatchet::offline::DataFreshness::Fresh;
    std::string FreshnessDetail;   // labels: why the tracker's list is missing, shown on hover
    bool IsTransitionList = false; // the list is StatusOptions, built from the rows' transitions
    smatchet::statuscombo::StatusOptionsSource StatusFrom = smatchet::statuscombo::StatusOptionsSource::Live;

    const std::vector<TrackerFieldOption>& Opts() const { return IsTransitionList ? StatusOptions : *Options; }
};

bool IsComponentsField(const TrackerField& field) { return ToLowerAsciiCopy(field.Id) == "components"; }

bool IsStatusField(const TrackerField& field) { return field.Id == "status"; }

// Live transitions fetches the status picker keeps in flight at once (one thread each): a selection of hundreds of rows
// must not send a request per row. Rows that are not live yet take turns (FetchCursor), so a row held back by the
// failure backoff never starves the others.
constexpr int kStatusFetchesInFlight = 6;
// The list is recomputed this often (in frames), not every frame: each row costs a cache lookup and a list copy.
constexpr int kStatusRefreshFrames = 10;
// Above this many rows one live fetch per (project, issue type, status) group is enough: it teaches the remembered
// workflow that every sibling row reads.
constexpr size_t kStatusGroupFetchAbove = 8;

bool IsFetching(const TransitionsLookup& lookup) {
    return !lookup.fromLive && (lookup.freshness == smatchet::offline::DataFreshness::Refreshing ||
                                lookup.freshness == smatchet::offline::DataFreshness::LoadingNoCache);
}

// The rows that read the same remembered workflow share this key; empty when the row's workflow cannot be keyed.
std::string StatusGroupKey(const TransitionsQuery& query) {
    return smatchet::workflow::BuildLearnedTransitionsKey(query.ProjectKey, query.IssueTypeKey, query.FromStatusKey);
}

// Re-reads every row's query from one snapshot of the pane, so the grouping, the coverage and the fetches below all see
// the status each row has now: the learned workflow is written under the row's status key, so a status a row left
// since the popup opened must not label the answer for the one it has now. A row that left its group no longer speaks
// for it. The snapshot is immutable, so the same one as the last pass means no row changed: nothing is rebuilt then.
void RefreshStatusQueries(AppController& app, BulkEditPopupRequest& req, const PendingActionTarget& pane,
                          bool byGroup) {
    BulkEditPopupRequest::StatusPickCache& cache = req.StatusCache;
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.TicketsSnapshotForTarget(pane);
    if (!tickets || tickets == cache.QuerySnapshot) {
        return;
    }
    cache.QuerySnapshot = tickets; // held, so a freed snapshot's address is never mistaken for a new one
    std::unordered_map<std::string, const CachedTicket*> byId;
    byId.reserve(tickets->size());
    for (const CachedTicket& ticket : *tickets) {
        byId.emplace(ticket.id, &ticket);
    }
    for (TransitionsQuery& query : req.StatusQueries) {
        const auto ticket = byId.find(query.IssueId);
        if (ticket == byId.end()) {
            continue;
        }
        const std::string before = byGroup ? StatusGroupKey(query) : std::string();
        query = smatchet::statuscombo::BuildStatusTransitionsQuery(app, *ticket->second, req.Field,
                                                                   ticket->second->GetFieldValue(req.Field.Id));
        if (!before.empty() && before != StatusGroupKey(query)) {
            const auto rep = cache.GroupRep.find(before);
            if (rep != cache.GroupRep.end() && rep->second == query.IssueId) {
                cache.GroupRep.erase(rep);
            }
        }
    }
}

// Starts the live transitions fetches this pass may start: up to kStatusFetchesInFlight in flight, rows taking turns
// from FetchCursor (each row is looked at once per pass), and above kStatusGroupFetchAbove rows one fetching row per
// group. Every fetch asks `pane`'s tracker: the rows are that pane's, whichever pane has focus (#2489).
void StartStatusFetches(AppController& app, BulkEditPopupRequest& req, const PendingActionTarget& pane,
                        std::vector<TransitionsLookup>& lookups, std::unordered_set<std::string>& covered, bool byGroup,
                        int inFlight) {
    BulkEditPopupRequest::StatusPickCache& cache = req.StatusCache;
    const size_t rowCount = req.StatusQueries.size();
    const size_t start = cache.FetchCursor % rowCount; // fixed for the pass: the cursor moves as fetches start
    for (size_t k = 0; k < rowCount && inFlight < kStatusFetchesInFlight; ++k) {
        const size_t i = (start + k) % rowCount;
        if (lookups[i].fromLive || IsFetching(lookups[i])) {
            continue;
        }
        const std::string group = byGroup ? StatusGroupKey(req.StatusQueries[i]) : std::string();
        if (!group.empty()) {
            // One row per group fetches for all of them, and keeps doing so after a failed fetch, so a tracker that
            // errors on one issue is not asked about every sibling in turn.
            const auto rep = cache.GroupRep.find(group);
            if (covered.count(group) != 0 ||
                (rep != cache.GroupRep.end() && rep->second != req.StatusQueries[i].IssueId)) {
                continue;
            }
        }
        const TransitionsQuery query = req.StatusQueries[i];
        app.EnsureIssueTransitionsLoaded(query, pane);
        lookups[i] = app.GetAvailableTransitionsForIssue(query, pane); // report the fetch this pass, not the next
        cache.FetchCursor = i + 1;
        if (!group.empty()) {
            cache.GroupRep.emplace(group, query.IssueId);
        }
        if (IsFetching(lookups[i]) || lookups[i].fromLive) { // a backed-off or offline row starts nothing
            ++inFlight;
            if (!group.empty()) {
                covered.insert(group);
            }
        }
    }
}

// Recomputes the status picker's list: the statuses every row the job will touch can move to. Each row's list is what
// its own status combo offers (live transitions, else the remembered workflow, else every status; its current status
// stays in it), so a row already at a status never rules that status out. The cue covers the least live row.
//
// The cost of a pass: one cache lookup per row, then one list per DISTINCT non-live answer (rows that read the same
// remembered workflow from the same status share one), so a thousand siblings cost about as much as one. When the
// pane's ticket snapshot changed since the last pass, one index of it and one query rebuild per row come first.
void RefreshStatusPick(AppController& app, BulkEditPopupRequest& req) {
    BulkEditPopupRequest::StatusPickCache& cache = req.StatusCache;
    cache.Valid = true;
    cache.Applicable = false;
    const size_t rowCount = req.StatusQueries.size();
    if (rowCount == 0) {
        return;
    }
    std::vector<TransitionsLookup> lookups;
    lookups.reserve(rowCount);
    std::unordered_set<std::string> covered; // groups with a live row or a fetch running
    const bool byGroup = rowCount > kStatusGroupFetchAbove;
    // Latched once per pass: the popup's pane names the tracker every row is asked about, not the focused pane.
    const PendingActionTarget pane = app.LatchPendingActionTargetForPane(req.PaneId);
    RefreshStatusQueries(app, req, pane, byGroup);
    int inFlight = 0;
    for (const TransitionsQuery& query : req.StatusQueries) {
        lookups.push_back(app.GetAvailableTransitionsForIssue(query, pane));
        const TransitionsLookup& lookup = lookups.back();
        if (!lookup.applicable) {
            return; // the tracker has no transitions: the catalog's list stands, as for any other choice field
        }
        if (IsFetching(lookup)) {
            ++inFlight;
        }
        if (byGroup && (lookup.fromLive || IsFetching(lookup))) {
            covered.insert(StatusGroupKey(query));
        }
    }
    StartStatusFetches(app, req, pane, lookups, covered, byGroup, inFlight);
    std::vector<std::vector<TrackerFieldOption>> lists;
    std::unordered_set<std::string> seen; // non-live answers already listed (same workflow, status and freshness)
    cache.From = smatchet::statuscombo::StatusOptionsSource::Live;
    cache.Freshness = smatchet::offline::DataFreshness::Fresh;
    for (size_t i = 0; i < rowCount; ++i) {
        const TransitionsQuery& query = req.StatusQueries[i];
        if (!lookups[i].fromLive) {
            const std::string key =
                StatusGroupKey(query) + '\x1f' + query.FromStatusKey + '\x1f' + query.FromStatusName + '\x1f' +
                std::to_string(static_cast<int>(lookups[i].freshness)) + (lookups[i].fromLearned ? 'L' : 'C');
            if (!seen.insert(key).second) {
                continue; // the same list, and so the same intersection and cue, as an earlier row
            }
        }
        smatchet::statuscombo::TicketStatusOptions status =
            smatchet::statuscombo::PickTicketStatusOptions(lookups[i], query, req.Field);
        if (!status.Applicable) {
            return;
        }
        cache.From = smatchet::statuscombo::LessLiveSource(cache.From, status.Pick.From);
        cache.Freshness = smatchet::statuscombo::LeastFresh(cache.Freshness, status.Freshness);
        lists.push_back(std::move(status.Pick.Options));
    }
    cache.Options = smatchet::statuscombo::IntersectStatusOptions(lists);
    cache.Applicable = true;
}

void ResolveStatusOptions(AppController& app, BulkEditPopupRequest& req, OptionList& list) {
    BulkEditPopupRequest::StatusPickCache& cache = req.StatusCache;
    const int frame = ImGui::GetFrameCount();
    if (!cache.Valid || frame < cache.Frame || frame - cache.Frame >= kStatusRefreshFrames) {
        RefreshStatusPick(app, req);
        cache.Frame = frame;
    }
    if (!cache.Applicable) {
        return;
    }
    list.StatusOptions = cache.Options;
    list.IsTransitionList = true;
    list.StatusFrom = cache.From;
    list.Freshness = cache.Freshness;
}

// The components list (the clicked row's own project); any other field keeps the catalog's list.
OptionList ResolveCatalogOptionList(AppController& app, const BulkEditPopupRequest& req) {
    OptionList list;
    list.Options = &req.Field.AllowedValueOptions;
    if (!IsComponentsField(req.Field)) {
        return list;
    }
    // req.Field's options are the catalog's as it was when the popup opened: PickProjectComponents trusts them for this
    // row only when that catalog was fetched for the row's project (the scope captured with the field), never by the
    // live catalog.
    const smatchet::components::ComponentOptionsPick pick = smatchet::components::PickProjectComponents(
        app, smatchet::ExtractIssueKeyPrefix(req.ClickedIssueId), req.Field, req.FieldCatalogProjectKey, list.Holder);
    list.Options = pick.Options;
    list.Freshness = pick.Freshness;
    return list;
}

// What the picker offers this frame: the status rows' common moves (cached, see RefreshStatusPick), else the above.
OptionList ResolveOptionList(AppController& app, BulkEditPopupRequest& req) {
    OptionList list = ResolveCatalogOptionList(app, req);
    if (IsStatusField(req.Field)) {
        ResolveStatusOptions(app, req, list);
    }
    return list;
}

// The field as the job must see it: components carry the clicked row's project list, so each row's before-value
// resolves against it. A copy: made on each draw of the confirm step and once on apply, so only while the modal is
// open.
TrackerField EffectiveField(AppController& app, const BulkEditPopupRequest& req) {
    TrackerField field = req.Field;
    if (IsComponentsField(field)) {
        // Always the row's resolved list, even when it is empty: keeping req.Field's catalog options would let the
        // before-values and the entry check use another project's components (Ui AGENTS.md, Pillar 6).
        const OptionList list = ResolveCatalogOptionList(app, req);
        field.AllowedValueOptions = list.Opts();
    }
    return field;
}

std::string FieldDisplayName(const TrackerField& field) { return field.Name.empty() ? field.Id : field.Name; }

std::string ValuesLabel(const TrackerField& field, const std::vector<std::string>& values) {
    if (values.empty()) {
        return SmatchetLocalization::T("grid.bulk.value_none", "(empty)");
    }
    std::string out;
    for (const std::string& value : values) {
        if (!out.empty()) {
            out += ", ";
        }
        out += TrackerFieldValueUtils::ResolveOptionLabel(field, value);
    }
    return out;
}

// "N rows · mixed (k values)" or "N rows · <value>" when every row holds the same value.
std::string HeaderText(const BulkFieldEditJob& preview) {
    const int distinct = smatchet::grid::bulk::DistinctBeforeValueCount(preview);
    std::string value;
    if (distinct > 1) {
        value = SmatchetLocalization::Format("grid.bulk.mixed", "mixed (%d values)", distinct);
    } else {
        value = smatchet::grid::bulk::MixedValueLabel(preview);
        if (value.empty()) {
            value = SmatchetLocalization::T("grid.bulk.value_none", "(empty)");
        }
    }
    return SmatchetLocalization::Format("grid.bulk.header", "%d rows \xC2\xB7 %s",
                                        static_cast<int>(preview.Rows.size()), value.c_str());
}

// The rows the pre-flight will skip, each with its reason, so the user sees them before anything is sent.
void DrawSkippedRows(const BulkFieldEditJob& job) {
    const smatchet::grid::bulk::BulkSummary summary = smatchet::grid::bulk::Summarize(job);
    if (summary.Skipped == 0) {
        return;
    }
    const std::string title =
        SmatchetLocalization::Format("grid.bulk.skip_summary", "%d rows will be skipped", summary.Skipped);
    if (!ImGui::TreeNode("##bulk_skipped", "%s", title.c_str())) {
        return;
    }
    int shown = 0;
    for (const BulkRow& row : job.Rows) {
        if (row.State != BulkRowState::Skipped) {
            continue;
        }
        if (shown == kMaxSkipLinesShown) {
            ImGui::TextDisabled("%s", SmatchetLocalization::Format("grid.bulk.skip_more", "+ %d more",
                                                                   summary.Skipped - kMaxSkipLinesShown));
            break;
        }
        ImGui::BulletText("%s: %s", row.IssueId.c_str(), row.Message.c_str());
        ++shown;
    }
    ImGui::TreePop();
}

// The labels to offer: the ones on the pane's tickets and the tracker's own lists for the projects the rows are in. Run
// each frame the picker is open, because a tracker list arrives on a worker; it is remembered, so an unchanged list
// costs a comparison. The ticked labels are included, so one typed here stays listed when a new list arrives.
void RefreshLabelSuggestions(PopupEnv& e, OptionList& list) {
    BulkEditPopupRequest& req = e.Req;
    const PendingActionTarget target = e.App.LatchPendingActionTargetForPane(req.PaneId);
    std::string ticked;
    for (const std::string& label : req.Picked) {
        ticked += (ticked.empty() ? "" : ",") + label;
    }
    const TrackerLabelsEditor::LabelOffer offer = TrackerLabelsEditor::LabelSuggestions(
        e.App, {req.Field, e.App.TicketsSnapshotForTarget(target), req.LabelProjectKeys, ticked,
                e.App.PaneCacheBackendKey(req.PaneId)});
    if (offer.Labels != req.LabelSuggestions) {
        req.LabelSuggestions = offer.Labels;
    }
    list.Freshness = offer.Freshness;
    list.FreshnessDetail = offer.Error;
}

// The projects the selected rows are in, each once: whose label lists the picker offers. Taken when the popup opens.
std::vector<std::string> LabelProjectsOf(const std::vector<std::string>& issueIds) {
    std::vector<std::string> projects;
    std::unordered_set<std::string> seen;
    for (const std::string& issueId : issueIds) {
        const std::string project = TrackerLabelsPure::LabelProjectOfIssueKey(issueId);
        if (!project.empty() && seen.insert(project).second) {
            projects.push_back(project);
        }
    }
    return projects;
}

// The status field's transitions query for each row the job will touch (a skipped row never moves, so it does not
// narrow the list), in row order. Taken once when the popup opens (a pane can hold thousands of tickets): a background
// sync that moves a row meanwhile is harmless, because the job re-reads each row's status when it starts.
void CollectStatusQueries(AppController& app, BulkEditPopupRequest& req) {
    req.StatusQueries.clear();
    const PendingActionTarget target = app.LatchPendingActionTargetForPane(req.PaneId);
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.TicketsSnapshotForTarget(target);
    if (!tickets) {
        return;
    }
    std::unordered_map<std::string, const CachedTicket*> byId;
    for (const BulkRow& row : req.Preview.Rows) {
        if (row.State != BulkRowState::Skipped) {
            byId.emplace(row.IssueId, nullptr);
        }
    }
    for (const CachedTicket& ticket : *tickets) {
        const auto it = byId.find(ticket.id);
        if (it != byId.end()) {
            it->second = &ticket;
        }
    }
    for (const BulkRow& row : req.Preview.Rows) {
        const auto it = byId.find(row.IssueId);
        if (row.State == BulkRowState::Skipped || it == byId.end() || it->second == nullptr) {
            continue;
        }
        req.StatusQueries.push_back(smatchet::statuscombo::BuildStatusTransitionsQuery(
            app, *it->second, req.Field, it->second->GetFieldValue(req.Field.Id)));
    }
}

// Whether the issue type of a row the job will touch requires the field. One value goes to every row, so one such row
// rules out a clear.
bool RequiredOnAnyRow(AppController& app, const BulkEditPopupRequest& req) {
    const std::shared_ptr<const std::vector<CachedTicket>> tickets =
        app.TicketsSnapshotForTarget(app.LatchPendingActionTargetForPane(req.PaneId));
    if (!tickets) {
        return false;
    }
    std::unordered_set<std::string> touched;
    for (const BulkRow& row : req.Preview.Rows) {
        if (row.State != BulkRowState::Skipped) {
            touched.insert(row.IssueId);
        }
    }
    const std::vector<TrackerIssueTypeCreateMeta> createMeta = app.CopyIssueTypeCreateMeta();
    return std::any_of(tickets->begin(), tickets->end(), [&](const CachedTicket& ticket) {
        return touched.count(ticket.id) != 0 &&
               smatchet::grid::paste::IsRequiredOnType(smatchet::grid::paste::IssueTypeMetaOf(createMeta, ticket),
                                                       req.Field.Id);
    });
}

// The popup was just requested: take the snapshot the header and the skip list read.
void PrepareOpen(PopupEnv& e) {
    BulkEditPopupRequest& req = e.Req;
    req.OpenPending = false;
    req.CurrentStage = BulkEditPopupRequest::Stage::Pick;
    req.Mode = BulkMode::Replace;
    req.Picked.clear();
    req.PendingValues.clear();
    req.Clear = false;
    req.FreeText.clear();
    // The preview's before-values resolve against the row's own list too (EffectiveField), as the apply does.
    req.Preview = PrepareBulkFieldEditJob(e.App, req.PaneId, EffectiveField(e.App, req), req.IssueIds,
                                          std::vector<std::string>(), BulkMode::Replace, nullptr);
    req.RequiredOnRows = RequiredOnAnyRow(e.App, req);
    if (smatchet::grid::bulk::ClassifyBulkField(req.Field) == BulkFieldKind::Labels) {
        req.LabelProjectKeys = LabelProjectsOf(req.IssueIds);
    }
    req.StatusQueries.clear();
    req.StatusCache = BulkEditPopupRequest::StatusPickCache();
    if (IsStatusField(req.Field)) {
        CollectStatusQueries(e.App, req);
    }
    ImGui::OpenPopup(kPickSuffix);
}

void DrawModeToggle(BulkEditPopupRequest& req) {
    int mode = static_cast<int>(req.Mode);
    ImGui::RadioButton(SmatchetLocalization::Label("grid.bulk.mode_replace", "Replace", "bulk_mode_replace"), &mode,
                       static_cast<int>(BulkMode::Replace));
    ImGui::SameLine();
    ImGui::RadioButton(SmatchetLocalization::Label("grid.bulk.mode_add", "Add", "bulk_mode_add"), &mode,
                       static_cast<int>(BulkMode::Add));
    ImGui::SameLine();
    ImGui::RadioButton(SmatchetLocalization::Label("grid.bulk.mode_remove", "Remove", "bulk_mode_remove"), &mode,
                       static_cast<int>(BulkMode::Remove));
    req.Mode = static_cast<BulkMode>(mode);
}

// The user chose the values: send now, or ask first when the selection is large (the confirm popup then opens on the
// next draw). The caller closes the picker.
void Proceed(PopupEnv& e, const std::vector<std::string>& values) {
    BulkEditPopupRequest& req = e.Req;
    const TrackerField field = EffectiveField(e.App, req);
    const BulkMode mode = req.Mode;
    if (smatchet::grid::bulk::NeedsConfirm(static_cast<int>(req.Preview.Rows.size()))) {
        req.PendingValues = values;
        // Re-run the pre-flight with the values, so the confirm text knows how many rows will really change.
        std::vector<std::vector<std::string>> rowValues;
        req.Preview = PrepareBulkFieldEditJob(e.App, req.PaneId, field, req.IssueIds, values, mode, &rowValues);
        req.EmptiesCells = smatchet::grid::bulk::EmptiesAnyCell(req.Preview, rowValues);
        req.CurrentStage = BulkEditPopupRequest::Stage::Confirm;
        req.ConfirmPending = true;
        return;
    }
    StartBulkFieldEdit(e.App, e.D, req.PaneId, field, req.IssueIds, values, mode, e.ReadOnly);
    req.Active = false;
}

// The option rows of the picker, as the shared dropdown reads them. Pointers into `list`, `req` and `common`.
std::vector<smatchet::dropdown::Item> BuildItems(const BulkEditPopupRequest& req, const OptionList& list,
                                                 BulkFieldKind kind, const std::string& commonBefore) {
    return smatchet::grid::bulk::BuildBulkPickItems(kind, req.LabelSuggestions, req.Picked, list.Opts(), commonBefore);
}

// What a pick did, for a tick-box picker: toggles the ticked set; a clear empties it.
void ApplyMultiEvent(BulkEditPopupRequest& req, const smatchet::dropdown::Event& ev) {
    smatchet::grid::bulk::ApplyBulkPickEvent(smatchet::grid::bulk::ClassifyBulkField(req.Field), ev, req.Picked,
                                             req.LabelSuggestions, req.Clear);
}

// Apply needs a pick, or Replace with an explicit clear.
bool CanApplyMulti(const BulkEditPopupRequest& req) {
    return !req.Picked.empty() || (req.Mode == BulkMode::Replace && req.Clear);
}

// Apply / Cancel row of the multi-value picker. `enterDone`: Enter finished the tick-box list this frame, which
// is Apply when Apply is enabled. Cancel wins when both fire in one frame: Enter on a focused Cancel button
// reaches the list as a finish too, and must cancel, not submit the pick.
void DrawMultiButtons(PopupEnv& e, bool enterDone) {
    BulkEditPopupRequest& req = e.Req;
    const bool canApply = CanApplyMulti(req);
    ImGui::BeginDisabled(!canApply);
    const bool applyClicked = ImGui::Button(SmatchetLocalization::Label("grid.bulk.apply", "Apply", "bulk_pick_apply"));
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::Label("grid.bulk.cancel", "Cancel", "bulk_pick_cancel"))) {
        req.Active = false;
        ImGui::CloseCurrentPopup();
        return;
    }
    if (applyClicked || (enterDone && canApply)) {
        Proceed(e, req.Picked);
        ImGui::CloseCurrentPopup();
    }
}

// A field the user types a value for (date, date-time, text, number, duration) instead of picking from a list.
bool IsFreeValueKind(const TrackerField& field) { return smatchet::grid::paste::IsBulkFreeValueField(field); }

// The input a free-value field is typed into: the cell editor's own widget for each kind.
enum class FreeWidget { Date, DateTime, Duration, Plain };

FreeWidget FreeWidgetFor(const TrackerField& field) {
    if (field.Type == "date") {
        return FreeWidget::Date;
    }
    if (field.Type == "datetime") {
        return FreeWidget::DateTime;
    }
    if (TrackerFieldValueUtils::IsTimeDurationField(field.Id)) {
        return FreeWidget::Duration;
    }
    return FreeWidget::Plain;
}

// Whether an empty value may be written: the rule Delete / Ctrl+X use (summary, project, status, issue type and
// required fields keep their value; the tracker would reject the rows).
bool ClearAllowed(const BulkEditPopupRequest& req) {
    std::vector<std::string> unused;
    return smatchet::grid::paste::ResolveCellClear(req.Field, unused, req.RequiredOnRows) ==
           smatchet::grid::paste::ClearVerdict::Clearable;
}

// Hint of the plain text box (text and number fields).
const char* FreeValueHint(const BulkEditPopupRequest& req) {
    const bool clears = ClearAllowed(req);
    if (req.Field.Family == TrackerFieldFamily::Number) {
        // source texts: SmatchetInput translates the hint
        return clears ? "Number (empty clears)" : "Number (required)";
    }
    return clears ? "Text (empty clears)" : "Text (required)";
}

// What the typed text means for the popup's field on a row that holds `current`, in the form the editors queue; false
// when it does not read as the field's kind. The paste reader, so a typed value and a pasted one parse alike.
bool ReadFreeValue(const PopupEnv& e, const std::string& text, const std::string& current,
                   std::vector<std::string>& out) {
    const BulkEditPopupRequest& req = e.Req;
    if (TrimCopy(text).empty() && !ClearAllowed(req)) {
        return false; // an empty value would clear a field that must keep one
    }
    smatchet::grid::paste::PasteValueInput in(TrackerParseExplain::BareUnitFromSetting(e.D.cfg.BareDurationIsHours));
    in.Text = text;
    in.Current = current;
    return smatchet::grid::paste::ResolveCellText(req.Field, in, GridToday(), out);
}

// Sends the typed value: one write per row (a typed date on a date-time field keeps each row's own time of day; a
// picked date-time carries its own time), through the keyboard bulk path, so the confirm step, the offline queue, the
// conflict base and the undo entry are the ones a paste gets.
void ApplyFreeValue(PopupEnv& e) {
    BulkEditPopupRequest& req = e.Req;
    const PendingActionTarget target = e.App.LatchPendingActionTargetForPane(req.PaneId);
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = e.App.TicketsSnapshotForTarget(target);
    std::unordered_map<std::string, const CachedTicket*> byId;
    if (tickets) {
        byId.reserve(tickets->size());
        for (const CachedTicket& ticket : *tickets) {
            byId.emplace(ticket.id, &ticket);
        }
    }
    smatchet::grid::bulk::BulkColumnWrite write;
    write.Field = req.Field;
    int skipped = 0;
    for (const std::string& issueId : req.IssueIds) {
        const auto it = byId.find(issueId);
        smatchet::grid::bulk::BulkRowInput input;
        input.IssueId = issueId;
        if (it == byId.end() ||
            !ReadFreeValue(e, req.FreeText, it->second->GetFieldValue(req.Field.Id), input.Values)) {
            ++skipped;
            continue;
        }
        write.Rows.push_back(std::move(input));
    }
    std::vector<smatchet::grid::bulk::BulkColumnWrite> columns;
    columns.push_back(std::move(write));
    RequestBulkFieldEdit(e.App, e.D, req.PaneId, std::move(columns), skipped, e.ReadOnly);
    req.Active = false;
}

enum class FreeAction { None, Apply, Clear, Cancel };

// What the free-value body did this frame: sends the value, clears the field, or drops the popup.
void FinishFreeValue(PopupEnv& e, FreeAction action) {
    switch (action) {
    case FreeAction::Apply:
        ApplyFreeValue(e);
        break;
    case FreeAction::Clear:
        e.Req.FreeText.clear(); // an empty value clears the field on every row
        ApplyFreeValue(e);
        break;
    case FreeAction::Cancel:
        e.Req.Active = false;
        break;
    case FreeAction::None:
        return;
    }
    ImGui::CloseCurrentPopup();
}

// The value of the first row the job will touch: what a typed value is checked against, and where a date picker starts.
bool FirstSampleValue(const BulkEditPopupRequest& req, std::string& sample) {
    for (const BulkRow& row : req.Preview.Rows) {
        if (row.State != BulkRowState::Skipped) {
            sample = row.BeforeValue;
            return true;
        }
    }
    return false;
}

// Apply / (Clear) / Cancel under a typed value. Clear is its own button where an empty box would not say "clear".
FreeAction DrawFreeButtons(bool canApply, bool withClear) {
    FreeAction action = FreeAction::None;
    ImGui::BeginDisabled(!canApply);
    if (ImGui::Button(SmatchetLocalization::Label("grid.bulk.apply", "Apply", "bulk_pick_apply"))) {
        action = FreeAction::Apply;
    }
    ImGui::EndDisabled();
    if (withClear) {
        ImGui::SameLine();
        if (ImGui::Button(SmatchetLocalization::Label("grid.bulk.free_clear", "Clear", "bulk_free_clear"))) {
            action = FreeAction::Clear;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::Label("grid.bulk.cancel", "Cancel", "bulk_pick_cancel"))) {
        action = FreeAction::Cancel;
    }
    return action;
}

// A date or date-time: the cell editor's own picker, with its own Apply / Clear / Cancel. It starts on the first row's
// value, and a date-time applies the time it shows to every row.
void DrawDateValue(PopupEnv& e, bool isDateTime) {
    BulkEditPopupRequest& req = e.Req;
    std::string sample;
    const bool haveSample = FirstSampleValue(req, sample);
    std::string picked;
    const TrackerDateTimeFieldEditor::FullPickerOutcome outcome = TrackerDateTimeFieldEditor::DrawFullDateTimePicker(
        sample, isDateTime, ImGui::IsWindowAppearing(), picked, ClearAllowed(req));
    if (!haveSample && outcome != TrackerDateTimeFieldEditor::FullPickerOutcome::Cancel) {
        return; // every row was skipped: there is nothing to write, only Cancel does anything
    }
    switch (outcome) {
    case TrackerDateTimeFieldEditor::FullPickerOutcome::Apply: {
        std::vector<std::string> unused;
        if (ReadFreeValue(e, picked, sample, unused)) {
            req.FreeText = picked;
            FinishFreeValue(e, FreeAction::Apply);
        }
        break;
    }
    case TrackerDateTimeFieldEditor::FullPickerOutcome::Clear:
        FinishFreeValue(e, FreeAction::Clear);
        break;
    case TrackerDateTimeFieldEditor::FullPickerOutcome::Cancel:
        FinishFreeValue(e, FreeAction::Cancel);
        break;
    case TrackerDateTimeFieldEditor::FullPickerOutcome::None:
        break;
    }
}

// A duration (Original Estimate and the like): the cell editor's own box with its suggestions list and its explanation
// of text that does not read. An empty box is not a value here; Clear empties the field.
void DrawDurationValue(PopupEnv& e) {
    BulkEditPopupRequest& req = e.Req;
    constexpr const char* kLabel = "##bulk_duration";
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "%s", req.FreeText.c_str());
    if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
    }
    bool explicitSubmit = false;
    DrawDurationFieldWithSuggestions(kLabel, buffer, sizeof(buffer), 0, nullptr, nullptr, nullptr, false,
                                     &explicitSubmit, /*typeToEditFocus=*/true);
    req.FreeText = buffer;
    const TrackerParseExplain::DurationParse parsed = TrackerParseExplain::ParseDurationInput(
        req.FreeText, TrackerParseExplain::BareUnitFromSetting(e.D.cfg.BareDurationIsHours));
    if (!parsed.Ok && !parsed.Empty) {
        smatchet::ui::DrawInlineParseError(parsed.Message);
    } else if (parsed.Ok && !parsed.Empty && !EqualsIgnoreCaseAscii(TrimCopy(req.FreeText), parsed.Canonical)) {
        smatchet::ui::DrawInlineParseHint("= " + parsed.Canonical);
    }
    std::string sample;
    const bool valid = FirstSampleValue(req, sample) && parsed.Ok && !parsed.Empty;
    if (explicitSubmit && !parsed.Ok && !parsed.Empty) {
        RequestDurationFieldRefocus(kLabel); // Enter on text that does not read: keep the caret in the box
    }
    FreeAction action = DrawFreeButtons(valid, /*withClear=*/ClearAllowed(req));
    if (explicitSubmit && valid) {
        action = FreeAction::Apply;
    }
    FinishFreeValue(e, action);
}

// Text and number: one plain line, as the cell editor has (the shared text field: a value of any length, Enter commits,
// Esc reverts). Empty text clears.
void DrawPlainValue(PopupEnv& e) {
    BulkEditPopupRequest& req = e.Req;
    std::string sample;
    const bool haveSample = FirstSampleValue(req, sample);
    std::vector<std::string> unused;
    const auto reads = [&]() { return haveSample && ReadFreeValue(e, req.FreeText, sample, unused); };
    SmatchetInput::TextOptions options;
    options.hint = FreeValueHint(req);
    options.focusOnAppear = true;
    options.refocusAfterEnter = !reads(); // Enter on a bad value hands the box back so it can be fixed
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22.0f);
    const SmatchetInput::TextResult typed = SmatchetInput::Text("##bulk_free_value", req.FreeText, options);
    const bool valid = reads();
    if (haveSample && !valid) {
        const bool emptyRequired = TrimCopy(req.FreeText).empty() && !ClearAllowed(req);
        smatchet::ui::DrawInlineTextErrorBelowRect(
            emptyRequired ? SmatchetLocalization::T("grid.bulk.free_required", "This field can't be empty.")
                          : SmatchetLocalization::T("grid.bulk.free_invalid", "Not a valid value for this field."),
            ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing())); // the overlay takes no layout room
    }
    FreeAction action = DrawFreeButtons(valid, /*withClear=*/false);
    if (typed.enterCommitted && valid) {
        action = FreeAction::Apply;
    }
    FinishFreeValue(e, action);
}

// The value input of a free-value field: header, skip list, then the widget the field's own cell editor uses.
void DrawFreeValueBody(PopupEnv& e) {
    BulkEditPopupRequest& req = e.Req;
    // Esc cancels the picker (a field with typed text is left first), as in every dialog of the scope.
    const smatchet::ui::DialogKeys keys = smatchet::ui::DialogReadKeys(req.Scope, req.FreeText.empty(), false);
    if (keys.Esc == smatchet::dialogkeys::EscapeAction::Cancel) {
        FinishFreeValue(e, FreeAction::Cancel);
        return;
    }
    ImGui::TextUnformatted(HeaderText(req.Preview).c_str());
    DrawSkippedRows(req.Preview);
    ImGui::Separator();
    switch (FreeWidgetFor(req.Field)) {
    case FreeWidget::Date:
        DrawDateValue(e, false);
        break;
    case FreeWidget::DateTime:
        DrawDateValue(e, true);
        break;
    case FreeWidget::Duration:
        DrawDurationValue(e);
        break;
    case FreeWidget::Plain:
        DrawPlainValue(e);
        break;
    }
}

// The value picker: header, skip list, the mode toggle for multi-value fields, then the shared dropdown body. A
// single-select pick closes the popup (the dropdown does that itself), a tick-box pick leaves it open.
void DrawPickBody(PopupEnv& e) {
    BulkEditPopupRequest& req = e.Req;
    if (IsFreeValueKind(req.Field)) {
        DrawFreeValueBody(e);
        return;
    }
    const BulkFieldKind kind = smatchet::grid::bulk::ClassifyBulkField(req.Field);
    const bool multi = smatchet::grid::bulk::IsMultiValueKind(kind);

    ImGui::TextUnformatted(HeaderText(req.Preview).c_str());
    DrawSkippedRows(req.Preview);
    const BulkMode modeBefore = req.Mode; // an Enter that switched the mode is not an Apply
    if (multi) {
        DrawModeToggle(req);
    }
    ImGui::Separator();

    OptionList list = ResolveOptionList(e.App, req);
    if (kind == BulkFieldKind::Labels) {
        RefreshLabelSuggestions(e, list);
    }
    if (list.IsTransitionList) {
        smatchet::statuscombo::DrawStatusOptionsCue(list.StatusFrom, list.Freshness); // the status combo's own cue
    } else if (list.Freshness != smatchet::offline::DataFreshness::Fresh) {
        DataFreshnessCue::Draw(list.Freshness, list.FreshnessDetail.c_str());
        ImGui::Separator();
    }
    std::string commonBefore;
    if (!multi && smatchet::grid::bulk::DistinctBeforeValueCount(req.Preview) == 1) {
        for (const BulkRow& row : req.Preview.Rows) {
            if (row.State != BulkRowState::Skipped && !row.BeforeValues.empty()) {
                commonBefore = row.BeforeValues.front();
                break;
            }
        }
    }
    const std::vector<smatchet::dropdown::Item> items = BuildItems(req, list, kind, commonBefore);

    // The pane's own cache key, never the focused pane's: the recent picks are per tracker instance, and a split over
    // two trackers shows rows of the pane that was clicked.
    const std::string cacheKey = !req.PaneCacheKey.empty() ? req.PaneCacheKey : e.App.PaneCacheBackendKey(req.PaneId);
    const std::string recentsScope = smatchet::recents::MakeScopeKey(cacheKey, req.Field.Id);
    smatchet::dropdown::Options options = smatchet::grid::bulk::BulkPickOptions(kind, multi, req.Field.Id == "status",
                                                                                list.IsTransitionList, recentsScope);
    if (req.RequiredOnRows || req.Field.IsRequired) {
        options.ClearLabel = nullptr;
    }
    if (kind == BulkFieldKind::Labels && !smatchet::offline::ShouldRenderContent(list.Freshness)) {
        options.EmptyText = ""; // the line above already says why the list is empty
    }
    const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, options);

    if (multi) {
        ApplyMultiEvent(req, ev);
        ImGui::Separator();
        DrawMultiButtons(e, ev.Kind == smatchet::dropdown::EventKind::Done && req.Mode == modeBefore);
        return;
    }
    if (ev.Kind == smatchet::dropdown::EventKind::Picked) {
        Proceed(e, std::vector<std::string>{ev.Id});
        ImGui::CloseCurrentPopup(); // the body closes on a pick; a clear may not, and the request is done either way
    } else if (ev.Kind == smatchet::dropdown::EventKind::Cleared) {
        Proceed(e, std::vector<std::string>());
        ImGui::CloseCurrentPopup();
    }
}

void DrawConfirmBody(PopupEnv& e) {
    BulkEditPopupRequest& req = e.Req;
    const smatchet::grid::bulk::BulkSummary summary = smatchet::grid::bulk::Summarize(req.Preview);
    const std::string fieldName = FieldDisplayName(req.Field);
    TrackerField effective; // components name their values from the clicked row's project list
    const TrackerField* shown = &req.Field;
    if (IsComponentsField(req.Field)) {
        effective = EffectiveField(e.App, req);
        shown = &effective;
    }
    ImGui::TextWrapped("%s",
                       SmatchetLocalization::Format("grid.bulk.confirm_body", "Apply to %d rows? %d will be skipped.",
                                                    summary.Remaining, summary.Skipped));
    ImGui::TextWrapped("%s", SmatchetLocalization::Format("grid.bulk.confirm_value", "Set %s to: %s", fieldName.c_str(),
                                                          ValuesLabel(*shown, req.PendingValues).c_str()));
    DrawSkippedRows(req.Preview);
    ImGui::Separator();
    // Enter applies and Esc cancels, once the Enter that picked the value is up.
    const std::string applyLabel = SmatchetLocalization::Label("grid.bulk.apply", "Apply", "bulk_confirm_apply");
    const std::string cancelLabel = SmatchetLocalization::Label("grid.bulk.cancel", "Cancel", "bulk_confirm_cancel");
    smatchet::ui::ConfirmFooterSpec footer;
    footer.PrimaryLabel = applyLabel.c_str();
    footer.CancelLabel = cancelLabel.c_str();
    footer.PrimaryDestructive = req.EmptiesCells;
    const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::ConfirmFooter(req.ConfirmScope, footer);
    if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
        StartBulkFieldEdit(e.App, e.D, req.PaneId, EffectiveField(e.App, req), req.IssueIds, req.PendingValues,
                           req.Mode, e.ReadOnly);
        ImGui::CloseCurrentPopup();
    }
    if (pick != smatchet::dialogkeys::ConfirmPick::None) {
        req.Active = false;
    }
}

void DrawPickStage(PopupEnv& e) {
    BulkEditPopupRequest& req = e.Req;
    if (req.OpenPending) {
        PrepareOpen(e);
    }
    const std::string fieldName = FieldDisplayName(req.Field);
    const std::string title =
        std::string(SmatchetLocalization::Format("grid.bulk.title", "Set %s for %d rows", fieldName.c_str(),
                                                 static_cast<int>(req.Preview.Rows.size()))) +
        kPickSuffix;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 26.0f, 0.0f), ImGuiCond_Appearing);
    bool open = true;
    if (smatchet::ui::BeginDialog(req.Scope, title.c_str(), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        DrawPickBody(e);
        smatchet::ui::EndDialog(req.Scope);
    } else if (!req.OpenPending && !req.ConfirmPending) {
        req.Active = false; // closed with Esc or the X
    }
    // A pick that needs the confirm step closed the picker above; the confirm popup opens on the next draw.
}

void DrawConfirmStage(PopupEnv& e) {
    BulkEditPopupRequest& req = e.Req;
    if (req.ConfirmPending) {
        req.ConfirmPending = false;
        ImGui::OpenPopup(kConfirmId);
    }
    const std::string title =
        std::string(SmatchetLocalization::T("grid.bulk.confirm_title", "Confirm bulk edit")) + kConfirmId;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    bool open = true;
    if (smatchet::ui::BeginDialog(req.ConfirmScope, title.c_str(), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        DrawConfirmBody(e);
        smatchet::ui::EndDialog(req.ConfirmScope);
    } else {
        req.Active = false; // closed with Esc or the X
    }
}

} // namespace

void DrawBulkFieldEditPopup(AppController& app, UiDrawSession& d, GridPane& pane, bool readOnlyMode) {
    BulkEditPopupRequest& req = d.bulkEditPopupRequest;
    if (!req.Active || req.PaneId != pane.id) {
        return;
    }
    PopupEnv env{app, d, pane, req, readOnlyMode};
    if (req.CurrentStage == BulkEditPopupRequest::Stage::Pick) {
        DrawPickStage(env);
    } else {
        DrawConfirmStage(env);
    }
}
