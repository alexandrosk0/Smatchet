#include "PlaneActivityFeed.h"

#include "ActivityFeedFinish.h"
#include "PlaneClient.h"
#include "PlaneClient_Internal.h"
#include "TunableLimits.h"
#include "Logger.h"
#include "StringUtil.h"
#include "PlaneIssueMappingPure.h"
#include "TrackerHttpUtils.h"

#include <cpr/cpr.h>

#include <atomic>
#include <string>
#include <utility>
#include <vector>

// The pure mapping half (EntriesFromActivitiesJson / WorkItemWorthScanning) lives in
// PlaneActivityFeedPure.cpp so the doctest rig links it without this TU's cpr +
// PlaneClient dependencies.

namespace {

cpr::Header ToCprHeader(const std::unordered_map<std::string, std::string>& headers) {
    cpr::Header out;
    for (const auto& kv : headers) {
        out[kv.first] = kv.second;
    }
    return out;
}

/// Display key for a discovered work item — the same key the grid shows for it.
std::string IssueKeyForWorkItem(const nlohmann::json& item, const std::string& projectIdentifier,
                                const std::string& issueId) {
    return smatchet::plane::PlaneVisualIssueKey(
        projectIdentifier, smatchet::plane_detail::JsonFieldToString(item, "sequence_id"), issueId);
}

/// True for a failure that can meet the following requests too: no connection, a refused key, a rate limit or a
/// server error. Anything else (a deleted issue, an unreadable reply) concerns the one issue.
bool EndsActivityScan(const TrackerError& error) { return error.IsRetryable() || error.Kind == TrackerErrorKind::Auth; }

/// Paginated per-issue /activities/ scan appending the actor's in-window entries. Returns an EndsActivityScan
/// error, of which the caller tolerates single server errors; a problem of this issue alone is logged and the issue is
/// skipped, which is Ok. A cancel is Ok too: the caller checks the flag itself.
TrackerError ScanIssueActivities(const std::string& listBase, const std::string& issueId, const cpr::Header& headers,
                                 const std::string& accountId, const std::string& dayFrom, const std::string& dayTo,
                                 const std::string& issueKey, const std::string& issueSummary,
                                 const std::string& issueUrl, const std::atomic<bool>& cancel,
                                 std::vector<TrackerActivityEntry>& outEntries) {
    const int kMaxActivityPages = smatchet::limits::Get().PlaneActivityMaxPages; // per-issue activity pagination bound
    std::string activityCursor;
    for (int activityPage = 1; activityPage <= kMaxActivityPages; ++activityPage) {
        if (cancel.load()) {
            return TrackerError::Ok();
        }
        cpr::Parameters activityParams{{"per_page", "100"}};
        if (!activityCursor.empty()) {
            activityParams.Add({"cursor", activityCursor});
        }
        const auto fetched = TrackerGetJson("PlaneClient", listBase + issueId + "/activities/", headers,
                                            "activity scan", activityParams, [&cancel]() { return cancel.load(); });
        if (!fetched) {
            if (cancel.load()) {
                return TrackerError::Ok();
            }
            LOG_WARN("PlaneClient: %s issue=%s", fetched.error().Detail.c_str(), TruncateForLog(issueKey, 40).c_str());
            return EndsActivityScan(fetched.error()) ? fetched.error() : TrackerError::Ok();
        }
        const nlohmann::json& activityPayload = fetched.value();
        // json::value(key, default) throws type_error on a non-object; a hostile
        // payload could be a top-level array/scalar, so guard before reading "results".
        if (!activityPayload.is_object()) {
            LOG_WARN("PlaneClient: activities payload not an object issue=%s", TruncateForLog(issueKey, 40).c_str());
            return TrackerError::Ok();
        }
        std::vector<TrackerActivityEntry> entries =
            PlaneActivityFeed::EntriesFromActivitiesJson(activityPayload.value("results", nlohmann::json::array()),
                                                         accountId, dayFrom, dayTo, issueKey, issueSummary, issueUrl);
        for (auto& entry : entries) {
            outEntries.push_back(std::move(entry));
        }
        activityCursor = smatchet::plane::NextPaginationCursor(activityPayload);
        if (activityCursor.empty()) {
            break;
        }
    }
    return TrackerError::Ok();
}

/// What the issues of one feed ended with. One issue that Plane cannot serve (a server error) must not hide the others;
/// several in a row, or no issue served at all, mean that Plane itself is failing. Any other error ends the feed.
struct IssueScanErrors {
    static constexpr int MaxServerErrorsInARow = 3;
    int ServerErrorsInARow = 0;
    bool AnyServed = false;
    TrackerError Last;

    /// Takes the result of one issue's scan; true when it must end the feed.
    bool EndsFeed(const TrackerError& scanError) {
        if (scanError.IsOk()) {
            AnyServed = true;
            ServerErrorsInARow = 0;
            return false;
        }
        Last = scanError;
        return scanError.Kind != TrackerErrorKind::ServerError || ++ServerErrorsInARow >= MaxServerErrorsInARow;
    }
    bool ServedNone() const { return !AnyServed && !Last.IsOk(); }
};

} // namespace

// SMATCHET_DEVIATION(rule=duplication; reason=same ITrackerActivity signature and opening guards as GitHubClient; the config checks differ per tracker; owner=tracker-backend; revisit=2027-11-18)
Result<std::vector<TrackerActivityEntry>, TrackerError>
PlaneClient::FetchUserActivity(const TrackerConfig& cfg, const std::string& accountId, const std::string& dayFrom,
                               const std::string& dayTo, const std::string& projectScope,
                               TrackerActivityProgress& progress) {
    using FeedResult = Result<std::vector<TrackerActivityEntry>, TrackerError>;
    using smatchet::plane_detail::JsonFieldToString;
    std::vector<TrackerActivityEntry> outEntries;
    if (cfg.PlaneUrl.empty() || cfg.PlaneApiKey.empty() || cfg.PlaneWorkspaceSlug.empty()) {
        return FeedResult::Err(TrackerErrorAuth("Missing Plane URL, API key, or workspace slug."));
    }
    if (accountId.empty()) {
        return FeedResult::Ok(std::move(outEntries));
    }
    activityCancel_.store(false);

    const std::string planeApi = smatchet::plane_detail::NormalizePlaneApiBase(cfg.PlaneUrl);
    const cpr::Header headers = ToCprHeader(BuildPlaneHeaders(cfg));

    // Plane's work-item + activity endpoints are project-scoped — resolve the scope
    // hint (falling back to the view query's project) before any scan.
    std::string projectKey = projectScope;
    if (projectKey.empty()) {
        projectKey = ExtractProjectFromQuery(cfg.JqlQuery);
    }
    if (projectKey.empty()) {
        return FeedResult::Err(
            TrackerErrorInvalidRequest("Plane activity requires a project scope (set a project in the view query)."));
    }
    std::string projectId;
    std::string projectIdentifier;
    std::string resolveError;
    TrackerError resolveClassified;
    if (!smatchet::plane_detail::ResolvePlaneProject(planeApi, cfg, projectKey, headers, projectId, projectIdentifier,
                                                     &resolveError, &resolveClassified,
                                                     [this]() { return activityCancel_.load(); })) {
        if (activityCancel_.load()) {
            return FeedResult::Err(TrackerErrorCancelled());
        }
        LOG_ERROR("PlaneClient: activity project resolve failed: %s", resolveError.c_str());
        // Classified at the resolve failure site (N12 slice 3).
        return FeedResult::Err(resolveClassified.IsOk() ? TrackerErrorUnknown(resolveError) : resolveClassified);
    }

    const std::string listBase =
        planeApi + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/" + projectId + "/work-items/";

    // Discovery: scan the project's work items (newest pages first is not guaranteed,
    // so the updated_at skip rule bounds the per-issue activity fetches instead).
    const int kMaxDiscoveryPages = smatchet::limits::Get().PlaneDiscoveryMaxPages; // bounded scan, not a full sync
    IssueScanErrors scanErrors;
    std::string cursor;
    for (int page = 1; page <= kMaxDiscoveryPages; ++page) {
        if (activityCancel_.load()) {
            break;
        }
        cpr::Parameters params{{"per_page", "100"}};
        if (!cursor.empty()) {
            params.Add({"cursor", cursor});
        }
        const auto fetched = TrackerGetJsonOrLogError("PlaneClient", listBase, headers, "activity discovery",
                                                      "account=" + TruncateForLog(accountId, 40), params,
                                                      [this]() { return activityCancel_.load(); });
        if (!fetched) {
            return FeedResult::Err(activityCancel_.load() ? TrackerErrorCancelled() : fetched.error());
        }
        const nlohmann::json& listPayload = fetched.value();
        // json::value(key, default) throws type_error on a non-object; guard the
        // discovery payload the same way before reading "results".
        if (!listPayload.is_object()) {
            LOG_WARN("PlaneClient: activity discovery payload not an object account=%s",
                     TruncateForLog(accountId, 40).c_str());
            break;
        }
        const auto results = listPayload.value("results", nlohmann::json::array());
        if (results.is_array()) {
            progress.Total.fetch_add(static_cast<int>(results.size()));
            for (const auto& item : results) {
                if (activityCancel_.load()) {
                    break;
                }
                if (!item.is_object()) {
                    progress.Current.fetch_add(1);
                    continue;
                }
                const std::string issueId = JsonFieldToString(item, "id");
                const std::string updatedAt = JsonFieldToString(item, "updated_at");
                if (issueId.empty() || !PlaneActivityFeed::WorkItemWorthScanning(updatedAt, dayFrom)) {
                    progress.Current.fetch_add(1);
                    continue;
                }
                const std::string issueKey = IssueKeyForWorkItem(item, projectIdentifier, issueId);
                const std::string issueSummary = JsonFieldToString(item, "name");
                const std::string issueUrl = BuildBrowseUrl(cfg, issueKey);
                TrackerError scanError =
                    ScanIssueActivities(listBase, issueId, headers, accountId, dayFrom, dayTo, issueKey, issueSummary,
                                        issueUrl, activityCancel_, outEntries);
                if (scanErrors.EndsFeed(scanError)) {
                    return FeedResult::Err(std::move(scanError));
                }
                progress.Current.fetch_add(1);
            }
        }
        cursor = smatchet::plane::NextPaginationCursor(listPayload);
        if (cursor.empty()) {
            break;
        }
    }

    if (scanErrors.ServedNone() && !activityCancel_.load()) {
        return FeedResult::Err(scanErrors.Last); // an empty feed would say that the user did nothing
    }
    return smatchet::activityfeed::Finish(std::move(outEntries), activityCancel_.load());
}

Result<std::vector<std::string>, TrackerError> PlaneClient::FetchUserGroupNames(const TrackerConfig& /*cfg*/,
                                                                                const std::string& /*accountId*/) {
    // Plane has no group concept — Ok-empty (supported, nothing to show), not the
    // default-deny Err (plan user-info-window.md item 17).
    return Result<std::vector<std::string>, TrackerError>::Ok(std::vector<std::string>());
}

Result<std::vector<TrackerUser>, TrackerError> PlaneClient::FetchGroupMembers(const TrackerConfig& /*cfg*/,
                                                                              const std::string& /*groupName*/) {
    return Result<std::vector<TrackerUser>, TrackerError>::Ok(std::vector<TrackerUser>());
}

void PlaneClient::ClearUserActivity() { activityCancel_.store(true); }
