#pragma once

// The decisions behind a grid pane's facet chips (docs/plans/input-ux-w3-filter-without-jql.md S6): which dialect a
// pane's view query is written in, why "+ Filter" may not add a condition, what a pick from "+ Filter" does, and the
// query a picker's choice writes. The clause editing itself is query_facets (Tracker/QueryFacetClausesPure.h). Pure
// and header-only: no ImGui, no I/O. SmatchetGridFacetChipsUi.cpp draws the chips.

#include "Tracker/QueryFacetClausesPure.h"
#include "Ui/GridSearchInputClassifier.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace smatchet {
namespace gridfacets {

/// The value a picker lists for "the signed-in user"; it writes currentUser().
constexpr const char* kCurrentUserValue = "currentUser()";

/// The dialect a pane's view query is written in. False for Plane: a Plane view query filters by key only.
inline bool DialectForBackend(gridsearch::GridSearchBackend b, query_facets::FacetDialect& out) {
    switch (b) {
    case gridsearch::GridSearchBackend::Jira:
        out = query_facets::FacetDialect::Jql;
        return true;
    case gridsearch::GridSearchBackend::GitHub:
        out = query_facets::FacetDialect::GitHubSubset;
        return true;
    case gridsearch::GridSearchBackend::Linear:
        out = query_facets::FacetDialect::LinearSubset;
        return true;
    case gridsearch::GridSearchBackend::Plane:
        break;
    }
    return false;
}

/// Why "+ Filter" cannot add a condition to the pane's view query.
enum class FacetMenuBlock : unsigned char {
    None,
    NoDialect,          ///< a Plane pane: its view query filters by key only
    NoView,             ///< the pane's own view is not loaded
    FixedIssues,        ///< GitHub or Linear, a view that lists its issues: with a condition it would be refused
    NotChippableSubset, ///< GitHub or Linear, a query the chips cannot read: a wrap would drop its parentheses
};

/// True when `query` holds a filter, not only an ORDER BY tail or spaces.
inline bool HasFilter(const std::string& query, const query_facets::FacetParse& p) {
    const std::size_t end = p.OrderByAt == std::string::npos ? query.size() : std::min(p.OrderByAt, query.size());
    for (std::size_t i = 0; i < end; ++i) {
        if (query[i] != ' ' && query[i] != '\t' && query[i] != '\r' && query[i] != '\n') {
            return true;
        }
    }
    return false;
}

inline FacetMenuBlock MenuBlockFor(bool hasDialect, bool hasView, query_facets::FacetDialect d,
                                   const query_facets::FacetParse& p, const std::string& query) {
    if (!hasDialect) {
        return FacetMenuBlock::NoDialect;
    }
    if (!hasView) {
        return FacetMenuBlock::NoView;
    }
    if (p.FixedIssues) {
        return FacetMenuBlock::FixedIssues;
    }
    if (d != query_facets::FacetDialect::Jql && !p.Chippable && HasFilter(query, p)) {
        return FacetMenuBlock::NotChippableSubset;
    }
    return FacetMenuBlock::None;
}

/// What picking a field in "+ Filter" does.
enum class FacetAddKind : unsigned char {
    AddNew,   ///< open a picker for a new condition
    EditChip, ///< open the picker of the field's chip that is there (ChipIndex)
    Locked,   ///< refused: a clause the chips cannot edit already names the field (GitHub or Linear)
};
struct FacetAddPlan {
    FacetAddKind Kind = FacetAddKind::AddNew;
    int ChipIndex = -1;
};

/// A field that does not repeat in this dialect, and already has a chip with any operator, opens that chip, so
/// "+ Filter" never writes a second clause on it. A field a non-chip clause names is locked.
inline FacetAddPlan PlanFacetAdd(const query_facets::FacetParse& p, query_facets::FacetDialect d,
                                 const std::string& fieldId) {
    FacetAddPlan plan;
    if (std::find(p.LockedFieldIds.begin(), p.LockedFieldIds.end(), fieldId) != p.LockedFieldIds.end()) {
        plan.Kind = FacetAddKind::Locked;
        return plan;
    }
    if (query_facets::FieldRepeats(d, fieldId)) {
        return plan;
    }
    for (std::size_t i = 0; i < p.Clauses.size(); ++i) {
        if (p.Clauses[i].FieldId == fieldId) {
            plan.Kind = FacetAddKind::EditChip;
            plan.ChipIndex = static_cast<int>(i);
            return plan;
        }
    }
    return plan;
}

/// True when the field's picker ticks several values (an IN list); false for a single pick (every GitHub field).
inline bool PickerIsMulti(query_facets::FacetDialect d, const std::string& fieldId) {
    return query_facets::DialectSupports(d, fieldId, query_facets::FacetOp::In, 2);
}

/// The clause a picker writes for the values it holds: one value is `=`, several are IN, and a chip that was
/// negated (`!=`, NOT IN) stays negated. kCurrentUserValue among `picked` writes currentUser().
inline query_facets::FacetClause ClauseForPick(const std::string& fieldId, bool negated,
                                               const std::vector<std::string>& picked) {
    query_facets::FacetClause c;
    c.FieldId = fieldId;
    for (const std::string& v : picked) {
        if (v == kCurrentUserValue) {
            c.CurrentUser = true;
        } else {
            c.Values.push_back(v);
        }
    }
    const std::size_t count = c.Values.size() + (c.CurrentUser ? 1u : 0u);
    if (count > 1) {
        c.Op = negated ? query_facets::FacetOp::NotIn : query_facets::FacetOp::In;
    } else {
        c.Op = negated ? query_facets::FacetOp::NotEq : query_facets::FacetOp::Eq;
    }
    return c;
}

/// True for a chip's `!=` or NOT IN.
inline bool IsNegated(query_facets::FacetOp op) {
    return op == query_facets::FacetOp::NotEq || op == query_facets::FacetOp::NotIn;
}

/// The query after a picker closes. A pick on chip `chipIndex` rewrites that clause and no other, and an empty pick
/// removes it; a pick from "+ Filter" (`chipIndex` < 0) adds a clause, and an empty pick leaves the query. The query
/// comes back unchanged for a chip index out of range or a clause the dialect cannot write.
inline std::string QueryAfterPick(const std::string& query, query_facets::FacetDialect d,
                                  const query_facets::FacetParse& p, int chipIndex,
                                  const query_facets::FacetClause& picked) {
    const bool empty = picked.Values.empty() && !picked.CurrentUser;
    if (chipIndex < 0) {
        return empty ? query : query_facets::AddFacetClause(query, d, picked);
    }
    if (static_cast<std::size_t>(chipIndex) >= p.Clauses.size()) {
        return query;
    }
    const query_facets::FacetClause& chip = p.Clauses[static_cast<std::size_t>(chipIndex)];
    if (empty) {
        return query_facets::RemoveFacetClause(query, chip.At, chip.Len);
    }
    return query_facets::ReplaceFacetClause(query, d, chip.At, chip.Len, picked);
}

/// The query without chip `chipIndex`; unchanged for an index out of range.
inline std::string QueryWithoutChip(const std::string& query, const query_facets::FacetParse& p, int chipIndex) {
    if (chipIndex < 0 || static_cast<std::size_t>(chipIndex) >= p.Clauses.size()) {
        return query;
    }
    const query_facets::FacetClause& chip = p.Clauses[static_cast<std::size_t>(chipIndex)];
    return query_facets::RemoveFacetClause(query, chip.At, chip.Len);
}

/// True when the dialect writes `value` on `fieldId` as the one value of a clause and its tracker applies it whole
/// (a GitHub status other than Open or Closed, or a Linear priority name it does not know, is not written). A picker
/// lists only such values; ValueSupported decides which of them it draws disabled.
inline bool PickerValueWritable(query_facets::FacetDialect d, const std::string& fieldId, const std::string& value) {
    query_facets::FacetClause c;
    c.FieldId = fieldId;
    if (value == kCurrentUserValue) {
        c.CurrentUser = true;
    } else {
        c.Values.push_back(value);
    }
    return !query_facets::AddFacetClause(std::string(), d, c).empty();
}

/// Values a field takes whatever the catalog says: a GitHub status is Open or Closed, a Linear priority one of
/// its five names. Empty for every other field.
inline const std::vector<std::string>& FixedPickerValues(query_facets::FacetDialect d, const std::string& fieldId) {
    static const std::vector<std::string> kNone;
    static const std::vector<std::string> kGitHubStatus = {"Open", "Closed"};
    static const std::vector<std::string> kLinearPriority = {"Urgent", "High", "Medium", "Low", "No priority"};
    if (d == query_facets::FacetDialect::GitHubSubset && fieldId == "status") {
        return kGitHubStatus;
    }
    if (d == query_facets::FacetDialect::LinearSubset && fieldId == "priority") {
        return kLinearPriority;
    }
    return kNone;
}

/// True for a field whose values are people, picked from the pane's saved roster.
inline bool IsUserField(const std::string& fieldId) { return fieldId == "assignee" || fieldId == "reporter"; }

/// The value a person is written as: a Jira account id, a GitHub login (the roster's id), a Linear name.
inline std::string UserQueryValue(query_facets::FacetDialect d, const std::string& accountId,
                                  const std::string& displayName) {
    if (d == query_facets::FacetDialect::LinearSubset || accountId.empty()) {
        return displayName;
    }
    return accountId;
}

/// The key a loaded row stores a facet field's text under, where it differs from the facet id (Jira's clause
/// names `component` and `fixVersion` are the row fields `components` and `fixVersions`).
inline std::string RowFieldKey(const std::string& fieldId) {
    if (fieldId == "component") {
        return "components";
    }
    if (fieldId == "fixVersion") {
        return "fixVersions";
    }
    return fieldId;
}

/// The row field that names the person of user field `fieldId`: a Linear row keeps the issue's creator, which the
/// `reporter` condition filters by, under `author`.
inline std::string PersonRowKey(query_facets::FacetDialect d, const std::string& fieldId) {
    return d == query_facets::FacetDialect::LinearSubset && fieldId == "reporter" ? std::string("author") : fieldId;
}

/// Whether a person named in a loaded row can be written as a condition's value. A GitHub login has no space; a commit
/// row whose author has no account holds the plain git name (`commitAuthorName`, empty on every other row), which no
/// GitHub search finds.
inline bool PersonFromRowUsable(query_facets::FacetDialect d, const std::string& value,
                                const std::string& commitAuthorName) {
    return d != query_facets::FacetDialect::GitHubSubset ||
           (value.find(' ') == std::string::npos && (commitAuthorName.empty() || value != commitAuthorName));
}

/// Appends `value` to `out` as one value, once, whatever it holds (a person's name or a catalog option's name may
/// have a comma in it). `seen` is as in AppendCellValues.
inline void AppendWholeValue(const std::string& value, std::vector<std::string>& out,
                             std::unordered_set<std::string>& seen) {
    if (!value.empty() && seen.insert(value).second) {
        out.push_back(value);
    }
}

/// Appends each comma-separated, trimmed part of a row's cell text to `out` once (a labels cell holds several).
/// `seen` holds every value already in `out`; it is kept by the caller so a scan over many rows stays O(1) per value.
inline void AppendCellValues(const std::string& cell, std::vector<std::string>& out,
                             std::unordered_set<std::string>& seen) {
    std::size_t start = 0;
    while (start <= cell.size()) {
        std::size_t end = cell.find(',', start);
        if (end == std::string::npos) {
            end = cell.size();
        }
        std::size_t a = start;
        std::size_t b = end;
        while (a < b && (cell[a] == ' ' || cell[a] == '\t')) {
            ++a;
        }
        while (b > a && (cell[b - 1] == ' ' || cell[b - 1] == '\t')) {
            --b;
        }
        if (b > a) {
            std::string v = cell.substr(a, b - a);
            if (seen.insert(v).second) {
                out.push_back(std::move(v));
            }
        }
        start = end + 1;
    }
}

/// True for a field whose row cell joins several values with commas; every other cell is one value, commas included.
inline bool RowCellIsJoinedList(const std::string& fieldId) {
    return fieldId == "labels" || fieldId == "component" || fieldId == "fixVersion";
}

/// Appends the values of a joined cell. The join does not mark where a value ends, so at each value the longest run of
/// parts that is a known value (one in `seen`: a catalog option) is taken as one, and only the rest is split.
inline void AppendJoinedCell(const std::string& cell, std::vector<std::string>& out,
                             std::unordered_set<std::string>& seen) {
    std::size_t start = 0;
    while (start < cell.size()) {
        if (cell[start] == ' ' || cell[start] == ',') {
            ++start;
            continue;
        }
        const std::size_t first = (std::min)(cell.find(',', start), cell.size());
        std::size_t end = first; // a known name is looked for in the next few parts only: no real one has more commas
        for (int part = 0; part < 8 && end < cell.size(); ++part) {
            end = (std::min)(cell.find(',', end + 1), cell.size());
        }
        while (end > first && seen.find(cell.substr(start, end - start)) == seen.end()) {
            end = cell.rfind(',', end - 1); // stops at `first` at the latest
        }
        AppendCellValues(end > first ? std::string() : cell.substr(start, first - start), out, seen);
        start = end + 1;
    }
}

/// The one-set form of AppendCellValues for a caller that appends a single cell.
inline void AppendCellValues(const std::string& cell, std::vector<std::string>& out) {
    std::unordered_set<std::string> seen(out.begin(), out.end());
    AppendCellValues(cell, out, seen);
}

/// The values a chip shows, joined: "Open, Done"; past `maxShown`, "Open, Done +3". `me` stands for currentUser().
inline std::string JoinChipValues(const std::vector<std::string>& valueLabels, bool currentUser, const std::string& me,
                                  std::size_t maxShown = 2) {
    std::vector<const std::string*> all;
    if (currentUser) {
        all.push_back(&me);
    }
    for (const std::string& v : valueLabels) {
        all.push_back(&v);
    }
    std::string out;
    const std::size_t shown = std::min(all.size(), maxShown);
    for (std::size_t i = 0; i < shown; ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += *all[i];
    }
    if (all.size() > shown) {
        out += " +" + std::to_string(all.size() - shown);
    }
    return out;
}

} // namespace gridfacets
} // namespace smatchet
