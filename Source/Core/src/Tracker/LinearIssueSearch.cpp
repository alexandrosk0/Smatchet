#include "LinearIssueSearch.h"

#include "LinearClientHelpers.h"
#include "LinearGraphQl.h"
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

// The `issues(filter,first,after)` document — every CachedTicket-relevant field
// the pure mapper reads (LinearIssueMappingPure.cpp), plus the cursor pageInfo.
const char* const kIssuesQuery = R"GQL(
query Issues($filter: IssueFilter, $first: Int, $after: String) {
  issues(filter: $filter, first: $first, after: $after) {
    nodes {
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
nlohmann::json BuildIssuesVariables(const nlohmann::json& filter, const std::string& afterCursor) {
    nlohmann::json variables = nlohmann::json::object();
    if (filter.is_object() && !filter.empty()) {
        variables["filter"] = filter;
    } else {
        variables["filter"] = nullptr;
    }
    variables["first"] = kLinearPerPage;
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

// Reads one page of the `issues` list. The sync deletes cached rows that a complete list does not name, so an answer
// that does not show its rows, or whether more follow, is an error and never "that was all".
Result<IssuesPage, TrackerError> ReadIssuesPage(const nlohmann::json& issues) {
    using PageResult = Result<IssuesPage, TrackerError>;
    const auto nodes = issues.find("nodes");
    if (nodes == issues.end() || !nodes->is_array()) {
        return PageResult::Err(TrackerErrorParse("Linear GraphQL response missing data.issues.nodes"));
    }
    if (nodes->size() > static_cast<std::size_t>(kLinearPerPage)) {
        return PageResult::Err(TrackerErrorParse("Linear returned more issues than one page holds"));
    }
    const nlohmann::json::json_pointer hasNextPath("/pageInfo/hasNextPage");
    if (!issues.contains(hasNextPath) || !issues.at(hasNextPath).is_boolean()) {
        return PageResult::Err(TrackerErrorParse("Linear GraphQL response missing data.issues.pageInfo.hasNextPage"));
    }
    IssuesPage out;
    out.HasNext = issues.at(hasNextPath).get<bool>();
    out.EndCursor = StringOrEmpty(issues.at("pageInfo"), "endCursor");
    out.Tickets = MapLinearIssueNodesToTickets(*nodes);
    out.Tickets.erase(std::remove_if(out.Tickets.begin(), out.Tickets.end(),
                                     [](const CachedTicket& ticket) {
                                         ParsedLinearIssueKey key;
                                         return !ParseLinearIssueKey(ticket.id, key);
                                     }),
                      out.Tickets.end());
    out.RowsSkipped = out.Tickets.size() != nodes->size();
    return PageResult::Ok(std::move(out));
}

// Fetch and map one issues page.
Result<IssuesPage, TrackerError> FetchIssuesPage(const LinearRequestAuth& auth, const nlohmann::json& variables,
                                                 const std::function<bool()>& shouldCancel) {
    const Result<nlohmann::json, TrackerError> fetched =
        PostLinearObjectQuery(auth, kIssuesQuery, variables, "issues", shouldCancel);
    return fetched ? ReadIssuesPage(fetched.value()) : Result<IssuesPage, TrackerError>::Err(fetched.error());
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

// Clauses [begin, begin + kLinearKeysPerRequest) as one `or` filter, on the issue itself or on its parent.
nlohmann::json KeyBatchFilter(const nlohmann::json& clauses, std::size_t begin, bool onParent) {
    const std::size_t end = (std::min)(begin + kLinearKeysPerRequest, clauses.size());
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

// One page of the issues `filter` matches. An Err keeps the failure's kind, except as NotAboutTheKeys says.
Result<IssuesPage, TrackerError> FetchKeyedIssuesPage(const LinearRequestAuth& auth, const nlohmann::json& filter,
                                                      const std::string& cursor,
                                                      const std::function<bool()>& cancelled) {
    using PageResult = Result<IssuesPage, TrackerError>;
    if (cancelled && cancelled()) {
        return PageResult::Err(TrackerErrorCancelled());
    }
    PageResult page = FetchIssuesPage(auth, BuildIssuesVariables(filter, cursor), cancelled);
    return page ? std::move(page) : PageResult::Err(NotAboutTheKeys(page.error()));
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

void MoveRowsInto(std::vector<CachedTicket>& rows, std::vector<CachedTicket>& page) {
    rows.insert(rows.end(), std::make_move_iterator(page.begin()), std::make_move_iterator(page.end()));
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
            FetchIssuesPage(auth, BuildIssuesVariables(filter, cursor), shouldCancel);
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
        // A key names one issue at most, so the answer for a batch fits one page.
        Result<IssuesPage, TrackerError> page = FetchKeyedIssuesPage(
            auth, KeyBatchFilter(clauses.value(), begin, /*onParent=*/false), std::string(), cancelled);
        if (!page) {
            LOG_ERROR("LinearIssueSearch: fetch by key failed — %s", page.error().Detail.c_str());
            return FetchResult::Err(page.error());
        }
        if (page.value().RowsSkipped || page.value().HasNext) {
            return FetchResult::Err(TrackerErrorParse("Linear did not return the issues that were asked for"));
        }
        KeepWantedRows(wanted, page.value().Tickets);
        MoveRowsInto(rows, page.value().Tickets);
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
        const nlohmann::json filter = KeyBatchFilter(clauses.value(), begin, /*onParent=*/true);
        std::string cursor;
        for (int pageNumber = 1;; ++pageNumber) {
            Result<IssuesPage, TrackerError> page = FetchKeyedIssuesPage(auth, filter, cursor, cancelled);
            if (!page) {
                LOG_ERROR("LinearIssueSearch: fetching sub-issues failed — %s", page.error().Detail.c_str());
                return FetchResult::Err(page.error());
            }
            MoveRowsInto(rows, page.value().Tickets);
            truncated = truncated || page.value().RowsSkipped;
            if (!page.value().HasNext) {
                break;
            }
            const std::string next = page.value().EndCursor;
            if (next.empty() || next == cursor || pageNumber == kLinearMaxChildPages) {
                LOG_WARN("LinearIssueSearch: sub-issues not read to the end (page %d)", pageNumber);
                truncated = true;
                break;
            }
            cursor = next;
        }
    }
    LOG_INFO("LinearIssueSearch: %zu parents → %zu sub-issues", parentKeys.size(), rows.size());
    return FetchResult::Ok(std::move(rows));
}

} // namespace linear
} // namespace smatchet
