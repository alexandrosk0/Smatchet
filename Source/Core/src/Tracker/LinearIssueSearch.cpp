#include "LinearIssueSearch.h"

#include "LinearClientHelpers.h"
#include "LinearGraphQl.h"
#include "LinearIssueMappingPure.h"
#include "LinearQueryFromJql.h"
#include "TunableLimits.h"
#include "Logger.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <iterator>
#include <map>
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

// Reads a list's `pageInfo`. Anything missing or of another type means "no next page".
void ReadPageInfo(const nlohmann::json& list, bool& outHasNext, std::string& outEndCursor) {
    outHasNext = false;
    outEndCursor.clear();
    const nlohmann::json::const_iterator pageInfo = list.find("pageInfo");
    if (pageInfo == list.end() || !pageInfo->is_object()) {
        return;
    }
    const nlohmann::json::const_iterator hasNext = pageInfo->find("hasNextPage");
    outHasNext = hasNext != pageInfo->end() && hasNext->is_boolean() && hasNext->get<bool>();
    const nlohmann::json::const_iterator endCursor = pageInfo->find("endCursor");
    if (endCursor != pageInfo->end() && endCursor->is_string()) {
        outEndCursor = endCursor->get<std::string>();
    }
}

// One issues page. Pure JSON → struct — no I/O.
struct IssuesPage {
    std::vector<CachedTicket> Tickets;
    bool HasNext = false;
    std::string EndCursor;
};

// Fetch and map one issues page.
Result<IssuesPage, TrackerError> FetchIssuesPage(const LinearRequestAuth& auth, const nlohmann::json& variables,
                                                 const std::function<bool()>& shouldCancel) {
    using PageResult = Result<IssuesPage, TrackerError>;
    const Result<nlohmann::json, TrackerError> fetched =
        PostLinearObjectQuery(auth, kIssuesQuery, variables, "issues", shouldCancel);
    if (!fetched) {
        return PageResult::Err(fetched.error());
    }
    IssuesPage out;
    const nlohmann::json& issues = fetched.value();
    const nlohmann::json::const_iterator nodes = issues.find("nodes");
    if (nodes != issues.end()) {
        out.Tickets = MapLinearIssueNodesToTickets(*nodes);
    }
    ReadPageInfo(issues, out.HasNext, out.EndCursor);
    return PageResult::Ok(std::move(out));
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
        *outFullSyncCompleted = reachedShortPage;
    }
    LOG_INFO("LinearIssueSearch::FetchIssuesViaGraphQl: fetched %zu issues (fullSync=%d)", results.size(),
             reachedShortPage ? 1 : 0);
    return results;
}

Result<std::vector<CachedTicket>, TrackerError>
FetchIssuesForKeysViaGraphQl(const std::string& apiUrl, const std::string& apiKey,
                             const std::vector<std::string>& issueKeys) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    std::vector<CachedTicket> outTickets;
    if (issueKeys.empty()) {
        return FetchResult::Ok(std::move(outTickets));
    }

    // Build an or:[{team,number}, ...] disjunction so all keys resolve in one
    // round-trip. A key that doesn't parse as TEAM-123 is a caller bug → Err.
    nlohmann::json orClauses = nlohmann::json::array();
    for (std::size_t i = 0; i < issueKeys.size(); ++i) {
        ParsedLinearIssueKey parsed;
        if (!ParseLinearIssueKey(issueKeys[i], parsed)) {
            return FetchResult::Err(TrackerErrorInvalidRequest(
                std::string("Invalid Linear issue key (expected TEAM-123): ") + issueKeys[i]));
        }
        nlohmann::json clause = nlohmann::json::object();
        clause["team"]["key"]["eq"] = parsed.TeamKey;
        clause["number"]["eq"] = parsed.Number;
        orClauses.push_back(clause);
    }
    nlohmann::json filter = nlohmann::json::object();
    filter["or"] = orClauses;

    // `first` covers the disjunction in one page; clamp to Linear's 250/page
    // ceiling so an oversized key list (well past any real use) isn't rejected.
    int firstCount = static_cast<int>(issueKeys.size());
    if (firstCount > 250) {
        firstCount = 250;
    }
    nlohmann::json variables = nlohmann::json::object();
    variables["filter"] = filter;
    variables["first"] = firstCount;
    variables["after"] = nullptr;
    LinearRequestAuth auth;
    auth.ApiUrl = apiUrl;
    auth.ApiKey = apiKey;
    Result<IssuesPage, TrackerError> fetched = FetchIssuesPage(auth, variables, nullptr);
    if (!fetched) {
        LOG_ERROR("LinearIssueSearch::FetchIssuesForKeysViaGraphQl: HTTP %d — %s", fetched.error().HttpStatus,
                  fetched.error().Detail.c_str());
        return FetchResult::Err(fetched.error());
    }
    outTickets = std::move(fetched.value().Tickets);
    LOG_INFO("LinearIssueSearch::FetchIssuesForKeysViaGraphQl: %zu keys → %zu tickets", issueKeys.size(),
             outTickets.size());
    return FetchResult::Ok(std::move(outTickets));
}

} // namespace linear
} // namespace smatchet
