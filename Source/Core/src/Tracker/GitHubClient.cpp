#include "GitHubClient.h"

#include "GitHubRestHeaders.h"

#include "BackendAuditTrail.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "FieldCatalogCache.h"
#include "GitHubClientHelpers.h"
#include "GitHubCommentMappingPure.h"
#include "GitHubIssueHierarchy.h"
#include "ParentHierarchyPure.h"
#include "GitHubIssueSearch.h"
#include "GitHubIssueSearchMapping.h"
#include "GitHubMutationPure.h"
#include "GitHubNativeFieldFamilyPure.h"
#include "GitHubProjectsV2.h"
#include "GitHubQueryFromJql.h"
#include "IssueCreatePipelineHelpers.h"
#include "IssueDraft.h"
#include "Json/BoundedJsonParse.h"
#include "JsonParseUtil.h"
#include "LabelEditDiffPure.h"
#include "TunableLimits.h"
#include "Logger.h"
#include "StringUtil.h"
#include "Sync/JqlChangedSincePure.h"
#include "Sync/LazyEnrichmentCarryForwardPure.h"
#include "TimeNowPure.h"
#include "TrackerFieldPayloadPure.h"
#include "Tracker/StreamedFetchCollect.h"
#include "TrackerFieldSchema.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h"
#include "TrackerHttpUtils.h"
#include "TrackerLabelListPure.h"
#include "TrackerLabelsPure.h"

#include <cpr/cpr.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <map>
#include <sstream>

namespace {

// Static field catalog — the 6 native GitHub-issue fields. Static because GitHub
// issues don't have user-configurable schemas like Jira customfields. Projects v2
// custom fields are the one dynamic extension: FetchFieldCatalog appends them from
// the configured board (docs/plans/shipped/github-projects-v2-fields.md).
const char* const kStateLabel = "State";
const char* const kLabelsLabel = "Labels";
const char* const kAssigneesLabel = "Assignees";
const char* const kMilestoneLabel = "Milestone";
const char* const kTitleLabel = "Title";
const char* const kBodyLabel = "Body";

// PR-only columns populated by the per-PR /pulls/{n} enrichment loop
// in GitHubIssueSearch.cpp. Read-only on the grid; never targeted by
// UpdateField (mergeable + draft + head/base are not user-editable from
// Smatchet's grid).
const char* const kPrHeadLabel = "PR Head Branch";
const char* const kPrBaseLabel = "PR Base Branch";
const char* const kPrMergeableLabel = "PR Mergeable";
const char* const kPrDraftLabel = "PR Draft";

const char* const kPatMissingError =
    "GitHub PAT not configured (set Preferences > Tracker > Backend & credentials > Personal Access Token)";

// True when the config anchors a Projects v2 board (owner + project number + PAT all
// present) — the gate for every projects-v2 code path
// (docs/plans/shipped/github-projects-v2-fields.md).
bool ProjectV2Configured(const TrackerConfig& cfg, const smatchet::github::GitHubRequestAuth& auth) {
    return !cfg.GitHubOwner.empty() && cfg.GitHubProjectNumber > 0 && !auth.Pat.empty();
}

// Put the board's values into one row. Every board field is set, empty when the issue has no value or is no item of
// the board: a row without any board field says that they could not be read, and the sync then keeps the cached ones.
void ApplyProjectV2Values(CachedTicket& ticket, const smatchet::github::ProjectV2BoardValues& board) {
    const auto it = board.ByKey.find(ticket.id);
    if (it == board.ByKey.end() && (!board.Complete || ticket.id.find('#') == std::string::npos)) {
        return; // past the item cap, or a commit row
    }
    for (const std::string& fieldId : board.FieldIds) {
        ticket.fieldValues[fieldId].clear();
    }
    if (it != board.ByKey.end()) {
        for (const auto& kv : it->second) {
            ticket.fieldValues[kv.first] = kv.second;
        }
    }
}

// True when the saved catalog the app would restore for this fetch has fields of the board. File I/O: catalog fetches
// run on a worker.
bool SavedCatalogHasBoardFields(const TrackerConfig& cfg, const std::string& projectKey) {
    std::vector<std::string> keys;
    keys.push_back(FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, projectKey));
    if (!projectKey.empty()) {
        keys.push_back(FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, std::string()));
    }
    std::vector<TrackerField> fields;
    std::vector<TrackerComponent> components;
    std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta;
    std::string error;
    std::size_t loadedIndex = 0;
    return FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot(keys, fields, components, issueTypeMeta, error,
                                                               loadedIndex) &&
           std::any_of(fields.begin(), fields.end(),
                       [](const TrackerField& field) { return smatchet::sync::IsBoardFieldId(field.Id); });
}

std::string ProjectV2UnavailableText(const TrackerConfig& cfg, const char* what, const TrackerError& error) {
    return "GitHub project #" + std::to_string(cfg.GitHubProjectNumber) + what + error.Detail;
}

// `login` as the field's list of people spells it: GitHub ignores the case of a typed login, but rows hold its own
// spelling and are compared as text. A login that is not listed is returned as it is.
std::string ListedLogin(const TrackerField* field, const std::string& login) {
    if (field == nullptr) {
        return login;
    }
    const auto listed =
        std::find_if(field->AllowedValueOptions.begin(), field->AllowedValueOptions.end(),
                     [&login](const TrackerFieldOption& o) { return EqualsIgnoreCaseAscii(o.Value, login); });
    return listed != field->AllowedValueOptions.end() ? listed->Value : login;
}

} // namespace

// GitHub REST API auth + content-negotiation headers, from the shared recipe in
// GitHubRestHeaders.h. Defined here, declared in GitHubIssueSearch.h so
// GitHubIssueSearch.cpp shares the helper.
namespace smatchet {
namespace github {

cpr::Header BuildGitHubHeaders(const std::string& pat) {
    cpr::Header headers = GitHubRestHeaders(pat, "Smatchet-GitHubClient");
    headers["Content-Type"] = "application/json"; // a body would be labelled as a form otherwise
    return headers;
}

} // namespace github
} // namespace smatchet

using smatchet::github::BuildGitHubHeaders;

ITrackerIssueReader& GitHubClient::Reader() { return *this; }
ITrackerConnectivity& GitHubClient::Connectivity() { return *this; }
ITrackerFieldCatalog* GitHubClient::FieldCatalog() { return this; }
ITrackerIssueMutations* GitHubClient::Mutations() { return this; }
ITrackerCollaboration* GitHubClient::Collaboration() { return this; }
ITrackerActivity* GitHubClient::Activity() { return this; }

GitHubClient::GitHubClient(const TrackerConfig& cfg) : GitHubClient(cfg.GitHubBaseUrl, cfg.GitHubPat) {
    siteKey_ = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "GitHub");
}

GitHubClient::GitHubClient(const std::string& baseUrl, const std::string& pat, Account account)
    : baseUrl_(baseUrl.empty() ? std::string("https://api.github.com") : baseUrl), pat_(pat), account_(account),
      lastLoggedPatBytes_(pat.size()) {
    LOG_INFO("GitHubClient: ctor baseUrl='%s' pat_bytes=%zu", baseUrl_.c_str(), pat_.size());
}

Result<smatchet::github::GitHubRequestAuth, TrackerError> GitHubClient::WriteAuth(const TrackerConfig& cfg) const {
    using AuthResult = Result<smatchet::github::GitHubRequestAuth, TrackerError>;
    // By cache key, not by URL: a change of that key is what replaces the client, so a refusal ends with the next sync.
    // Only an address that is not plain is refused until it is corrected.
    if (smatchet::cache_keys::ConfigNamesOtherGitHubServer(cfg, siteKey_)) {
        LOG_WARN("GitHubClient: write for '%s' not sent: the configuration names another server.",
                 smatchet::cache_keys::DescribeCacheBackendKey(siteKey_).c_str());
        return AuthResult::Err(
            TrackerErrorTransportNotSent("The configured GitHub server has changed; nothing was sent."));
    }
    smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    return auth.Pat.empty() ? AuthResult::Err(TrackerErrorAuth(kPatMissingError)) : AuthResult::Ok(std::move(auth));
}

smatchet::github::GitHubRequestAuth GitHubClient::ResolveAuth(const TrackerConfig* configOverride) const {
    if (account_ == Account::Own) {
        return smatchet::github::ResolveGitHubRequestAuth(baseUrl_, pat_, baseUrl_);
    }
    // SMATCHET_DEVIATION(rule=duplication; reason=the Linear and GitHub clients resolve their own credential fields the same way by design (#979); owner=tracker-backend; revisit=never)
    // Issue #979 — per-request credential resolution (see header). cfg-less call paths
    // (UpdateField / CreateIssue) read the settled on-disk config, mirroring
    // JiraIssueMutation's per-request ConfigManager::Load() pattern; by mutation time the
    // debounced prefs save has long flushed.
    TrackerConfig loaded;
    const TrackerConfig* cfg = configOverride;
    if (!cfg) {
        loaded = ConfigManager::Load();
        cfg = &loaded;
    }
    const smatchet::github::GitHubRequestAuth auth =
        smatchet::github::ResolveGitHubRequestAuth(cfg->GitHubBaseUrl, cfg->GitHubPat, baseUrl_);
    // Rotation visibility — pairs with the ctor `pat_bytes=` line so the fixed flow
    // (stale ctor snapshot superseded by the live cfg) is verifiable in logs. atomic
    // exchange: this const method runs concurrently on the sync worker, the
    // connectivity-probe async, and the UI thread (review 2026-06-07).
    const std::size_t prev = lastLoggedPatBytes_.exchange(auth.Pat.size(), std::memory_order_relaxed);
    if (auth.Pat.size() != prev) {
        LOG_INFO("GitHubClient: per-request credential resolution pat_bytes=%zu (ctor snapshot=%zu, source=%s)",
                 auth.Pat.size(), pat_.size(), configOverride ? "live-cfg" : "disk");
    }
    return auth;
}

Result<smatchet::github::ProjectV2Catalog, TrackerError>
GitHubClient::EnsureProjectV2Catalog(const smatchet::github::GitHubRequestAuth& auth, const std::string& owner,
                                     int projectNumber, bool refresh, const CancelCallback& shouldCancel) const {
    using CatalogResult = Result<smatchet::github::ProjectV2Catalog, TrackerError>;
    const auto cachedForAnchor = [&]() { // caller holds pv2Mutex_
        return pv2CatalogLoaded_ && pv2CatalogOwner_ == owner && pv2CatalogNumber_ == projectNumber;
    };
    if (!refresh) {
        std::lock_guard<std::mutex> lock(pv2Mutex_);
        if (cachedForAnchor()) {
            return CatalogResult::Ok(pv2Catalog_);
        }
    }
    auto fetched = smatchet::github::FetchProjectV2Catalog(auth.BaseUrl, auth.Pat, owner, projectNumber, shouldCancel);
    if (!fetched) {
        std::lock_guard<std::mutex> lock(pv2Mutex_);
        if (fetched.error().KeepsCachedData() && cachedForAnchor()) {
            LOG_WARN("GitHubClient: project fields not refreshed, using the ones read before: %s",
                     fetched.error().Detail.c_str());
            return CatalogResult::Ok(pv2Catalog_);
        }
        return CatalogResult::Err(fetched.error()); // failures are not cached — the next call retries
    }
    std::lock_guard<std::mutex> lock(pv2Mutex_);
    pv2Catalog_ = fetched.value();
    pv2CatalogLoaded_ = true;
    pv2CatalogOwner_ = owner;
    pv2CatalogNumber_ = projectNumber;
    return CatalogResult::Ok(pv2Catalog_);
}

Result<smatchet::github::ProjectV2BoardValues, TrackerError>
GitHubClient::FetchProjectV2BoardValues(const smatchet::github::GitHubRequestAuth& auth, const TrackerConfig& cfg,
                                        bool refreshCatalog, const std::vector<std::string>& wantedKeys,
                                        std::string* outWarning, const CancelCallback& shouldCancel) const {
    using BoardResult = Result<smatchet::github::ProjectV2BoardValues, TrackerError>;
    if (shouldCancel && shouldCancel()) {
        return BoardResult::Err(TrackerErrorCancelled());
    }
    smatchet::github::ProjectV2BoardValues board;
    const auto catalog =
        EnsureProjectV2Catalog(auth, cfg.GitHubOwner, cfg.GitHubProjectNumber, refreshCatalog, shouldCancel);
    if (!catalog) {
        return BoardResult::Err(catalog.error());
    }
    if (catalog.value().Fields.empty()) {
        return BoardResult::Ok(std::move(board)); // board has no representable custom fields — nothing to join
    }
    std::string capWarning;
    auto values =
        smatchet::github::FetchProjectV2ItemValues(auth.BaseUrl, auth.Pat, catalog.value().ProjectNodeId,
                                                   catalog.value().Fields, &capWarning, wantedKeys, shouldCancel);
    if (!values) {
        return BoardResult::Err(values.error());
    }
    for (const TrackerField& field : catalog.value().Fields) {
        board.FieldIds.push_back(field.Id);
    }
    board.ByKey = std::move(values.value());
    board.Complete = capWarning.empty();
    smatchet::github::AppendOutWarning(outWarning, capWarning);
    return BoardResult::Ok(std::move(board));
}

TrackerError GitHubClient::AddProjectV2Values(const smatchet::github::GitHubRequestAuth& auth, const TrackerConfig& cfg,
                                              std::vector<CachedTicket>& tickets,
                                              const CancelCallback& shouldCancel) const {
    if (tickets.empty() || !ProjectV2Configured(cfg, auth)) {
        return TrackerError::Ok();
    }
    std::vector<std::string> keys;
    keys.reserve(tickets.size());
    for (const CachedTicket& ticket : tickets) {
        if (ticket.id.find('#') != std::string::npos) { // a commit is never on a board
            keys.push_back(ticket.id);
        }
    }
    if (keys.empty()) {
        return TrackerError::Ok();
    }
    const auto board = FetchProjectV2BoardValues(auth, cfg, /*refreshCatalog=*/false, keys, nullptr, shouldCancel);
    if (!board) {
        LOG_WARN("GitHubClient: %s",
                 ProjectV2UnavailableText(cfg, " field values unavailable: ", board.error()).c_str());
        // A board that is gone for good must not block every read of the issues themselves. Values that were only
        // not read must: a change probe that counted as done would never look at that change again.
        return board.error().KeepsCachedData() ? board.error() : TrackerError::Ok();
    }
    for (CachedTicket& ticket : tickets) {
        ApplyProjectV2Values(ticket, board.value());
    }
    return TrackerError::Ok();
}

std::string GitHubClient::GetTrackerType() const { return "github"; }

namespace {

TrackerReachabilityProbeResult ProbeResult(TrackerReachabilityProbeKind kind, std::string diagnostic) {
    TrackerReachabilityProbeResult out;
    out.Kind = kind;
    out.Diagnostic = std::move(diagnostic);
    return out;
}

// "HTTP 200", with the core quota when the /rate_limit body carries one. The quota is a nicety: a body that
// does not parse still means the token was accepted.
std::string DescribeRateLimitAnswer(const std::string& body) {
    std::ostringstream oss;
    oss << "HTTP 200";
    try {
        // Bounded parse — the try can't catch a depth-bomb's destructor-time SIGSEGV
        // (audit: unbounded-recursion-DoS). Discarded on failure → the guards below skip.
        const nlohmann::json j = smatchet::json_safe::ParseBoundedOrDiscarded(body);
        if (j.contains("resources") && j["resources"].contains("core")) {
            const auto& core = j["resources"]["core"];
            const int limit = ParseJsonIntFieldLoose(core, "limit");
            const int remaining = ParseJsonIntFieldLoose(core, "remaining");
            oss << " (core " << remaining << "/" << limit << ")";
        }
    } catch (const std::exception&) {
        // Body wasn't JSON or didn't carry the expected shape — banner still passes.
    }
    return oss.str();
}

// True when `body` is GitHub's answer to GET /user, not a page some other server sends with status 200.
bool IsGitHubUserAnswer(const std::string& body) {
    const nlohmann::json j = smatchet::json_safe::ParseBoundedOrDiscarded(body);
    if (!j.is_object()) {
        return false;
    }
    const auto login = j.find("login");
    return login != j.end() && login->is_string();
}

TrackerReachabilityProbeResult ProbeBaseUrlError(long status) {
    return ProbeResult(TrackerReachabilityProbeKind::ReachableAuthOrConfigError,
                       "HTTP " + std::to_string(status) +
                           " (check Base URL — expected https://api.github.com or https://<enterprise>/api/v3)");
}

// Classify a probe answer other than 200.
TrackerReachabilityProbeResult ClassifyProbeFailure(const cpr::Response& resp) {
    const long sc = resp.status_code;
    // A bad PAT answers 401; a missing scope or a secondary rate limit answers 403. Both mean "you reached us
    // but auth is off", with the same connectivity banner shape.
    if (sc == 401) {
        return ProbeResult(TrackerReachabilityProbeKind::ReachableAuthOrConfigError,
                           "HTTP 401 (invalid or expired PAT)");
    }
    if (sc == 403) {
        return ProbeResult(TrackerReachabilityProbeKind::ReachableAuthOrConfigError,
                           "HTTP 403 (PAT missing scope, or secondary rate-limit)");
    }
    if (sc == 429) {
        return ProbeResult(TrackerReachabilityProbeKind::ServiceUnavailable, "HTTP 429 (rate limited, retrying later)");
    }
    if (sc >= 500 && sc < 600) {
        return ProbeResult(TrackerReachabilityProbeKind::ServiceUnavailable, "HTTP " + std::to_string(sc));
    }
    if (sc > 0 && sc < 500) {
        return ProbeBaseUrlError(sc); // 404 / 4xx that aren't auth — typically a malformed Base URL.
    }
    return ProbeResult(TrackerReachabilityProbeKind::TransportDown,
                       resp.error.message.empty() ? std::string("Unknown network error") : resp.error.message);
}

} // namespace

TrackerReachabilityProbeResult GitHubClient::ProbeReachability(const TrackerConfig& cfg) {
    // GET /rate_limit — cheap, costs no quota, returns auth status + remaining quota. Maps HTTP codes to
    // TrackerReachabilityProbeKind the same shape JiraClient::ProbeReachability uses so the connectivity
    // banner doesn't care which backend is active.
    // Issue #979 — resolve from the caller's live cfg so a PAT entered after this
    // client was constructed makes the very next probe succeed.
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return ProbeResult(TrackerReachabilityProbeKind::ReachableAuthOrConfigError, kPatMissingError);
    }

    const cpr::Header headers = BuildGitHubHeaders(auth.Pat);
    const auto get = [&auth, &headers](const char* path) {
        return TrackerGetLogged("GitHubClient", auth.BaseUrl + path, headers, TrackerProbeConnectTimeoutMs(),
                                TrackerProbeOverallTimeoutMs());
    };
    const cpr::Response quota = get("/rate_limit");
    if (quota.status_code == 200) {
        return ProbeResult(TrackerReachabilityProbeKind::AuthenticatedReachable, DescribeRateLimitAnswer(quota.text));
    }
    if (quota.status_code != 404) {
        return ClassifyProbeFailure(quota);
    }
    // A GitHub Enterprise Server with rate limits off (its default) answers /rate_limit with 404 whatever the
    // token, so a wrong Base URL and a healthy server look the same here. /user tells them apart (#3316).
    const cpr::Response user = get("/user");
    if (user.status_code != 200) {
        return ClassifyProbeFailure(user);
    }
    if (!IsGitHubUserAnswer(user.text)) {
        return ProbeBaseUrlError(quota.status_code);
    }
    return ProbeResult(TrackerReachabilityProbeKind::AuthenticatedReachable, "HTTP 200 (rate limits off)");
}

std::vector<CachedTicket> GitHubClient::FetchIssues(bool* outFullSyncCompleted, const TrackerConfig* configOverride,
                                                    const ViewsStore* /*viewsOverride*/, std::string* outFetchError,
                                                    std::string* outWarning, TrackerError* outFetchErrorStructured) {
    // Delegate to the standalone fetcher (mirrors JiraIssueSearch /
    // PlaneIssueSearch convention; the per-class FetchIssues is just a thin
    // shim that resolves config + forwards). Called from
    // TicketSyncService::SyncWithBackend on a worker thread (never the UI
    // thread, per Pillar 2).
    const TrackerConfig cfg = configOverride ? *configOverride : ConfigManager::Load();
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg); // issue #979 — live-cfg credentials
    std::vector<CachedTicket> tickets = smatchet::github::FetchIssuesViaRestApi(
        auth.BaseUrl, auth.Pat, cfg.GitHubOwner, cfg.GitHubRepo, cfg.JqlQuery, outFullSyncCompleted, outFetchError,
        outWarning, nullptr, outFetchErrorStructured);
    // Projects v2 enrichment — join the configured board's field values onto the
    // fetched rows. Degrades to a warning: a broken board must never fail the sync.
    if (ProjectV2Configured(cfg, auth) && !tickets.empty()) {
        const auto board = FetchProjectV2BoardValues(auth, cfg, /*refreshCatalog=*/true, {}, outWarning, nullptr);
        if (board) {
            for (auto& ticket : tickets) {
                ApplyProjectV2Values(ticket, board.value());
            }
        } else {
            smatchet::github::AppendOutWarning(
                outWarning, ProjectV2UnavailableText(cfg, " field values unavailable: ", board.error()));
        }
    }
    return tickets;
}

TrackerIssueFetchSummary GitHubClient::FetchIssuesStreamed(const BatchCallback& onBatch,
                                                           const CancelCallback& shouldCancel,
                                                           const TrackerConfig* configOverride,
                                                           const ViewsStore* /*viewsOverride*/) {
    // Latency fix — per-page emission. Each GraphQL page's mapped tickets
    // are posted to `onBatch` immediately, so the UI grid populates
    // progressively instead of waiting for all 4 pages (~6s wall-clock).
    TrackerIssueFetchSummary summary;
    const TrackerConfig cfg = configOverride ? *configOverride : ConfigManager::Load();

    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg); // issue #979 — live-cfg credentials

    // Projects v2 enrichment — fetched BEFORE the page stream starts so each page can
    // merge the board's field values as it is emitted (an already-emitted batch cannot
    // be amended). Degrades to a warning; never fails the sync.
    smatchet::github::ProjectV2BoardValues board;
    if (ProjectV2Configured(cfg, auth)) {
        auto fetched =
            FetchProjectV2BoardValues(auth, cfg, /*refreshCatalog=*/true, {}, &summary.Warning, shouldCancel);
        if (fetched) {
            board = std::move(fetched.value());
        } else if (fetched.error().Kind != TrackerErrorKind::Cancelled) {
            smatchet::github::AppendOutWarning(
                &summary.Warning, ProjectV2UnavailableText(cfg, " field values unavailable: ", fetched.error()));
        }
    }

    smatchet::tracker::StreamedPageEmitter emitter("GitHubClient", onBatch, shouldCancel);
    smatchet::github::FetchIssuesViaRestApi(
        auth.BaseUrl, auth.Pat, cfg.GitHubOwner, cfg.GitHubRepo, cfg.JqlQuery, &summary.FullSyncCompleted,
        &summary.FetchError, &summary.Warning,
        [&](const std::vector<CachedTicket>& page, bool isLast) {
            emitter.Emit(page, isLast, [&](CachedTicket& ticket) { ApplyProjectV2Values(ticket, board); });
        },
        &summary.Error, std::string(), shouldCancel);
    emitter.Finish(summary);
    return summary;
}

Result<std::vector<CachedTicket>, TrackerError>
GitHubClient::FetchIssuesForKeys(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                 const ViewsStore& views) {
    return FetchIssuesForKeysCancellable(cfg, issueKeys, views, nullptr);
}

Result<std::vector<CachedTicket>, TrackerError>
GitHubClient::FetchIssuesForKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                            const ViewsStore& /*views*/, const CancelCallback& shouldCancel) {
    using KeysResult = Result<std::vector<CachedTicket>, TrackerError>;
    // Credentials resolve from the live cfg (issue #979); owner/repo aren't consulted because the canonical owner/repo
    // is already embedded in each key (`owner/repo#N`).
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return KeysResult::Err(TrackerErrorAuth(kPatMissingError));
    }
    // Several issues (the parents a view does not hold) are read together, a single one by its own address.
    smatchet::github::KeyedIssues issues;
    issues.Unread = issueKeys;
    if (issueKeys.size() > 1) {
        auto together = smatchet::github::FetchIssuesTogether(auth, issueKeys, shouldCancel);
        if (!together) {
            return KeysResult::Err(together.error());
        }
        issues = std::move(together.value());
    }
    std::vector<CachedTicket>& rows = issues.Rows;
    TrackerError skipped = TrackerError::Ok();
    auto single =
        smatchet::github::FetchIssuesForKeysViaRestApi(auth.BaseUrl, auth.Pat, issues.Unread, shouldCancel, &skipped);
    if (!single) {
        // The look-up stopped at one key. The ones after it would look gone, so the rows already read are no answer.
        return KeysResult::Err(single.error());
    }
    smatchet::github::AddParentTitles(auth, single.value(), shouldCancel);
    rows.insert(rows.end(), std::make_move_iterator(single.value().begin()),
                std::make_move_iterator(single.value().end()));
    if (rows.empty() && !skipped.IsOk()) {
        return KeysResult::Err(std::move(skipped));
    }
    // An offline edit of a board field is compared with this answer when it is sent (#2935). A board that cannot be
    // read must not hide the issue: a save of its assignees reads it first. The rows then have no board field,
    // which keeps the cached values and makes the offline queue wait.
    (void)AddProjectV2Values(auth, cfg, rows, shouldCancel);
    return KeysResult::Ok(std::move(rows));
}

Result<std::vector<CachedTicket>, TrackerError> GitHubClient::FetchChildrenOfKeysReportingTruncation(
    const TrackerConfig& cfg, const std::vector<std::string>& parentKeys, const ViewsStore& /*views*/,
    const CancelCallback& shouldCancel, bool& truncated) {
    truncated = false;
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return Result<std::vector<CachedTicket>, TrackerError>::Err(TrackerErrorAuth(kPatMissingError));
    }
    auto children = smatchet::github::FetchSubIssues(auth, parentKeys, shouldCancel);
    if (!children) {
        return Result<std::vector<CachedTicket>, TrackerError>::Err(children.error());
    }
    truncated = !children.value().Complete;
    (void)AddProjectV2Values(auth, cfg, children.value().Rows, shouldCancel); // as in FetchIssuesForKeys
    return Result<std::vector<CachedTicket>, TrackerError>::Ok(std::move(children.value().Rows));
}

Result<std::vector<CachedTicket>, TrackerError>
GitHubClient::FetchIssuesChangedSince(const TrackerConfig& cfg, const ViewsStore& /*views*/,
                                      std::chrono::seconds window, const std::vector<std::string>& /*salientFields*/) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    // Lightweight change probe: append a native `updated:>=<ISO>` qualifier to the translated
    // GraphQL search so GitHub filters server-side — an idle poll returns a near-empty page instead
    // of the whole view. The `since` lower bound is now minus the caller's window (anchor + margin).
    // Commit rows are left out: a commit does not change, and the window cannot narrow the commit list.
    // A view of commits only therefore has nothing to probe and is refused below as an incomplete fetch.
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    const std::string sinceIso =
        smatchet::IsoSinceFromWindow(TimeNowPure::NowUnixSeconds(), static_cast<std::int64_t>(window.count()));
    const std::string qualifier = std::string("updated:>=") + sinceIso;

    FetchResult results = smatchet::github::FetchWholeView(auth, cfg, qualifier, /*keysOnly=*/false);
    if (!results) {
        return results;
    }
    const TrackerError boardError = AddProjectV2Values(auth, cfg, results.value(), nullptr);
    if (!boardError.IsOk()) {
        return FetchResult::Err(boardError);
    }
    return results;
}

Result<std::vector<std::string>, TrackerError> GitHubClient::FetchIssueKeysForView(const TrackerConfig& cfg,
                                                                                   const ViewsStore& /*views*/) {
    return smatchet::tracker::KeysOfRows(
        smatchet::github::FetchWholeView(ResolveAuth(&cfg), cfg, std::string(), /*keysOnly=*/true));
}

Result<std::vector<TrackerFieldChange>, TrackerError>
GitHubClient::FetchIssueFieldChanges(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                     const CancelCallback& shouldCancel) {
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return Result<std::vector<TrackerFieldChange>, TrackerError>::Err(TrackerErrorAuth(kPatMissingError));
    }
    return smatchet::github::FetchFieldChanges(auth, issueKeys, shouldCancel);
}

Result<bool, TrackerError> GitHubClient::ProbeIssueExists(const TrackerConfig& cfg, const std::string& issueKey) {
    using ProbeResult = Result<bool, TrackerError>;
    // One `GET /repos/{owner}/{repo}/issues/{n}` to separate a deletion/transfer (404, or a 410 whose body says
    // the issue was deleted → Ok(false))
    // from an issue that merely left the view (still 200 → Ok(true)). Any other non-200 is an
    // inconclusive Err that the reconcile treats non-destructively.
    if (issueKey.empty()) {
        return ProbeResult::Err(TrackerErrorInvalidRequest("ProbeIssueExists: empty issue key"));
    }
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return ProbeResult::Err(TrackerErrorAuth(kPatMissingError));
    }
    smatchet::github::ParsedIssueKey parsed;
    if (!smatchet::github::ParseGitHubIssueKey(issueKey, parsed)) {
        return ProbeResult::Err(
            TrackerErrorInvalidRequest(std::string("Invalid GitHub issue key (expected owner/repo#N): ") + issueKey));
    }
    const cpr::Header headers = smatchet::github::BuildGitHubHeaders(auth.Pat);
    const std::string url =
        auth.BaseUrl + "/repos/" + parsed.Owner + "/" + parsed.Repo + "/issues/" + std::to_string(parsed.Number);
    const cpr::Response resp = TrackerGetLogged("GitHubClient", url, headers);
    return TrackerHttpPure::ClassifyGitHubIssueExistsProbe(resp.status_code, resp.text);
}

Result<TrackerFieldCatalogResult, TrackerError> GitHubClient::FetchFieldCatalog(const TrackerConfig& cfg,
                                                                                const std::string& projectKey) {
    // Native fields are static (GitHub issues have no configurable schema); the
    // Projects v2 block below appends the configured board's custom fields.
    TrackerFieldCatalogResult outCatalog;
    // An editable field needs its family, or an edit made offline is refused instead of queued.
    auto addField = [&outCatalog](const char* id, const char* label, const char* type) {
        TrackerField f;
        f.Id = id;
        f.Name = label;
        f.Type = type;
        f.Family = smatchet::github::NativeFieldFamily(f.Id);
        outCatalog.Fields.push_back(std::move(f));
    };
    // Field IDs must match what GitHubIssueSearchMapping writes into
    // CachedTicket::fieldValues (summary/description/status/assignee/labels/
    // author/created/updated) — otherwise the Views UI fields-picker shows
    // entries that have no underlying data, and Jira-shaped column IDs
    // (which the data IS keyed by) are absent from the picker. The kFooLabel
    // strings remain GitHub-native display names.
    addField("summary", kTitleLabel, "string");
    addField("description", kBodyLabel, "string");
    addField("status", kStateLabel, "string");
    for (const char* state : {"open", "closed"}) { // all an edit can set; "merged" is a pull request's own
        TrackerFieldOption option;
        option.Id = option.Value = state;
        outCatalog.Fields.back().AllowedValueOptions.push_back(std::move(option));
    }
    addField("assignee", kAssigneesLabel, "string");
    addField("labels", kLabelsLabel, "array");
    addField("author", "Author", "string");
    addField("created", "Created", "datetime");
    addField("updated", "Updated", "datetime");
    addField("milestone", kMilestoneLabel, "string");
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    auto optionsWarning = AddRepositoryOptions(cfg, auth, projectKey, outCatalog.Fields);
    if (!optionsWarning) {
        return Result<TrackerFieldCatalogResult, TrackerError>::Err(optionsWarning.error());
    }
    outCatalog.Warning = std::move(optionsWarning.value());
    // issue-comments PR-A — read-only comment count. Unprefixed `comments`
    // (plural) by design — GitHub's catalog uses unprefixed ids for common
    // fields and there's no collision with Jira's singular `comment` blob.
    // Non-editable in editmeta below (the UI intercepts the cell).
    addField("comments", "Comments", "number");
    // PR-only fields. Strings ("true"/"false"/"computing"/"" for
    // mergeable; "true"/"false"/"" for draft) consistent with the existing
    // bool-as-string pattern used by other tracker catalogs.
    addField("pr.head", kPrHeadLabel, "string");
    addField("pr.base", kPrBaseLabel, "string");
    addField("pr.mergeable", kPrMergeableLabel, "string");
    addField("pr.draft", kPrDraftLabel, "string");
    // github-commit-tracker-rows — row-kind discriminator + commit-only columns.
    // All read-only (commits are immutable history); they appear in the field
    // picker so commit rows render their git metadata in the grid.
    addField("github.kind", "Kind", "string");
    addField("commit.sha", "Commit SHA", "string");
    addField("commit.short_sha", "Commit Short SHA", "string");
    addField("commit.author_name", "Commit Author", "string");
    addField("commit.author_email", "Commit Author Email", "string");
    addField("commit.committer_name", "Commit Committer", "string");
    addField("commit.committer_email", "Commit Committer Email", "string");
    addField("commit.url", "Commit URL", "string");
    addField("commit.parents", "Commit Parents", "string");
    addField("commit.verified", "Commit Verified", "string");
    // Projects v2 custom fields (docs/plans/shipped/github-projects-v2-fields.md) —
    // the configured board's TEXT / NUMBER / DATE / SINGLE_SELECT / ITERATION fields
    // as custom columns. A missing board degrades to a catalog Warning so the native
    // fields still load. So does a failure that can pass or an answer that cannot be read,
    // unless the saved catalog has the board's fields: this one would replace it, so that is an error (#2934).
    if (ProjectV2Configured(cfg, auth)) {
        auto pv2 = EnsureProjectV2Catalog(auth, cfg.GitHubOwner, cfg.GitHubProjectNumber, /*refresh=*/true);
        if (pv2) {
            for (const auto& field : pv2.value().Fields) {
                outCatalog.Fields.push_back(field);
            }
        } else if (pv2.error().KeepsCachedData() && SavedCatalogHasBoardFields(cfg, projectKey)) {
            return Result<TrackerFieldCatalogResult, TrackerError>::Err(pv2.error());
        } else {
            outCatalog.Warning += std::string(outCatalog.Warning.empty() ? "" : " ") +
                                  ProjectV2UnavailableText(cfg, " fields unavailable: ", pv2.error());
        }
    }
    return Result<TrackerFieldCatalogResult, TrackerError>::Ok(std::move(outCatalog));
}

bool GitHubClient::IssueEditMetaVariesPerIssue(const std::string& issueKeyOrId) const {
    smatchet::github::ParsedCommitKey commitKey;
    return smatchet::github::ParseGitHubCommitKey(issueKeyOrId, commitKey);
}

Result<std::unordered_map<std::string, bool>, TrackerError>
GitHubClient::FetchIssueEditMeta(const TrackerConfig& cfg, const std::string& issueKeyOrId) {
    // GitHub has no per-issue editmeta endpoint — the 6 native fields are uniformly
    // editable when the PAT has repo write scope. Return success with all-true so
    // AppController caches the result and doesn't refetch every UI frame (the
    // default `ITrackerIssueReader::FetchIssueEditMeta` returns false + an "unsupported"
    // error, which AppController treats as a transient failure and retries forever).
    // github-commit-tracker-rows — commit rows are immutable git history. Return
    // success with every field non-editable so the grid never offers an edit
    // affordance (FieldEditPipelineService keeps an edit out of the offline queue).
    std::unordered_map<std::string, bool> outFieldIdCanEdit;
    {
        smatchet::github::ParsedCommitKey ck;
        if (smatchet::github::ParseGitHubCommitKey(issueKeyOrId, ck)) {
            // Every catalog field id maps to false so the grid offers no edit
            // affordance on any column of a commit row (CR #504).
            const char* const kCommitReadOnlyFields[] = {"summary",
                                                         "description",
                                                         "status",
                                                         "assignee",
                                                         "labels",
                                                         "milestone",
                                                         "comments",
                                                         "author",
                                                         "created",
                                                         "updated",
                                                         "github.kind",
                                                         "commit.sha",
                                                         "commit.short_sha",
                                                         "commit.author_name",
                                                         "commit.author_email",
                                                         "commit.committer_name",
                                                         "commit.committer_email",
                                                         "commit.url",
                                                         "commit.parents",
                                                         "commit.verified"};
            for (const char* id : kCommitReadOnlyFields) {
                outFieldIdCanEdit[id] = false;
            }
            return Result<std::unordered_map<std::string, bool>, TrackerError>::Ok(std::move(outFieldIdCanEdit));
        }
    }
    // Field IDs aligned with the catalog (summary/description/status/assignee).
    outFieldIdCanEdit["summary"] = true;
    outFieldIdCanEdit["description"] = true;
    outFieldIdCanEdit["status"] = true;
    outFieldIdCanEdit["assignee"] = true;
    outFieldIdCanEdit["labels"] = true;
    outFieldIdCanEdit["milestone"] = true;
    outFieldIdCanEdit["author"] = false; // immutable on GitHub
    outFieldIdCanEdit["created"] = false;
    outFieldIdCanEdit["updated"] = false;
    // issue-comments PR-A — comment count is read-only; the UI intercepts the
    // cell, but editmeta must agree so the grid never offers an edit affordance.
    outFieldIdCanEdit["comments"] = false;
    // Projects v2 fields — MUST be present here: the editmeta cache is default-deny
    // for ids missing from a loaded map, so an absent "pv2.*" id would silently block
    // its grid edit. Ids are already-lowercase slugs (the cache lower-cases lookups).
    // The answer is cached for the session, so a failure that can pass, or an answer that
    // cannot be read, is an error; a missing board leaves native-only editability, consistent with the catalog.
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (ProjectV2Configured(cfg, auth)) {
        auto pv2 = EnsureProjectV2Catalog(auth, cfg.GitHubOwner, cfg.GitHubProjectNumber, /*refresh=*/false);
        if (pv2) {
            for (const auto& field : pv2.value().Fields) {
                outFieldIdCanEdit[field.Id] = !field.ReadOnly;
            }
        } else if (pv2.error().KeepsCachedData()) {
            return Result<std::unordered_map<std::string, bool>, TrackerError>::Err(pv2.error());
        }
    }
    return Result<std::unordered_map<std::string, bool>, TrackerError>::Ok(std::move(outFieldIdCanEdit));
}

Result<std::vector<TrackerIssueComment>, TrackerError> GitHubClient::FetchIssueComments(const std::string& issueKey) {
    using CommentsResult = Result<std::vector<TrackerIssueComment>, TrackerError>;
    // No cfg parameter on this interface — resolve from the settled on-disk config
    // (issue #979; same per-request pattern UpdateField / CreateIssue use).
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(nullptr);
    if (auth.Pat.empty()) {
        return CommentsResult::Err(TrackerErrorAuth(kPatMissingError));
    }
    smatchet::github::ParsedIssueKey parsed;
    if (!smatchet::github::ParseGitHubIssueKey(issueKey, parsed)) {
        return CommentsResult::Err(TrackerErrorInvalidRequest(
            "GitHubClient::FetchIssueComments: invalid issueKey shape (expected owner/repo#N): " + issueKey));
    }
    const cpr::Header headers = BuildGitHubHeaders(auth.Pat);
    const std::string baseSuffix =
        smatchet::github::BuildIssuePatchUrlSuffix(parsed.Owner, parsed.Repo, parsed.Number) + "/comments";

    constexpr int kPerPage = 100;
    const int kMaxPages = smatchet::limits::Get().GitHubCommentsMaxPages; // safety ceiling, well past any real issue.
    std::vector<TrackerIssueComment> all;
    for (int page = 1; page <= kMaxPages; ++page) {
        std::ostringstream urlOut;
        urlOut << auth.BaseUrl << baseSuffix << "?per_page=" << kPerPage << "&page=" << page;
        const std::string url = urlOut.str();
        const cpr::Response resp =
            TrackerGetLogged("GitHubClient", url, headers, TrackerConnectTimeoutMs(), TrackerOverallTimeoutMs());
        if (resp.status_code != 200) {
            const std::string msg =
                smatchet::github::ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
            LOG_ERROR("GitHubClient::FetchIssueComments: HTTP %ld on page %d for %s — %s", resp.status_code, page,
                      issueKey.c_str(), msg.c_str());
            return CommentsResult::Err(ClassifyRejectedTrackerResponse(resp, msg));
        }
        // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
        const nlohmann::json parsedJson = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
        if (parsedJson.is_discarded() || !parsedJson.is_array()) {
            LOG_ERROR("GitHubClient::FetchIssueComments: invalid JSON / not an array on page %d for %s", page,
                      issueKey.c_str());
            return CommentsResult::Err(TrackerErrorParse("GitHub issue-comments response was not a JSON array."));
        }
        const std::size_t pageCount = parsedJson.size();
        std::vector<TrackerIssueComment> mapped = smatchet::github::MapGitHubIssueComments(parsedJson);
        all.insert(all.end(), std::make_move_iterator(mapped.begin()), std::make_move_iterator(mapped.end()));
        // Short page (< per_page) means the last page was reached — stop paging.
        if (pageCount < static_cast<std::size_t>(kPerPage)) {
            break;
        }
    }
    LOG_INFO("GitHubClient::FetchIssueComments: %s → %zu comments", issueKey.c_str(), all.size());
    return CommentsResult::Ok(std::move(all));
}

TrackerError GitHubClient::AddIssueCommentPlain(const TrackerConfig& cfg, const std::string& issueKey,
                                                const std::string& plainText) {
    // cfg-carrying mutation — resolve credentials from the live cfg (matches
    // CreateIssue / UpdateField). Direct-post: comments are exempt from the
    // offline-queue + audit-trail wiring (mirrors the existing Jira comment post).
    const auto resolved = WriteAuth(cfg);
    if (!resolved) {
        return resolved.error();
    }
    const smatchet::github::GitHubRequestAuth& auth = resolved.value();
    smatchet::github::ParsedIssueKey parsed;
    if (!smatchet::github::ParseGitHubIssueKey(issueKey, parsed)) {
        return TrackerErrorInvalidRequest(
            "GitHubClient::AddIssueCommentPlain: invalid issueKey shape (expected owner/repo#N): " + issueKey);
    }
    const std::string url = auth.BaseUrl +
                            smatchet::github::BuildIssuePatchUrlSuffix(parsed.Owner, parsed.Repo, parsed.Number) +
                            "/comments";
    nlohmann::json body = nlohmann::json::object();
    body["body"] = smatchet::github::MentionTokensToLogins(plainText);
    const cpr::Response resp = TrackerPostLogged("GitHubClient", url, BuildGitHubHeaders(auth.Pat), body.dump());
    if (resp.status_code != 201 && resp.status_code != 200) {
        const std::string msg =
            smatchet::github::ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
        LOG_ERROR("GitHubClient::AddIssueCommentPlain: HTTP %ld for %s — %s", resp.status_code, issueKey.c_str(),
                  msg.c_str());
        return ClassifyRejectedTrackerResponse(resp, msg);
    }
    return TrackerError::Ok();
}

// github-commit-tracker-rows — shared read-only message for commit-key mutations.
static const char* const kCommitReadOnlyError = "GitHub commit rows are immutable history and cannot be edited";

namespace {

// Resolve a milestone display title to its number via GET /repos/{o}/{r}/milestones
// (state=all so a closed milestone can still be assigned — the grid shows titles,
// PATCH wants the number). Paginated, exact-title match; a text that is no title but a number is taken as the number.
// False → outError is already classified for the caller's retry/offline-queue semantics.
bool ResolveGitHubMilestoneNumber(const std::string& baseUrl, const cpr::Header& headers,
                                  const smatchet::github::ParsedIssueKey& key, const std::string& title,
                                  std::int64_t& outNumber, TrackerError& outError) {
    // The paginated GET scaffold (page/per_page URL → TrackerGetLogged → status guard → bounded parse →
    // short-page break) is deliberately uniform with FetchIssueComments above; a shared
    // PaginatedGitHubFetch helper would need a Result-type-generic per-page callback spanning the two
    // call shapes (accumulate-and-map vs find-first-and-stop) for two call sites in one TU.
    constexpr int kPerPage = 100;
    const int kMaxPages = smatchet::limits::Get().GitHubMilestonesMaxPages; // safety ceiling, well past any real repo
    for (int page = 1; page <= kMaxPages; ++page) {
        std::ostringstream urlOut;
        urlOut << baseUrl << "/repos/" << key.Owner << "/" << key.Repo << "/milestones?state=all&per_page=" << kPerPage
               << "&page=" << page;
        const cpr::Response resp = TrackerGetLogged("GitHubClient", urlOut.str(), headers);
        if (resp.status_code != 200) {
            const std::string msg =
                smatchet::github::ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
            LOG_ERROR("GitHubClient: milestone lookup HTTP %ld — %s", resp.status_code, msg.c_str());
            outError = ClassifyRejectedTrackerResponse(resp, "Milestone lookup failed: " + msg);
            return false;
        }
        // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
        const nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
        if (parsed.is_discarded() || !parsed.is_array()) {
            outError = TrackerErrorParse("GitHub milestones response was not a JSON array.");
            return false;
        }
        const std::int64_t number = smatchet::github::FindGitHubMilestoneNumberByTitle(parsed, title);
        if (number > 0) {
            outNumber = number;
            return true;
        }
        if (parsed.size() < static_cast<std::size_t>(kPerPage)) {
            break; // short page — no more milestones to scan
        }
    }
    outNumber = smatchet::github::GitHubMilestoneNumberFromText(title);
    if (outNumber > 0) {
        return true;
    }
    outError = TrackerErrorInvalidRequest("Milestone '" + title + "' not found in " + key.Owner + "/" + key.Repo +
                                          " (create it on GitHub first, or clear the field)");
    return false;
}

// Put a plan's milestone title into its body as the number GitHub's REST API wants; no request when the plan holds
// no title. False → outError classified.
bool ResolvePlanMilestone(smatchet::github::GitHubIssueUpdatePlan& plan, const std::string& baseUrl,
                          const cpr::Header& headers, const smatchet::github::ParsedIssueKey& key,
                          TrackerError& outError) {
    if (!plan.NeedsMilestoneResolve) {
        return true;
    }
    std::int64_t milestoneNumber = 0;
    if (!ResolveGitHubMilestoneNumber(baseUrl, headers, key, plan.MilestoneTitle, milestoneNumber, outError)) {
        return false;
    }
    plan.PatchBody["milestone"] = milestoneNumber;
    return true;
}

// Set `milestone` (a title or a number) in a create body, read the same way as an edit reads it. A failure keeps its
// kind and is marked as not sent: it happens before the issue POST, so the create can wait in the offline queue.
TrackerError AddMilestoneToCreateBody(const std::string& baseUrl, const cpr::Header& headers, const std::string& owner,
                                      const std::string& repo, const std::string& milestone, nlohmann::json& body) {
    smatchet::github::ParsedIssueKey repoKey;
    repoKey.Owner = owner;
    repoKey.Repo = repo;
    TrackerError error;
    auto planResult = smatchet::github::BuildGitHubIssueUpdatePlan(nlohmann::json{{"milestone", milestone}});
    if (!planResult) {
        error = TrackerErrorInvalidRequest(planResult.error());
    } else if (ResolvePlanMilestone(planResult.value(), baseUrl, headers, repoKey, error)) {
        body["milestone"] = planResult.value().PatchBody["milestone"];
        return TrackerError::Ok();
    }
    error.RequestNotSent = true;
    return error;
}

// Every label of the repository, up to the list caps.
smatchet::labels::LabelListResult FetchRepoLabels(const std::string& baseUrl, const cpr::Header& headers,
                                                  const smatchet::github::ParsedIssueKey& repo,
                                                  smatchet::labels::CommaNames commaNames) {
    constexpr std::size_t kPerPage = 100;
    const std::string listUrl = baseUrl + "/repos/" + UrlEncode(repo.Owner) + "/" + UrlEncode(repo.Repo) +
                                "/labels?per_page=" + std::to_string(kPerPage) + "&page=";
    return smatchet::labels::CollectLabelPages(
        smatchet::limits::Get().GitHubReposMaxPages,
        [&](int page) {
            return TrackerGetJson("GitHubClient", listUrl + std::to_string(page + 1), headers,
                                  "Fetching the GitHub label list");
        },
        [&](const nlohmann::json& body, std::vector<std::string>& names, bool& last) {
            return smatchet::labels::ReadGitHubLabelPage(body, kPerPage, names, last, commaNames);
        });
}

// An undo or a paste adds a label with a comma in its name as its parts, and the issue does not hold that label now, so
// only the repository's list can tell (#2951). GitHub creates a label it does not know, so the parts would be added as
// new labels. Asks for the list only when the edit adds a label beside another one. False: refused, or no list.
bool RejoinAddedRepoLabels(const std::string& baseUrl, const cpr::Header& headers,
                           const smatchet::github::ParsedIssueKey& key, const std::vector<std::string>& current,
                           const std::vector<std::string>& toAdd, std::vector<std::string>& wanted,
                           TrackerError& outError) {
    if (toAdd.empty() || wanted.size() < 2) {
        return true;
    }
    auto listed = FetchRepoLabels(baseUrl, headers, key, smatchet::labels::CommaNames::Keep);
    if (!listed) {
        outError = listed.error();
        outError.RequestNotSent = true; // no label was written: an unreadable list lets a queued edit wait
        return false;
    }
    std::vector<std::string> known = std::move(listed.value());
    // Only a comma label that this edit may mean stays in the list. Not meant is one that shares no part with the
    // additions, and one whose parts are all labels of the repository while the issue holds one already (or while there
    // is one part only): then the edit adds the other part as the label it is.
    const std::vector<std::string> repoLabels = known;
    const auto notMeant = [&](const std::string& label) {
        using TrackerLabelsPure::ContainsLabelCaseInsensitive;
        if (label.find(',') == std::string::npos || ContainsLabelCaseInsensitive(wanted, label)) {
            return false;
        }
        const std::vector<std::string> parts = TrackerLabelsPure::ParseCsv(label);
        const auto isIn = [](const std::vector<std::string>& set) {
            return [&set](const std::string& part) { return ContainsLabelCaseInsensitive(set, part); };
        };
        if (std::none_of(parts.begin(), parts.end(), isIn(toAdd))) {
            return true;
        }
        return (parts.size() == 1 || std::any_of(parts.begin(), parts.end(), isIn(current))) &&
               std::all_of(parts.begin(), parts.end(), isIn(repoLabels));
    };
    known.erase(std::remove_if(known.begin(), known.end(), notMeant), known.end());
    known.insert(known.end(), current.begin(), current.end()); // a comma label the issue holds stays whole
    std::string unclearLabel;
    if (!TrackerLabelsPure::RejoinKnownLabels(known, wanted, unclearLabel)) {
        outError = TrackerErrorInvalidRequest(TrackerLabelsPure::UnclearLabelError(unclearLabel));
        return false;
    }
    return true;
}

// Reconcile the intended full label set against GitHub's additive label API (plan
// decision 4): GET current → ComputeLabelEditDiff → one batch POST for the additions +
// one DELETE per removal. Emits label_add / label_remove audit rows under the caller's
// auditOp so the outer issue_update_fields pair brackets the per-primitive evidence
// (plan § audit-row nesting). A DELETE 404 counts as converged — the label is already
// gone and set-replace only cares about the end state. False → outError classified, and RequestNotSent when the current
// labels could not be read. `written` becomes true once GitHub has accepted a change.
bool ApplyGitHubLabelSetReplace(const std::string& baseUrl, const cpr::Header& headers, const std::string& issueId,
                                const smatchet::github::ParsedIssueKey& key, const std::vector<std::string>& intended,
                                const std::string& auditOp, bool& written, TrackerError& outError) {
    const std::string issueSuffix = smatchet::github::BuildIssuePatchUrlSuffix(key.Owner, key.Repo, key.Number);
    const cpr::Response current = TrackerGetLogged("GitHubClient", baseUrl + issueSuffix, headers);
    if (current.status_code != 200) {
        const std::string msg =
            smatchet::github::ExtractGitHubErrorMessage(static_cast<int>(current.status_code), current.text);
        LOG_ERROR("GitHubClient::UpdateIssueFields: label pre-fetch HTTP %ld for %s — %s", current.status_code,
                  issueId.c_str(), msg.c_str());
        outError = ClassifyRejectedTrackerResponse(current, "Label pre-fetch failed: " + msg);
        outError.RequestNotSent = true;
        return false;
    }
    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    const nlohmann::json issueJson = smatchet::json_safe::ParseBoundedOrDiscarded(current.text);
    // Without every current label, one the user removed would stay on the issue while the edit reports success.
    const std::vector<std::string> names = smatchet::github::ExtractGitHubIssueLabelNames(issueJson);
    if (!issueJson.is_object() || !issueJson.contains("labels") || !issueJson["labels"].is_array() ||
        names.size() != issueJson["labels"].size()) {
        outError = TrackerErrorParse("GitHub issue response (label pre-fetch) has no readable list of labels.");
        outError.RequestNotSent = true;
        return false;
    }
    std::vector<std::string> wanted = intended;
    std::string unclearLabel;
    if (!TrackerLabelsPure::RejoinCurrentLabels(names, wanted, unclearLabel)) {
        outError = TrackerErrorInvalidRequest(TrackerLabelsPure::UnclearLabelError(unclearLabel));
        return false;
    }
    smatchet::github::LabelEditDiff diff = smatchet::github::ComputeLabelEditDiff(names, wanted);
    if (!RejoinAddedRepoLabels(baseUrl, headers, key, names, diff.ToAdd, wanted, outError)) {
        return false;
    }
    diff = smatchet::github::ComputeLabelEditDiff(names, wanted);
    if (!diff.ToAdd.empty()) {
        nlohmann::json body = nlohmann::json::object();
        body["labels"] = nlohmann::json(diff.ToAdd);
        const cpr::Response resp =
            TrackerPostLogged("GitHubClient", baseUrl + issueSuffix + "/labels", headers, body.dump());
        const bool ok = (resp.status_code == 200 || resp.status_code == 201);
        const std::string msg =
            ok ? std::string()
               : smatchet::github::ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
        BackendAuditTrail::AppendResult("label_add", "github_client", issueId, auditOp, ok, msg,
                                        nlohmann::json{{"labels", diff.ToAdd}});
        if (!ok) {
            LOG_ERROR("GitHubClient::UpdateIssueFields: label add HTTP %ld for %s — %s", resp.status_code,
                      issueId.c_str(), msg.c_str());
            outError = ClassifyRejectedTrackerResponse(resp, "Label add failed: " + msg);
            return false;
        }
        written = true;
    }
    for (const std::string& name : diff.ToRemove) {
        const cpr::Response resp =
            TrackerDeleteLogged("GitHubClient", baseUrl + issueSuffix + "/labels/" + UrlEncode(name), headers);
        const bool ok = (resp.status_code == 200 || resp.status_code == 204 || resp.status_code == 404);
        const std::string msg =
            ok ? std::string()
               : smatchet::github::ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
        BackendAuditTrail::AppendResult("label_remove", "github_client", issueId, auditOp, ok, msg,
                                        nlohmann::json{{"label", name}});
        if (!ok) {
            LOG_ERROR("GitHubClient::UpdateIssueFields: label remove HTTP %ld for %s — %s", resp.status_code,
                      issueId.c_str(), msg.c_str());
            outError = ClassifyRejectedTrackerResponse(resp, "Label remove failed: " + msg);
            return false;
        }
        written = true;
    }
    return true;
}

// Execute the plan's Projects v2 edits: resolve this issue's item id inside the
// configured board (absent → the user must add the issue to the project on GitHub
// first — Smatchet never auto-adds board items), then one update/clear mutation per
// edit. Emits pv2_field_update audit rows under the caller's auditOp so the outer
// issue_update_fields pair brackets the per-primitive evidence, mirroring
// label_add / label_remove above, with `written` as there. False → outError classified.
bool ApplyGitHubProjectV2Edits(const smatchet::github::GitHubRequestAuth& auth, const std::string& issueId,
                               const smatchet::github::ParsedIssueKey& key, const std::string& projectNodeId,
                               int projectNumber, const std::vector<smatchet::github::GitHubProjectV2Edit>& edits,
                               const std::string& auditOp, bool& written, TrackerError& outError) {
    auto itemResult = smatchet::github::ResolveProjectV2ItemId(auth.BaseUrl, auth.Pat, key.Owner, key.Repo, key.Number,
                                                               projectNodeId);
    if (!itemResult) {
        outError = itemResult.error();
        outError.RequestNotSent = true;
        return false;
    }
    const std::string itemId = itemResult.value();
    if (itemId.empty()) {
        outError = TrackerErrorInvalidRequest("GitHub issue " + issueId + " is not an item of GitHub project #" +
                                              std::to_string(projectNumber) +
                                              " — add it to the project on GitHub first, then retry the edit");
        return false;
    }
    for (const auto& edit : edits) {
        const TrackerError err = smatchet::github::UpdateProjectV2FieldValue(auth.BaseUrl, auth.Pat, projectNodeId,
                                                                             itemId, edit.FieldNodeId, edit.Value);
        BackendAuditTrail::AppendResult("pv2_field_update", "github_client", issueId, auditOp, err.IsOk(), err.Detail,
                                        nlohmann::json{{"fieldNodeId", edit.FieldNodeId}, {"value", edit.Value}});
        if (!err.IsOk()) {
            LOG_ERROR("GitHubClient::UpdateIssueFields: projectV2 field update failed for %s — %s", issueId.c_str(),
                      err.Detail.c_str());
            outError = err;
            return false;
        }
        written = true;
    }
    return true;
}

} // namespace

TrackerError GitHubClient::UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) {
    smatchet::github::ParsedCommitKey commitKey;
    if (smatchet::github::ParseGitHubCommitKey(issueId, commitKey)) {
        return TrackerErrorInvalidRequest(kCommitReadOnlyError);
    }
    smatchet::github::ParsedIssueKey parsed;
    if (!smatchet::github::ParseGitHubIssueKey(issueId, parsed)) {
        return TrackerErrorInvalidRequest(
            "GitHubClient::UpdateIssueFields: invalid issueId shape (expected owner/repo#N): " + issueId);
    }
    const std::string auditOp = BackendAuditTrail::MakeOperationId("issue-update");
    BackendAuditTrail::AppendBegin("issue_update_fields", "github_client", issueId, auditOp,
                                   nlohmann::json{{"diff", BackendAuditTrail::MakeFieldDiffUnknownBefore(fields)}});
    // Single failure funnel — every reject below records the audit result exactly once. A step only knows about its own
    // requests: once an earlier step has written, the edit as a whole was sent.
    bool written = false;
    auto fail = [&issueId, &auditOp, &written](TrackerError error) {
        error.RequestNotSent = error.RequestNotSent && !written;
        BackendAuditTrail::AppendResult("issue_update_fields", "github_client", issueId, auditOp, false, error.Detail);
        return error;
    };

    // No cfg parameter on this interface — resolve from the settled on-disk config
    // (issue #979; same per-request pattern JiraIssueMutation uses).
    const TrackerConfig cfg = ConfigManager::Load();
    const auto resolved = WriteAuth(cfg);
    if (!resolved) {
        return fail(resolved.error());
    }
    const smatchet::github::GitHubRequestAuth& auth = resolved.value();
    auto planResult = smatchet::github::BuildGitHubIssueUpdatePlan(fields);
    if (!planResult) {
        return fail(TrackerErrorInvalidRequest(planResult.error()));
    }
    smatchet::github::GitHubIssueUpdatePlan plan = std::move(planResult.value());

    const cpr::Header headers = BuildGitHubHeaders(auth.Pat);
    TrackerError milestoneError;
    if (!ResolvePlanMilestone(plan, auth.BaseUrl, headers, parsed, milestoneError)) {
        milestoneError.RequestNotSent = true;
        return fail(milestoneError);
    }
    if (!plan.PatchBody.empty()) {
        const std::string url =
            auth.BaseUrl + smatchet::github::BuildIssuePatchUrlSuffix(parsed.Owner, parsed.Repo, parsed.Number);
        const cpr::Response resp = TrackerPatchLogged("GitHubClient", url, headers, plan.PatchBody.dump());
        if (resp.status_code != 200) {
            const std::string msg =
                smatchet::github::ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
            LOG_ERROR("GitHubClient::UpdateIssueFields: PATCH HTTP %ld for %s — %s", resp.status_code, issueId.c_str(),
                      msg.c_str());
            return fail(ClassifyRejectedTrackerResponse(resp, msg));
        }
        written = true;
    }
    if (plan.HasLabelsEdit) {
        TrackerError labelError;
        if (!ApplyGitHubLabelSetReplace(auth.BaseUrl, headers, issueId, parsed, plan.LabelsIntended, auditOp, written,
                                        labelError)) {
            return fail(labelError);
        }
    }
    if (!plan.ProjectV2Edits.empty()) {
        // Projects v2 write path (docs/plans/shipped/github-projects-v2-fields.md).
        // The board anchor comes from the same configuration as the auth above — a pv2 payload can only exist if
        // FetchFieldCatalog surfaced the field from a configured board, so an unconfigured anchor here means the config
        // changed under an in-flight edit.
        if (!ProjectV2Configured(cfg, auth)) {
            return fail(TrackerErrorInvalidRequest(
                "GitHub project fields need Owner and Project number set under Preferences > Tracker > Backend & "
                "credentials"));
        }
        auto catalog = EnsureProjectV2Catalog(auth, cfg.GitHubOwner, cfg.GitHubProjectNumber, /*refresh=*/false);
        if (!catalog) {
            TrackerError catalogError = catalog.error();
            catalogError.RequestNotSent = true;
            return fail(catalogError);
        }
        TrackerError pv2Error;
        if (!ApplyGitHubProjectV2Edits(auth, issueId, parsed, catalog.value().ProjectNodeId, cfg.GitHubProjectNumber,
                                       plan.ProjectV2Edits, auditOp, written, pv2Error)) {
            return fail(pv2Error);
        }
    }
    LOG_INFO("GitHubClient: updated GitHub issue %s fields successfully.", issueId.c_str());
    BackendAuditTrail::AppendResult("issue_update_fields", "github_client", issueId, auditOp, true, std::string());
    return TrackerError::Ok();
}

TrackerError GitHubClient::UpdateField(const std::string& issueId, const TrackerField& field,
                                       const std::vector<std::string>& values) {
    // github-commit-tracker-rows — reject commit keys before payload building; the
    // defensive last line behind editmeta's all-false map.
    smatchet::github::ParsedCommitKey commitKey;
    if (smatchet::github::ParseGitHubCommitKey(issueId, commitKey)) {
        return TrackerErrorInvalidRequest(kCommitReadOnlyError);
    }
    // Set-replace single-field edit: the shared default builds the catalog-id-keyed
    // payload and sends it through the PATCH + label-reconcile path (UpdateIssueFields).
    return ITrackerIssueMutations::UpdateField(issueId, field, values);
}

Result<nlohmann::json, TrackerError> GitHubClient::BuildFieldPayload(const TrackerField& field,
                                                                     const std::vector<std::string>& values) {
    // Catalog-id-keyed single-field payload consumed by UpdateIssueFields (the grid edit
    // pipeline calls BuildFieldPayload → UpdateIssueFields). Ids here are the
    // FetchFieldCatalog ids; BuildGitHubIssueUpdatePlan translates them to the REST
    // names (summary→title, status→state, assignee→assignees) at PATCH time.
    if (field.Id.compare(0, 4, "pv2.") == 0) {
        // Projects v2 custom field — the typed-value conversion happens HERE (this is
        // the only mutation-path stop that still has the catalog TrackerField with the
        // option list and the case-sensitive node id in SchemaCustom); the payload
        // carries both so UpdateIssueFields can run the GraphQL mutation without a
        // catalog lookup (docs/plans/shipped/github-projects-v2-fields.md).
        auto valueResult = smatchet::github::BuildProjectV2FieldValue(field, values);
        if (!valueResult) {
            return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(valueResult.error()));
        }
        nlohmann::json edit = nlohmann::json::object();
        edit["fieldId"] = field.SchemaCustom;
        edit["value"] = std::move(valueResult.value());
        nlohmann::json outPayload = nlohmann::json::object();
        outPayload[field.Id] = std::move(edit);
        return Result<nlohmann::json, TrackerError>::Ok(std::move(outPayload));
    }
    if (field.Id == "labels" || field.Id == "assignee") {
        std::vector<std::string> set;
        for (const auto& value : values) {
            // Grid cells carry multi-value fields comma-joined; split like the mapper joins.
            for (const std::string& token : TrackerFieldPayloadPure::SplitCommaSeparatedTrimmed(value)) {
                set.push_back(field.Id == "assignee" ? ListedLogin(&field, token) : token);
            }
        }
        nlohmann::json outPayload = nlohmann::json::object();
        if (field.Id == "assignee") {
            // One text, so the offline conflict dialog can show the queued people; the update plan splits it.
            outPayload[field.Id] = JoinStrings(set, ", ");
        } else {
            outPayload[field.Id] = std::move(set);
        }
        return Result<nlohmann::json, TrackerError>::Ok(std::move(outPayload));
    }
    if (field.Id == "summary" || field.Id == "description" || field.Id == "status" || field.Id == "milestone") {
        nlohmann::json outPayload = nlohmann::json::object();
        outPayload[field.Id] = values.empty() ? std::string() : ResolveDisplayValue(field.Id, &field, values.front());
        // Refused now, not when it is sent: an edit made offline would be queued and shown until then.
        const auto plan = smatchet::github::BuildGitHubIssueUpdatePlan(outPayload);
        if (!plan) {
            return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(plan.error()));
        }
        return Result<nlohmann::json, TrackerError>::Ok(std::move(outPayload));
    }
    return Result<nlohmann::json, TrackerError>::Err(
        TrackerErrorInvalidRequest(std::string("GitHub field '") + field.Id + "' is not editable"));
}

Result<nlohmann::json, TrackerError> GitHubClient::BuildCreatePayload(const IssueDraft& draft,
                                                                      const std::vector<TrackerField>& /*catalog*/) {
    // catalog ignored — GitHub's create surface is title/body/labels/assignees/milestone,
    // not a configurable customfield schema. Resolve target repo from ProjectKey
    // ("owner/repo") and delegate the body shape to the cpr-free pure helper.
    const std::string& projectKey = draft.ProjectKey;
    const std::size_t slash = projectKey.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= projectKey.size()) {
        return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(
            "GitHub create requires ProjectKey shaped 'owner/repo' (got '" + projectKey + "')"));
    }
    const std::string owner = projectKey.substr(0, slash);
    const std::string repo = projectKey.substr(slash + 1);
    if (!smatchet::github::IsGitHubNameSegment(owner) || !smatchet::github::IsGitHubNameSegment(repo)) {
        return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(
            "GitHub create requires ProjectKey shaped 'owner/repo' (got '" + projectKey + "')"));
    }

    auto fieldOr = [&draft](const char* key) -> std::string {
        const auto it = draft.FieldValues.find(key);
        return it == draft.FieldValues.end() ? std::string() : it->second;
    };

    // The catalog's id is `assignee`; scripts and older queued drafts may carry GitHub's own `assignees`.
    std::string assignees = TrimCopy(fieldOr("assignee"));
    if (assignees.empty()) {
        assignees = fieldOr("assignees");
    }
    auto payloadResult = smatchet::github::BuildGitHubCreatePayload(fieldOr("summary"), fieldOr("description"),
                                                                    fieldOr("labels"), assignees, owner, repo);
    if (!payloadResult) {
        return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(payloadResult.error()));
    }
    nlohmann::json payload = std::move(payloadResult.value());
    // Out-of-band like the target: the draft holds the title and GitHub wants the number, which only CreateIssue
    // may look up (building a payload makes no request).
    const std::string milestone = TrimCopy(fieldOr("milestone"));
    if (!milestone.empty()) {
        payload["__target"]["milestone"] = milestone;
    }
    const std::string parentKey = ParentHierarchyPure::ParentKeyFromFieldValue(draft.ParentKey);
    if (!parentKey.empty()) {
        smatchet::github::ParsedIssueKey parent;
        if (!smatchet::github::ParseGitHubIssueKey(parentKey, parent)) {
            return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(
                "The parent '" + parentKey + "' is no GitHub issue key (owner/repo#number)."));
        }
        if (ToLowerAsciiCopy(parent.Owner) != ToLowerAsciiCopy(owner)) {
            return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(
                "GitHub takes a parent only from the same owner: " + parentKey + " is not in " + owner + "."));
        }
        payload["__target"]["parent"] = parentKey;
    }
    return Result<nlohmann::json, TrackerError>::Ok(std::move(payload));
}

Result<nlohmann::json, TrackerError> GitHubClient::BuildUpdatePayload(const IssueDraft& draft,
                                                                      const std::vector<TrackerField>& catalog) {
    return IssueCreatePipelineHelpers::BuildUpdatePayloadFromFields(*this, draft, catalog);
}

std::string GitHubClient::ResolveDisplayValue(const std::string& fieldId, const TrackerField* field,
                                              const std::string& value) const {
    if (fieldId == "assignee") {
        std::vector<std::string> logins = SplitAndTrim(value);
        std::transform(logins.begin(), logins.end(), logins.begin(),
                       [field](const std::string& login) { return ListedLogin(field, login); });
        return JoinStrings(logins, ", ");
    }
    if (fieldId == "description") {
        return smatchet::github::MentionTokensToLogins(value); // as it is sent and will be read back
    }
    // GitHub's enum-like fields (state, milestone) carry display-ready strings server-side.
    return value;
}

Result<std::string, TrackerError> GitHubClient::CreateIssue(const nlohmann::json& fields) {
    std::string outError;
    const std::string auditOp = BackendAuditTrail::MakeOperationId("issue-create");
    BackendAuditTrail::AppendBegin("issue_create", "github_client", std::string(), auditOp,
                                   nlohmann::json{{"diff", BackendAuditTrail::MakeFieldDiffUnknownBefore(fields)}});

    // No cfg parameter on this interface — resolve from the settled on-disk config
    // (issue #979; same per-request pattern JiraIssueMutation uses).
    const auto resolved = WriteAuth(ConfigManager::Load());
    if (!resolved) {
        BackendAuditTrail::AppendResult("issue_create", "github_client", std::string(), auditOp, false,
                                        resolved.error().Detail);
        return Result<std::string, TrackerError>::Err(resolved.error());
    }
    const smatchet::github::GitHubRequestAuth& auth = resolved.value();
    if (!fields.is_object() || !fields.contains("__target")) {
        outError = "GitHubClient::CreateIssue: payload missing __target (call BuildCreatePayload first)";
        BackendAuditTrail::AppendResult("issue_create", "github_client", std::string(), auditOp, false, outError);
        return Result<std::string, TrackerError>::Err(TrackerErrorInvalidRequest(outError));
    }

    // Extract + strip the out-of-band target before POSTing the body.
    nlohmann::json body = fields;
    const nlohmann::json target = body["__target"];
    body.erase("__target");
    const std::string owner = target.value("owner", std::string());
    const std::string repo = target.value("repo", std::string());
    // Checked here too: both go into the request path, and a row queued earlier was not checked when it was built.
    if (!smatchet::github::IsGitHubNameSegment(owner) || !smatchet::github::IsGitHubNameSegment(repo)) {
        outError = "GitHubClient::CreateIssue: __target is no valid owner/repo";
        BackendAuditTrail::AppendResult("issue_create", "github_client", std::string(), auditOp, false, outError);
        return Result<std::string, TrackerError>::Err(TrackerErrorInvalidRequest(outError));
    }

    const cpr::Header headers = BuildGitHubHeaders(auth.Pat);
    const std::string milestone = target.value("milestone", std::string());
    if (!milestone.empty()) {
        TrackerError error = AddMilestoneToCreateBody(auth.BaseUrl, headers, owner, repo, milestone, body);
        if (!error.IsOk()) {
            BackendAuditTrail::AppendResult("issue_create", "github_client", std::string(), auditOp, false,
                                            error.Detail);
            return Result<std::string, TrackerError>::Err(std::move(error));
        }
    }

    const std::string parentKey = target.value("parent", std::string());
    if (!parentKey.empty()) {
        TrackerError error = smatchet::github::CheckNewParent(auth, parentKey);
        if (!error.IsOk()) {
            BackendAuditTrail::AppendResult("issue_create", "github_client", std::string(), auditOp, false,
                                            error.Detail);
            return Result<std::string, TrackerError>::Err(std::move(error));
        }
    }

    const std::string url = auth.BaseUrl + "/repos/" + owner + "/" + repo + "/issues";
    const cpr::Response resp = TrackerPostLogged("GitHubClient", url, headers, body.dump());

    if (resp.status_code != 201 && resp.status_code != 200) {
        outError = smatchet::github::ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
        LOG_ERROR("GitHubClient::CreateIssue: HTTP %ld — %s", resp.status_code, outError.c_str());
        BackendAuditTrail::AppendResult("issue_create", "github_client", std::string(), auditOp, false, outError);
        return Result<std::string, TrackerError>::Err(ClassifyRejectedTrackerResponse(resp, outError));
    }

    try {
        // Bounded parse — the try can't catch a depth-bomb's destructor-time SIGSEGV
        // (audit: unbounded-recursion-DoS). Discarded on failure → value() below hits the catch.
        const nlohmann::json j = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
        const std::int64_t number = j.value("number", static_cast<std::int64_t>(0));
        if (number <= 0) {
            outError = "GitHubClient::CreateIssue: response missing issue 'number'";
            LOG_ERROR("GitHubClient::CreateIssue: %s", outError.c_str());
            BackendAuditTrail::AppendResult("issue_create", "github_client", std::string(), auditOp, false, outError);
            return Result<std::string, TrackerError>::Err(TrackerErrorParse(outError));
        }
        const std::string key = smatchet::github::FormatGitHubIssueKey(owner, repo, number);
        LOG_INFO("GitHubClient: created GitHub issue %s.", key.c_str());
        if (!parentKey.empty()) {
            TrackerError error = smatchet::github::AddSubIssue(auth, parentKey, j);
            if (!error.IsOk()) {
                error = smatchet::github::NotLinkedError(std::move(error), key, parentKey);
                LOG_ERROR("GitHubClient::CreateIssue: %s", error.Detail.c_str());
                BackendAuditTrail::AppendResult("issue_create", "github_client", key, auditOp, false, error.Detail);
                return Result<std::string, TrackerError>::Err(std::move(error));
            }
        }
        BackendAuditTrail::AppendResult("issue_create", "github_client", key, auditOp, true, std::string());
        return Result<std::string, TrackerError>::Ok(key);
    } catch (const std::exception& ex) {
        outError = std::string("GitHubClient::CreateIssue: failed to parse response: ") + ex.what();
        LOG_ERROR("GitHubClient::CreateIssue: %s", outError.c_str());
        BackendAuditTrail::AppendResult("issue_create", "github_client", std::string(), auditOp, false, outError);
        return Result<std::string, TrackerError>::Err(TrackerErrorParse(outError));
    }
}

std::string GitHubClient::ExtractProjectFromQuery(const std::string& query) const {
    // GitHub backend's "project" anchor is `owner/repo` — extracted from the
    // query string if formatted as such (e.g. user typed `owner/repo` in the
    // tracker query field). Delegates to the pure, unit-tested anchor extractor,
    // which anchors on the leading `owner/repo` token by STRUCTURE so a stray '/'
    // inside a value (e.g. a `ui/ux` label) is never mistaken for a repo anchor.
    return smatchet::github::ExtractGitHubProjectAnchor(query);
}

ProjectListResult GitHubClient::ListProjectsTyped() {
    // Repos the PAT can see (owner / collaborator / org member) via GET /user/repos —
    // GitHub's "project" for Smatchet is a repository, and the picker row's key feeds
    // IssueDraft::ProjectKey ("owner/repo") straight into BuildCreatePayload's split.
    // A failure keeps its kind (Transport when GitHub is unreachable) so the picker can show the
    // saved list; ListProjects() stays the best-effort empty-on-failure view.
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(nullptr);
    if (auth.Pat.empty()) {
        LOG_WARN("GitHubClient::ListProjects: PAT not configured.");
        return ProjectListResult::Err(TrackerErrorInvalidRequest("No GitHub personal access token is configured."));
    }
    const cpr::Header headers = BuildGitHubHeaders(auth.Pat);
    std::vector<RemoteProject> projects;
    constexpr int kPerPage = 100;
    const int kMaxPages = smatchet::limits::Get().GitHubReposMaxPages; // safety ceiling, well past a usable picker list
    for (int page = 1; page <= kMaxPages; ++page) {
        const std::string url = auth.BaseUrl + "/user/repos?sort=full_name&per_page=" + std::to_string(kPerPage) +
                                "&page=" + std::to_string(page);
        const cpr::Response resp = TrackerGetLogged("GitHubClient", url, headers);
        if (resp.status_code != 200) {
            const std::string msg =
                smatchet::github::ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
            LOG_WARN("GitHubClient::ListProjects: HTTP %ld on page %d — %s", resp.status_code, page, msg.c_str());
            std::string detail = DescribeRejectedResponse("Listing GitHub repositories", resp);
            if (!msg.empty()) {
                detail += " — " + msg;
            }
            return ProjectListResult::Err(ClassifyRejectedTrackerResponse(resp, detail));
        }
        // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
        const nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
        if (parsed.is_discarded() || !parsed.is_array()) {
            LOG_WARN("GitHubClient::ListProjects: page %d response was not a JSON array.", page);
            return ProjectListResult::Err(TrackerErrorParse("The GitHub repository list was not a JSON array."));
        }
        smatchet::github::AppendGitHubReposAsRemoteProjects(parsed, projects);
        if (parsed.size() < static_cast<std::size_t>(kPerPage)) {
            break; // short page — no more repos to list
        }
    }
    LOG_INFO("GitHubClient::ListProjects: %zu repo(s) visible to the PAT.", projects.size());
    return ProjectListResult::Ok(std::move(projects));
}

smatchet::labels::LabelListResult GitHubClient::FetchLabels(const TrackerConfig& cfg, const std::string& projectKey) {
    using smatchet::labels::LabelListResult;
    smatchet::github::ParsedIssueKey repo;
    if (!smatchet::github::ParseGitHubIssueKey(projectKey + "#1", repo)) { // the one owner/repo check
        return LabelListResult::Err(TrackerErrorInvalidRequest("FetchLabels needs an owner/repo project key."));
    }
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return LabelListResult::Err(TrackerErrorAuth(kPatMissingError));
    }
    return FetchRepoLabels(auth.BaseUrl, BuildGitHubHeaders(auth.Pat), repo, smatchet::labels::CommaNames::Skip);
}
