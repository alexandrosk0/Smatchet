#include "PlaneClient.h"

#include "TimeNowPure.h"
#include "PlaneClient_Internal.h"
#include "PlaneIssueMappingPure.h"
#include "PlaneListQuery.h"

#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "Tracker/SearchFetchGuards.h"
#include "Tracker/NamedIssueView.h"
#include "Tracker/StreamedFetchCollect.h"
#include "StringUtil.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cpr/cpr.h>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

using smatchet::plane_detail::JsonFieldToString;
using smatchet::plane_detail::NormalizePlaneApiBase;
using smatchet::plane_detail::ResolvePlaneProject;

namespace {

// Widen neutral id-and-name pairs into a typed cache vector. Templated so it
// works for any cache struct that carries an Id and a Name member.
template <typename CachedT>
std::vector<CachedT> PairsToCached(std::vector<std::pair<std::string, std::string>>& pairs) {
    std::vector<CachedT> out;
    out.reserve(pairs.size());
    for (auto& p : pairs) {
        CachedT c;
        c.Id = std::move(p.first);
        c.Name = std::move(p.second);
        out.push_back(std::move(c));
    }
    return out;
}

// Normalize the configured Plane URL to the REST API base, logging once when
// the configured value was the web-app host and got rewritten.
std::string NormalizeAndLogPlaneApiBase(const std::string& configuredUrl) {
    const std::string planeApi = NormalizePlaneApiBase(configuredUrl);
    if (planeApi != configuredUrl) {
        LOG_INFO(
            "PlaneClient::FetchIssuesStreamed: REST base %s (configured URL was web app host; use https://api.plane.so "
            "in preferences to skip this rewrite).",
            planeApi.c_str());
    }
    return planeApi;
}

// Convert a header name→value map into a cpr::Header.
cpr::Header ToCprHeader(const std::unordered_map<std::string, std::string>& kvs) {
    cpr::Header headers;
    for (const auto& kv : kvs) {
        headers.insert({kv.first, kv.second});
    }
    return headers;
}

bool LooksHtmlPrefix(const std::string& t) {
    size_t i = 0;
    while (i < t.size() && std::isspace(static_cast<unsigned char>(t[i])) != 0) {
        ++i;
    }
    return i < t.size() && t[i] == '<';
}

std::string SanitizeAsciiSnippet(const std::string& s, size_t maxLen) {
    std::string o;
    o.reserve((std::min)(maxLen, s.size()));
    for (size_t i = 0; i < s.size() && o.size() < maxLen; ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 32 && c < 127 && c != '"' && c != '\\') {
            o += static_cast<char>(c);
        } else {
            o += '?';
        }
    }
    return o;
}

// Pull `project_id` from a Plane structured-query JSON blob. "" sentinel covers
// both "no project_id key" and "malformed JSON" — callers must fall back.
std::string ExtractProjectFromPlaneQuery(const std::string& planeQueryJson) {
    if (planeQueryJson.empty()) {
        return "";
    }
    try {
        const nlohmann::json j = smatchet::json_safe::ParseBoundedOrDiscarded(planeQueryJson);
        if (j.is_object()) {
            auto it = j.find("project_id");
            if (it != j.end() && it->is_string()) {
                return it->get<std::string>();
            }
            auto it2 = j.find("project");
            if (it2 != j.end() && it2->is_string()) {
                return it2->get<std::string>();
            }
        }
    } catch (const std::exception&) {
        return "";
    } catch (...) { // catch-all-ok: project-name lookup is best-effort; empty string on any parse failure
        return "";
    }
    return "";
}

constexpr std::int64_t kPlaneListProjectsTtlSeconds = 300; // 5 minutes

std::string ActiveViewJqlFromStore(const ViewsStore* viewsOverride) {
    if (viewsOverride == nullptr) {
        return std::string();
    }
    for (const ViewDefinition& view : viewsOverride->Views) {
        if (view.Id == viewsOverride->ActiveViewId) {
            return view.Jql;
        }
    }
    return std::string();
}

PlaneClient::BatchCallback WrapPlaneKeyFilterBatch(const std::string& keyFilter,
                                                   const PlaneClient::BatchCallback& onBatch) {
    if (keyFilter.empty() || !onBatch) {
        return onBatch;
    }
    return PlaneClient::BatchCallback([onBatch, keyFilter](std::vector<CachedTicket>&& batch) {
        std::vector<CachedTicket> kept;
        for (auto& t : batch) {
            const std::string keyField = t.GetFieldValue("key");
            if (t.id == keyFilter || (!keyField.empty() && keyField == keyFilter)) {
                kept.push_back(std::move(t));
            }
        }
        if (!kept.empty()) {
            onBatch(std::move(kept));
        }
    });
}

// Phase 1: validate Plane connection config + active-view project scope. Returns the
// fetch-error string on failure (empty on success). Byte-for-byte mirror of the original
// inline guards in FetchIssuesStreamed.
std::string ValidatePlaneFetchConfig(const TrackerConfig& cfg, const std::string& projectKey) {
    if (cfg.PlaneUrl.empty() || cfg.PlaneWorkspaceSlug.empty() || projectKey.empty()) {
        return "Plane is not configured or active view has no project scope. "
               "Set URL / Workspace Slug in Preferences, and choose a Plane view with a project.";
    }
    if (cfg.PlaneApiKey.empty()) {
        return "Plane API key is missing. Set it in Preferences → Tracker.";
    }
    return std::string();
}

// Phase 3: fetch + parse the project `states` list into (id, name) pairs (display-value mapping).
// Mirrors the original inline block exactly: only a 200 with a non-discarded body commits, and an
// empty-but-valid parse still commits (clears stale states). The outShouldCommit flag tells the
// caller when a parse is committable (even when empty) versus when the response was skipped. Returns
// neutral id-plus-name pairs rather than the private nested CachedState struct, so this free helper
// stays out of the class; the orchestrator widens the pairs into the typed cache.
std::vector<std::pair<std::string, std::string>>
FetchPlaneStatePairs(const std::string& planeApi, const std::string& workspaceSlug, const std::string& planeProjectId,
                     const cpr::Header& headers, bool& outShouldCommit) {
    outShouldCommit = false;
    std::vector<std::pair<std::string, std::string>> pairs;
    const std::string statesUrl =
        planeApi + "/api/v1/workspaces/" + workspaceSlug + "/projects/" + planeProjectId + "/states/";
    auto r = TrackerGetLogged("PlaneClient", statesUrl, headers);
    if (r.status_code != 200) {
        return pairs;
    }
    const std::string statesBody = StripUtf8BomCopy(r.text);
    std::string parseErr;
    nlohmann::json j = smatchet::json_safe::ParseBounded(statesBody, parseErr);
    if (!parseErr.empty()) {
        return pairs;
    }
    outShouldCommit = true;
    auto results = (j.is_object() && j.contains("results")) ? j["results"] : j;
    if (!results.is_array()) {
        return pairs;
    }
    for (const auto& s : results) {
        std::string id = JsonFieldToString(s, "id");
        std::string name = JsonFieldToString(s, "name");
        if (!id.empty())
            pairs.emplace_back(std::move(id), std::move(name));
    }
    return pairs;
}

// Outcome of fetching + validating a single work-items page. On a hard failure `Error` carries the
// caller-facing message (return immediately). On success `Results` aliases into `Body` (kept alive
// here) and `Body` drives cursor extraction.
struct PlaneIssuePageFetch {
    bool Ok = false;
    std::string Error;
    // Structured twin of Error, classified where the response (and its status) is in scope
    // (retire-transport-error-text item 12).
    TrackerError Classified;
    nlohmann::json Body;
    std::size_t RawBodyBytes = 0; // HTTP response size, for the cumulative size guard
};

// Phase 4: HTTP GET one work-items page + classify the response body. Reproduces the original
// inline non-200 / empty / HTML / invalid-JSON / no-results-array error paths byte-for-byte.
PlaneIssuePageFetch FetchPlaneIssuePage(const std::string& planeApi, const std::string& workspaceSlug,
                                        const std::string& planeProjectId, const cpr::Header& headers, int pageSize,
                                        const std::string& listCursor, const smatchet::plane::ListQuery& query,
                                        const PlaneClient::CancelCallback& shouldCancel) {
    PlaneIssuePageFetch out;
    const std::string listBase =
        planeApi + "/api/v1/workspaces/" + workspaceSlug + "/projects/" + planeProjectId + "/work-items/";
    cpr::Parameters params;
    params.Add({"per_page", std::to_string(pageSize)});
    if (query.KeysOnly) {
        params.Add({"fields", "id,sequence_id"});
    } else {
        params.Add({"expand", "assignees,labels,state,parent"});
    }
    if (!listCursor.empty()) {
        params.Add({"cursor", listCursor});
    }
    // §B4-v2: server-side narrowing to the requested sequence_ids. cpr URL-encodes the value, so
    // the comma-separated list is transmitted safely. Empty ≡ no filter (full/early-exit sweep).
    if (!query.SequenceIds.empty()) {
        params.Add({"sequence_id__in", query.SequenceIds});
    }
    // Plane has no filter by time, but it can put the issues changed last first.
    if (query.ChangedSinceSec > 0) {
        params.Add({"order_by", "-updated_at"});
    }

    // Thread the sync worker's cancellation token into the retry loop so an abort during a
    // backoff/retry window is honoured immediately, not only at the next page boundary.
    auto response = TrackerGetLogged("PlaneClient", listBase, headers, params, shouldCancel);

    out.RawBodyBytes = response.text.size();

    if (response.status_code != 200) {
        const std::string urlHint = SanitizeAsciiSnippet(listBase, 200);
        std::string apiDetail;
        {
            const std::string tb = StripUtf8BomCopy(response.text);
            std::string detailParseErr;
            const nlohmann::json ej = smatchet::json_safe::ParseBounded(tb, detailParseErr);
            if (detailParseErr.empty() && ej.is_object() && ej.contains("detail")) {
                apiDetail = RedactHttpBodyForLog(JsonFieldToString(ej, "detail"));
            }
        }
        std::string err = "Plane API error " + std::to_string(response.status_code) +
                          " fetching issues (URL: " + urlHint +
                          "): " + RedactHttpBodyForLog(response.text).substr(0, 300);
        if (!apiDetail.empty()) {
            err += " [detail: " + apiDetail + "]";
        }
        if (response.status_code == 404) {
            err += " Check Workspace Slug and Project ID (UUID from app URL or Plane settings), and API key "
                   "scopes.";
        }
        out.Error = err;
        out.Classified = ClassifyRejectedTrackerResponse(response, out.Error);
        return out;
    }

    const std::string bodyForJson = StripUtf8BomCopy(response.text);
    const bool looksHtml = LooksHtmlPrefix(bodyForJson);

    if (bodyForJson.empty()) {
        out.Error = "Plane returned empty response body (HTTP 200) when fetching issues.";
        out.Classified = TrackerErrorParse(out.Error);
        return out;
    }
    if (looksHtml) {
        const std::string urlHint = SanitizeAsciiSnippet(listBase, 220);
        out.Error = "Plane returned HTML instead of JSON (HTTP 200). Request URL: " + urlHint +
                    ". For Plane Cloud set base URL to https://api.plane.so (origin only, no /workspace path). "
                    "Self-hosted: use the API origin your reverse proxy serves for /api/v1/.";
        out.Classified = TrackerErrorParse(out.Error);
        return out;
    }

    std::string parseErr;
    nlohmann::json j = smatchet::json_safe::ParseBounded(bodyForJson, parseErr);
    if (!parseErr.empty()) {
        out.Error = "Plane returned invalid JSON when fetching issues (HTTP 200). Verify Plane URL, workspace slug, "
                    "project UUID, and API key.";
        out.Classified = TrackerErrorParse(out.Error);
        return out;
    }

    auto results = (j.is_object() && j.contains("results")) ? j["results"] : j;
    if (!results.is_array()) {
        std::string keyList;
        if (j.is_object()) {
            for (auto it = j.begin(); it != j.end() && keyList.size() < 240; ++it) {
                if (!keyList.empty())
                    keyList += ',';
                keyList += it.key();
            }
        }
        out.Error =
            "Plane list response has no results array (wrong endpoint or API version). Top-level keys: " + keyList;
        out.Classified = TrackerErrorParse(out.Error);
        return out;
    }

    out.Ok = true;
    out.Body = std::move(j);
    return out;
}

// Translate cached TrackerUsers into the pure mapper's opaque (AccountId, DisplayName) lookup
// pairs once, ahead of the page loop. Byte-for-byte mirror of the original inline build.
std::vector<smatchet::plane::UserDisplayLookup> BuildPlaneUserLookups(const std::vector<TrackerUser>& cachedUsers) {
    std::vector<smatchet::plane::UserDisplayLookup> userLookup;
    userLookup.reserve(cachedUsers.size());
    for (const auto& u : cachedUsers) {
        smatchet::plane::UserDisplayLookup lk;
        lk.AccountId = u.AccountId;
        lk.DisplayName = u.DisplayName;
        userLookup.push_back(std::move(lk));
    }
    return userLookup;
}

// Outcome of the work-items pagination loop. `HardFailed` ≡ the original inline `return summary`
// (FetchError already on `summary`); the caller returns immediately. Otherwise the loop ran to a
// clean or warned termination and `EndedCleanly` / `PageCount` drive FullSyncCompleted.
struct PlanePageLoopResult {
    bool HardFailed = false;
    bool EndedCleanly = false;
    int PageCount = 0;
    size_t TotalFetchedBytes = 0; // cumulative response size (bytes) across all pages
};

// A guard that stopped the page loop leaves the result cut short: a soft warning on the summary (the
// rows fetched are valid), so the sync shows a caveat instead of a plain success.
void AppendPlaneTruncationWarning(TrackerIssueFetchSummary& summary, const std::string& warning) {
    LOG_WARN("PlaneClient::FetchIssuesStreamed %s", warning.c_str());
    summary.AppendWarning(warning);
}

// This account may not read what was asked for. A rate limit, which can have the same status, is not that.
bool MayNotBeRead(const TrackerError& error) { return error.Kind == TrackerErrorKind::Auth && error.HttpStatus == 403; }

TrackerError ReadTookTooLong() { return TrackerErrorTransport("Reading these Plane issues took too long."); }

// Whether the walk has used up its time or its pages. The rows fetched so far are valid, so this is a soft warning.
bool WalkReachedItsLimit(const smatchet::search_guards::Deadline& deadline, int pageCount, int maxPages,
                         TrackerIssueFetchSummary& summary) {
    if (deadline.Expired()) {
        AppendPlaneTruncationWarning(summary, "Plane fetch time limit reached; remaining issues not fetched. "
                                              "Narrow your view.");
        return true;
    }
    if (pageCount >= maxPages) {
        AppendPlaneTruncationWarning(summary, "Plane pagination outer page cap (" + std::to_string(maxPages) +
                                                  ") reached; remaining issues not fetched. Narrow your view.");
        return true;
    }
    return false;
}

// Asks for the issue changed longest ago, to tell a server that sorts by the last change from one that ignores the
// order. No answer means that it is not known, so the walk goes on.
bool ServerSortsByChange(const std::string& listBase, const cpr::Header& headers,
                         const smatchet::plane::NewestChangeFirst& newest,
                         const PlaneClient::CancelCallback& shouldCancel) {
    const cpr::Parameters params{{"per_page", "1"}, {"order_by", "updated_at"}, {"fields", "id,updated_at"}};
    const auto answer = TrackerGetJson("PlaneClient", listBase, headers, "change order check", params, shouldCancel);
    if (!answer || !answer.value().is_object()) {
        return false;
    }
    const auto results = answer.value().find("results");
    const std::vector<CachedTicket> rows =
        results != answer.value().end()
            ? smatchet::plane::MapPlaneWorkItemsArrayToCachedTickets(*results, std::string(), {}, nullptr)
            : std::vector<CachedTicket>();
    return !rows.empty() && newest.IsServersOldest(rows.front());
}

// The last word on a walk: a row that could not be read, or a list that changed meanwhile, leaves a gap in it.
void CheckWalkIsComplete(bool rowsSkipped, const smatchet::plane::PlaneListProof& proof, PlanePageLoopResult& result,
                         TrackerIssueFetchSummary& summary) {
    if (rowsSkipped) {
        summary.AnswerUnreadable = true;
        AppendPlaneTruncationWarning(summary, "Plane returned an issue that could not be read; cached issues were "
                                              "kept.");
    }
    if (result.EndedCleanly && !proof.Holds()) {
        result.EndedCleanly = false;
        summary.AnswerUnreadable = true;
        AppendPlaneTruncationWarning(summary, "Plane's issue list changed while it was read, so an issue may be "
                                              "missing; cached issues were kept.");
    }
}

// Phase 4-6: drive the cursor-paginated work-items loop — fetch + classify each page, map its
// rows via the pure mapper, stream completed batches, and advance/terminate on the cursor.
// The sync deletes cached rows that a complete walk does not name, so the walk only ends cleanly when every row could
// be read and the last page says that it is the last.
PlanePageLoopResult
RunPlanePageLoop(const std::string& planeApi, const std::string& workspaceSlug, const std::string& planeProjectId,
                 const std::string& projectIdentifier, const cpr::Header& headers,
                 const std::vector<smatchet::plane::UserDisplayLookup>& userLookup,
                 const smatchet::plane::ProjectIdentifierLookup& identifierOf,
                 const PlaneClient::BatchCallback& onBatch, const PlaneClient::CancelCallback& shouldCancel,
                 const smatchet::plane::ListQuery& query, std::unordered_map<std::string, std::string>& localKeyToId,
                 TrackerIssueFetchSummary& summary, const smatchet::search_guards::LoopCaps& caps) {
    PlanePageLoopResult result;
    const int pageSize = smatchet::search_guards::kPageSize;
    // Hard cap on outer pagination to bound a misbehaving cursor that loops back to itself.
    // The page, byte and result caps are user-tunable (Config/TunableLimits.h) and mirror the per-server
    // safety limits in JiraIssueSearch.cpp.
    const size_t kMaxTotalFetchBytes = caps.maxTotalFetchBytes;
    const size_t kMaxResultCount = caps.maxResultCount;
    const smatchet::search_guards::Deadline deadline = smatchet::search_guards::StartSearchDeadline();
    std::string listCursor;
    bool rowsSkipped = false;
    smatchet::plane::PlaneListProof proof;
    smatchet::plane::NewestChangeFirst newest(query.ChangedSinceSec);
    bool orderChecked = false;

    while (true) {
        if (shouldCancel && shouldCancel()) {
            result.EndedCleanly = false;
            break;
        }
        if (WalkReachedItsLimit(deadline, result.PageCount, caps.maxPages, summary)) {
            break;
        }
        ++result.PageCount;

        // Phase 4: fetch + classify one page. Any hard failure carries a ready error string.
        PlaneIssuePageFetch page = FetchPlaneIssuePage(planeApi, workspaceSlug, planeProjectId, headers, pageSize,
                                                       listCursor, query, shouldCancel);
        if (!page.Ok) {
            LOG_ERROR("PlaneClient::FetchIssuesStreamed %s", page.Error.c_str());
            summary.FetchError = page.Error;
            summary.Error = page.Classified;
            result.HardFailed = true;
            return result;
        }

        // Track cumulative response size for total-fetch guard.
        result.TotalFetchedBytes += page.RawBodyBytes;
        if (result.TotalFetchedBytes > kMaxTotalFetchBytes) {
            AppendPlaneTruncationWarning(summary, "Plane result size exceeded " +
                                                      std::to_string(kMaxTotalFetchBytes / 1024 / 1024) +
                                                      " MB; remaining issues not fetched. Narrow your view.");
            result.EndedCleanly = false;
            break;
        }

        auto results = (page.Body.is_object() && page.Body.contains("results")) ? page.Body["results"] : page.Body;

        // Phase 5: map this page's work-items into CachedTickets via the pure mapper, which
        // reproduces the per-issue field mapping (status / assignee / sprint / labels / type /
        // description-html) and silently skips rows that throw — parity with the old inline
        // try/catch. Fills localKeyToId with the visual-key → uuid associations.
        std::vector<CachedTicket> pageIssues = smatchet::plane::MapPlaneWorkItemsArrayToCachedTickets(
            results, projectIdentifier, userLookup, &localKeyToId, identifierOf);

        if (shouldCancel && shouldCancel()) {
            result.EndedCleanly = false;
            break;
        }

        size_t added = pageIssues.size();
        rowsSkipped =
            rowsSkipped || added != results.size() || (query.KeysOnly && smatchet::plane::AnyWithoutNumber(pageIssues));
        summary.FetchedCount += added;
        proof.Add(page.Body, pageIssues);
        newest.Add(pageIssues);

        if (onBatch && added > 0) {
            onBatch(std::move(pageIssues));
        }

        // Phase 6: cursor pagination — advance or terminate.
        listCursor = smatchet::plane::NextPaginationCursor(page.Body);
        if (!listCursor.empty() && newest.PassedWindow() && !orderChecked) {
            orderChecked = true;
            if (ServerSortsByChange(planeApi + "/api/v1/workspaces/" + workspaceSlug + "/projects/" + planeProjectId +
                                        "/work-items/",
                                    headers, newest, shouldCancel)) {
                result.EndedCleanly = !rowsSkipped; // every issue that follows is older than the window
                break;
            }
        }

        // Guard result count to prevent memory exhaustion from massive result sets. The cap is a soft
        // bound rounded up to a whole page, and it only counts as truncation when more pages remain:
        // a walk that just finished its last page is complete however many rows it held.
        if (summary.FetchedCount >= kMaxResultCount && !listCursor.empty()) {
            AppendPlaneTruncationWarning(summary, "Plane result count reached " + std::to_string(kMaxResultCount) +
                                                      " issues; remaining issues not fetched. Narrow your view.");
            result.EndedCleanly = false;
            break;
        }
        if (listCursor.empty()) {
            const bool lastPage = smatchet::plane::SaysNoPageFollows(page.Body);
            if (!lastPage) {
                summary.AnswerUnreadable = true;
                AppendPlaneTruncationWarning(summary, "Plane did not say how the issue list goes on; cached issues "
                                                      "were kept.");
            }
            result.EndedCleanly = lastPage && !rowsSkipped;
            break;
        }
    }
    CheckWalkIsComplete(rowsSkipped, proof, result, summary);
    return result;
}

} // namespace

TrackerIssueFetchSummary PlaneClient::FetchIssuesStreamed(const BatchCallback& onBatch,
                                                          const CancelCallback& shouldCancel,
                                                          const TrackerConfig* configOverride,
                                                          const ViewsStore* viewsOverride) {
    const TrackerConfig cfg = configOverride ? *configOverride : ConfigManager::Load();
    const smatchet::named_view::NamedView named = smatchet::named_view::ReadNamedView("Plane", cfg.JqlQuery);
    if (named.Kind != smatchet::named_view::NamedViewKind::NotNamed) {
        {
            std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
            projectRefs_.clear(); // as every sync of a view does
        }
        TrackerIssueFetchSummary summary;
        Result<smatchet::named_view::NamedIssueRead, TrackerError> read = ReadNamedIssues(cfg, named, shouldCancel);
        if (read) {
            AdoptProjectOfNamedView(cfg, named.Keys, read.value().Rows, shouldCancel);
        }
        smatchet::named_view::PublishNamedIssues(named.Keys, std::move(read), onBatch, summary);
        return summary;
    }
    // Public full-sync path: no server-side key narrowing (a sync needs every issue). The
    // sequence_id__in filter is B4-v2's targeted-fetch optimisation, applied only by
    // FetchIssuesForKeys via FetchIssuesStreamedImpl.
    return FetchIssuesStreamedImpl(onBatch, shouldCancel, &cfg, viewsOverride, smatchet::plane::ListQuery());
}

bool PlaneClient::ResolveFetchProject(const std::string& planeApi, const TrackerConfig& cfg,
                                      const std::string& projectKey, bool ofView, ProjectRef& outProject,
                                      std::vector<TrackerUser>& outUsers, TrackerIssueFetchSummary& summary) {
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        outProject = ProjectRef{planeProjectId_, planeProjectIdentifier_};
        outUsers = cachedUsers_;
        const auto known = projectRefs_.find(projectKey);
        if (!ofView && known != projectRefs_.end()) {
            outProject = known->second;
            return true;
        }
    }
    const std::string previousId = outProject.Id;
    if (!ResolvePlaneProject(planeApi, cfg, projectKey, ToCprHeader(BuildPlaneHeaders(cfg)), outProject.Id,
                             outProject.Identifier, &summary.FetchError, &summary.Error)) {
        return false; // classified at the resolve failure site (N12 slice 3)
    }
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    if (ofView) {
        projectRefs_.clear();
        planeProjectId_ = outProject.Id;
        planeProjectIdentifier_ = outProject.Identifier;
        if (planeProjectId_ != previousId) {
            keyToId_.clear();
        }
    }
    projectRefs_[projectKey] = outProject;
    return true;
}

TrackerIssueFetchSummary PlaneClient::FetchIssuesStreamedImpl(const BatchCallback& onBatch,
                                                              const CancelCallback& shouldCancel,
                                                              const TrackerConfig* configOverride,
                                                              const ViewsStore* viewsOverride,
                                                              const smatchet::plane::ListQuery& query) {

    TrackerIssueFetchSummary summary;

    const TrackerConfig cfg = configOverride ? *configOverride : ConfigManager::Load();

    summary.Error = CheckSite(cfg); // another workspace's keys would be remembered as this one's
    if (!summary.Error.IsOk()) {
        summary.FetchError = summary.Error.Detail;
        return summary;
    }
    const bool ofView = query.Project.empty();
    const Result<std::string, TrackerError> project = ofView ? SyncProject(cfg, ActiveViewJqlFromStore(viewsOverride))
                                                             : Result<std::string, TrackerError>::Ok(query.Project);
    if (!project) {
        summary.Error = project.error();
        summary.FetchError = summary.Error.Detail;
        return summary;
    }
    const std::string& projectKey = project.value();

    summary.FetchError = ValidatePlaneFetchConfig(cfg, projectKey);
    if (!summary.FetchError.empty()) {
        summary.Error = TrackerErrorInvalidRequest(summary.FetchError);
        return summary;
    }

    // Plan user-info-window.md item 18b: a `key` member in the structured query narrows the
    // stream to one issue (client-side post-filter — Plane's list endpoint has no key filter).
    // Same match rule as FetchIssuesForKeys: UUID or visual key, exact.
    const std::string keyFilter = ofView ? smatchet::plane::ExtractKeyFromPlaneQuery(cfg.JqlQuery) : std::string();
    const BatchCallback filteredOnBatch = WrapPlaneKeyFilterBatch(keyFilter, onBatch);

    const std::string planeApi = NormalizeAndLogPlaneApiBase(cfg.PlaneUrl);

    const cpr::Header headers = ToCprHeader(BuildPlaneHeaders(cfg));

    ProjectRef target;
    std::vector<TrackerUser> localCachedUsers;
    if (!ResolveFetchProject(planeApi, cfg, projectKey, ofView, target, localCachedUsers, summary)) {
        return summary;
    }
    const std::string& planeProjectId = target.Id;
    std::unordered_map<std::string, std::string> localKeyToId;
    bool projectsFailed = false;

    try {
        // Phase 3: fetch states for display value mapping. A 200 + parseable body commits even when
        // the parsed list is empty (clears stale states); non-200 / discarded leave the cache as-is.
        // The names shown belong to the view, so a read of another project leaves them alone.
        bool shouldCommitStates = false;
        std::vector<std::pair<std::string, std::string>> statePairs;
        if (ofView && !query.KeysOnly) {
            statePairs =
                FetchPlaneStatePairs(planeApi, cfg.PlaneWorkspaceSlug, planeProjectId, headers, shouldCommitStates);
        }
        if (shouldCommitStates) {
            std::vector<CachedState> tempCachedStates = PairsToCached<CachedState>(statePairs);
            std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
            cachedStates_ = std::move(tempCachedStates);
            RememberListLocked(cachedStates_, planeProjectId);
        }

        // Assignee-display lookup for the pure mapper: translate cached TrackerUsers into the
        // mapper's opaque (AccountId, DisplayName) pairs once, ahead of the page loop.
        const std::vector<smatchet::plane::UserDisplayLookup> userLookup = BuildPlaneUserLookups(localCachedUsers);

        const smatchet::plane::ProjectIdentifierLookup identifierOf =
            IdentifierLookup(cfg, target, shouldCancel, projectsFailed);

        // Phases 4-6: drive the cursor-paginated work-items fetch/map/stream loop.
        PlanePageLoopResult loop = RunPlanePageLoop(
            planeApi, cfg.PlaneWorkspaceSlug, planeProjectId, target.Identifier, headers, userLookup, identifierOf,
            filteredOnBatch, shouldCancel, query, localKeyToId, summary,
            // The background checks get the looser probe ceiling, so a large project is not rejected as a partial walk.
            query.ChangedSinceSec > 0 || query.KeysOnly ? smatchet::search_guards::ProbeCaps()
                                                        : smatchet::search_guards::PlaneCaps());
        if (loop.HardFailed) {
            return summary;
        }
        if (projectsFailed && loop.EndedCleanly) {
            loop.EndedCleanly = false; // the sync drops a cached parent that no row names
            AppendPlaneTruncationWarning(summary, "The project of a parent issue could not be read; cached issues were "
                                                  "kept.");
        }
        summary.FullSyncCompleted = loop.EndedCleanly && loop.PageCount > 0 && (!shouldCancel || !shouldCancel());
        LOG_INFO("PlaneClient::FetchIssuesStreamed fetched %zu issues from Plane.", summary.FetchedCount);
    } catch (const nlohmann::json::exception& jex) {
        LOG_ERROR("PlaneClient::FetchIssuesStreamed outer json error: %s", jex.what());
        summary.FetchError = std::string("Plane sync failed (JSON): ") + jex.what();
        summary.Error = TrackerErrorParse(summary.FetchError);
    } catch (const std::exception& ex) {
        LOG_ERROR("PlaneClient::FetchIssuesStreamed outer error: %s", ex.what());
        summary.FetchError = std::string("Plane sync failed: ") + ex.what();
        // Deliberately non-retryable (13a precedent): transport failures surface as classified
        // page-HTTP statuses, never as throws — a thrown path is a bug shape, and the
        // non-transient branch is the safe ask-the-user path.
        summary.Error = TrackerErrorUnknown(summary.FetchError);
    } catch (...) {
        LOG_ERROR("PlaneClient::FetchIssuesStreamed outer error: unknown exception");
        summary.FetchError = "Plane sync failed: unknown exception";
        summary.Error = TrackerErrorUnknown(summary.FetchError);
    }

    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        for (const auto& kv : localKeyToId) {
            keyToId_[kv.first] = IssueTarget{planeProjectId, kv.second};
        }
    }

    return summary;
}

TrackerReachabilityProbeResult PlaneClient::ProbeReachability(const TrackerConfig& cfg) {
    TrackerReachabilityProbeResult out;
    if (cfg.PlaneUrl.empty() || cfg.PlaneApiKey.empty()) {
        out.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
        out.Diagnostic = "Missing Plane URL or API key.";
        return out;
    }

    const std::string planeApi = NormalizePlaneApiBase(cfg.PlaneUrl);
    const std::string url = planeApi + "/api/v1/users/me/";
    cpr::Header headers;
    for (const auto& kv : BuildPlaneHeaders(cfg)) {
        headers.insert({kv.first, kv.second});
    }

    // Route through TrackerGetLogged so NetworkUsageTracker + body-trace logging stay in the
    // loop (was a §2.1 P1 bug: raw cpr::Get bypassed both). Classification via TrackerError
    // also fixes the second §2.1 P1: a 404 from a stale base URL was wrongly TransportDown.
    const cpr::Response resp =
        TrackerGetLogged("PlaneClient", url, headers, TrackerProbeConnectTimeoutMs(), TrackerProbeOverallTimeoutMs());
    // §B2: shared reachability-probe classifier (see TrackerHttpClient.h). The per-backend switch
    // was hoisted there so Jira / Plane (and future backends) share one status → probe-kind matrix.
    return ClassifyReachabilityProbe(resp);
}

Result<std::vector<CachedTicket>, TrackerError>
PlaneClient::FetchIssuesForKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                           const ViewsStore& /*views*/, const CancelCallback& shouldCancel) {
    return ReadIssuesByKey(cfg, issueKeys, shouldCancel, nullptr);
}

Result<std::vector<CachedTicket>, TrackerError> PlaneClient::ReadIssuesByKey(const TrackerConfig& cfg,
                                                                             const std::vector<std::string>& issueKeys,
                                                                             const CancelCallback& shouldCancel,
                                                                             std::vector<std::string>* outRefused) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    TrackerError error = issueKeys.empty() ? TrackerError::Ok() : CheckSite(cfg);
    if (issueKeys.empty() || !error.IsOk()) {
        return error.IsOk() ? FetchResult::Ok({}) : FetchResult::Err(std::move(error));
    }
    std::vector<CachedTicket> outTickets;
    const auto cancelled = [&shouldCancel]() { return shouldCancel && shouldCancel(); };
    // The keys can name many projects, each with a list to walk.
    const smatchet::search_guards::Deadline deadline = smatchet::search_guards::StartSearchDeadline();
    const CancelCallback mustStop = [&cancelled, &deadline]() { return cancelled() || deadline.Expired(); };

    // One key is asked for directly: Plane CE ignores the list filter below, so the list would be walked page by
    // page (and stop at the page cap) for one issue. A 404 falls through to the list, for a server without this
    // route; the list then reports a missing issue as an empty result.
    const std::string identifier =
        issueKeys.size() == 1 ? smatchet::plane::PlaneProjectIdentifierOfKey(issueKeys.front()) : std::string();
    if (!identifier.empty() && !cfg.PlaneUrl.empty() && !cfg.PlaneWorkspaceSlug.empty() && !cfg.PlaneApiKey.empty()) {
        Result<CachedTicket, TrackerError> row = FetchRowByKey(cfg, issueKeys.front(), mustStop);
        if (row) {
            outTickets.push_back(std::move(row.value()));
            return FetchResult::Ok(std::move(outTickets));
        }
        if (outRefused != nullptr && MayNotBeRead(row.error()) && !cancelled()) {
            outRefused->push_back(issueKeys.front());
            return FetchResult::Ok(std::move(outTickets));
        }
        if (row.error().Kind != TrackerErrorKind::NotFound) {
            return FetchResult::Err(cancelled() ? TrackerErrorCancelled() : row.error());
        }
    }

    // Each key is read from its own project, which need not be the view's (#2928). Only a UUID names none: it is
    // looked for in the view's project ("").
    std::map<std::string, std::vector<std::string>> keysByProject;
    for (const std::string& key : issueKeys) {
        keysByProject[smatchet::plane::PlaneProjectIdentifierOfKey(key)].push_back(key);
    }
    std::size_t refused = 0;
    for (const auto& group : keysByProject) {
        if (mustStop()) {
            return FetchResult::Err(cancelled() ? TrackerErrorCancelled() : ReadTookTooLong());
        }
        TrackerError groupError = FetchKeysOfProject(cfg, group.first, group.second, mustStop, outTickets);
        if (groupError.IsOk()) {
            continue;
        }
        if (!MayNotBeRead(groupError)) {
            return FetchResult::Err(cancelled() ? TrackerErrorCancelled() : std::move(groupError));
        }
        LOG_WARN("PlaneClient::FetchIssuesForKeys: %zu issue(s) left out: %s", group.second.size(),
                 groupError.Detail.c_str());
        ++refused;
        if (outRefused != nullptr) {
            outRefused->insert(outRefused->end(), group.second.begin(), group.second.end());
        }
        error = std::move(groupError);
    }
    if (refused == keysByProject.size() && outRefused == nullptr) {
        return FetchResult::Err(std::move(error)); // a project this account may not read hides only its own issues
    }
    return FetchResult::Ok(std::move(outTickets));
}

Result<CachedTicket, TrackerError> PlaneClient::FetchRowByKey(const TrackerConfig& cfg, const std::string& issueKey,
                                                              const CancelCallback& shouldCancel) {
    using RowResult = Result<CachedTicket, TrackerError>;
    const Result<nlohmann::json, TrackerError> item = FetchWorkItemByKey(cfg, issueKey, shouldCancel);
    if (!item) {
        return RowResult::Err(item.error());
    }
    std::vector<TrackerUser> users;
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        users = cachedUsers_;
    }
    const std::string identifier = smatchet::plane::PlaneProjectIdentifierOfKey(issueKey);
    bool projectsFailed = false; // the row then has no parent field, which is no change
    std::vector<CachedTicket> rows = smatchet::plane::MapPlaneWorkItemsArrayToCachedTickets(
        nlohmann::json::array({item.value()}), identifier, BuildPlaneUserLookups(users), nullptr,
        IdentifierLookup(cfg, ProjectRef{smatchet::plane::PlaneProjectIdOf(item.value()), identifier}, shouldCancel,
                         projectsFailed));
    if (rows.size() != 1 || rows.front().id != issueKey) {
        return RowResult::Err(TrackerErrorParse("Plane's answer for " + issueKey + " is not that issue."));
    }
    return RowResult::Ok(std::move(rows.front()));
}

namespace {

// What FetchRowsNotMet passes on. A 403 or a 400 is not: about a list it means that its issues can be left out, but
// here the list was just read, so it only leaves open whether the issue exists.
TrackerError FailureToPassOn(const TrackerError& error) {
    if (MayNotBeRead(error) || error.Kind == TrackerErrorKind::InvalidRequest) {
        LOG_WARN("PlaneClient::FetchIssuesForKeys: not known whether an issue exists: %s", error.Detail.c_str());
        return TrackerError::Ok();
    }
    return error;
}

} // namespace

TrackerError PlaneClient::FetchRowsNotMet(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                          const std::string& servedKey, const CancelCallback& mustStop,
                                          std::vector<CachedTicket>& outTickets, bool& outDecided) {
    constexpr std::size_t kMaxRequests = 20;
    outDecided = false;
    if (mustStop()) {
        return ReadTookTooLong();
    }
    const auto hasNoAddress = [](const std::string& key) {
        return smatchet::plane::PlaneProjectIdentifierOfKey(key).empty(); // a UUID
    };
    if (issueKeys.size() > kMaxRequests || std::any_of(issueKeys.begin(), issueKeys.end(), hasNoAddress)) {
        return TrackerError::Ok();
    }
    std::size_t served = 0;
    for (const std::string& key : issueKeys) {
        Result<CachedTicket, TrackerError> row = FetchRowByKey(cfg, key, mustStop);
        if (row) {
            outTickets.push_back(std::move(row.value()));
            ++served;
        } else if (row.error().Kind != TrackerErrorKind::NotFound) {
            return FailureToPassOn(row.error());
        }
    }
    outDecided = served > 0;
    if (!outDecided && !servedKey.empty()) {
        // A server without this address answers "not found" to everything, so ask for an issue that the list just had.
        const Result<CachedTicket, TrackerError> known = FetchRowByKey(cfg, servedKey, mustStop);
        if (!known && known.error().Kind != TrackerErrorKind::NotFound) {
            return FailureToPassOn(known.error());
        }
        outDecided = known.has_value();
    }
    return TrackerError::Ok();
}

TrackerError PlaneClient::FetchKeysOfProject(const TrackerConfig& cfg, const std::string& project,
                                             const std::vector<std::string>& issueKeys, const CancelCallback& mustStop,
                                             std::vector<CachedTicket>& outTickets) {
    if (project.empty()) {
        const Result<std::string, TrackerError> viewProject = SyncProject(cfg, std::string());
        if (!viewProject) {
            return viewProject.error();
        }
        if (viewProject.value().empty() && ValidatePlaneFetchConfig(cfg, issueKeys.front()).empty()) {
            return ProjectNotKnownYet(issueKeys.front());
        }
    } else {
        const Result<ProjectRef, TrackerError> resolved = ResolveProject(cfg, project, mustStop);
        if (!resolved) {
            // No such project in this workspace: its issues are simply not found.
            return resolved.error().Kind == TrackerErrorKind::NotFound && resolved.error().HttpStatus == 0
                       ? TrackerError::Ok()
                       : resolved.error();
        }
    }

    // §B4-v2: server-side narrowing. When every requested key parses to a Plane sequence_id
    // (visual keys `PROJ-123`), pass `sequence_id__in=<csv>` so the list endpoint returns only the
    // requested issues — O(1-2 pages) instead of scanning until the keys happen to appear. If ANY
    // key can't parse (a bare UUID or malformed key), the filter is abandoned (empty) so the server
    // never excludes an issue we still need; the early-exit pagination below then does the work.
    smatchet::plane::ListQuery query;
    query.Project = project;
    query.SequenceIds = smatchet::plane::BuildPlaneSequenceIdInFilter(issueKeys);

    // Stream pages and early-exit once every requested key has been found. Cuts wall-time and
    // HTTP cost on hot prefetch-open-links paths where the targeted keys typically live on the
    // first one or two pages. Falls back to a full sweep only when keys are missing or spread
    // across the page cap. With the server-side sequence_id__in filter above, the very first page
    // typically already carries every match; the early-exit sweep remains as the safety net for
    // the unparseable-key (empty-filter) fallback and for any server that ignores the param.
    std::unordered_set<std::string> wanted(issueKeys.begin(), issueKeys.end());
    std::unordered_set<std::string> found;
    found.reserve(wanted.size());

    std::string servedKey; // any issue that the list has
    auto onBatch = [&](std::vector<CachedTicket>&& batch) {
        if (servedKey.empty() && !batch.empty()) {
            servedKey = batch.front().id;
        }
        for (auto& t : batch) {
            const std::string keyField = t.GetFieldValue("key");
            const bool match = wanted.count(t.id) > 0 || (!keyField.empty() && wanted.count(keyField) > 0);
            if (!match) {
                continue;
            }
            if (!t.id.empty()) {
                found.insert(t.id);
            }
            if (!keyField.empty()) {
                found.insert(keyField);
            }
            outTickets.push_back(std::move(t));
        }
    };
    auto shouldCancel = [&]() { return found.size() >= wanted.size() || mustStop(); };

    const TrackerIssueFetchSummary summary = FetchIssuesStreamedImpl(onBatch, shouldCancel, &cfg, nullptr, query);
    if (!summary.FetchError.empty()) {
        // Carries the kind classified at the page-fetch site (item 12); Unknown only for a path that did not classify.
        return summary.Error.IsOk() ? TrackerErrorUnknown(summary.FetchError) : summary.Error;
    }
    std::vector<std::string> notMet;
    std::copy_if(wanted.begin(), wanted.end(), std::back_inserter(notMet),
                 [&found](const std::string& key) { return found.count(key) == 0; });
    std::sort(notMet.begin(), notMet.end());
    if (!notMet.empty() && !summary.FullSyncCompleted) {
        bool decided = false;
        TrackerError error = FetchRowsNotMet(cfg, notMet, servedKey, mustStop, outTickets, decided);
        if (decided || !error.IsOk()) {
            return error;
        }
        // The walk ended early: that does not say that these issues do not exist, and the caller may drop their rows.
        if (summary.AnswerUnreadable) {
            return TrackerErrorParse("Part of the Plane issue list could not be read, looking for " + notMet.front() +
                                     ".");
        }
        return TrackerErrorUnknown("The Plane project is too large to look through for " + notMet.front() + ".");
    }
    return TrackerError::Ok();
}

Result<std::vector<CachedTicket>, TrackerError> PlaneClient::FetchWholeList(const TrackerConfig& cfg,
                                                                            const ViewsStore& views,
                                                                            const smatchet::plane::ListQuery& query,
                                                                            const char* what) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    TrackerIssueFetchSummary summary;
    std::vector<CachedTicket> rows =
        smatchet::tracker::CollectStreamedTickets([&](const BatchCallback& onBatch, const CancelCallback& neverCancel) {
            summary = FetchIssuesStreamedImpl(onBatch, neverCancel, &cfg, &views, query);
        });
    if (!summary.FetchError.empty()) {
        return FetchResult::Err(summary.Error.IsOk() ? TrackerErrorUnknown(summary.FetchError) : summary.Error);
    }
    // The membership reconcile takes a missing row for one that left, so it never gets a list with a gap.
    if (!summary.FullSyncCompleted || !summary.Warning.empty()) {
        return FetchResult::Err(TrackerErrorUnknown(std::string(what) + " returned a partial/warned fetch"));
    }
    return FetchResult::Ok(std::move(rows));
}

Result<std::vector<CachedTicket>, TrackerError>
PlaneClient::FetchIssuesChangedSince(const TrackerConfig& cfg, const ViewsStore& views, std::chrono::seconds window,
                                     const std::vector<std::string>& /*salientFields*/) {
    const smatchet::named_view::NamedView named = smatchet::named_view::ReadNamedView("Plane", cfg.JqlQuery);
    if (named.Kind != smatchet::named_view::NamedViewKind::NotNamed) {
        return smatchet::named_view::RowsForMonitor(ReadNamedIssues(cfg, named, nullptr));
    }
    smatchet::plane::ListQuery query;
    query.ChangedSinceSec =
        (std::max)(std::int64_t{1}, TimeNowPure::NowUnixSeconds() - static_cast<std::int64_t>(window.count()));
    Result<std::vector<CachedTicket>, TrackerError> rows = FetchWholeList(cfg, views, query, "changed-since probe");
    if (rows) {
        smatchet::plane::KeepChangedSince(rows.value(), query.ChangedSinceSec);
    }
    return rows;
}

Result<std::vector<std::string>, TrackerError> PlaneClient::FetchIssueKeysForView(const TrackerConfig& cfg,
                                                                                  const ViewsStore& views) {
    const smatchet::named_view::NamedView named = smatchet::named_view::ReadNamedView("Plane", cfg.JqlQuery);
    if (named.Kind != smatchet::named_view::NamedViewKind::NotNamed) {
        return Result<std::vector<std::string>, TrackerError>::Err(smatchet::named_view::FixedListError());
    }
    smatchet::plane::ListQuery query;
    query.KeysOnly = true;
    return smatchet::tracker::KeysOfRows(FetchWholeList(cfg, views, query, "key list"));
}

std::function<std::string(const std::string&)> PlaneClient::IdentifierLookup(const TrackerConfig& cfg,
                                                                             const ProjectRef& own,
                                                                             const CancelCallback& shouldCancel,
                                                                             bool& outFailed) {
    // The projects are listed at most once in a walk, and only when a parent of another project is met.
    const auto known = std::make_shared<std::unordered_map<std::string, std::string>>();
    (*known)[own.Id] = own.Identifier;
    const auto listed = std::make_shared<bool>(false);
    const auto listFailed = std::make_shared<bool>(false);
    return [this, &cfg, &shouldCancel, &outFailed, known, listed, listFailed](const std::string& projectId) {
        const auto found = known->find(projectId);
        if (found != known->end()) {
            return found->second;
        }
        if (*listed) {
            outFailed = outFailed || *listFailed; // the older list named an earlier project, but not this one
            return std::string();
        }
        *listed = true;
        const ProjectListResult projects = ListProjectsFor(cfg, shouldCancel);
        std::vector<RemoteProject> rows;
        if (projects) {
            rows = projects.value();
        } else {
            LOG_WARN("PlaneClient: parents of other projects may be missing: %s", projects.error().Detail.c_str());
            std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
            rows = cachedProjects_; // an older list still names the projects
            *listFailed = true;
        }
        for (const RemoteProject& project : rows) {
            known->emplace(project.id, project.key);
        }
        const auto now = known->find(projectId);
        outFailed = outFailed || (*listFailed && now == known->end());
        return now != known->end() ? now->second : std::string();
    };
}

Result<std::vector<CachedTicket>, TrackerError>
PlaneClient::FetchIssuesForKeys(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                const ViewsStore& views) {
    return FetchIssuesForKeysCancellable(cfg, issueKeys, views, CancelCallback());
}

std::string PlaneClient::ExtractProjectFromQuery(const std::string& query) const {
    return ExtractProjectFromPlaneQuery(query);
}

void PlaneClient::InvalidateListProjectsCache() {
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    cachedProjects_.clear();
    cachedProjectsAtUnix_ = 0;
}

ProjectListResult PlaneClient::ListProjectsTyped() { return ListProjectsFor(ConfigManager::Load()); }

Result<std::string, TrackerError> PlaneClient::SyncProject(const TrackerConfig& cfg, const std::string& viewQuery) {
    using ProjectResult = Result<std::string, TrackerError>;
    std::string project = ExtractProjectFromQuery(viewQuery);
    if (project.empty()) {
        project = ExtractProjectFromQuery(cfg.JqlQuery);
    }
    // Missing settings are the caller's to report.
    if (project.empty() && !cfg.PlaneUrl.empty() && !cfg.PlaneWorkspaceSlug.empty() && !cfg.PlaneApiKey.empty()) {
        const ProjectListResult projects = ListProjectsFor(cfg);
        if (!projects) {
            return ProjectResult::Err(projects.error());
        }
        if (projects.value().size() == 1) {
            project = projects.value().front().id;
        }
    }
    return ProjectResult::Ok(std::move(project));
}

ProjectListResult PlaneClient::ListProjectsFor(const TrackerConfig& cfg, const CancelCallback& shouldCancel) {
    TrackerError site = CheckSite(cfg);
    if (!site.IsOk()) {
        return ProjectListResult::Err(std::move(site));
    }
    const std::string listOf = cfg.PlaneUrl + '\n' + cfg.PlaneWorkspaceSlug + '\n' + cfg.PlaneApiKey;
    // Fast path: serve from cache when still warm.
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        const std::int64_t now = TimeNowPure::NowUnixSeconds();
        if (!cachedProjects_.empty() && cachedProjectsOf_ == listOf &&
            (now - cachedProjectsAtUnix_) < kPlaneListProjectsTtlSeconds) {
            return ProjectListResult::Ok(cachedProjects_);
        }
    }

    if (cfg.PlaneWorkspaceSlug.empty()) {
        LOG_WARN("PlaneClient::ListProjects: PlaneWorkspaceSlug is empty.");
        return ProjectListResult::Err(TrackerErrorInvalidRequest("No Plane workspace is configured."));
    }

    const std::string planeApi = NormalizePlaneApiBase(cfg.PlaneUrl);
    cpr::Header headers;
    for (const auto& kv : BuildPlaneHeaders(cfg)) {
        headers[kv.first] = kv.second;
    }

    const std::string url = planeApi + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/";

    std::vector<RemoteProject> projects;
    std::string cursor;
    // Follow Plane's cursor pagination so projects beyond the first page are listed (DR25).
    // The page cap bounds a cursor that never signals end-of-list.
    for (int page = 0; page < 100; ++page) {
        cpr::Parameters params;
        params.Add({"per_page", "100"});
        if (!cursor.empty()) {
            params.Add({"cursor", cursor});
        }
        const cpr::Response resp = TrackerGetLogged("PlaneClient", url, headers, params, shouldCancel);
        if (resp.status_code != 200) {
            LOG_WARN("PlaneClient::ListProjects: HTTP %ld on %s", resp.status_code, url.c_str());
            return ProjectListResult::Err(
                ClassifyRejectedTrackerResponse(resp, DescribeRejectedResponse("Listing Plane projects", resp)));
        }
        try {
            std::string parseErr;
            const nlohmann::json j = smatchet::json_safe::ParseBounded(StripUtf8BomCopy(resp.text), parseErr);
            if (!parseErr.empty()) {
                LOG_WARN("PlaneClient::ListProjects: invalid JSON in response: %s", parseErr.c_str());
                return ProjectListResult::Err(
                    TrackerErrorParse("The Plane project list was not valid JSON: " + parseErr));
            }
            const auto& arr = (j.is_object() && j.contains("results")) ? j["results"] : j;
            if (!arr.is_array()) {
                LOG_WARN("PlaneClient::ListProjects: response has no results array.");
                return ProjectListResult::Err(TrackerErrorParse("The Plane project list had no results array."));
            }
            projects.reserve(projects.size() + arr.size());
            for (const auto& p : arr) {
                if (!p.is_object()) {
                    continue;
                }
                RemoteProject rp;
                rp.id = JsonFieldToString(p, "id");
                rp.key = JsonFieldToString(p, "identifier"); // may be empty
                rp.displayName = JsonFieldToString(p, "name");
                if (rp.id.empty()) {
                    continue;
                }
                projects.push_back(std::move(rp));
            }
            cursor = smatchet::plane::NextPaginationCursor(j);
        } catch (const std::exception& ex) {
            LOG_WARN("PlaneClient::ListProjects: parse error: %s", ex.what());
            return ProjectListResult::Err(
                TrackerErrorParse(std::string("The Plane project list could not be read: ") + ex.what()));
        } catch (...) { // catch-all-ok: reported as a Parse failure, not swallowed
            LOG_WARN("PlaneClient::ListProjects: parse error (unknown)");
            return ProjectListResult::Err(TrackerErrorParse("The Plane project list could not be read."));
        }
        if (cursor.empty()) {
            break;
        }
    }

    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        cachedProjects_ = projects;
        cachedProjectsOf_ = listOf;
        cachedProjectsAtUnix_ = TimeNowPure::NowUnixSeconds();
    }
    return ProjectListResult::Ok(std::move(projects));
}
