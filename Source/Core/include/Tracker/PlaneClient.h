#pragma once

#include "ITrackerActivity.h"
#include "ITrackerBackend.h"
#include "ITrackerCollaboration.h"
#include "ITrackerConnectivity.h"
#include "ITrackerFieldCatalog.h"
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"
#include "Tracker/StreamedFetchCollect.h"
#include "ConfigManager.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <cstdint>
#include <unordered_map>
#include <mutex>

// SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
class PlaneClient : public ITrackerBackend,
                    public smatchet::tracker::StreamedIssueReader,
                    public ITrackerConnectivity,
                    public ITrackerFieldCatalog,
                    public ITrackerIssueMutations,
                    public ITrackerCollaboration,
                    public ITrackerActivity {
  public:
    ITrackerIssueReader& Reader() override;
    ITrackerConnectivity& Connectivity() override;
    ITrackerFieldCatalog* FieldCatalog() override;
    ITrackerIssueMutations* Mutations() override;
    ITrackerCollaboration* Collaboration() override;
    ITrackerActivity* Activity() override;
    PlaneClient();
    ~PlaneClient() override;
    std::string GetTrackerType() const override { return "Plane"; }
    TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& cfg) override;

    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    TrackerIssueFetchSummary FetchIssuesStreamed(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                 const TrackerConfig* configOverride = nullptr,
                                                 const ViewsStore* viewsOverride = nullptr) override;

    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& cfg,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& views) override;

    // ---- ticket-change-monitor concrete overrides (ticket-change-monitor plan, deferred slice) ----
    // FetchIssuesChangedSince adds Plane's native `updated_at__gte=<ISO>` list filter so an idle
    // probe is near-empty; ProbeIssueExists is a single work-item GET (404 → deleted).
    // FetchIssueKeysForView is intentionally NOT overridden: Plane's list endpoint returns full
    // work-items regardless, so the ITrackerIssueReader default (full fetch → project ids) is already
    // the minimal path — see the plan's § Deviations (deferred slice).
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesChangedSince(const TrackerConfig& cfg, const ViewsStore& views, std::chrono::seconds window,
                            const std::vector<std::string>& salientFields) override;
    Result<bool, TrackerError> ProbeIssueExists(const TrackerConfig& cfg, const std::string& issueKey) override;

    Result<TrackerFieldCatalogResult, TrackerError> FetchFieldCatalog(const TrackerConfig& cfg,
                                                                      const std::string& projectKey) override;

    std::string BuildBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const override;

    void SetMutationCancelToken(std::shared_ptr<std::atomic<bool>> token) override;
    std::string BuildIssueKeyQuery(const std::string& issueKey) const override;

    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    TrackerError UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) override;
    bool ReplacesAllAssignees() const override { return true; }

    Result<nlohmann::json, TrackerError> BuildFieldPayload(const TrackerField& field,
                                                           const std::vector<std::string>& values) override;
    Result<nlohmann::json, TrackerError> BuildCreatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& catalog) override;
    Result<nlohmann::json, TrackerError> BuildUpdatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& catalog) override;
    std::string ResolveDisplayValue(const std::string& fieldId, const TrackerField* field,
                                    const std::string& value) const override;

    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::string, TrackerError> CreateIssue(const nlohmann::json& fields) override;

    Result<std::vector<std::pair<std::string, std::string>>, TrackerError>
    AttachFilesToIssue(const std::string& issueKey, const std::vector<std::string>& absolutePaths) override;

    TrackerError AddIssueToSprint(const std::string& issueKey, const std::string& sprintId) override;

    Result<std::unordered_map<std::string, bool>, TrackerError>
    FetchIssueEditMeta(const TrackerConfig& cfg, const std::string& issueKeyOrId) override;

    // issue-comments PR-C — ITrackerCollaboration comment read + post overrides.
    // FetchIssueComments takes no cfg (resolves on-disk config internally); both
    // resolve the workspace slug + project id + work-item UUID before the HTTP call.
    Result<std::vector<TrackerIssueComment>, TrackerError> FetchIssueComments(const std::string& issueKey) override;

    TrackerError AddIssueCommentPlain(const TrackerConfig& cfg, const std::string& issueKey,
                                      const std::string& plainText) override;

    /// The project's members by display name, full name or email. Reads the member list on every call. Mentions stay
    /// off: Plane documents no markup for them.
    Result<std::vector<TrackerUser>, TrackerError> SearchUsersByQuery(const TrackerConfig& cfg,
                                                                      const std::string& query) override;

    std::string ExtractProjectFromQuery(const std::string& query) const override;

    /**
     * GET /api/v1/workspaces/{slug}/projects/ — list projects in the configured workspace.
     * Caches result in-memory for 5 minutes (per-instance). A failure logs WARN, returns its
     * classified error (Transport when the host is unreachable) and never poisons the cache.
     */
    ProjectListResult ListProjectsTyped() override;

    /** Drop the cached project list so the next ListProjectsTyped() refetches. */
    void InvalidateListProjectsCache();

    /**
     * Project-scoped work-item scan + per-issue `/activities/` fetch (PlaneActivityFeed) —
     * one entry per user-authored activity inside the day window.
     */
    Result<std::vector<TrackerActivityEntry>, TrackerError>
    FetchUserActivity(const TrackerConfig& cfg, const std::string& accountId, const std::string& dayFrom,
                      const std::string& dayTo, const std::string& projectScope,
                      TrackerActivityProgress& progress) override;

    /** Plane has no group concept — Ok-empty (supported, nothing to show). */
    Result<std::vector<std::string>, TrackerError> FetchUserGroupNames(const TrackerConfig& cfg,
                                                                       const std::string& accountId) override;

    /** Plane has no group concept — Ok-empty. */
    Result<std::vector<TrackerUser>, TrackerError> FetchGroupMembers(const TrackerConfig& cfg,
                                                                     const std::string& groupName) override;

    /** Raise the cancel flag for any in-flight FetchUserActivity run. */
    void ClearUserActivity() override;

  private:
    // Per-instance project-list cache (5 min TTL). Mutated under planeCacheMutex_.
    std::vector<RemoteProject> cachedProjects_;
    std::int64_t cachedProjectsAtUnix_ = 0;

    struct CachedState {
        std::string Id;
        std::string Name;
    };
    struct CachedCycle {
        std::string Id;
        std::string Name;
    };
    struct CachedLabel {
        std::string Id;
        std::string Name;
    };
    std::vector<CachedState> cachedStates_;
    std::vector<CachedCycle> cachedCycles_;
    std::vector<TrackerUser> cachedUsers_;
    std::vector<CachedLabel> cachedLabels_;
    std::string planeProjectId_;
    std::string planeProjectIdentifier_;

    /// Where a work item's own routes live. The project is kept with the id because a key can belong to another
    /// project than the active one.
    struct IssueTarget {
        std::string ProjectId;
        std::string IssueId;
    };
    std::unordered_map<std::string, IssueTarget> keyToId_; // visual key -> target
    mutable std::recursive_mutex planeCacheMutex_;

    // Cancel flag for the in-flight FetchUserActivity run (checked inside the discovery
    // + per-issue activity loops; raised by ClearUserActivity from any thread).
    std::atomic<bool> activityCancel_{false};

    // Shutdown/abort cancel token shared with AppController (set via SetMutationCancelToken). When
    // raised, an in-flight UpdateIssueFields PATCH retry loop aborts promptly so an automation worker
    // blocked in a mutation unwinds at shutdown (mutation-path twin of the search-path cancel, #1529).
    std::shared_ptr<std::atomic<bool>> mutationCancel_;

    static std::unordered_map<std::string, std::string> BuildPlaneHeaders(const TrackerConfig& cfg);

    /// GET the one work item named by a visual key, workspace-wide, with assignees / labels / state expanded.
    Result<nlohmann::json, TrackerError> FetchWorkItemByKey(const TrackerConfig& cfg,
                                                            const std::string& visualKey) const;

    /// The target of `issueKey` (a visual key or a UUID): from the loaded rows, else looked up by key. A UUID is in
    /// the active project. Runs inside the sending call, on a worker. A failure keeps its kind and sets
    /// RequestNotSent, since the write it is for was not sent.
    Result<IssueTarget, TrackerError> ResolveIssueTarget(const TrackerConfig& cfg, const std::string& issueKey);

    /// Replaces a visual key in `wire["parent"]` with the parent's UUID.
    TrackerError ResolveParentInPlace(const TrackerConfig& cfg, nlohmann::json& wire);

    /// UpdateIssueFields / CreateIssue / AddIssueToSprint without the Backend Audit entries.
    TrackerError SendIssueUpdate(const std::string& issueId, const nlohmann::json& fields);
    Result<std::string, TrackerError> SendIssueCreate(const nlohmann::json& fields);
    TrackerError SendIssueToCycle(const TrackerConfig& cfg, const std::string& issueKey, const std::string& cycleId);

    /// Polled by the retry loop of a write and of its lookups, so a worker unwinds promptly at shutdown (#1529). Holds
    /// its own reference to the token, which keeps it alive across a backend swap. Empty when no token is installed.
    std::function<bool()> CancelCheck() const;

    /// Adds the fields a draft fills in to `payload`; a field it leaves out or blank is not sent.
    TrackerError AddDraftFields(const IssueDraft& draft, const std::vector<TrackerField>& catalog,
                                nlohmann::json& payload) const;

    /// The ids behind the names or ids in `values`, checked against the loaded members / labels, or against
    /// `field`'s options before the first catalog load.
    Result<std::vector<std::string>> ResolveMemberIds(const TrackerField* field,
                                                      const std::vector<std::string>& values) const;
    Result<std::vector<std::string>> ResolveLabelIds(const TrackerField* field,
                                                     const std::vector<std::string>& values) const;

    // Shared body behind FetchIssuesStreamed. `sequenceIdInFilter`, when non-empty, is passed to
    // Plane's work-items list as `sequence_id__in=<csv>` so the server returns only the requested
    // issues (BACKLOG_CODE_REVIEW.md §B4-v2). `updatedAtGteFilter`, when non-empty, is passed as
    // `updated_at__gte=<ISO>` for the ticket-change monitor's server-side change window. Empty ≡ the
    // unfiltered full/early-exit sweep; the public FetchIssuesStreamed override always passes empty
    // for both (a full sync needs every issue).
    TrackerIssueFetchSummary FetchIssuesStreamedImpl(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                     const TrackerConfig* configOverride,
                                                     const ViewsStore* viewsOverride,
                                                     const std::string& sequenceIdInFilter,
                                                     const std::string& updatedAtGteFilter = std::string());
};
