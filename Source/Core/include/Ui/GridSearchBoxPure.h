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
#include "Tracker/NamedIssueView.h"
#include "Tracker/QueryFacetClausesPure.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "Ui/GridSearchInputClassifier.h"

#include <algorithm>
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

/// The unsaved query of the active view, as the session holds it.
struct UnsavedViewQuery {
    bool Unsaved = false; ///< a query was applied and neither saved nor discarded
    std::string ViewId;   ///< the view it was applied to
    std::string Query;    ///< the query in force
};

/// Whether emptying the search box also takes back the query its last Enter applied: only while that very query is
/// still the unsaved query of the pane's own view. A chip edit, another apply, Save or a view switch ends that.
inline bool ClearTakesBackQuery(const std::string& appliedQuery, const std::string& appliedViewId,
                                const std::string& paneViewId, const UnsavedViewQuery& now) {
    return !appliedViewId.empty() && now.Unsaved && appliedViewId == paneViewId && appliedViewId == now.ViewId &&
           appliedQuery == now.Query;
}

/// What the line says about `input` read as a query on a pane of `backend`, before Enter: a structural fault (it
/// blocks the apply), an unknown field, or the part of the query a GitHub or Linear translator will ignore
/// (QueryClausesDropped), or a view of fixed issues whose list was damaged; ParseMessageId::None when there is nothing
/// to say. Jira is JQL with its field names checked against `jiraFields` (may be null). Linear is JQL structure only:
/// the validator's built-in field names are Jira's and do not include `team`. GitHub and Plane are field:value
/// structure.
inline TrackerParseExplain::ParseMessage GridSearchQueryProblem(const std::string& input, GridSearchBackend backend,
                                                                const std::vector<TrackerField>* jiraFields) {
    const bool jql = backend == GridSearchBackend::Jira || backend == GridSearchBackend::Linear;
    TrackerParseExplain::ParseMessage problem = JqlQueryValidate::ValidateQuery(
        input, jql ? JqlQueryValidate::QueryDialect::Jql : JqlQueryValidate::QueryDialect::FieldValue,
        backend == GridSearchBackend::Jira ? jiraFields : nullptr);
    if (problem.IsError() || backend == GridSearchBackend::Jira) {
        return problem;
    }
    const char* const tracker = backend == GridSearchBackend::GitHub   ? "GitHub"
                                : backend == GridSearchBackend::Linear ? "Linear"
                                                                       : "Plane";
    if (named_view::IsDamagedNamedView(tracker, input)) {
        return TrackerParseExplain::MakeParseMessage(TrackerParseExplain::ParseMessageId::QueryFixedListDamaged,
                                                     std::string(), 0, 0);
    }
    if (backend == GridSearchBackend::Plane) {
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

/// Which list the box offers while it holds the caret. Recents: the box is empty, on any tracker, and the list
/// holds the recent queries. Query: a Jira pane whose text reads as a query, and the list comes from the Jira
/// suggestion engine. Off: no list, so a title search never gets one.
enum class GridSearchSuggestMode : unsigned char { Off, Recents, Query };

namespace detail {

inline bool IsAsciiLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

inline bool IsWordChar(char c) {
    return IsAsciiLetter(c) || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '[' || c == ']';
}

inline char LowerAscii(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

/// True when `word` equals `name` (or starts it, when `prefix`), ignoring ASCII case. No allocation: the box calls
/// this for each field of the catalog.
inline bool MatchesIgnoringCase(const std::string& word, const std::string& name, bool prefix) {
    if (word.size() > name.size() || (!prefix && word.size() != name.size())) {
        return false;
    }
    for (std::size_t i = 0; i < word.size(); ++i) {
        if (LowerAscii(word[i]) != LowerAscii(name[i])) {
            return false;
        }
    }
    return true;
}

/// True when `word` names a field in `fields` (its name or its id), ignoring case. A prefix match when `prefix`.
inline bool NamesField(const std::string& word, const std::vector<TrackerField>& fields, bool prefix) {
    return std::any_of(fields.begin(), fields.end(), [&word, prefix](const TrackerField& f) {
        return MatchesIgnoringCase(word, f.Name, prefix) || MatchesIgnoringCase(word, f.Id, prefix);
    });
}

/// Splits `text` into its words (runs of word characters), in order.
inline std::vector<std::string> Words(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (const char c : text) {
        if (IsWordChar(c)) {
            cur.push_back(c);
        } else if (!cur.empty()) {
            out.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) {
        out.push_back(cur);
    }
    return out;
}

/// Longest field name, in words, the operator check reads before a word operator ("Fix Version", "Story point
/// estimate").
constexpr std::size_t kMaxFieldNameWords = 3;

/// True when the words ending just before index `fieldEnd` name a field: the last one, two or up to
/// kMaxFieldNameWords of them.
inline bool FieldNameEndsAt(const std::vector<std::string>& words, std::size_t fieldEnd,
                            const std::vector<TrackerField>& fields) {
    std::string name;
    for (std::size_t n = 1; n <= kMaxFieldNameWords && n <= fieldEnd; ++n) {
        name = n == 1 ? words[fieldEnd - 1] : words[fieldEnd - n] + " " + name;
        if (NamesField(name, fields, false)) {
            return true;
        }
    }
    return false;
}

/// True when the text before the caret is a field name, a word operator, and then at most one value word being typed
/// (`status in `, `status in (Do`, `assignee is not `, `"Fix Version" in (`), so the list offers values. The field
/// name may hold spaces, quoted or not, up to kMaxFieldNameWords words. The symbol operators already make the text a
/// query; a title with no field before its operator never gets a list.
inline bool CaretFollowsFieldAndOperator(const std::string& beforeCaret, const std::vector<TrackerField>& fields) {
    std::size_t end = beforeCaret.size();
    while (end > 0 && IsWordChar(beforeCaret[end - 1])) { // the value being typed, if any
        --end;
    }
    if (end == 0) {
        return false;
    }
    const std::vector<std::string> words = Words(beforeCaret.substr(0, end));
    if (words.size() < 2) {
        return false;
    }
    // The operator's width in words. An "in" operator also reads one word narrower when the wider reading names no
    // field ("not in", "in" are operators too): "x was not in" is "was not in" after "x", or "not in" after a field
    // whose name ends in "was"; "x was in" is "was in" after "x", or "in" after "x was".
    std::size_t opWords = 0;
    const std::string last = ToLowerAsciiCopy(words.back());
    const std::string prev = ToLowerAsciiCopy(words[words.size() - 2]);
    if (last == "in" || last == "is" || last == "was") {
        const bool wasNotIn =
            last == "in" && prev == "not" && words.size() >= 3 && ToLowerAsciiCopy(words[words.size() - 3]) == "was";
        if (wasNotIn) {
            opWords = 3;
        } else {
            opWords = (prev == "not" || prev == "was") && last == "in" ? 2 : 1;
        }
    } else if (last == "not" && (prev == "is" || prev == "was")) {
        opWords = 2;
    }
    const std::size_t altOpWords = last == "in" && opWords >= 2 ? opWords - 1 : 0;
    for (const std::size_t width : {opWords, altOpWords}) {
        if (width != 0 && words.size() >= width + 1 && FieldNameEndsAt(words, words.size() - width, fields)) {
            return true;
        }
    }
    return false;
}

} // namespace detail

/// The list for the box's `text` with the caret at byte `cursor`, on a pane of `b`. `fields` is the pane's field
/// catalog and may be null (never Query then). Query needs a Jira pane and text that reads as a query: it already
/// classifies as one, the caret follows a field and a word operator (or a value being typed after them), or the whole
/// text is one word of two or more letters that starts a field name. Pure.
inline GridSearchSuggestMode SuggestModeFor(const char* text, int cursor, GridSearchBackend b,
                                            const std::vector<TrackerField>* fields) {
    const std::string raw = text != nullptr ? std::string(text) : std::string();
    const std::string trimmed = TrimCopyAsciiWhitespace(raw);
    if (trimmed.empty()) {
        return GridSearchSuggestMode::Recents;
    }
    if (b != GridSearchBackend::Jira || fields == nullptr) {
        return GridSearchSuggestMode::Off;
    }
    if (ClassifyGridSearchInput(raw, b) == GridSearchInputKind::Jql) {
        return GridSearchSuggestMode::Query;
    }
    const std::size_t caret = cursor < 0 ? 0 : (std::min)(static_cast<std::size_t>(cursor), raw.size());
    if (detail::CaretFollowsFieldAndOperator(raw.substr(0, caret), *fields)) {
        return GridSearchSuggestMode::Query;
    }
    const bool oneWordOfLetters =
        trimmed.size() >= 2 && std::all_of(trimmed.begin(), trimmed.end(), detail::IsAsciiLetter);
    if (oneWordOfLetters && detail::NamesField(trimmed, *fields, true)) {
        return GridSearchSuggestMode::Query;
    }
    return GridSearchSuggestMode::Off;
}

/// Waits for the tracker's answer to one applied query. Armed when the apply succeeds; `BaselineRequestId` is
/// the request id of the pane's last finished session at that moment, so only a later session can resolve it.
/// `NextPollAt` is the host's clock (seconds) before which it does not look again. After a refusal (`Refused`)
/// it keeps looking: a later session of the same view and query (a Refresh, an automatic retry) may work, and then the
/// message must go.
struct QueryRejectWatch {
    bool Armed = false;
    bool Refused = false; ///< the tracker refused this query, and no later session has run it yet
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
    if ((!w.Armed && !w.Refused) || !s.Valid || s.Cancelled || s.RequestId <= w.BaselineRequestId ||
        s.ViewId != w.ViewId || s.Query != w.Query) {
        return TrackerParseExplain::ParseMessage();
    }
    w.BaselineRequestId = s.RequestId;
    if (w.Refused && s.ErrorTransient && !s.Error.empty()) {
        return TrackerParseExplain::ParseMessage(); // an outage says nothing new about the refusal on screen
    }
    outResolved = true;
    w.Armed = false;
    if (s.Error.empty() || s.ErrorTransient) {
        w.Refused = false;
        return TrackerParseExplain::ParseMessage();
    }
    w.Refused = true;
    return TrackerParseExplain::MakeParseMessage(TrackerParseExplain::ParseMessageId::QueryRejectedByTracker, s.Error,
                                                 0, 0);
}

} // namespace gridsearch
} // namespace smatchet
