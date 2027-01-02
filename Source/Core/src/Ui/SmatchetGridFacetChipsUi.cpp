// The facet chip row under a grid pane's toolbar (docs/plans/input-ux-w3-filter-without-jql.md S6). Each chip is one
// condition of the pane's own view query: status, assignee, labels and so on. A click opens a value picker, the
// cross removes the chip, and "+ Filter" adds one. A chip never writes the view itself. It computes the new query
// with the pure clause editor of query_facets, through Ui/GridFacetChipsPure.h, and latches it as
// PaneDeferredActionKind::GridFacetApply with the view id and the query it was computed from. The pane host replays
// it after the pane loop (applyGridFacetEdit), as an unsaved edit through applyQueryToPaneView, so the Save /
// Discard strip decides it like a query typed in the search box. The box's own text is never touched, so a title
// search still narrows the rows the chips fetched.
//
// The chips read the pane's OWN view: the focused view only when it is this pane's (the header's
// headerViewIsPanesOwn test), else the pane's resolved-view snapshot; never another pane's view standing in. The
// parse is memoized on the pane (GridPane::facet*), so a steady frame compares a few strings and parses nothing.
// Pickers are built once when they open, from the pane's catalog, its saved roster and its loaded rows, and send no
// request, so they work offline.

#include "SmatchetGridUiSupport.h"

#include "DataFreshnessCue.h"
#include "FilterDropdown.h"
#include "GridPane.h"
#include "RecentSelections.h"
#include "SmatchetImGuiFonts.h"
#include "SmatchetLocalization.h"
#include "SmatchetLocalizedImGui.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "StringUtil.h"
#include "Views.h"
#include "Tracker/QueryFacetClausesPure.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Ui/GridFacetChipsPure.h"
#include "Ui/GridSearchInputClassifier.h"

#include "IconsFontAwesome6.h"
#include "imgui.h"
#include "imgui_internal.h" // SetFocusID

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

namespace qf = query_facets;
namespace gf = smatchet::gridfacets;

constexpr const char* kFacetMenuPopup = "##grid_facet_menu";
constexpr const char* kFacetPickerPopup = "##grid_facet_picker";

// The fields a chip can be on, and their English names; the localization key is "gridfacet.field." + the id in
// lower case.
const char* const kFacetFieldIds[] = {"status",     "assignee",   "labels",   "priority", "issuetype", "component",
                                      "fixVersion", "resolution", "reporter", "project",  "team"};
const char* const kFacetFieldEnglish[] = {"Status",      "Assignee",   "Labels",   "Priority", "Type", "Component",
                                          "Fix version", "Resolution", "Reporter", "Project",  "Team"};
static_assert(sizeof(kFacetFieldIds) == sizeof(kFacetFieldEnglish), "one English name per field id");

const char* FacetFieldLabel(const std::string& fieldId) {
    for (std::size_t i = 0; i < sizeof(kFacetFieldIds) / sizeof(kFacetFieldIds[0]); ++i) {
        if (fieldId == kFacetFieldIds[i]) {
            std::string key = std::string("gridfacet.field.") + kFacetFieldIds[i];
            std::transform(key.begin(), key.end(), key.begin(),
                           [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
            return SmatchetLocalization::T(key.c_str(), kFacetFieldEnglish[i]);
        }
    }
    return fieldId.c_str();
}

// The pane's own view, or null: the loaded view when it is this pane's, else the one its own tracker's bucket holds
// now, so a Save, an applied query or a view switch made while the pane was focused shows here too.
const ViewDefinition* PaneOwnView(const GridFacetPaneSource& src, const GridPane& pane,
                                  const ViewDefinition* activeViewForGrid) {
    return PaneOwnsView(pane, activeViewForGrid) ? activeViewForGrid : src.StoredView(pane);
}

// A chip's value as shown: a Jira account id becomes the person's name from the saved roster, else stays the id.
std::string ChipValueLabel(qf::FacetDialect dialect, const std::string& fieldId, const std::string& value,
                           const std::vector<TrackerUser>& roster) {
    if (dialect == qf::FacetDialect::Jql && gf::IsUserField(fieldId)) {
        for (const TrackerUser& u : roster) {
            if (u.AccountId == value && !u.DisplayName.empty()) {
                return u.DisplayName;
            }
        }
    }
    return value;
}

std::string ChipText(qf::FacetDialect dialect, const qf::FacetClause& c, const std::vector<TrackerUser>& roster) {
    std::vector<std::string> labels;
    labels.reserve(c.Values.size());
    for (const std::string& v : c.Values) {
        labels.push_back(ChipValueLabel(dialect, c.FieldId, v, roster));
    }
    const std::string values =
        gf::JoinChipValues(labels, c.CurrentUser, SmatchetLocalization::T("gridfacet.me_short", "me"));
    return gf::IsNegated(c.Op) ? std::string(SmatchetLocalization::Format("gridfacet.chip_not", "%s is not: %s",
                                                                          FacetFieldLabel(c.FieldId), values.c_str()))
                               : std::string(SmatchetLocalization::Format("gridfacet.chip", "%s: %s",
                                                                          FacetFieldLabel(c.FieldId), values.c_str()));
}

// The tooltip of the read-only chip: the conditions the chips cannot show, then what the tracker will ignore.
std::string OtherConditionsText(const std::string& query, bool hasDialect, qf::FacetDialect dialect,
                                const qf::FacetParse& p) {
    std::string out;
    if (p.Chippable) {
        for (const std::pair<std::size_t, std::size_t>& span : p.OtherSpans) {
            if (span.first < query.size()) {
                if (!out.empty()) {
                    out += '\n';
                }
                out += query.substr(span.first, span.second);
            }
        }
    } else if (gf::HasFilter(query, p)) {
        out = p.OrderByAt == std::string::npos ? query : query.substr(0, p.OrderByAt);
    }
    if (hasDialect && dialect != qf::FacetDialect::Jql) {
        const std::string note = qf::IgnoredClauseNote(query, dialect);
        if (!note.empty()) {
            out += "\n\n";
            out += SmatchetLocalization::Format("gridfacet.ignored", "This tracker will ignore part of the query: %s",
                                                note.c_str());
        }
    }
    return out;
}

// The read-only chip's text: "Custom query" for a query the chips cannot read, else how many conditions it holds.
std::string OtherConditionsLabel(const qf::FacetParse& p) {
    if (p.FixedIssues) {
        return SmatchetLocalization::T("gridfacet.fixed_issues", "Fixed list of issues");
    }
    if (!p.Chippable) {
        return SmatchetLocalization::T("gridfacet.custom_query", "Custom query");
    }
    if (p.OtherSpans.size() == 1) {
        return SmatchetLocalization::T("gridfacet.one_more", "1 more condition");
    }
    if (!p.OtherSpans.empty()) {
        return SmatchetLocalization::Format("gridfacet.n_more", "%d more conditions",
                                            static_cast<int>(p.OtherSpans.size()));
    }
    return SmatchetLocalization::T("gridfacet.ignored_short", "Partly ignored");
}

// Re-reads the pane's view query only when the view, its query, the pane's backend, the roster or the language changed.
void RefreshFacetMemo(const GridFacetPaneSource& src, GridPane& pane, const ViewDefinition& view, bool hasDialect,
                      qf::FacetDialect dialect) {
    const std::vector<TrackerUser>& roster = src.Roster(pane.id);
    const std::uint64_t languageGeneration = SmatchetLocalization::LanguageGeneration();
    if (pane.facetParsed && pane.facetViewId == view.Id && pane.facetSource == view.Jql &&
        pane.facetBackend == pane.backendKey && pane.facetRosterSize == roster.size() &&
        pane.facetLanguageGeneration == languageGeneration) {
        return;
    }
    pane.facetParsed = true;
    pane.facetLanguageGeneration = languageGeneration;
    pane.facetViewId = view.Id;
    pane.facetSource = view.Jql;
    pane.facetBackend = pane.backendKey;
    pane.facetRosterSize = roster.size();
    pane.facetParse =
        hasDialect ? qf::ParseFacetClauses(view.Jql, dialect, qf::FacetFieldIds(dialect)) : qf::FacetParse();
    pane.facetChipText.clear();
    for (const qf::FacetClause& c : pane.facetParse.Clauses) {
        pane.facetChipText.push_back(ChipText(dialect, c, roster) + "###facet_chip");
    }
    pane.facetOtherText =
        hasDialect ? OtherConditionsText(view.Jql, hasDialect, dialect, pane.facetParse) : std::string();
    pane.facetOtherLabel = OtherConditionsLabel(pane.facetParse) + "###facet_other";
}

void LatchFacetApply(UiDrawSession& d, const GridPane& pane, const std::string& newQuery, const std::string& source,
                     const std::string& viewId) {
    if (newQuery == source) {
        return;
    }
    d.paneDeferredActionPaneId = pane.id;
    d.paneDeferredActionKind = UiDrawSession::PaneDeferredActionKind::GridFacetApply;
    d.paneDeferredSearchText = newQuery;
    d.paneDeferredFacetSource = source;
    d.paneDeferredFacetViewId = viewId;
    d.paneDeferredWaitFrames = 0;
}

const TrackerField* FindCatalogField(const std::vector<TrackerField>* fields, const std::string& fieldId) {
    if (fields == nullptr) {
        return nullptr;
    }
    const std::string rowKey = gf::RowFieldKey(fieldId);
    for (const TrackerField& f : *fields) {
        if (f.Id == fieldId || f.Id == rowKey || EqualsIgnoreCaseAscii(f.Name, fieldId)) {
            return &f;
        }
    }
    return nullptr;
}

// The values a non-person field's picker lists: the field's fixed names, the pane's catalog, then the loaded rows.
std::vector<std::string> CandidateValues(const GridFacetPaneSource& src, const GridPane& pane, qf::FacetDialect dialect,
                                         const std::string& fieldId) {
    std::vector<std::string> out = gf::FixedPickerValues(dialect, fieldId);
    // One set for the whole scan: a pane with many loaded rows dedupes each value in O(1), not against `out`.
    std::unordered_set<std::string> seen(out.begin(), out.end());
    const std::shared_ptr<const std::vector<TrackerField>> catalog = src.Catalog(pane.id);
    if (const TrackerField* f = FindCatalogField(catalog.get(), fieldId)) {
        for (const TrackerFieldOption& o : f->AllowedValueOptions) {
            gf::AppendWholeValue(o.Value, out, seen);
        }
        for (const std::string& v : f->AllowedValues) {
            gf::AppendWholeValue(v, out, seen);
        }
    }
    if (pane.ticketsSnapshot) {
        const std::string rowKey = gf::RowFieldKey(fieldId);
        const bool joined = gf::RowCellIsJoinedList(fieldId);
        // Only a catalog name with a comma in it needs the longest-known-value reading of a joined cell.
        const bool commaNames =
            std::any_of(out.begin(), out.end(), [](const std::string& v) { return v.find(',') != std::string::npos; });
        for (const CachedTicket& t : *pane.ticketsSnapshot) {
            const std::string& cell = t.GetFieldValueRef(rowKey);
            if (joined && commaNames) {
                gf::AppendJoinedCell(cell, out, seen);
            } else if (joined) {
                gf::AppendCellValues(cell, out, seen);
            } else {
                gf::AppendWholeValue(cell, out, seen);
            }
        }
    }
    return out;
}

// The people a GitHub or Linear pane knows besides its saved roster, which neither tracker fills: the catalog's
// assignee options (a Linear team's members), then the people named in the loaded rows, then those an earlier picker
// listed (`remembered`, which this call brings up to date).
std::vector<std::string> PeopleFromCatalogAndRows(const GridFacetPaneSource& src, const GridPane& pane,
                                                  qf::FacetDialect dialect, const std::string& fieldId,
                                                  std::vector<std::string>& remembered) {
    static const std::string kCommitAuthorKey = "commit.author_name";
    constexpr std::size_t kMaxRemembered = 500;
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;
    const std::shared_ptr<const std::vector<TrackerField>> catalog = src.Catalog(pane.id);
    if (const TrackerField* f = FindCatalogField(catalog.get(), "assignee")) {
        for (const TrackerFieldOption& o : f->AllowedValueOptions) {
            gf::AppendWholeValue(o.Value, out, seen);
        }
    }
    if (pane.ticketsSnapshot) {
        const std::string rowKey = gf::PersonRowKey(dialect, fieldId);
        for (const CachedTicket& t : *pane.ticketsSnapshot) {
            const std::string& person = t.GetFieldValueRef(rowKey);
            if (gf::PersonFromRowUsable(dialect, person, t.GetFieldValueRef(kCommitAuthorKey))) {
                gf::AppendWholeValue(person, out, seen);
            }
        }
    }
    for (const std::string& person : remembered) {
        gf::AppendWholeValue(person, out, seen);
    }
    remembered.assign(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(std::min(out.size(), kMaxRemembered)));
    return out;
}

void AddPickerOption(UiDrawSession::GridFacetPicker& pk, qf::FacetDialect dialect, const std::string& id,
                     const std::string& label, const std::vector<std::string>& current) {
    if (std::find(pk.Ids.begin(), pk.Ids.end(), id) != pk.Ids.end()) {
        return;
    }
    const bool checked = std::find(current.begin(), current.end(), id) != current.end();
    std::string reason;
    if (id != gf::kCurrentUserValue && !qf::ValueSupported(dialect, id, pk.Multi)) {
        reason = SmatchetLocalization::T("gridfacet.value_unsupported",
                                         "This tracker cannot read this value in a filter (a double quote, or a "
                                         "comma in a list)");
    } else if (!checked && !gf::PickerValueWritable(dialect, pk.FieldId, id)) {
        return; // the tracker would not apply it as written
    }
    pk.Ids.push_back(id);
    pk.Labels.push_back(label);
    pk.Reasons.push_back(reason);
    pk.Checked.push_back(checked ? 1 : 0);
}

// Opens the picker for chip `chipIndex` (or a new condition on `fieldId` when it is negative), built once from the
// pane's own lists. Nothing here sends a request.
void BuildFacetPicker(const GridFacetPaneSource& src, UiDrawSession& d, const GridPane& pane,
                      const ViewDefinition& view, qf::FacetDialect dialect, int chipIndex, const std::string& fieldId) {
    UiDrawSession::GridFacetPicker& pk = d.gridFacetPicker;
    pk = UiDrawSession::GridFacetPicker();
    pk.Open = true;
    pk.PaneId = pane.id;
    pk.ChipIndex = chipIndex;
    pk.FieldId = fieldId;
    pk.Dialect = static_cast<int>(dialect);
    pk.Source = view.Jql;
    pk.ViewId = view.Id;
    pk.Multi = gf::PickerIsMulti(dialect, fieldId);
    pk.RecentsScope = smatchet::recents::MakeScopeKey(src.CacheBackendKey(pane.id), fieldId);
    pk.Title = FacetFieldLabel(fieldId);
    std::vector<std::string> current;
    if (chipIndex >= 0 && static_cast<std::size_t>(chipIndex) < pane.facetParse.Clauses.size()) {
        const qf::FacetClause& chip = pane.facetParse.Clauses[static_cast<std::size_t>(chipIndex)];
        pk.Negated = gf::IsNegated(chip.Op);
        current = chip.Values;
        if (chip.CurrentUser) {
            current.insert(current.begin(), gf::kCurrentUserValue);
        }
        pk.Original = current;
    }
    if (gf::IsUserField(fieldId)) {
        AddPickerOption(pk, dialect, gf::kCurrentUserValue,
                        SmatchetLocalization::T("gridfacet.me", "Me (the signed-in user)"), current);
        for (const TrackerUser& u : src.Roster(pane.id)) {
            const std::string value = gf::UserQueryValue(dialect, u.AccountId, u.DisplayName);
            if (u.Active && !value.empty()) {
                AddPickerOption(pk, dialect, value, u.DisplayName.empty() ? value : u.DisplayName, current);
            }
        }
        if (dialect != qf::FacetDialect::Jql) { // a Jira row holds a name, and its clause needs the account id
            std::vector<std::string>& remembered =
                d.gridFacetPeopleSeen[src.CacheBackendKey(pane.id) + "|" + gf::PersonRowKey(dialect, fieldId)];
            for (const std::string& v : PeopleFromCatalogAndRows(src, pane, dialect, fieldId, remembered)) {
                AddPickerOption(pk, dialect, v, v, current);
            }
        }
        pk.NoPeople = pk.Ids.size() <= 1; // only "Me"
    } else {
        for (const std::string& v : CandidateValues(src, pane, dialect, fieldId)) {
            AddPickerOption(pk, dialect, v, v, current);
        }
    }
    // A value the chip holds stays listed (ticked) even when no list names it, so editing never drops it unseen.
    for (const std::string& v : current) {
        AddPickerOption(pk, dialect, v, ChipValueLabel(dialect, fieldId, v, src.Roster(pane.id)), current);
    }
}

// The query the picker's choice writes, read against the query it was built from (never the live memo: its spans
// may belong to a newer query), latched for the host.
void ApplyFacetPicker(UiDrawSession& d, const GridPane& pane, std::vector<std::string> picked) {
    const UiDrawSession::GridFacetPicker& pk = d.gridFacetPicker;
    // The chip's own values keep their order, new picks follow: re-ticking a value never reorders an IN list, and
    // ending on the values the chip already held writes nothing (no unsaved edit for no change).
    std::vector<std::string> ordered;
    for (const std::string& v : pk.Original) {
        if (std::find(picked.begin(), picked.end(), v) != picked.end()) {
            ordered.push_back(v);
        }
    }
    if (pk.ChipIndex >= 0 && ordered.size() == pk.Original.size() && ordered.size() == picked.size()) {
        return;
    }
    for (const std::string& v : picked) {
        if (std::find(ordered.begin(), ordered.end(), v) == ordered.end()) {
            ordered.push_back(v);
        }
    }
    picked.swap(ordered);
    const qf::FacetDialect dialect = static_cast<qf::FacetDialect>(pk.Dialect);
    const qf::FacetParse parse = qf::ParseFacetClauses(pk.Source, dialect, qf::FacetFieldIds(dialect));
    const qf::FacetClause clause = gf::ClauseForPick(pk.FieldId, pk.Negated, picked);
    LatchFacetApply(d, pane, gf::QueryAfterPick(pk.Source, dialect, parse, pk.ChipIndex, clause), pk.Source, pk.ViewId);
}

void DrawFacetPicker(const GridFacetPaneSource& src, UiDrawSession& d, const GridPane& pane) {
    UiDrawSession::GridFacetPicker& pk = d.gridFacetPicker;
    const bool mine = pk.Open && pk.PaneId == pane.id;
    if (!ImGui::BeginPopup(kFacetPickerPopup)) {
        if (mine) {
            // Closed this frame (a click away, Esc, Enter): a tick-box list applies what it holds now.
            if (pk.Multi && pk.Dirty) {
                std::vector<std::string> picked;
                for (std::size_t i = 0; i < pk.Ids.size(); ++i) {
                    if (pk.Checked[i] != 0) {
                        picked.push_back(pk.Ids[i]);
                    }
                }
                ApplyFacetPicker(d, pane, picked);
            }
            pk.Open = false;
        }
        return;
    }
    if (!mine) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    ImGui::TextDisabled("%s", pk.Title.c_str());
    const bool offline = src.TrackerOffline();
    if (offline) {
        DataFreshnessCue::Draw(smatchet::offline::DataFreshness::CachedOffline);
    }
    if (pk.NoPeople) {
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::T("gridfacet.no_people", "No other people are known for this pane yet."));
    }
    std::vector<smatchet::dropdown::Item> items(pk.Ids.size());
    for (std::size_t i = 0; i < pk.Ids.size(); ++i) {
        items[i].Id = pk.Ids[i].c_str();
        items[i].Label = pk.Labels[i].c_str();
        items[i].Checked = pk.Checked[i] != 0;
        items[i].Disabled = !pk.Reasons[i].empty();
        items[i].Tooltip = pk.Reasons[i].empty() ? nullptr : pk.Reasons[i].c_str();
    }
    smatchet::dropdown::Options opts =
        pk.Multi ? smatchet::dropdown::TickBoxes(pk.RecentsScope,
                                                 SmatchetLocalization::T("gridfacet.clear_all", "Clear all"))
                 : smatchet::dropdown::SingleSelect(pk.RecentsScope);
    if (offline) {
        opts.EmptyText =
            SmatchetLocalization::T("gridfacet.no_saved_values", "No saved values while the tracker is offline.");
    }
    const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, opts);
    if (ev.Kind == smatchet::dropdown::EventKind::Picked && ev.ItemIndex >= 0 &&
        static_cast<std::size_t>(ev.ItemIndex) < pk.Ids.size()) {
        const std::size_t i = static_cast<std::size_t>(ev.ItemIndex);
        if (pk.Multi) {
            pk.Checked[i] = pk.Checked[i] != 0 ? 0 : 1;
            pk.Dirty = true;
        } else {
            ApplyFacetPicker(d, pane, std::vector<std::string>(1, pk.Ids[i]));
            pk.Open = false; // a single pick closes the popup
        }
    } else if (ev.Kind == smatchet::dropdown::EventKind::Cleared && pk.Multi) {
        std::fill(pk.Checked.begin(), pk.Checked.end(), static_cast<char>(0));
        pk.Dirty = true;
    }
    ImGui::EndPopup();
}

const char* MenuBlockReason(gf::FacetMenuBlock block) {
    switch (block) {
    case gf::FacetMenuBlock::NoDialect:
        return SmatchetLocalization::T("gridfacet.block.plane",
                                       "A Plane view query filters by issue key only, so it takes no filter "
                                       "conditions.");
    case gf::FacetMenuBlock::NoView:
        return SmatchetLocalization::T("gridfacet.block.no_view", "This pane's view is not loaded yet.");
    case gf::FacetMenuBlock::FixedIssues:
        return SmatchetLocalization::T("gridfacet.block.fixed_issues",
                                       "This view lists fixed issues, so it takes no filter conditions.");
    case gf::FacetMenuBlock::NotChippableSubset:
        return SmatchetLocalization::T("gridfacet.block.custom",
                                       "This tracker would drop the parentheses a new condition needs around this "
                                       "query. Edit it in the search box.");
    case gf::FacetMenuBlock::None:
        break;
    }
    return "";
}

// The "+ Filter" menu: one row per field the pane's tracker can filter by. Returns the field picked this frame and
// sets `chipIndex` to the chip it opens (-1 = a new condition), or returns empty.
std::string DrawFacetMenu(const GridPane& pane, qf::FacetDialect dialect, int& chipIndex) {
    std::string picked;
    if (!ImGui::BeginPopup(kFacetMenuPopup)) {
        return picked;
    }
    for (const std::string& fieldId : qf::FacetFieldIds(dialect)) {
        const gf::FacetAddPlan plan = gf::PlanFacetAdd(pane.facetParse, dialect, fieldId);
        const bool locked = plan.Kind == gf::FacetAddKind::Locked;
        ImGui::BeginDisabled(locked);
        if (ImGui::Selectable((std::string(FacetFieldLabel(fieldId)) + "###" + fieldId).c_str())) {
            picked = fieldId;
            chipIndex = plan.Kind == gf::FacetAddKind::EditChip ? plan.ChipIndex : -1;
        }
        ImGui::EndDisabled();
        if (locked && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            SmatchetLocalizedImGui::SetTooltip(
                "%s", SmatchetLocalization::T("gridfacet.locked", "This query already has a condition on this field "
                                                                  "that the chips cannot edit"));
        }
    }
    ImGui::EndPopup();
    return picked;
}

// Remembers that chip `chip` was removed, so TakeFocusAfterRemoval can hand the focus on.
void NoteFacetRemoval(GridPane& pane, int chip) {
    constexpr int kFramesToWait = 30; // the query changes on the next frame; a refused edit leaves the chip there
    GridPane::FacetRemoval& r = pane.facetRemoval;
    r = GridPane::FacetRemoval();
    r.WaitUntilFrame = ImGui::GetFrameCount() + kFramesToWait;
    r.ChipIndex = chip;
    r.ChipsBefore = pane.facetChipText.size();
    r.ViewId = pane.viewId;
    r.ActiveIssueId = pane.gridState.ActiveIssueId;
    r.ActiveFieldId = pane.gridState.ActiveFieldId;
}

// Forgets the removal once its wait is over, or the user picked another cell or view. Before the chips are drawn.
void ExpireFacetRemoval(GridPane& pane) {
    GridPane::FacetRemoval& r = pane.facetRemoval;
    if (r.WaitUntilFrame < 0 && !r.OnAddButton) {
        return;
    }
    const bool movedOn = r.ViewId != pane.viewId || r.ActiveIssueId != pane.gridState.ActiveIssueId ||
                         r.ActiveFieldId != pane.gridState.ActiveFieldId;
    if (movedOn || (!r.OnAddButton && ImGui::GetFrameCount() > r.WaitUntilFrame)) {
        r = GridPane::FacetRemoval();
    }
}

// After the item that may take the focus over was drawn: focuses it when it is the one. `chip`: the item's chip index,
// -1 for the "+ Filter" button.
void TakeFocusAfterRemoval(GridPane& pane, int chip) {
    GridPane::FacetRemoval& r = pane.facetRemoval;
    const int chips = static_cast<int>(pane.facetChipText.size());
    if (r.WaitUntilFrame < 0 || pane.facetChipText.size() >= r.ChipsBefore ||
        chip != std::min(r.ChipIndex, chips - 1)) {
        return;
    }
    r.WaitUntilFrame = -1;
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        return; // the user went to another window meanwhile
    }
    ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
    r.OnAddButton = chip < 0;
}

// Keeps Delete from the grid while the focus is on its way, and while the "+ Filter" button it ended on has it. Right
// after that button.
void KeepDeleteAfterRemoval(GridPane& pane) {
    GridPane::FacetRemoval& r = pane.facetRemoval;
    r.OnAddButton = r.OnAddButton && ImGui::IsItemFocused();
    if (r.WaitUntilFrame >= 0 || r.OnAddButton) {
        pane.gridState.DeleteKeyElsewhere = true;
    }
}

// The chip row's small buttons. On the phone they are as high as the chip beside them, for a finger.
bool ChipRowButton(const char* label, bool phone) { return phone ? ImGui::Button(label) : ImGui::SmallButton(label); }

// One chip with its remove cross. Returns true when the chip asked to remove itself (the cross, or Delete while either
// has keyboard focus); sets `open` when it was clicked.
bool DrawFacetChip(GridPane& pane, std::size_t i, const std::string& query, bool phone, bool& open) {
    const std::string& text = pane.facetChipText[i];
    const qf::FacetClause& c = pane.facetParse.Clauses[i];
    ImGui::PushID(static_cast<int>(i));
    open = ImGui::Button(text.c_str());
    if (ImGui::IsItemHovered() && c.At < query.size()) {
        SmatchetLocalizedImGui::SetTooltip("%s", query.substr(c.At, c.Len).c_str());
    }
    TakeFocusAfterRemoval(pane, static_cast<int>(i));
    bool focused = ImGui::IsItemFocused();
    ImGui::SameLine(0.0f, 2.0f);
    const char* cross = SmatchetAreFaIconsLoaded() ? ICON_FA_XMARK "###facet_remove" : "x###facet_remove";
    const bool crossClicked = ChipRowButton(cross, phone);
    focused = focused || ImGui::IsItemFocused();
    if (focused) {
        pane.gridState.DeleteKeyElsewhere = true; // Delete removes this chip, not the grid's cells
    }
    const bool remove = crossClicked || (focused && ImGui::IsKeyPressed(ImGuiKey_Delete, false));
    if (ImGui::IsItemHovered()) {
        SmatchetLocalizedImGui::SetTooltip(
            "%s",
            smatchet::ui::KeyNamedText(SmatchetLocalization::T("gridfacet.remove", "Remove this condition (Delete)"))
                .c_str());
    }
    ImGui::PopID();
    return remove;
}

// The read-only chip for what the chips cannot edit: "N more conditions", or "Custom query" for a query they cannot
// read at all. Its tooltip holds the text, and what a GitHub or Linear pane will ignore.
void DrawOtherConditionsChip(const GridPane& pane) {
    if (pane.facetOtherText.empty()) {
        return;
    }
    ImGui::BeginDisabled();
    ImGui::Button(pane.facetOtherLabel.c_str());
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        SmatchetLocalizedImGui::SetTooltip("%s", pane.facetOtherText.c_str());
    }
    ImGui::SameLine();
}

} // namespace

void DrawGridFacetChips(const GridFacetPaneSource& src, UiDrawSession& d, GridPane& pane,
                        const ViewDefinition* activeViewForGrid) {
    qf::FacetDialect dialect = qf::FacetDialect::Jql;
    const bool hasDialect =
        gf::DialectForBackend(smatchet::gridsearch::GridSearchBackendFromKey(pane.backendKey), dialect);
    const ViewDefinition* view = PaneOwnView(src, pane, activeViewForGrid);
    pane.facetFromLiveView = view != nullptr && view == activeViewForGrid;
    if (view != nullptr) {
        RefreshFacetMemo(src, pane, *view, hasDialect, dialect);
    }
    static const qf::FacetParse kNoParse;
    static const std::string kNoQuery;
    const std::string& query = view != nullptr ? view->Jql : kNoQuery;
    const qf::FacetParse& parse = view != nullptr ? pane.facetParse : kNoParse;
    const gf::FacetMenuBlock block = gf::MenuBlockFor(hasDialect, view != nullptr, dialect, parse, query);

    const bool phone = d.effectiveUiMode == EffectiveUiMode::Mobile;

    ImGui::PushID("facet_row");
    int removeChip = -1;
    int openChip = -1;
    ExpireFacetRemoval(pane);
    if (view != nullptr && hasDialect) {
        for (std::size_t i = 0; i < pane.facetChipText.size() && i < parse.Clauses.size(); ++i) {
            bool open = false;
            if (DrawFacetChip(pane, i, query, phone, open)) {
                removeChip = static_cast<int>(i);
            }
            if (open) {
                openChip = static_cast<int>(i);
            }
            ImGui::SameLine();
        }
        DrawOtherConditionsChip(pane);
    }

    ImGui::BeginDisabled(block != gf::FacetMenuBlock::None);
    // A stable id under the localized label: tests and the command find the button in every language.
    const std::string addLabel = std::string(SmatchetLocalization::T("gridfacet.add", "+ Filter")) + "###facet_add";
    const bool menuClicked = ChipRowButton(addLabel.c_str(), phone);
    ImGui::EndDisabled();
    TakeFocusAfterRemoval(pane, -1);
    KeepDeleteAfterRemoval(pane);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        SmatchetLocalizedImGui::SetTooltip(
            "%s", block == gf::FacetMenuBlock::None
                      ? SmatchetLocalization::T("gridfacet.add_tooltip", "Add a condition to this view's query")
                      : MenuBlockReason(block));
    }
    if (pane.gridFacetMenuFramesLeft > 0) {
        // grid.search.add_filter: open the menu once this pane can; the request expires after a few frames.
        --pane.gridFacetMenuFramesLeft;
        if (block == gf::FacetMenuBlock::None) {
            pane.gridFacetMenuFramesLeft = 0;
            ImGui::OpenPopup(kFacetMenuPopup);
        }
    }
    if (menuClicked && block == gf::FacetMenuBlock::None) {
        ImGui::OpenPopup(kFacetMenuPopup);
    }

    // The open picker's close is read first, so a tick-box list closed by this frame's click is applied before a
    // click on another chip or menu row replaces it.
    DrawFacetPicker(src, d, pane);
    std::string pickField;
    int pickChip = -1;
    if (view != nullptr && hasDialect) {
        pickField = DrawFacetMenu(pane, dialect, pickChip);
        if (openChip >= 0) {
            pickField = parse.Clauses[static_cast<std::size_t>(openChip)].FieldId;
            pickChip = openChip;
        }
        if (!pickField.empty()) {
            BuildFacetPicker(src, d, pane, *view, dialect, pickChip, pickField);
            ImGui::OpenPopup(kFacetPickerPopup);
        }
        if (removeChip >= 0) {
            NoteFacetRemoval(pane, removeChip);
            LatchFacetApply(d, pane, gf::QueryWithoutChip(query, parse, removeChip), query, view->Id);
        }
    }
    ImGui::PopID();
}
