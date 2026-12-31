#include "LinearIssueSearch.h"

#include "ActivityFeedFinish.h"
#include "LinearClientHelpers.h"
#include "LinearGraphQl.h"
#include "LinearHistoryPure.h"
#include "LinearIssueMappingPure.h"
#include "LinearMutationPure.h" // StringOrEmpty
#include "LinearQueryFromJql.h"
#include "TunableLimits.h"
#include "Logger.h"
#include "StringUtil.h"
#include "TrackerHttpPure.h" // RedactHttpBodyForLog

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Slice 2 of docs/plans/linear-tracker-backend.md — cursor-paginated
// Linear GraphQL `issues` fetch. Mirrors GitHubIssueSearch.cpp: a thin
// HTTP-touching adapter over the cpr-free pure helpers (key parse, filter
// translation, node mapping). All GraphQL POSTs route through PostLinearQuery (LinearGraphQl.h).

namespace smatchet {
namespace linear {

namespace {

// Linear's default `issues` page is 50; the API caps `first` well above that.
// We page 50/request up to limits::Get().LinearMaxPages pages, then soft-warn (matches the
// GitHub/Plane convention of capping + warning rather than failing).
constexpr int kLinearPerPage = 50;

// Linear prices a query by the rows it may return (at most 10,000 points) and an issue costs about 70, so a lookup
// by key asks for one page of issues at a time.
constexpr std::size_t kLinearKeysPerRequest = 50;
constexpr int kLinearMaxChildPages = 50; // for the sub-issues of one request's parents
constexpr int kLinearKeysPerPage = 250;  // the most Linear allows; a row of only a key costs next to nothing

// A history entry costs about 20 points: 10 issues with kMaxLinearHistoryEntries each stay well below the limit.
constexpr std::size_t kLinearHistoriesPerRequest = 10;

// What a row of the grid is made of: every field the pure mapper reads (LinearIssueMappingPure.cpp).
const char* const kIssueFields = R"GQL(
      id
      identifier
      number
      title
      description
      url
      priority
      priorityLabel
      createdAt
      updatedAt
      state { id name type }
      assignee { id name displayName }
      creator { id name displayName }
      labels { nodes { id name } }
      team { id key name }
      project { id name }
      cycle { id number name }
      parent { identifier title }
)GQL";

/// Which rows a list of issues has, and what is read of each.
enum class IssueRows : unsigned char {
    Active,     ///< all fields, without the archived issues, as Linear lists them
    ActiveKeys, ///< the key only
    AnyState,   ///< all fields, archived issues too; those in the trash are left out
};

std::string IssuesQuery(IssueRows which) {
    // An issue in the trash is archived too, and nothing else tells the two apart.
    const bool archived = which == IssueRows::AnyState;
    return std::string("query Issues($filter: IssueFilter, $first: Int, $after: String) {\n"
                       "  issues(filter: $filter, first: $first, after: $after") +
           (archived ? ", includeArchived: true" : "") + ") {\n    nodes {" + kIssueFields +
           (archived ? "      trashed\n" : "") + "    }\n    pageInfo { hasNextPage endCursor }\n  }\n}\n";
}

// Without orderBy Linear lists by creation date, and its cursor names a row. An issue that is edited or leaves the view
// between two pages therefore moves no other one past the walk. Do not order a list of keys by updatedAt.
const char* const kIssueKeysQuery = R"GQL(
query IssueKeys($filter: IssueFilter, $first: Int, $after: String) {
  issues(filter: $filter, first: $first, after: $after) {
    nodes { identifier }
    pageInfo { hasNextPage endCursor }
  }
}
)GQL";

const char* const kIssueStateQuery = R"GQL(
query IssueState($id: String!) {
  issue(id: $id) { identifier trashed }
}
)GQL";

// Archived issues are included: being archived is one way to leave a view.
const char* const kIssueHistoriesQuery = R"GQL(
query IssueHistories($filter: IssueFilter, $first: Int, $after: String, $entries: Int) {
  issues(filter: $filter, first: $first, after: $after, includeArchived: true,
         sort: [{ updatedAt: { order: Descending } }]) {
    nodes {
      identifier
      title
      url
      history(first: $entries) {
        nodes {
          createdAt
          updatedAt
          actorId
          actor { name displayName }
          botActor { name }
          fromStateId toStateId fromState { name } toState { name }
          fromAssigneeId toAssigneeId fromAssignee { name displayName } toAssignee { name displayName }
          fromProjectId toProjectId fromProject { name } toProject { name }
          fromCycleId toCycleId fromCycle { number name } toCycle { number name }
          fromParentId toParentId fromParent { identifier } toParent { identifier }
          fromTeamId toTeamId fromTeam { key } toTeam { key }
          fromPriority toPriority
          fromEstimate toEstimate
          fromDueDate toDueDate
          fromTitle toTitle
          addedLabels { name }
          removedLabels { name }
          archived
          trashed
        }
      }
    }
    pageInfo { hasNextPage endCursor }
  }
}
)GQL";

// Build the team-scope clause: prefer the stable team key, else the team UUID.
// Empty object when neither is configured (the caller still scopes via the
// view-query translation, if any).
nlohmann::json BuildTeamScopeFilter(const std::string& teamId, const std::string& teamKey) {
    nlohmann::json scope = nlohmann::json::object();
    // Build nested objects via chained operator[] (NOT brace-init) — the same
    // idiom LinearQueryFromJql uses — to avoid nlohmann's object-vs-array
    // ambiguity on `{{"eq", value}}`.
    if (!teamKey.empty()) {
        scope["team"]["key"]["eq"] = teamKey;
    } else if (!teamId.empty()) {
        scope["team"]["id"]["eq"] = teamId;
    }
    return scope;
}

// Adds `msg` to `*out` (null: nobody asked), "; " between entries.
void AppendOutWarning(std::string* out, const std::string& msg) {
    if (out != nullptr && !msg.empty()) {
        *out += out->empty() ? msg : "; " + msg;
    }
}

// Merge the team scope with the translated view-query filter into the single `filter` IssueFilter variable. Keys are
// implicitly AND-ed by Linear; on a key clash the view-query filter wins (it is
// the more specific user intent). Translator warnings are appended to outWarning.
nlohmann::json BuildIssueFilter(const std::string& teamId, const std::string& teamKey, const std::string& viewQuery,
                                std::string* outWarning) {
    nlohmann::json filter = BuildTeamScopeFilter(teamId, teamKey);

    const JqlToLinearResult translated = TranslateJqlToLinearFilter(viewQuery);
    if (!translated.Warning.empty()) {
        AppendOutWarning(outWarning, translated.Warning);
    }
    if (translated.HasFilter()) {
        for (nlohmann::json::const_iterator it = translated.Filter.begin(); it != translated.Filter.end(); ++it) {
            filter[it.key()] = it.value();
        }
    }
    return filter;
}

// Build the GraphQL `variables` object for one issues page. An empty `filter`
// object is sent as JSON null so Linear lists the (team-less) issue set rather
// than rejecting an empty IssueFilter.
nlohmann::json BuildIssuesVariables(const nlohmann::json& filter, const std::string& afterCursor,
                                    int perPage = kLinearPerPage) {
    nlohmann::json variables = nlohmann::json::object();
    if (filter.is_object() && !filter.empty()) {
        variables["filter"] = filter;
    } else {
        variables["filter"] = nullptr;
    }
    variables["first"] = perPage;
    if (afterCursor.empty()) {
        variables["after"] = nullptr;
    } else {
        variables["after"] = afterCursor;
    }
    return variables;
}

// One issues page. Pure JSON → struct — no I/O.
struct IssuesPage {
    std::vector<CachedTicket> Tickets;
    bool HasNext = false;
    std::string EndCursor;
    bool RowsSkipped = false; // a row had no usable key, so Tickets is not the whole page
};

// The rows of an `issues` answer; none, an unreadable list or more rows than asked for is a Parse error.
Result<const nlohmann::json*, TrackerError> RowsOf(const nlohmann::json& issues, std::size_t perPage) {
    using RowsResult = Result<const nlohmann::json*, TrackerError>;
    const auto nodes = issues.find("nodes");
    if (nodes == issues.end() || !nodes->is_array()) {
        return RowsResult::Err(TrackerErrorParse("Linear GraphQL response missing data.issues.nodes"));
    }
    if (nodes->size() > perPage) {
        return RowsResult::Err(TrackerErrorParse("Linear returned more issues than one page holds"));
    }
    return RowsResult::Ok(&*nodes);
}

Result<bool, TrackerError> HasNextPage(const nlohmann::json& issues) {
    const nlohmann::json::json_pointer path("/pageInfo/hasNextPage");
    if (!issues.contains(path) || !issues.at(path).is_boolean()) {
        return Result<bool, TrackerError>::Err(
            TrackerErrorParse("Linear GraphQL response missing data.issues.pageInfo.hasNextPage"));
    }
    return Result<bool, TrackerError>::Ok(issues.at(path).get<bool>());
}

// Deleted: Linear keeps the issue for a while, as an archived one.
bool IsInTrash(const nlohmann::json& issue) {
    const auto trashed = issue.find("trashed");
    return trashed != issue.end() && trashed->is_boolean() && trashed->get<bool>();
}

// Reads one page of the `issues` list. The sync deletes cached rows that a complete list does not name, so an answer
// that does not show its rows, or whether more follow, is an error and never "that was all".
Result<IssuesPage, TrackerError> ReadIssuesPage(nlohmann::json issues, int perPage) {
    using PageResult = Result<IssuesPage, TrackerError>;
    const Result<const nlohmann::json*, TrackerError> rows = RowsOf(issues, static_cast<std::size_t>(perPage));
    if (!rows) {
        return PageResult::Err(rows.error());
    }
    const Result<bool, TrackerError> hasNext = HasNextPage(issues);
    if (!hasNext) {
        return PageResult::Err(hasNext.error());
    }
    nlohmann::json& nodes = issues["nodes"];
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(), IsInTrash), nodes.end());
    IssuesPage out;
    out.HasNext = hasNext.value();
    out.EndCursor = StringOrEmpty(issues.at("pageInfo"), "endCursor");
    out.Tickets = MapLinearIssueNodesToTickets(nodes);
    out.Tickets.erase(std::remove_if(out.Tickets.begin(), out.Tickets.end(),
                                     [](const CachedTicket& ticket) {
                                         ParsedLinearIssueKey key;
                                         return !ParseLinearIssueKey(ticket.id, key);
                                     }),
                      out.Tickets.end());
    out.RowsSkipped = out.Tickets.size() != nodes.size();
    return PageResult::Ok(std::move(out));
}

// Fetch and map one issues page.
Result<IssuesPage, TrackerError> FetchIssuesPage(const LinearRequestAuth& auth, const nlohmann::json& filter,
                                                 const std::string& cursor, const std::function<bool()>& shouldCancel,
                                                 IssueRows which) {
    const bool keysOnly = which == IssueRows::ActiveKeys;
    const int perPage = keysOnly ? kLinearKeysPerPage : kLinearPerPage;
    Result<nlohmann::json, TrackerError> fetched =
        PostLinearObjectQuery(auth, keysOnly ? kIssueKeysQuery : IssuesQuery(which),
                              BuildIssuesVariables(filter, cursor, perPage), "issues", shouldCancel);
    return fetched ? ReadIssuesPage(std::move(fetched.value()), perPage)
                   : Result<IssuesPage, TrackerError>::Err(fetched.error());
}

// The filter clause of each key, as {team, number}. A key that is not TEAM-123 is a caller's mistake.
Result<nlohmann::json, TrackerError> KeyClauses(const std::vector<std::string>& issueKeys) {
    using ClausesResult = Result<nlohmann::json, TrackerError>;
    nlohmann::json clauses = nlohmann::json::array();
    for (const std::string& key : issueKeys) {
        ParsedLinearIssueKey parsed;
        if (!ParseLinearIssueKey(key, parsed)) {
            return ClausesResult::Err(TrackerErrorInvalidRequest("Invalid Linear issue key (expected TEAM-123): " +
                                                                 RedactHttpBodyForLog(key)));
        }
        nlohmann::json clause = nlohmann::json::object();
        clause["team"]["key"]["eq"] = ToUpperAsciiCopy(std::move(parsed.TeamKey));
        clause["number"]["eq"] = parsed.Number;
        clauses.push_back(std::move(clause));
    }
    return ClausesResult::Ok(std::move(clauses));
}

// Clauses [begin, begin + perRequest) as one `or` filter, on the issue itself or on its parent.
nlohmann::json KeyBatchFilter(const nlohmann::json& clauses, std::size_t begin, bool onParent,
                              std::size_t perRequest = kLinearKeysPerRequest) {
    const std::size_t end = (std::min)(begin + perRequest, clauses.size());
    nlohmann::json batch = nlohmann::json::array();
    for (std::size_t i = begin; i < end; ++i) {
        batch.push_back(clauses[i]);
    }
    nlohmann::json filter = nlohmann::json::object();
    if (onParent) {
        filter["parent"]["or"] = std::move(batch);
    } else {
        filter["or"] = std::move(batch);
    }
    return filter;
}

// The sync reads a refusal of a single-key request as "this issue is gone". Linear answers an unknown key with no row,
// so a refused request says nothing about the keys in it.
TrackerError NotAboutTheKeys(TrackerError error) {
    if (error.Kind == TrackerErrorKind::InvalidRequest || error.Kind == TrackerErrorKind::NotFound) {
        error.Kind = TrackerErrorKind::Unknown;
    }
    return error;
}

void MoveRowsInto(std::vector<CachedTicket>& rows, std::vector<CachedTicket>& page) {
    rows.insert(rows.end(), std::make_move_iterator(page.begin()), std::make_move_iterator(page.end()));
}

// Adds the issues `filter` matches to `rows`, page by page. Ok(false) when they are not all there: more than
// `maxPages`, no usable cursor to the next page, or a row without a key.
Result<bool, TrackerError> ReadPages(const LinearRequestAuth& auth, const nlohmann::json& filter, int maxPages,
                                     const std::function<bool()>& cancelled, std::vector<CachedTicket>& rows,
                                     IssueRows which) {
    using ReadResult = Result<bool, TrackerError>;
    bool complete = true;
    std::string cursor;
    for (int pageNumber = 1;; ++pageNumber) {
        if (cancelled && cancelled()) {
            return ReadResult::Err(TrackerErrorCancelled());
        }
        Result<IssuesPage, TrackerError> page = FetchIssuesPage(auth, filter, cursor, cancelled, which);
        if (!page) {
            return ReadResult::Err(page.error());
        }
        MoveRowsInto(rows, page.value().Tickets);
        complete = complete && !page.value().RowsSkipped;
        if (!page.value().HasNext) {
            return ReadResult::Ok(complete);
        }
        const std::string next = page.value().EndCursor;
        if (next.empty() || next == cursor || pageNumber == maxPages) {
            LOG_WARN("LinearIssueSearch: issues not read to the end (page %d)", pageNumber);
            return ReadResult::Ok(false);
        }
        cursor = next;
    }
}

// "eng-1", "ENG-1" and "ENG-01" name one issue.
std::pair<std::string, std::int64_t> IssueOfKey(const std::string& issueKey) {
    ParsedLinearIssueKey key;
    ParseLinearIssueKey(issueKey, key);
    return {ToUpperAsciiCopy(std::move(key.TeamKey)), key.Number};
}

// Keeps the rows whose key is still in `wanted`, once each: callers use them without checking the key again.
void KeepWantedRows(std::set<std::pair<std::string, std::int64_t>>& wanted, std::vector<CachedTicket>& rows) {
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&wanted](const CachedTicket& row) { return wanted.erase(IssueOfKey(row.id)) == 0; }),
               rows.end());
}

} // namespace

cpr::Header BuildLinearHeaders(const std::string& apiKey) {
    return cpr::Header{
        {"Authorization", BuildLinearAuthHeaderValue(apiKey)},
        {"Content-Type", "application/json"},
    };
}

std::vector<CachedTicket>
FetchIssuesViaGraphQl(const std::string& apiUrl, const std::string& apiKey, const std::string& teamId,
                      const std::string& teamKey, const std::string& viewQuery, bool* outFullSyncCompleted,
                      std::string* outFetchError, std::string* outWarning,
                      const std::function<void(const std::vector<CachedTicket>& page, bool isLast)>& onPage,
                      TrackerError* outFetchErrorStructured, const std::function<bool()>& shouldCancel) {
    if (outFullSyncCompleted) {
        *outFullSyncCompleted = false;
    }
    std::vector<CachedTicket> results;
    bool emittedTerminal = false;
    auto emit = [&](const std::vector<CachedTicket>& page, bool isLast) {
        if (onPage) {
            onPage(page, isLast);
        }
        if (isLast) {
            emittedTerminal = true;
        }
    };
    auto emitTerminalIfNeeded = [&]() {
        if (!emittedTerminal) {
            const std::vector<CachedTicket> empty;
            emit(empty, /*isLast*/ true);
        }
    };

    const nlohmann::json filter = BuildIssueFilter(teamId, teamKey, viewQuery, outWarning);
    LinearRequestAuth auth;
    auth.ApiUrl = apiUrl;
    auth.ApiKey = apiKey;

    bool reachedShortPage = false;
    bool rowsSkipped = false;
    std::string cursor; // empty → page 1; subsequent pages use endCursor.
    const int kLinearMaxPages = smatchet::limits::Get().LinearMaxPages;
    for (int page = 1; page <= kLinearMaxPages; ++page) {
        if (shouldCancel && shouldCancel()) {
            LOG_INFO("LinearIssueSearch::FetchIssuesViaGraphQl: cancelled before page %d", page);
            break;
        }
        Result<IssuesPage, TrackerError> fetched =
            FetchIssuesPage(auth, filter, cursor, shouldCancel, IssueRows::Active);
        if (!fetched) {
            const TrackerError& error = fetched.error();
            if (error.Kind == TrackerErrorKind::Cancelled) {
                LOG_INFO("LinearIssueSearch::FetchIssuesViaGraphQl: cancelled during page %d", page);
                break;
            }
            LOG_ERROR("LinearIssueSearch::FetchIssuesViaGraphQl: page %d failed (HTTP %d): %s", page, error.HttpStatus,
                      error.Detail.c_str());
            if (outFetchError) {
                *outFetchError = error.Detail;
            }
            if (outFetchErrorStructured) {
                *outFetchErrorStructured = error;
            }
            emitTerminalIfNeeded();
            return results;
        }

        IssuesPage& parse = fetched.value();
        rowsSkipped = rowsSkipped || parse.RowsSkipped;
        std::vector<CachedTicket> pageTickets = std::move(parse.Tickets);
        bool isLastPage = false;
        bool stopLoop = false;
        if (!parse.HasNext) {
            reachedShortPage = true;
            isLastPage = true;
            stopLoop = true;
        } else if (page == kLinearMaxPages) {
            AppendOutWarning(outWarning, std::string("Linear fetch page cap (") + std::to_string(kLinearMaxPages) +
                                             ") reached; further results not fetched. Narrow your view query to fit.");
            LOG_WARN("LinearIssueSearch::FetchIssuesViaGraphQl: page cap %d reached", kLinearMaxPages);
            isLastPage = true;
            stopLoop = true;
        } else if (parse.EndCursor.empty()) {
            AppendOutWarning(outWarning,
                             "Linear GraphQL pageInfo.endCursor missing while hasNextPage=true; stopped early.");
            LOG_WARN("LinearIssueSearch::FetchIssuesViaGraphQl: empty endCursor with hasNextPage=true on page %d",
                     page);
            isLastPage = true;
            stopLoop = true;
        }

        LOG_INFO("LinearIssueSearch::FetchIssuesViaGraphQl: page %d mapped=%zu isLast=%d", page, pageTickets.size(),
                 isLastPage ? 1 : 0);
        emit(pageTickets, isLastPage);
        results.insert(results.end(), std::make_move_iterator(pageTickets.begin()),
                       std::make_move_iterator(pageTickets.end()));

        if (stopLoop) {
            break;
        }
        cursor = parse.EndCursor;
    }

    emitTerminalIfNeeded();
    if (outFullSyncCompleted) {
        *outFullSyncCompleted = reachedShortPage && !rowsSkipped;
    }
    if (rowsSkipped) {
        AppendOutWarning(outWarning, "Linear returned an issue without a usable key; cached issues were kept.");
    }
    LOG_INFO("LinearIssueSearch::FetchIssuesViaGraphQl: fetched %zu issues (fullSync=%d)", results.size(),
             reachedShortPage && !rowsSkipped ? 1 : 0);
    return results;
}

Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeysViaGraphQl(const LinearRequestAuth& auth,
                                                                             const std::vector<std::string>& issueKeys,
                                                                             const std::function<bool()>& cancelled) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    const Result<nlohmann::json, TrackerError> clauses = KeyClauses(issueKeys);
    if (!clauses) {
        return FetchResult::Err(clauses.error());
    }
    std::set<std::pair<std::string, std::int64_t>> wanted;
    for (const std::string& key : issueKeys) {
        wanted.insert(IssueOfKey(key));
    }
    std::vector<CachedTicket> rows;
    for (std::size_t begin = 0; begin < clauses.value().size(); begin += kLinearKeysPerRequest) {
        std::vector<CachedTicket> batch;
        // A key names one issue at most, so the answer for a batch fits one page.
        const Result<bool, TrackerError> complete = ReadPages(
            auth, KeyBatchFilter(clauses.value(), begin, /*onParent=*/false), 1, cancelled, batch, IssueRows::AnyState);
        if (!complete) {
            LOG_ERROR("LinearIssueSearch: fetch by key failed — %s", complete.error().Detail.c_str());
            return FetchResult::Err(NotAboutTheKeys(complete.error()));
        }
        if (!complete.value()) {
            return FetchResult::Err(TrackerErrorParse("Linear did not return the issues that were asked for"));
        }
        KeepWantedRows(wanted, batch);
        MoveRowsInto(rows, batch);
    }
    LOG_INFO("LinearIssueSearch: %zu keys → %zu issues", issueKeys.size(), rows.size());
    return FetchResult::Ok(std::move(rows));
}

Result<std::vector<CachedTicket>, TrackerError>
FetchChildrenOfKeysViaGraphQl(const LinearRequestAuth& auth, const std::vector<std::string>& parentKeys,
                              const std::function<bool()>& cancelled, bool& truncated) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    truncated = false;
    const Result<nlohmann::json, TrackerError> clauses = KeyClauses(parentKeys);
    if (!clauses) {
        return FetchResult::Err(clauses.error());
    }
    std::vector<CachedTicket> rows;
    for (std::size_t begin = 0; begin < clauses.value().size(); begin += kLinearKeysPerRequest) {
        const Result<bool, TrackerError> complete =
            ReadPages(auth, KeyBatchFilter(clauses.value(), begin, /*onParent=*/true), kLinearMaxChildPages, cancelled,
                      rows, IssueRows::Active);
        if (!complete) {
            LOG_ERROR("LinearIssueSearch: fetching sub-issues failed — %s", complete.error().Detail.c_str());
            return FetchResult::Err(NotAboutTheKeys(complete.error()));
        }
        truncated = truncated || !complete.value();
    }
    LOG_INFO("LinearIssueSearch: %zu parents → %zu sub-issues", parentKeys.size(), rows.size());
    return FetchResult::Ok(std::move(rows));
}

Result<std::vector<CachedTicket>, TrackerError>
FetchWholeViewViaGraphQl(const LinearRequestAuth& auth, const std::string& teamId, const std::string& teamKey,
                         const std::string& viewQuery, const std::string& updatedSince, bool keysOnly) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    // What the query translator leaves out is left out of the grid's own fetch too, so its warning does not make this
    // list incomplete.
    nlohmann::json filter = BuildIssueFilter(teamId, teamKey, viewQuery, nullptr);
    if (!updatedSince.empty()) {
        nlohmann::json recent = nlohmann::json::object();
        recent["updatedAt"]["gte"] = updatedSince;
        filter["and"].push_back(std::move(recent)); // beside a condition of the view on the same field
    }
    // No more than the grid's own fetch reads: a view the grid holds in part, against a list of all of it, would make
    // the monitor take sub-issues that were loaded beside the view for issues that left it.
    const int maxRows = smatchet::limits::Get().LinearMaxPages * kLinearPerPage;
    const int perPage = keysOnly ? kLinearKeysPerPage : kLinearPerPage;
    std::vector<CachedTicket> rows;
    const Result<bool, TrackerError> complete = ReadPages(auth, filter, (maxRows + perPage - 1) / perPage, nullptr,
                                                          rows, keysOnly ? IssueRows::ActiveKeys : IssueRows::Active);
    if (!complete) {
        return FetchResult::Err(complete.error());
    }
    if (!complete.value() || rows.size() > static_cast<std::size_t>(maxRows)) {
        return FetchResult::Err(TrackerErrorUnknown("Linear did not return the whole view"));
    }
    return FetchResult::Ok(std::move(rows));
}

Result<bool, TrackerError> IssueExistsViaGraphQl(const LinearRequestAuth& auth, const std::string& issueKey) {
    using ProbeResult = Result<bool, TrackerError>;
    ParsedLinearIssueKey key;
    if (!ParseLinearIssueKey(issueKey, key)) {
        return ProbeResult::Err(TrackerErrorInvalidRequest("Not a Linear issue key (expected TEAM-123)"));
    }
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = issueKey;
    const Result<nlohmann::json, TrackerError> issue =
        PostLinearObjectQuery(auth, kIssueStateQuery, variables, "issue");
    if (!issue) {
        return ProbeResult::Err(issue.error());
    }
    // "Gone" erases the cached row, so the answer has to be about this issue. One that moved to another team has a new
    // key there.
    return ProbeResult::Ok(!IsInTrash(issue.value()) ||
                           IssueOfKey(StringOrEmpty(issue.value(), "identifier")) != IssueOfKey(issueKey));
}

Result<std::vector<TrackerFieldChange>, TrackerError>
FetchFieldChangesViaGraphQl(const LinearRequestAuth& auth, const std::vector<std::string>& issueKeys,
                            const std::function<bool()>& cancelled) {
    using ChangesResult = Result<std::vector<TrackerFieldChange>, TrackerError>;
    const Result<nlohmann::json, TrackerError> clauses = KeyClauses(issueKeys);
    if (!clauses) {
        return ChangesResult::Err(clauses.error());
    }
    std::set<std::pair<std::string, std::int64_t>> wanted;
    for (const std::string& key : issueKeys) {
        wanted.insert(IssueOfKey(key));
    }
    std::vector<TrackerFieldChange> changes;
    for (std::size_t begin = 0; begin < clauses.value().size(); begin += kLinearHistoriesPerRequest) {
        if (cancelled && cancelled()) {
            return ChangesResult::Err(TrackerErrorCancelled());
        }
        nlohmann::json variables = nlohmann::json::object();
        variables["filter"] = KeyBatchFilter(clauses.value(), begin, /*onParent=*/false, kLinearHistoriesPerRequest);
        variables["first"] = kLinearHistoriesPerRequest;
        variables["entries"] = kMaxLinearHistoryEntries;
        const Result<nlohmann::json, TrackerError> issues =
            PostLinearObjectQuery(auth, kIssueHistoriesQuery, variables, "issues", cancelled);
        if (!issues) {
            return ChangesResult::Err(NotAboutTheKeys(issues.error()));
        }
        const Result<const nlohmann::json*, TrackerError> nodes = RowsOf(issues.value(), kLinearHistoriesPerRequest);
        if (!nodes) {
            return ChangesResult::Err(nodes.error());
        }
        for (const nlohmann::json& issue : *nodes.value()) {
            if (wanted.erase(IssueOfKey(StringOrEmpty(issue, "identifier"))) == 0) {
                continue; // not asked for, or already read
            }
            std::vector<TrackerFieldChange> rows = FieldChangesFromLinearIssue(issue);
            changes.insert(changes.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
        }
    }
    return ChangesResult::Ok(std::move(changes));
}

Result<std::vector<TrackerActivityEntry>, TrackerError>
FetchActivityViaGraphQl(const LinearRequestAuth& auth, const ActivityQuery& wanted, TrackerActivityProgress& progress,
                        const std::function<bool()>& cancelled) {
    using FeedResult = Result<std::vector<TrackerActivityEntry>, TrackerError>;
    nlohmann::json filter = BuildTeamScopeFilter(wanted.TeamId, wanted.TeamKey);
    if (!wanted.DayFrom.empty()) {
        filter["updatedAt"]["gte"] = wanted.DayFrom + "T00:00:00.000Z";
    }
    std::vector<TrackerActivityEntry> entries;
    std::string cursor;
    const int maxPages = smatchet::limits::Get().LinearActivityMaxPages;
    for (int page = 1; !cancelled(); ++page) {
        nlohmann::json variables = BuildIssuesVariables(filter, cursor, static_cast<int>(kLinearHistoriesPerRequest));
        variables["entries"] = kMaxLinearHistoryEntries;
        const Result<nlohmann::json, TrackerError> issues =
            PostLinearObjectQuery(auth, kIssueHistoriesQuery, variables, "issues", cancelled);
        if (!issues) {
            return FeedResult::Err(issues.error());
        }
        const Result<const nlohmann::json*, TrackerError> nodes = RowsOf(issues.value(), kLinearHistoriesPerRequest);
        if (!nodes) {
            return FeedResult::Err(nodes.error());
        }
        const Result<bool, TrackerError> hasNext = HasNextPage(issues.value());
        if (!hasNext) {
            return FeedResult::Err(hasNext.error());
        }
        progress.Total.fetch_add(static_cast<int>(nodes.value()->size()));
        for (const nlohmann::json& issue : *nodes.value()) {
            std::vector<TrackerActivityEntry> found =
                ActivityFromLinearIssue(issue, wanted.AccountId, wanted.DayFrom, wanted.DayTo);
            entries.insert(entries.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
            progress.Current.fetch_add(1);
        }
        if (!hasNext.value()) {
            break;
        }
        const std::string next = StringOrEmpty(issues.value().at("pageInfo"), "endCursor");
        if (next.empty() || next == cursor) {
            return FeedResult::Err(TrackerErrorParse("Linear named no next page of issues"));
        }
        if (page == maxPages) {
            LOG_WARN("LinearIssueSearch: activity read from the %d most recently updated issues only",
                     progress.Current.load());
            break;
        }
        cursor = next;
    }
    return activityfeed::Finish(std::move(entries), cancelled());
}

} // namespace linear
} // namespace smatchet
