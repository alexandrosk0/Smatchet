#include "JiraClient.h"

#include "JiraChangelogDeltaPure.h"
#include "JiraCommentMappingPure.h"
#include "JiraIssueMappingPure.h"
#include "Sync/JqlChangedSincePure.h"
#include "Tracker/JqlEscape.h"
#include "Tracker/SearchFetchGuards.h"
#include "TrackerFieldValueParser.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h"
#include "TrackerHttpUtils.h"
#include "JsonParseUtil.h"
#include "Tracker/JiraErrorMessagePure.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "Tracker/StreamedFetchCollect.h"
#include "StringUtil.h"

#include <algorithm>
#include <functional>
#include <iterator>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

// `outError` (optional) receives the failure's kind: a page the tracker refused or never answered keeps
// its HTTP classification (status 0 = Transport), so a caller can tell a retryable blip from a rejection.
bool JiraFetchIssueCommentsPages(const std::string& base, const cpr::Header& headers, const std::string& issueKey,
                                 nlohmann::json& outComments, TrackerError* outError = nullptr) {
    outComments = nlohmann::json::array();
    int startAt = 0;
    const int maxResults = 100;
    const int maxPages = 20;
    const auto fail = [&](TrackerError err) {
        if (outError != nullptr) {
            *outError = std::move(err);
        }
        return false;
    };

    for (int page = 0; page < maxPages; ++page) {
        const std::string commentsUrl = base + "/rest/api/3/issue/" + UrlEncode(issueKey) +
                                        "/comment?startAt=" + std::to_string(startAt) +
                                        "&maxResults=" + std::to_string(maxResults);
        auto commentsResp = TrackerGetLogged("JiraClient", commentsUrl, headers);
        if (commentsResp.status_code != 200) {
            LOG_WARN("JiraClient: failed to fetch comments for issue %s. HTTP %ld", issueKey.c_str(),
                     commentsResp.status_code);
            // Signal failure on a mid-stream page error rather than returning the pages gathered
            // so far — a partial-Ok would silently truncate the thread shown in the modal.
            return fail(ClassifyRejectedTrackerResponse(
                commentsResp, DescribeRejectedResponse("Comment fetch for " + issueKey, commentsResp)));
        }

        try {
            std::string parseErr;
            auto commentsJson = smatchet::json_safe::ParseBounded(commentsResp.text, parseErr);
            if (!parseErr.empty()) {
                LOG_WARN("JiraClient: failed to parse comments for issue %s: %s", issueKey.c_str(), parseErr.c_str());
                return fail(TrackerErrorParse("Comment page for " + issueKey + " did not parse: " + parseErr));
            }
            if (!commentsJson.contains("comments") || !commentsJson["comments"].is_array()) {
                LOG_WARN("JiraClient: comments endpoint for %s missing comments array.", issueKey.c_str());
                return fail(TrackerErrorParse("Comment page for " + issueKey + " has no comments array"));
            }

            const auto& pageComments = commentsJson["comments"];
            std::copy(pageComments.begin(), pageComments.end(), std::back_inserter(outComments));

            const int total = ParseJsonIntFieldLoose(commentsJson, "total", static_cast<int>(outComments.size()));
            const int pageCount = static_cast<int>(pageComments.size());
            const int reportedMaxResults = ParseJsonIntFieldLoose(commentsJson, "maxResults", pageCount);
            // Never step past the page size we asked for: a server-sent INT_MAX here would
            // overflow `startAt` on the next page.
            startAt += (reportedMaxResults > 0 && reportedMaxResults <= maxResults ? reportedMaxResults : pageCount);

            if (static_cast<int>(outComments.size()) >= total || pageCount == 0) {
                break;
            }
        } catch (const std::exception& ex) {
            LOG_WARN("JiraClient: failed to parse comments for issue %s: %s", issueKey.c_str(), ex.what());
            return fail(TrackerErrorParse("Comment page for " + issueKey + " did not parse: " + ex.what()));
        }
    }
    return true;
}

// Outcome of parsing + mapping one Jira search page. `Stop` ends the pagination loop; `Token`
// carries the next-page cursor when the loop should continue. Mirrors the original inline
// control-flow byte-for-byte (isLast / empty-token / parse-error early exits).
struct JiraSearchPageOutcome {
    bool Stop = false;          // terminate the pagination loop after this page
    bool EndedCleanly = false;  // value to assign to syncEndedCleanly
    bool HadFetchError = false; // when set, FetchError + Error carry the failure
    std::string FetchError;     // populated only when HadFetchError
    TrackerError Error;         // the failure's kind, classified where it happened; Detail == FetchError
    std::string NextToken;      // next-page cursor; always empty when Stop
    std::size_t Unreadable = 0; // issues of the page that could not be mapped to a row
};

// The banner text for a search page whose body did not parse; the parser detail stays in the log.
const char* const kJiraUnreadableSearchPage = "the Tracker returned an unreadable response (invalid JSON)";

const char* const kJiraUnreadableIssue = "The Tracker returned an unreadable response for this issue — try again.";

// Maps the body of one issue GET onto `outTickets`; false when it cannot be read.
bool AppendIssueFromBody(const std::string& body, const std::vector<std::string>& selectedFields,
                         const std::function<bool(const std::string&, nlohmann::json&)>& fetchIssueComments,
                         std::vector<CachedTicket>& outTickets) {
    std::string parseErr;
    const nlohmann::json issue = smatchet::json_safe::ParseBounded(body, parseErr);
    return parseErr.empty() &&
           smatchet::jira::AppendCachedTicketFromJiraSearchIssue(issue, selectedFields, fetchIssueComments, outTickets);
}

// Ends the page walk on a failure: the loop stops, the walk is not clean, and the failure keeps the
// kind its producer gave it (a bad response body is Parse; a local cache failure is not a tracker one).
JiraSearchPageOutcome FailJiraSearchPage(TrackerError error) {
    JiraSearchPageOutcome outcome;
    outcome.Stop = true;
    outcome.EndedCleanly = false;
    outcome.HadFetchError = true;
    outcome.FetchError = error.Detail;
    outcome.Error = std::move(error);
    return outcome;
}

// Hands one mapped page to the caller's batch callback. The callback belongs to the caller, and the
// sync's ends in the local SQLite cache write (TicketSyncService::QueueBatch), so a throw from it is a
// local failure: it is reported here, apart from the response-parse catch in ProcessJiraSearchPage,
// and never as "the Tracker returned an unreadable response" (#2590). The cache raises its own
// corruption latch and Repair notice; this message only says the fetched rows were not stored.
bool DeliverJiraSearchPage(int page, std::vector<CachedTicket>&& pageTickets, const JiraClient::BatchCallback& onBatch,
                           JiraSearchPageOutcome& outcome) {
    const std::size_t count = pageTickets.size();
    try {
        onBatch(std::move(pageTickets));
    } catch (const std::exception& ex) {
        LOG_ERROR("JiraClient: local cache write failed for page %d (%zu issues); the Tracker response was "
                  "valid: %s",
                  page, count, ex.what());
        outcome = FailJiraSearchPage(TrackerErrorUnknown(
            "the fetched issues could not be saved to the local database (a local cache error, not a Tracker one)"));
        return false;
    }
    return true;
}

// Phase: parse one search-page body, map its issues onto `summary` + the batch callback, and
// classify pagination. Reproduces the original inline per-page block exactly — including the
// per-issue map-failure logging, the cancel checks, and the isLast / empty-token branches.
JiraSearchPageOutcome
ProcessJiraSearchPage(int page, const std::string& responseText, const std::string& lastResponseBody,
                      const std::vector<std::string>& selectedFields,
                      const std::function<bool(const std::string&, nlohmann::json&)>& fetchIssueComments,
                      const JiraClient::BatchCallback& onBatch, const JiraClient::CancelCallback& shouldCancel,
                      TrackerIssueFetchSummary& summary) {
    JiraSearchPageOutcome outcome;
    try {
        std::string parseErr;
        auto json = smatchet::json_safe::ParseBounded(responseText, parseErr);
        if (!parseErr.empty()) {
            LOG_ERROR("JiraClient: JSON parse error on page %d: %s | response excerpt: %s", page, parseErr.c_str(),
                      RedactHttpBodyForLog(lastResponseBody).c_str());
            // Parser detail stays in the log line above; the banner shows actionable text.
            return FailJiraSearchPage(TrackerErrorParse(kJiraUnreadableSearchPage));
        }
        if (!json.contains("issues") || !json["issues"].is_array()) {
            LOG_WARN("JiraClient: page %d response has no 'issues' array. Body (truncated):\n%s", page,
                     RedactHttpBodyForLog(responseText).c_str());
            return FailJiraSearchPage(TrackerErrorParse("Jira search response missing 'issues' array."));
        }

        std::vector<CachedTicket> pageTickets;
        for (const auto& issue : json["issues"]) {
            if (shouldCancel && shouldCancel()) {
                break;
            }
            if (!smatchet::jira::AppendCachedTicketFromJiraSearchIssue(issue, selectedFields, fetchIssueComments,
                                                                       pageTickets)) {
                const std::string issueKey = issue.is_object() ? JsonGetStringIfString(issue, "key") : std::string();
                LOG_ERROR("JiraClient: JSON error on page %d while parsing issue %s", page,
                          issueKey.empty() ? "(unknown key)" : issueKey.c_str());
                ++outcome.Unreadable;
            }
        }

        if (shouldCancel && shouldCancel()) {
            outcome.Stop = true;
            outcome.EndedCleanly = false;
            return outcome;
        }

        size_t added = pageTickets.size();
        if (added == 0 && outcome.Unreadable != 0) {
            return FailJiraSearchPage(TrackerErrorParse("the Tracker returned issues that cannot be read"));
        }
        summary.FetchedCount += added;
        LOG_INFO("JiraClient: fetched page %d with %zu issues (total=%zu).", page, added, summary.FetchedCount);

        if (onBatch && added > 0 && !DeliverJiraSearchPage(page, std::move(pageTickets), onBatch, outcome)) {
            return outcome;
        }

        const bool isLast = json.value("isLast", true);
        std::string newToken = JsonGetStringIfString(json, "nextPageToken");
        if (json.contains("nextPageToken") && !json["nextPageToken"].is_null() && !json["nextPageToken"].is_string()) {
            LOG_WARN("JiraClient: page %d nextPageToken is not a string (JSON type: %s); pagination may stop.", page,
                     json["nextPageToken"].type_name());
        }
        if (isLast) {
            outcome.Stop = true;
            outcome.EndedCleanly = true;
            return outcome;
        }
        if (newToken.empty()) {
            LOG_WARN("JiraClient: page %d indicates more pages but nextPageToken is empty. Stopping pagination.", page);
            outcome.Stop = true;
            outcome.EndedCleanly = false;
            return outcome;
        }
        outcome.NextToken = std::move(newToken);
    } catch (const std::exception& ex) {
        // Only the response parse + mapping can reach here: the batch callback has its own catch above.
        LOG_ERROR("JiraClient: JSON parse error on page %d: %s | response excerpt: %s", page, ex.what(),
                  RedactHttpBodyForLog(lastResponseBody).c_str());
        return FailJiraSearchPage(TrackerErrorParse(kJiraUnreadableSearchPage));
    }
    return outcome;
}

// Phase: when a 200-OK sync yields zero issues with no error, confirm which account the API sees.
// Distinguishes authenticated-vs-anonymous 200 responses. Logs a WARN; no state mutation.
void JiraDiagnoseZeroIssueResult(const TrackerConfig& cfg, const std::string& base, const cpr::Header& headers,
                                 int fetchedPages, const std::function<bool()>& cancelled) {
    std::string who = cfg.Email;
    bool verifiedIdentity = false;
    std::string myselfUrl = base + "/rest/api/3/myself";
    auto myselfResp = TrackerGetLogged("JiraClient", myselfUrl, headers, cancelled);
    if (cancelled && cancelled()) {
        return; // the sync was told to stop: whatever came back says nothing about the account
    }
    if (myselfResp.status_code == 200) {
        try {
            std::string parseErr;
            auto me = smatchet::json_safe::ParseBounded(myselfResp.text, parseErr);
            if (!parseErr.empty()) {
                LOG_WARN("JiraClient: failed to parse /myself response: %s body=%s", parseErr.c_str(),
                         RedactHttpBodyForLog(myselfResp.text).c_str());
            } else {
                std::string name = me.value("displayName", std::string());
                std::string emailAddr = me.value("emailAddress", std::string());
                who = name.empty() ? emailAddr : (name + " <" + emailAddr + ">");
                verifiedIdentity = true;
            }
        } catch (const std::exception& ex) {
            LOG_WARN("JiraClient: failed to parse /myself response: %s body=%s", ex.what(),
                     RedactHttpBodyForLog(myselfResp.text).c_str());
        }
    }

    if (verifiedIdentity) {
        LOG_WARN("JiraClient: API returned 0 issues for your JQL after %d page(s). Verified identity: %s. "
                 "If the same URL in the browser shows issues, compare browser account/permissions with this API "
                 "identity.",
                 fetchedPages, who.c_str());
    } else {
        LOG_WARN("JiraClient: API returned 0 issues and /myself was not authenticated (HTTP %ld). "
                 "This usually means the app sent invalid credentials (often a truncated API token). "
                 "Re-open Preferences → Tracker → Backend & credentials and paste the full API token.",
                 myselfResp.status_code);
    }
}

// Trim leading/trailing spaces + tabs so JQL matches what you'd paste in the
// browser. Returns the trimmed copy.
std::string TrimJqlWhitespace(const std::string& raw) {
    std::string jqlRaw = raw;
    while (!jqlRaw.empty() && (jqlRaw.front() == ' ' || jqlRaw.front() == '\t'))
        jqlRaw.erase(0, 1);
    while (!jqlRaw.empty() && (jqlRaw.back() == ' ' || jqlRaw.back() == '\t'))
        jqlRaw.pop_back();
    return jqlRaw;
}

// Build the JQL key clause for the requested keys: a single equality match for
// one key, or an "in" list for several. Reads count keys from the given offset.
std::string BuildKeyInJql(const std::vector<std::string>& keys, std::size_t offset, std::size_t count) {
    // Issue keys come from the tracker server, so JQL-escape each through
    // tracker_jql::QuoteLiteral before adding the surrounding quotes — a `"` or `\`
    // in a key is escaped, never allowed to break out of the literal (security: E1).
    if (count == 1) {
        return "key = \"" + tracker_jql::QuoteLiteral(keys[offset]) + "\"";
    }
    std::string jql = "key in (";
    for (std::size_t i = 0; i < count; ++i) {
        if (i) {
            jql += ',';
        }
        jql += '"';
        jql += tracker_jql::QuoteLiteral(keys[offset + i]);
        jql += '"';
    }
    jql += ')';
    return jql;
}

// Build the JQL `parent` clause for the requested parent keys — the downward mirror of
// BuildKeyInJql. Same escaping contract (E1): every key is JQL-escaped through
// tracker_jql::QuoteLiteral before being wrapped in quotes.
std::string BuildParentInJql(const std::vector<std::string>& keys, std::size_t offset, std::size_t count) {
    if (count == 1) {
        return "parent = \"" + tracker_jql::QuoteLiteral(keys[offset]) + "\"";
    }
    std::string jql = "parent in (";
    for (std::size_t i = 0; i < count; ++i) {
        if (i) {
            jql += ',';
        }
        jql += '"';
        jql += tracker_jql::QuoteLiteral(keys[offset + i]);
        jql += '"';
    }
    jql += ')';
    return jql;
}

// Log a non-200 page response and return the summary fetch-error string.
std::string LogAndBuildPageFetchError(int page, const cpr::Response& response) {
    LOG_ERROR("JiraClient: failed to fetch issues page %d. HTTP %ld, error code %d.", page, response.status_code,
              static_cast<int>(response.error.code));
    if (response.status_code == 401 || response.status_code == 403 ||
        (response.text.find("authenticated") != std::string::npos)) {
        LOG_WARN("JiraClient: login failed. Check Email and API Token under Preferences → Tracker → Backend & "
                 "credentials.");
    }
    // Jira explains a refused query in the body; an HTTP error leaves the transport message empty.
    const std::string reason = response.error.message.empty()
                                   ? smatchet::jira::ExtractJiraErrorMessage(response.status_code, response.text)
                                   : response.error.message;
    LOG_WARN("JiraClient: page %d failed: %s", page, RedactHttpBodyForLog(reason).c_str());
    std::string msg = "HTTP " + std::to_string(response.status_code);
    // Promote the auth hint into the user-facing summary — it was log-only, leaving the
    // banner a bare status code with no next step on the most common failure.
    if (response.status_code == 401 || response.status_code == 403) {
        msg += " — authentication failed. Check Email and API Token under Preferences → Tracker → Backend & "
               "credentials.";
    } else if (!response.error.message.empty()) {
        msg += std::string(" ") + response.error.message;
    }
    return msg;
}

// Deduplicate + trim issue keys, preserving first-seen order.
std::vector<std::string> DedupeIssueKeys(const std::vector<std::string>& issueKeys) {
    std::vector<std::string> keys;
    keys.reserve(issueKeys.size());
    std::unordered_set<std::string> seen;
    for (const auto& k : issueKeys) {
        const std::string t = TrimCopy(k);
        if (t.empty() || !seen.insert(t).second) {
            continue;
        }
        keys.push_back(t);
    }
    return keys;
}

// Outcome of driving the /search/jql pagination loop for a prebuilt search URL.
struct JiraPageLoopResult {
    bool endedCleanly = false;    // every page consumed with a clean isLast (no abort / cap / error)
    int fetchedPages = 0;         // pages that returned HTTP 200 and were mapped
    bool tokenLeftover = false;   // a next-page cursor was still pending when the loop broke
    size_t totalFetchedBytes = 0; // cumulative response size (bytes) across all pages
};

// A guard that stopped the page loop leaves the result cut short: say so on the summary (a soft
// warning — the rows fetched are valid), so the sync shows a caveat instead of a plain success.
void AppendJiraTruncationWarning(TrackerIssueFetchSummary& summary, const std::string& warning) {
    LOG_WARN("JiraClient: %s", warning.c_str());
    summary.AppendWarning(warning);
}

// Drive the token-paginated /search/jql loop for `baseSearchUrl`, mapping each page through
// ProcessJiraSearchPage into `onBatch` and classifying failures onto `summary`. Extracted so the
// full sync (FetchIssuesStreamed) and the lightweight change-monitor probes share one copy of the
// loop instead of three near-identical clones (dup-gate). The caller owns everything AFTER the
// loop (zero-result diagnostics, FullSyncCompleted, key projection) so this stays generic.
JiraPageLoopResult
JiraRunSearchPageLoop(const std::string& baseSearchUrl, const cpr::Header& headers,
                      const std::vector<std::string>& selectedFields,
                      const std::function<bool(const std::string&, nlohmann::json&)>& fetchIssueComments,
                      const JiraClient::BatchCallback& onBatch, const JiraClient::CancelCallback& shouldCancel,
                      TrackerIssueFetchSummary& summary, const smatchet::search_guards::LoopCaps& caps) {
    JiraPageLoopResult result;
    std::size_t unreadable = 0;
    std::string nextPageToken;
    const int kMaxPages = caps.maxPages;
    const size_t kMaxTotalFetchBytes = caps.maxTotalFetchBytes;
    const size_t kMaxResultCount = caps.maxResultCount;
    const smatchet::search_guards::Deadline deadline(caps.maxTotalSeconds);
    bool guardWarned = false; // the size or count guard stopped the walk and said why, maybe on the last page

    for (int page = 1; page <= kMaxPages; ++page) {
        if (shouldCancel && shouldCancel()) {
            result.endedCleanly = false;
            break;
        }
        // Wall-clock guard: the pending cursor stays in nextPageToken, so the caller sees a partial walk.
        if (deadline.Expired()) {
            AppendJiraTruncationWarning(summary, "Jira fetch time limit reached; remaining issues not fetched. "
                                                 "Narrow the view's JQL.");
            result.endedCleanly = false;
            break;
        }

        std::string pageUrl = baseSearchUrl;
        if (!nextPageToken.empty()) {
            pageUrl += "&nextPageToken=" + UrlEncode(nextPageToken);
        }
        LOG_DEBUG("JiraClient: fetching issues page %d from URL: %s", page, pageUrl.c_str());

        // Thread the sync worker's cancellation token into the retry loop so an abort during a
        // backoff/retry window is honoured immediately, not only at the next page boundary.
        auto response = TrackerGetLogged("JiraClient", pageUrl, headers, shouldCancel);
        const std::string lastResponseBody = response.text;
        if (response.status_code != 200 && shouldCancel && shouldCancel()) {
            result.endedCleanly = false; // the sync was told to stop: no failure to report
            break;
        }
        if (response.status_code != 200) {
            summary.FetchError = LogAndBuildPageFetchError(page, response);
            // 2xx-other would map to Ok() in FromHttpStatus (FIX-1 precedent) — wrap Unknown.
            summary.Error =
                (response.status_code >= 200 && response.status_code < 300)
                    ? TrackerErrorUnknown(summary.FetchError, static_cast<int>(response.status_code))
                    : TrackerErrorFromHttpStatus(static_cast<int>(response.status_code), summary.FetchError);
            break;
        }

        result.fetchedPages++;

        // Track cumulative response size for total-fetch guard.
        result.totalFetchedBytes += lastResponseBody.size();
        if (result.totalFetchedBytes > kMaxTotalFetchBytes) {
            AppendJiraTruncationWarning(summary, "Jira result size exceeded " +
                                                     std::to_string(kMaxTotalFetchBytes / 1024 / 1024) +
                                                     " MB; remaining issues not fetched. Narrow the view's JQL.");
            guardWarned = true;
            result.endedCleanly = false;
            break;
        }

        JiraSearchPageOutcome outcome = ProcessJiraSearchPage(page, response.text, lastResponseBody, selectedFields,
                                                              fetchIssueComments, onBatch, shouldCancel, summary);
        unreadable += outcome.Unreadable;
        if (outcome.HadFetchError) {
            // The kind travels from the producer: a body-shape problem is Parse, a local cache write
            // failure is not a tracker failure and must not be reported as one.
            summary.FetchError = std::move(outcome.FetchError);
            summary.Error = std::move(outcome.Error);
        }

        // Guard result count to prevent memory exhaustion from massive result sets. The cap is a soft
        // bound rounded up to a whole page, and it only counts as truncation when more pages remain:
        // a walk that just finished its last page is complete however many rows it held.
        if (summary.FetchedCount >= kMaxResultCount && !outcome.Stop && !outcome.NextToken.empty()) {
            AppendJiraTruncationWarning(summary, "Jira result count reached " + std::to_string(kMaxResultCount) +
                                                     " issues; remaining issues not fetched. Narrow the view's JQL.");
            guardWarned = true;
            result.endedCleanly = false;
            break;
        }

        // Carry this page's cursor BEFORE the Stop check: a Stop outcome never carries a next token,
        // so this clears the previous page's (already-consumed) token. Without it a clean multi-page
        // walk ended with the prior page's token still set, `tokenLeftover` read true, and every
        // caller gating on it rejected any query spanning more than one page as a partial walk.
        nextPageToken = std::move(outcome.NextToken);
        if (outcome.Stop) {
            result.endedCleanly = outcome.EndedCleanly;
            break;
        }
    }

    // Non-empty only when the loop broke before consuming a page's cursor (page cap, size/count
    // cap, pre-request cancel, HTTP error); every Stop outcome clears it.
    result.tokenLeftover = !nextPageToken.empty();
    if (!guardWarned && result.fetchedPages >= kMaxPages && result.tokenLeftover) {
        AppendJiraTruncationWarning(summary, "Jira pagination page cap (" + std::to_string(kMaxPages) +
                                                 ") reached; remaining issues not fetched. Narrow the view's JQL.");
    }
    if (unreadable != 0) {
        // The walk does not know every row of the view, so the rows it did not see must stay cached.
        AppendJiraTruncationWarning(summary, std::to_string(unreadable) +
                                                 " Jira issue(s) could not be read; the rows saved before are kept.");
        result.endedCleanly = false;
    }
    return result;
}

} // namespace

TrackerIssueFetchSummary JiraClient::FetchIssuesStreamed(const BatchCallback& onBatch,
                                                         const CancelCallback& shouldCancel,
                                                         const TrackerConfig* configOverride,
                                                         const ViewsStore* viewsOverride) {

    TrackerIssueFetchSummary summary;

    TrackerConfig cfgStorage;
    const TrackerConfig* cfgPtr = configOverride;
    if (!cfgPtr) {
        cfgStorage = ConfigManager::Load();
        cfgPtr = &cfgStorage;
    }
    const TrackerConfig& cfg = *cfgPtr;

    if (cfg.ApiToken.empty() || cfg.Domain.empty()) {
        LOG_WARN("JiraClient: missing API token or domain; skipping FetchIssues.");
        summary.FetchError = "Missing Tracker domain or API token.";
        summary.Error = TrackerErrorInvalidRequest(summary.FetchError);
        return summary;
    }

    std::string base = NormalizeBaseUrl(cfg.Domain);

    const std::string jqlRaw =
        TrimJqlWhitespace(cfg.JqlQuery.empty() ? std::string("assignee=currentUser()") : cfg.JqlQuery);
    const std::string jqlEncoded = UrlEncode(jqlRaw);

    // Prefer the active view's field list as the single source of truth.
    ViewsStore viewsStorage;
    const ViewsStore* viewsPtr = viewsOverride;
    if (!viewsPtr) {
        viewsStorage = ConfigManager::LoadViewsOrBootstrap(cfg);
        viewsPtr = &viewsStorage;
    }
    const ViewsStore& viewStore = *viewsPtr;

    std::vector<std::string> fieldsList;
    std::vector<std::string> selectedFields;
    smatchet::jira::BuildFetchFieldListsFromView(viewStore, fieldsList, selectedFields);
    const std::string fields = JoinStrings(fieldsList, ",");

    // Use the new Jira Cloud search endpoint as per Atlassian migration guidance.
    std::string baseSearchUrl =
        smatchet::jira::BuildJiraSearchUrl(base, jqlEncoded, smatchet::search_guards::kPageSize, fields,
                                           smatchet::jira::NeedsChangelogExpand(selectedFields));

    const cpr::Header headers = BuildTrackerHeaders(cfg);
    auto fetchIssueComments = [&](const std::string& issueKey, nlohmann::json& outComments) -> bool {
        return JiraFetchIssueCommentsPages(base, headers, issueKey, outComments);
    };

    const JiraPageLoopResult loop =
        JiraRunSearchPageLoop(baseSearchUrl, headers, selectedFields, fetchIssueComments, onBatch, shouldCancel,
                              summary, smatchet::search_guards::JiraCaps());

    summary.FullSyncCompleted = loop.endedCleanly && loop.fetchedPages > 0 && (!shouldCancel || !shouldCancel());

    // A cancelled sync also ends with no issues and no error, but there is nothing to diagnose.
    if (summary.FetchedCount == 0 && summary.FetchError.empty() && (!shouldCancel || !shouldCancel())) {
        JiraDiagnoseZeroIssueResult(cfg, base, headers, loop.fetchedPages, shouldCancel);
    }

    return summary;
}

Result<std::vector<CachedTicket>, TrackerError>
JiraClient::FetchIssuesForKeys(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                               const ViewsStore& viewStore) {
    return FetchIssuesForKeysCancellable(cfg, issueKeys, viewStore, CancelCallback());
}

Result<std::vector<CachedTicket>, TrackerError>
JiraClient::FetchIssuesForKeysCancellable(const TrackerConfig& callerCfg, const std::vector<std::string>& issueKeys,
                                          const ViewsStore& viewStore, const CancelCallback& shouldCancel) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    std::vector<CachedTicket> outTickets;
    std::string outError;
    if (issueKeys.empty()) {
        return FetchResult::Ok(std::move(outTickets));
    }
    TrackerConfig siteCfg;
    TrackerError siteError;
    const TrackerConfig& cfg = AuthedSiteConfig(callerCfg, siteCfg, siteError);
    if (!siteError.IsOk()) {
        return FetchResult::Err(siteError);
    }

    const std::vector<std::string> keys = DedupeIssueKeys(issueKeys);
    if (keys.empty()) {
        return FetchResult::Ok(std::move(outTickets));
    }

    std::vector<std::string> fieldsList;
    std::vector<std::string> selectedFields;
    smatchet::jira::BuildFetchFieldListsFromView(viewStore, fieldsList, selectedFields);
    const std::string fields = JoinStrings(fieldsList, ",");

    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const cpr::Header headers = BuildTrackerHeaders(cfg);
    auto fetchIssueComments = [&](const std::string& issueKey, nlohmann::json& outComments) -> bool {
        return JiraFetchIssueCommentsPages(base, headers, issueKey, outComments);
    };

    constexpr std::size_t kMaxKeysPerRequest = 40;
    for (size_t offset = 0; offset < keys.size(); offset += kMaxKeysPerRequest) {
        const size_t n = (std::min)(kMaxKeysPerRequest, keys.size() - offset);
        const std::string jql = BuildKeyInJql(keys, offset, n);
        const std::string jqlEncoded = UrlEncode(jql);
        const std::string pageUrl = smatchet::jira::BuildJiraSearchUrl(
            base, jqlEncoded, static_cast<int>(n), fields, smatchet::jira::NeedsChangelogExpand(selectedFields));

        auto response = TrackerGetLogged("JiraClient", pageUrl, headers, shouldCancel);
        if (response.status_code != 200) {
            if (shouldCancel && shouldCancel()) {
                return FetchResult::Err(TrackerErrorCancelled());
            }
            outError =
                "Fetch by key failed: " + smatchet::jira::ExtractJiraErrorMessage(response.status_code, response.text);
            LOG_WARN("JiraClient::FetchIssuesForKeys: %s", outError.c_str());
            return FetchResult::Err(ClassifyRejectedHttpStatus(response.status_code, outError));
        }
        try {
            std::string parseErr;
            auto json = smatchet::json_safe::ParseBounded(response.text, parseErr);
            if (!parseErr.empty()) {
                LOG_ERROR("JiraClient: fetch-by-key parse failed: %s", parseErr.c_str());
                return FetchResult::Err(TrackerErrorParse(kJiraUnreadableIssue));
            }
            if (!json.contains("issues") || !json["issues"].is_array()) {
                outError = "Fetch by key: response missing issues array.";
                return FetchResult::Err(TrackerErrorParse(outError));
            }
            std::unordered_set<std::string> fetchedKeys;
            for (const auto& issue : json["issues"]) {
                const std::string issueKey = issue.is_object() ? JsonGetStringIfString(issue, "key") : std::string();
                if (smatchet::jira::AppendCachedTicketFromJiraSearchIssue(issue, selectedFields, fetchIssueComments,
                                                                          outTickets)) {
                    fetchedKeys.insert(issueKey);
                } else {
                    LOG_WARN("JiraClient::FetchIssuesForKeys: failed to parse issue %s",
                             issueKey.empty() ? "(unknown)" : issueKey.c_str());
                }
            }
            if (n == 1) {
                const std::string& requestedKey = keys[offset];
                if (!requestedKey.empty() && fetchedKeys.count(requestedKey) == 0) {
                    const std::string issueUrl = smatchet::jira::BuildJiraIssueUrl(
                        base, UrlEncode(requestedKey), fields, smatchet::jira::NeedsChangelogExpand(selectedFields));
                    auto issueResp = TrackerGetLogged("JiraClient", issueUrl, headers, shouldCancel);
                    if (shouldCancel && shouldCancel()) {
                        return FetchResult::Err(TrackerErrorCancelled());
                    }
                    // Among several keys the unreadable one is only skipped. Alone it is an error: an empty answer
                    // would say that the issue is gone.
                    if (issueResp.status_code == 200 &&
                        !AppendIssueFromBody(issueResp.text, selectedFields, fetchIssueComments, outTickets)) {
                        LOG_WARN("JiraClient::FetchIssuesForKeys: unreadable answer for %s", requestedKey.c_str());
                        if (keys.size() == 1) {
                            return FetchResult::Err(TrackerErrorParse(kJiraUnreadableIssue));
                        }
                    }
                }
            }
        } catch (const std::exception& ex) {
            LOG_ERROR("JiraClient: fetch-by-key parse failed: %s", ex.what());
            return FetchResult::Err(TrackerErrorParse(kJiraUnreadableIssue));
        }
    }
    return FetchResult::Ok(std::move(outTickets));
}

Result<std::vector<CachedTicket>, TrackerError>
JiraClient::FetchChildrenOfKeys(const TrackerConfig& cfg, const std::vector<std::string>& parentKeys,
                                const ViewsStore& viewStore) {
    return FetchChildrenOfKeysCancellable(cfg, parentKeys, viewStore, CancelCallback());
}

Result<std::vector<CachedTicket>, TrackerError>
JiraClient::FetchChildrenOfKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& parentKeys,
                                           const ViewsStore& viewStore, const CancelCallback& shouldCancel) {
    bool truncated = false;
    return FetchChildrenOfKeysReportingTruncation(cfg, parentKeys, viewStore, shouldCancel, truncated);
}

Result<std::vector<CachedTicket>, TrackerError>
JiraClient::FetchChildrenOfKeysReportingTruncation(const TrackerConfig& cfg, const std::vector<std::string>& parentKeys,
                                                   const ViewsStore& viewStore, const CancelCallback& shouldCancel,
                                                   bool& truncated) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    truncated = false;
    std::vector<CachedTicket> outTickets;
    std::string outError;
    if (parentKeys.empty()) {
        return FetchResult::Ok(std::move(outTickets));
    }
    if (!EnsureTrackerAuthConfig(cfg, outError)) {
        return FetchResult::Err(TrackerErrorAuth(outError));
    }

    const std::vector<std::string> keys = DedupeIssueKeys(parentKeys);
    if (keys.empty()) {
        return FetchResult::Ok(std::move(outTickets));
    }

    std::vector<std::string> fieldsList;
    std::vector<std::string> selectedFields;
    smatchet::jira::BuildFetchFieldListsFromView(viewStore, fieldsList, selectedFields);
    const std::string fields = JoinStrings(fieldsList, ",");

    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const cpr::Header headers = BuildTrackerHeaders(cfg);
    auto fetchIssueComments = [&](const std::string& issueKey, nlohmann::json& outComments) -> bool {
        return JiraFetchIssueCommentsPages(base, headers, issueKey, outComments);
    };

    // Unlike FetchIssuesForKeys (`key = X` matches at most one issue per requested key, so
    // maxResults == key count is a safe upper bound), a single parent can have arbitrarily many
    // children — an epic with 50 stories, say. So each parent-key batch's result set is paged
    // properly via nextPageToken, independent of how many keys are in the `parent in (...)`
    // clause. kMaxPagesPerBatch bounds worst-case pathological data (one parent-key batch with
    // more than kMaxPagesPerBatch * kPageSize children). Every sync asks the same way, so children
    // past the cap are not loaded by any sync; hitting it is logged and reported through `truncated`, so
    // the walk keeps the children cached earlier instead of purging them.
    constexpr std::size_t kMaxKeysPerRequest = 40;
    constexpr int kMaxPagesPerBatch = 50;
    constexpr int kPageSize = 100;
    for (size_t offset = 0; offset < keys.size(); offset += kMaxKeysPerRequest) {
        const size_t n = (std::min)(kMaxKeysPerRequest, keys.size() - offset);
        const std::string jql = BuildParentInJql(keys, offset, n);
        const std::string jqlEncoded = UrlEncode(jql);

        std::string nextPageToken;
        for (int page = 0; page < kMaxPagesPerBatch; ++page) {
            std::string pageUrl = smatchet::jira::BuildJiraSearchUrl(
                base, jqlEncoded, kPageSize, fields, smatchet::jira::NeedsChangelogExpand(selectedFields));
            if (!nextPageToken.empty()) {
                pageUrl += "&nextPageToken=" + UrlEncode(nextPageToken);
            }

            auto response = TrackerGetLogged("JiraClient", pageUrl, headers, shouldCancel);
            if (response.status_code != 200) {
                if (shouldCancel && shouldCancel()) {
                    return FetchResult::Err(TrackerErrorCancelled());
                }
                outError = "Fetch children failed: " +
                           smatchet::jira::ExtractJiraErrorMessage(response.status_code, response.text);
                LOG_WARN("JiraClient::FetchChildrenOfKeys: %s", outError.c_str());
                return FetchResult::Err(ClassifyRejectedHttpStatus(response.status_code, outError));
            }
            try {
                std::string parseErr;
                auto json = smatchet::json_safe::ParseBounded(response.text, parseErr);
                if (!parseErr.empty()) {
                    LOG_ERROR("JiraClient: fetch-children parse failed: %s", parseErr.c_str());
                    outError = "The Tracker returned an unreadable response for these children — try again.";
                    return FetchResult::Err(TrackerErrorParse(outError));
                }
                if (!json.contains("issues") || !json["issues"].is_array()) {
                    outError = "Fetch children: response missing issues array.";
                    return FetchResult::Err(TrackerErrorParse(outError));
                }
                for (const auto& issue : json["issues"]) {
                    if (!smatchet::jira::AppendCachedTicketFromJiraSearchIssue(issue, selectedFields,
                                                                               fetchIssueComments, outTickets)) {
                        const std::string issueKey =
                            issue.is_object() ? JsonGetStringIfString(issue, "key") : std::string();
                        LOG_WARN("JiraClient::FetchChildrenOfKeys: failed to parse issue %s",
                                 issueKey.empty() ? "(unknown)" : issueKey.c_str());
                        // The child exists: an incomplete result keeps its cached row.
                        truncated = true;
                    }
                }
                const bool isLast = json.value("isLast", true);
                if (isLast) {
                    break;
                }
                std::string newToken = JsonGetStringIfString(json, "nextPageToken");
                if (newToken.empty()) {
                    LOG_WARN("JiraClient::FetchChildrenOfKeys: page indicates more results but nextPageToken is "
                             "empty. Stopping pagination for this parent-key batch.");
                    truncated = true;
                    break;
                }
                nextPageToken = std::move(newToken);
                if (page == kMaxPagesPerBatch - 1) {
                    LOG_WARN("JiraClient::FetchChildrenOfKeys: hit the %d-page cap for one parent-key batch; "
                             "the remaining children are not loaded.",
                             kMaxPagesPerBatch);
                    truncated = true;
                }
            } catch (const std::exception& ex) {
                LOG_ERROR("JiraClient: fetch-children parse failed: %s", ex.what());
                outError = "The Tracker returned an unreadable response for these children — try again.";
                return FetchResult::Err(TrackerErrorParse(outError));
            }
        }
    }
    return FetchResult::Ok(std::move(outTickets));
}

// SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated FetchIssuesChangedSince signature; owner=tracker-backend; revisit=never)
Result<std::vector<CachedTicket>, TrackerError>
JiraClient::FetchIssuesChangedSince(const TrackerConfig& cfg, const ViewsStore& views, std::chrono::seconds window,
                                    const std::vector<std::string>& /*salientFields*/) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    // The lightweight change probe: wrap the pane's view JQL in a server-side `updated >= -Nm`
    // window so an idle poll returns a near-empty page instead of the whole view. We keep the
    // view's own field list (not just `salientFields`) so the cache rows patched from the result
    // stay complete — the `updated` filter is what makes this cheap, not narrowing the columns.
    std::string outError;
    if (!EnsureTrackerAuthConfig(cfg, outError)) {
        return FetchResult::Err(TrackerErrorAuth(outError));
    }

    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const std::string jqlRaw =
        TrimJqlWhitespace(cfg.JqlQuery.empty() ? std::string("assignee=currentUser()") : cfg.JqlQuery);
    // window already carries AppController's margin; round up to whole minutes (Jira `updated` has
    // minute granularity) and clamp to >= 1 so a sub-minute window still probes.
    const int minutes = smatchet::ChangedSinceWindowMinutes(window);
    const std::string windowedJql = smatchet::WrapJqlChangedWithin(jqlRaw, minutes);
    const std::string jqlEncoded = UrlEncode(windowedJql);

    std::vector<std::string> fieldsList;
    std::vector<std::string> selectedFields;
    smatchet::jira::BuildFetchFieldListsFromView(views, fieldsList, selectedFields);
    const std::string fields = JoinStrings(fieldsList, ",");

    const std::string baseSearchUrl =
        smatchet::jira::BuildJiraSearchUrl(base, jqlEncoded, smatchet::search_guards::kPageSize, fields,
                                           smatchet::jira::NeedsChangelogExpand(selectedFields));
    const cpr::Header headers = BuildTrackerHeaders(cfg);
    auto fetchIssueComments = [&](const std::string& issueKey, nlohmann::json& outComments) -> bool {
        return JiraFetchIssueCommentsPages(base, headers, issueKey, outComments);
    };

    TrackerIssueFetchSummary summary;
    JiraPageLoopResult loop;
    std::vector<CachedTicket> results =
        smatchet::tracker::CollectStreamedTickets([&](const BatchCallback& onBatch, const CancelCallback& neverCancel) {
            loop = JiraRunSearchPageLoop(baseSearchUrl, headers, selectedFields, fetchIssueComments, onBatch,
                                         neverCancel, summary, smatchet::search_guards::ProbeCaps());
        });

    if (!summary.FetchError.empty()) {
        return FetchResult::Err(summary.Error.Kind != TrackerErrorKind::None ? summary.Error
                                                                             : TrackerErrorUnknown(summary.FetchError));
    }
    // A capped/partial page walk is NOT an authoritative changed-since snapshot; refusing it keeps
    // the monitor's membership reconcile from acting on a truncated list (mirrors the default impl).
    if (!loop.endedCleanly || loop.tokenLeftover) {
        return FetchResult::Err(TrackerErrorUnknown("changed-since probe returned a partial page walk"));
    }
    return FetchResult::Ok(std::move(results));
}

namespace {
/// Runs one roster query (`fields=updated`, no bodies) for `jqlRaw` and appends its entries to `roster`.
/// Returns the failure (kind preserved), a Cancelled error when `shouldCancel` fired, or Ok; `complete` is
/// false when a cap cut the walk short (the caller decides what an incomplete answer is worth).
TrackerError RunJiraRosterQuery(const std::string& base, const cpr::Header& headers, const std::string& jqlRaw,
                                int pageSize, const smatchet::search_guards::LoopCaps& caps,
                                const JiraClient::CancelCallback& shouldCancel, TrackerRoster& roster, bool& complete,
                                std::string& warning) {
    const std::string baseSearchUrl =
        smatchet::jira::BuildJiraSearchUrl(base, UrlEncode(jqlRaw), pageSize, "updated", false);
    const std::vector<std::string> selectedFields = {"updated"};
    auto noComments = [](const std::string&, nlohmann::json&) -> bool { return true; };
    auto onBatch = [&](std::vector<CachedTicket>&& batch) {
        for (std::size_t i = 0; i < batch.size(); ++i) {
            if (!batch[i].id.empty()) {
                TrackerRosterEntry entry;
                entry.Key = batch[i].id;
                entry.Updated = batch[i].GetFieldValue("updated");
                roster.Entries.push_back(std::move(entry));
            }
        }
    };
    TrackerIssueFetchSummary summary;
    const JiraPageLoopResult loop =
        JiraRunSearchPageLoop(baseSearchUrl, headers, selectedFields, noComments, onBatch, shouldCancel, summary, caps);
    if (shouldCancel && shouldCancel()) {
        return TrackerErrorCancelled();
    }
    if (!summary.FetchError.empty()) {
        return summary.Error.Kind != TrackerErrorKind::None ? summary.Error : TrackerErrorUnknown(summary.FetchError);
    }
    warning = summary.Warning;
    complete = loop.endedCleanly && !loop.tokenLeftover && loop.fetchedPages > 0 && warning.empty();
    return TrackerError::Ok();
}

constexpr std::size_t kJiraRosterKeysPerRequest = 40;
} // namespace

Result<TrackerRoster, TrackerError> JiraClient::FetchViewRoster(const TrackerConfig& cfg, const ViewsStore& /*views*/,
                                                                const CancelCallback& shouldCancel) {
    using RosterResult = Result<TrackerRoster, TrackerError>;
    // The view's full JQL with `fields=updated`: each issue rides back as its key and last-updated stamp
    // only. No expand, no comments - a page is a few dozen bytes per row, which is what lets a reload
    // learn which tickets changed without downloading any of them.
    std::string outError;
    if (!EnsureTrackerAuthConfig(cfg, outError)) {
        return RosterResult::Err(TrackerErrorAuth(outError));
    }
    const std::string jqlRaw =
        TrimJqlWhitespace(cfg.JqlQuery.empty() ? std::string("assignee=currentUser()") : cfg.JqlQuery);
    TrackerRoster roster;
    bool complete = false;
    const TrackerError err = RunJiraRosterQuery(
        NormalizeBaseUrl(cfg.Domain), BuildTrackerHeaders(cfg), jqlRaw, smatchet::search_guards::kJiraRosterPageSize,
        smatchet::search_guards::JiraCaps(), shouldCancel, roster, complete, roster.Warning);
    if (!err.IsOk()) {
        return RosterResult::Err(err);
    }
    roster.Complete = complete;
    return RosterResult::Ok(std::move(roster));
}

Result<TrackerRoster, TrackerError> JiraClient::FetchRosterForKeys(const TrackerConfig& cfg,
                                                                   const std::vector<std::string>& keys,
                                                                   const CancelCallback& shouldCancel) {
    using RosterResult = Result<TrackerRoster, TrackerError>;
    std::string outError;
    if (!EnsureTrackerAuthConfig(cfg, outError)) {
        return RosterResult::Err(TrackerErrorAuth(outError));
    }
    const std::vector<std::string> deduped = DedupeIssueKeys(keys);
    TrackerRoster roster;
    roster.Complete = true;
    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const cpr::Header headers = BuildTrackerHeaders(cfg);
    const smatchet::search_guards::LoopCaps probe = smatchet::search_guards::ProbeCaps();
    for (std::size_t offset = 0; offset < deduped.size(); offset += kJiraRosterKeysPerRequest) {
        const std::size_t n = (std::min)(kJiraRosterKeysPerRequest, deduped.size() - offset);
        bool complete = false;
        std::string warning;
        const TrackerError err =
            RunJiraRosterQuery(base, headers, BuildKeyInJql(deduped, offset, n), static_cast<int>(n),
                               // One page of exactly `n` keys: never more pages or rows.
                               smatchet::search_guards::LoopCaps{1, n, probe.maxTotalFetchBytes, probe.maxTotalSeconds},
                               shouldCancel, roster, complete, warning);
        if (!err.IsOk()) {
            return RosterResult::Err(err);
        }
        roster.Complete = roster.Complete && complete;
        roster.AppendWarningText(warning);
    }
    return RosterResult::Ok(std::move(roster));
}

Result<TrackerRoster, TrackerError> JiraClient::FetchChildRosterOfKeys(const TrackerConfig& cfg,
                                                                       const std::vector<std::string>& parentKeys,
                                                                       const CancelCallback& shouldCancel) {
    using RosterResult = Result<TrackerRoster, TrackerError>;
    std::string outError;
    if (!EnsureTrackerAuthConfig(cfg, outError)) {
        return RosterResult::Err(TrackerErrorAuth(outError));
    }
    const std::vector<std::string> deduped = DedupeIssueKeys(parentKeys);
    TrackerRoster roster;
    roster.Complete = true;
    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const cpr::Header headers = BuildTrackerHeaders(cfg);
    for (std::size_t offset = 0; offset < deduped.size(); offset += kJiraRosterKeysPerRequest) {
        const std::size_t n = (std::min)(kJiraRosterKeysPerRequest, deduped.size() - offset);
        bool complete = false;
        std::string warning;
        const TrackerError err = RunJiraRosterQuery(
            base, headers, BuildParentInJql(deduped, offset, n), smatchet::search_guards::kJiraRosterPageSize,
            smatchet::search_guards::ProbeCaps(), shouldCancel, roster, complete, warning);
        if (!err.IsOk()) {
            return RosterResult::Err(err);
        }
        roster.Complete = roster.Complete && complete;
        roster.AppendWarningText(warning);
    }
    return RosterResult::Ok(std::move(roster));
}

Result<std::vector<std::string>, TrackerError> JiraClient::FetchIssueKeysForView(const TrackerConfig& cfg,
                                                                                 const ViewsStore& /*views*/) {
    using KeysResult = Result<std::vector<std::string>, TrackerError>;
    // Keys-only membership snapshot for the disappearance reconcile: the view's full JQL (NO
    // `updated` window — we need the whole current membership) with `fields=*none` so each issue
    // rides back as just its top-level key. A backend that rejects `*none` fails this fetch, which
    // the monitor treats as a non-destructive skip of the reconcile for this cycle.
    std::string outError;
    if (!EnsureTrackerAuthConfig(cfg, outError)) {
        return KeysResult::Err(TrackerErrorAuth(outError));
    }

    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const std::string jqlRaw =
        TrimJqlWhitespace(cfg.JqlQuery.empty() ? std::string("assignee=currentUser()") : cfg.JqlQuery);
    const std::string jqlEncoded = UrlEncode(jqlRaw);
    const std::string baseSearchUrl =
        smatchet::jira::BuildJiraSearchUrl(base, jqlEncoded, smatchet::search_guards::kPageSize, "*none", false);
    const cpr::Header headers = BuildTrackerHeaders(cfg);

    // fields=*none ⇒ no per-field mapping; the ticket carries only its key (its `id`), which we
    // project out. Reuse the shared page loop so pagination/classification stay identical.
    const std::vector<std::string> selectedFields; // empty: keys only
    auto noComments = [](const std::string&, nlohmann::json&) -> bool { return true; };
    std::vector<std::string> keys;
    auto onBatch = [&](std::vector<CachedTicket>&& batch) {
        for (std::size_t i = 0; i < batch.size(); ++i) {
            if (!batch[i].id.empty()) {
                keys.push_back(batch[i].id);
            }
        }
    };
    auto shouldCancel = []() { return false; };
    TrackerIssueFetchSummary summary;
    const JiraPageLoopResult loop = JiraRunSearchPageLoop(baseSearchUrl, headers, selectedFields, noComments, onBatch,
                                                          shouldCancel, summary, smatchet::search_guards::ProbeCaps());

    if (!summary.FetchError.empty()) {
        return KeysResult::Err(summary.Error.Kind != TrackerErrorKind::None ? summary.Error
                                                                            : TrackerErrorUnknown(summary.FetchError));
    }
    if (!loop.endedCleanly || loop.tokenLeftover) {
        return KeysResult::Err(TrackerErrorUnknown("keys-only membership fetch returned a partial page walk"));
    }
    return KeysResult::Ok(std::move(keys));
}

Result<std::vector<TrackerFieldChange>, TrackerError>
JiraClient::FetchIssueFieldChanges(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                   const CancelCallback& shouldCancel) {
    using ChangesResult = Result<std::vector<TrackerFieldChange>, TrackerError>;
    std::vector<TrackerFieldChange> changes;
    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const cpr::Header headers = BuildTrackerHeaders(cfg);
    constexpr std::size_t kMaxKeysPerRequest = 40;
    for (std::size_t offset = 0; offset < issueKeys.size(); offset += kMaxKeysPerRequest) {
        const std::size_t count = (std::min)(kMaxKeysPerRequest, issueKeys.size() - offset);
        const std::string url = base +
                                "/rest/api/3/search/jql?jql=" + UrlEncode(BuildKeyInJql(issueKeys, offset, count)) +
                                "&maxResults=" + std::to_string(count) + "&fields=summary&expand=changelog";
        const auto response = TrackerGetLogged("JiraClient", url, headers, shouldCancel);
        if (response.status_code != 200) {
            if (shouldCancel && shouldCancel()) {
                return ChangesResult::Err(TrackerErrorCancelled());
            }
            return ChangesResult::Err(ClassifyRejectedHttpStatus(
                response.status_code, smatchet::jira::ExtractJiraErrorMessage(response.status_code, response.text)));
        }
        const nlohmann::json body = smatchet::json_safe::ParseBoundedOrDiscarded(response.text);
        if (!body.is_object() || !body.contains("issues") || !body["issues"].is_array()) {
            return ChangesResult::Err(TrackerErrorParse("field-change search returned an unexpected body"));
        }
        for (const nlohmann::json& issue : body["issues"]) {
            std::vector<TrackerFieldChange> rows = JiraChangelogDeltaPure::AllChangesFromIssueJson(issue);
            changes.insert(changes.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
        }
    }
    return ChangesResult::Ok(std::move(changes));
}

Result<bool, TrackerError> JiraClient::ProbeIssueExists(const TrackerConfig& cfg, const std::string& issueKey) {
    using ProbeResult = Result<bool, TrackerError>;
    // One cheap `GET /issue/{key}` to tell a deletion (404 → Ok(false)) apart from a ticket that
    // merely left the view (still 200 → Ok(true)). Any other non-200 is an inconclusive Err, which
    // the reconcile treats non-destructively (keeps the cache row).
    std::string outError;
    if (!EnsureTrackerAuthConfig(cfg, outError)) {
        return ProbeResult::Err(TrackerErrorAuth(outError));
    }
    if (issueKey.empty()) {
        return ProbeResult::Err(TrackerErrorInvalidRequest("ProbeIssueExists: empty issue key"));
    }

    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const cpr::Header headers = BuildTrackerHeaders(cfg);
    const std::string url = base + "/rest/api/3/issue/" + UrlEncode(issueKey) + "?fields=*none";
    return TrackerHttpPure::ClassifyIssueExistsProbe(TrackerGetLogged("JiraClient", url, headers).status_code);
}

Result<std::vector<TrackerIssueComment>, TrackerError> JiraClient::FetchIssueComments(const std::string& issueKey) {
    using CommentsResult = Result<std::vector<TrackerIssueComment>, TrackerError>;
    // Reject an empty key before any network call — otherwise the URL builder emits
    // `/issue//comment`, returning transport noise instead of a deterministic error.
    if (issueKey.empty()) {
        return CommentsResult::Err(TrackerErrorInvalidRequest("JiraClient::FetchIssueComments: empty issue key"));
    }
    // No cfg parameter on this interface — resolve from the settled on-disk config
    // (mirrors GitHubClient::FetchIssueComments / the cfg-less Jira read pattern).
    const TrackerConfig loaded = ConfigManager::Load();
    TrackerConfig siteCfg;
    TrackerError siteError;
    const TrackerConfig& cfg = AuthedSiteConfig(loaded, siteCfg, siteError);
    if (!siteError.IsOk()) {
        return CommentsResult::Err(siteError);
    }
    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const cpr::Header headers = BuildTrackerHeaders(cfg);

    nlohmann::json nodes = nlohmann::json::array();
    TrackerError fetchError =
        TrackerErrorUnknown("JiraClient::FetchIssueComments: comment fetch failed for " + issueKey);
    if (!JiraFetchIssueCommentsPages(base, headers, issueKey, nodes, &fetchError)) {
        return CommentsResult::Err(std::move(fetchError));
    }

    std::vector<TrackerIssueComment> all = smatchet::jira::MapJiraIssueComments(nodes);
    LOG_INFO("JiraClient::FetchIssueComments: %s → %zu comments", issueKey.c_str(), all.size());
    return CommentsResult::Ok(std::move(all));
}
