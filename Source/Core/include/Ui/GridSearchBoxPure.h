#pragma once

// The grid search box's decisions that need no ImGui (docs/plans/input-ux-w3-filter-without-jql.md): which one
// message the line under the box shows, and when the tracker's answer to an applied query is in.
//
// The line shows one message at a time, in this order: a structural fault that keeps the query from being sent,
// the tracker's refusal of the last query applied from the box, a warning about the typed text (an unknown field,
// or a part of the query this tracker will ignore), then a hint. The refusal comes from the pane's own sync
// stats: a watch armed when the query is applied resolves on the first finished, not cancelled session for that view
// and that query, and only a non-transient error counts. An outage and a clean session show nothing.
//
// Pure, header-only, C++14: no ImGui, no AppController (IgnoredClauseNote and ValidateQuery are pure TUs). Doctest:
// tests/Core/GridSearchBoxPure.test.cpp.

#include "Sync/SyncSessionStats.h"
#include "Tracker/JqlQueryValidatePure.h"
#include "Tracker/QueryFacetClausesPure.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "Ui/GridSearchInputClassifier.h"

#include <cstdint>
#include <string>
#include <vector>

namespace smatchet {
namespace gridsearch {

enum class GridSearchLineKind : unsigned char { None, BlockingError, TrackerRejection, Warning, Hint };

/// What the line under the box shows. `Msg` is empty for None and Hint.
struct GridSearchLine {
    GridSearchLineKind Kind = GridSearchLineKind::None;
    TrackerParseExplain::ParseMessage Msg;
};

/// Picks the one message to show. `typed` is the validation of the text in the box (blocking or a warning),
/// `rejection` the tracker's refusal of the last query applied from it, `closeMatches` that the rows shown are
/// only close matches of the typed words.
inline GridSearchLine PickGridSearchLine(const TrackerParseExplain::ParseMessage& typed,
                                         const TrackerParseExplain::ParseMessage& rejection, bool closeMatches) {
    GridSearchLine line;
    if (JqlQueryValidate::IsBlockingQueryError(typed)) {
        line.Kind = GridSearchLineKind::BlockingError;
        line.Msg = typed;
    } else if (rejection.IsError()) {
        line.Kind = GridSearchLineKind::TrackerRejection;
        line.Msg = rejection;
    } else if (typed.IsError()) {
        line.Kind = GridSearchLineKind::Warning;
        line.Msg = typed;
    } else if (closeMatches) {
        line.Kind = GridSearchLineKind::Hint;
    }
    return line;
}

/// What the line says about `input` read as a query on a pane of `backend`, before Enter: a structural fault (it
/// blocks the apply), an unknown field, or the part of the query a GitHub or Linear translator will ignore
/// (QueryClausesDropped); ParseMessageId::None when there is nothing to say. Jira is JQL with its field names
/// checked against `jiraFields` (may be null). Linear is JQL structure only: the validator's built-in field names
/// are Jira's and do not include `team`. GitHub and Plane are field:value structure.
inline TrackerParseExplain::ParseMessage GridSearchQueryProblem(const std::string& input, GridSearchBackend backend,
                                                                const std::vector<TrackerField>* jiraFields) {
    const bool jql = backend == GridSearchBackend::Jira || backend == GridSearchBackend::Linear;
    TrackerParseExplain::ParseMessage problem = JqlQueryValidate::ValidateQuery(
        input, jql ? JqlQueryValidate::QueryDialect::Jql : JqlQueryValidate::QueryDialect::FieldValue,
        backend == GridSearchBackend::Jira ? jiraFields : nullptr);
    if (problem.IsError() || (backend != GridSearchBackend::GitHub && backend != GridSearchBackend::Linear)) {
        return problem;
    }
    // A GitHub or Linear view query is a translated JQL subset: say before Enter what its translator will drop.
    const std::string note = query_facets::IgnoredClauseNote(input, backend == GridSearchBackend::GitHub
                                                                        ? query_facets::FacetDialect::GitHubSubset
                                                                        : query_facets::FacetDialect::LinearSubset);
    if (!note.empty()) {
        problem =
            TrackerParseExplain::MakeParseMessage(TrackerParseExplain::ParseMessageId::QueryClausesDropped, note, 0, 0);
    }
    return problem;
}

/// True when the box's last validation no longer describes `text`: the text changed, or what the validation read
/// did (the pane's backend key picks the dialect, the field-catalog revision the field names). The host runs the
/// validation only then, never once a frame.
inline bool GridSearchValidationStale(const char* text, const std::string& checkedText, const std::string& backendKey,
                                      const std::string& checkedBackendKey, std::uint64_t catalogRevision,
                                      std::uint64_t checkedCatalogRevision) {
    return checkedText != text || checkedBackendKey != backendKey || checkedCatalogRevision != catalogRevision;
}

/// Waits for the tracker's answer to one applied query. Armed when the apply succeeds; `BaselineRequestId` is
/// the request id of the pane's last finished session at that moment, so only a later session can resolve it.
/// `NextPollAt` is the host's clock (seconds) before which it does not look again.
struct QueryRejectWatch {
    bool Armed = false;
    std::uint64_t BaselineRequestId = 0;
    std::string ViewId;
    std::string Query;
    double NextPollAt = 0;
};

/// Resolves only on a finished session newer than the baseline whose ViewId and Query equal the watch's (any
/// other session leaves it armed). A cancelled session is not an answer either: applying the same query while its
/// session is in flight cancels that one and parks a new one, which carries the tracker's answer. A non-transient
/// Error gives QueryRejectedByTracker with the tracker's text; a transient Error or a clean session gives None. Sets
/// `outResolved` and disarms when it resolves.
inline TrackerParseExplain::ParseMessage
ResolveQueryRejectWatch(QueryRejectWatch& w, const smatchet::sync::SyncSessionStats& s, bool& outResolved) {
    outResolved = false;
    if (!w.Armed || !s.Valid || s.Cancelled || s.RequestId <= w.BaselineRequestId || s.ViewId != w.ViewId ||
        s.Query != w.Query) {
        return TrackerParseExplain::ParseMessage();
    }
    w.Armed = false;
    outResolved = true;
    if (s.Error.empty() || s.ErrorTransient) {
        return TrackerParseExplain::ParseMessage();
    }
    return TrackerParseExplain::MakeParseMessage(TrackerParseExplain::ParseMessageId::QueryRejectedByTracker, s.Error,
                                                 0, 0);
}

} // namespace gridsearch
} // namespace smatchet
