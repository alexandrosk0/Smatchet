#pragma once

#include "ITrackerActivity.h"
#include "ITrackerBackend.h"
#include "ITrackerCollaboration.h"
#include "ITrackerConnectivity.h"
#include "ITrackerFieldCatalog.h"
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"
#include "Tracker/ActivityCancelCounter.h"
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

namespace smatchet {
namespace named_view {
struct NamedIssueRead;
struct NamedView;
} // namespace named_view
namespace plane {
struct ListQuery;
struct UserDisplayLookup;
} // namespace plane
} // namespace smatchet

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
    /// A client tied to no workspace: it uses whatever configuration each request is given.
    PlaneClient();
    /// A client of the workspace `cfg` names. While the configuration names another one its requests are refused
    /// unsent (Transport, RequestNotSent): the same issue key would be another issue there.
    explicit PlaneClient(const TrackerConfig& cfg);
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

    /// All projects and requests of one call share one time limit.
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesForKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                  const ViewsStore& views, const CancelCallback& shouldCancel) override;

    // ---- ticket-change-monitor concrete overrides (ticket-change-monitor plan, deferred slice) ----
    // FetchIssuesChangedSince asks for the issues changed last first and stops at the first one older than the window.
    // ProbeIssueExists is a single work-item GET (404 → deleted).
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesChangedSince(const TrackerConfig& cfg, const ViewsStore& views, std::chrono::seconds window,
                            const std::vector<std::string>& salientFields) override;
    Result<std::vector<std::string>, TrackerError> FetchIssueKeysForView(const TrackerConfig& cfg,
                                                                         const ViewsStore& views) override;
    Result<bool, TrackerError> ProbeIssueExists(const TrackerConfig& cfg, const std::string& issueKey) override;
    /// One request per issue, so only the first issues of a long list are read; the caller compares rows for the rest.
    Result<std::vector<TrackerFieldChange>, TrackerError>
    FetchIssueFieldChanges(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                           const CancelCallback& shouldCancel) override;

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
                      const std::string& dayTo, const std::string& projectScope, TrackerActivityProgress& progress,
                      const ActivityCancelled& cancelled = nullptr) override;

    /** Plane has no group concept — Ok-empty (supported, nothing to show). */
    Result<std::vector<std::string>, TrackerError>
    FetchUserGroupNames(const TrackerConfig& cfg, const std::string& accountId,
                        const ActivityCancelled& cancelled = nullptr) override;

    /** Plane has no group concept — Ok-empty. */
    Result<std::vector<TrackerUser>, TrackerError>
    FetchGroupMembers(const TrackerConfig& cfg, const std::string& groupName,
                      const ActivityCancelled& cancelled = nullptr) override;

    /** End the FetchUserActivity that is running. */
    void ClearUserActivity() override;

  private:
    // Per-instance project-list cache (5 min TTL). Mutated under planeCacheMutex_.
    std::vector<RemoteProject> cachedProjects_;
    std::int64_t cachedProjectsAtUnix_ = 0;
    std::string cachedProjectsOf_; // the workspace address and API key the list was read with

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
    std::string planeProjectId_; // the view's
    std::string planeProjectIdentifier_;

    /// A project as the API names it: its UUID, and the identifier its work items' keys start with.
    struct ProjectRef {
        std::string Id;
        std::string Identifier;
    };
    const std::string siteKey_; // the workspace this client belongs to, as a cache key; empty when tied to none
    struct SeenOption {
        std::string Name;
        std::string ProjectId; ///< empty while only the picked option is known
    };
    /// The states and labels of every project seen so far, by id: an id picked in one can be sent to another.
    std::unordered_map<std::string, SeenOption> seenOptions_;
    ProjectRef listsProject_;   // the project the cached lists above were read from
    std::string listsAskedFor_; // the name it was asked for: UUID, identifier or display name
    // Projects already looked up, by the name they were asked for. Every sync of the view starts it again, because a
    // project can be renamed and its old name given to another one.
    std::unordered_map<std::string, ProjectRef> projectRefs_;

    /// Where a work item's own routes live. The project is kept with the id because a key can belong to another
    /// project than the active one.
    struct IssueTarget {
        std::string ProjectId;
        std::string IssueId;
    };
    std::unordered_map<std::string, IssueTarget> keyToId_; // visual key -> target
    // Guards the caches above. ResolveDisplayValue takes it on the UI thread for every drawn cell, so it is never
    // held across a request.
    mutable std::recursive_mutex planeCacheMutex_;

    smatchet::tracker::ActivityCancelCounter activityCancels_; // ends the running FetchUserActivity

    // Shutdown/abort cancel token shared with AppController (set via SetMutationCancelToken). When
    // raised, an in-flight UpdateIssueFields PATCH retry loop aborts promptly so an automation worker
    // blocked in a mutation unwinds at shutdown (mutation-path twin of the search-path cancel, #1529).
    std::shared_ptr<std::atomic<bool>> mutationCancel_;

    static std::unordered_map<std::string, std::string> BuildPlaneHeaders(const TrackerConfig& cfg);

    /// Refuses `cfg` when it names another workspace than this client's; the error carries RequestNotSent.
    TrackerError CheckSite(const TrackerConfig& cfg) const;

    /// For an issue listed by its UUID while no view and no sync says which project it is in: WaitsForSetup.
    static TrackerError ProjectNotKnownYet(const std::string& issueKey);

    /// The project `projectKey` names, cached or looked up in the workspace. An empty key is refused. An error carries
    /// RequestNotSent: it is found before the request that needed the project.
    /// `shouldCancel` ends the lookup, as the shutdown of the app does.
    Result<ProjectRef, TrackerError> ResolveProject(const TrackerConfig& cfg, const std::string& projectKey,
                                                    const CancelCallback& shouldCancel = nullptr);
    /// True when the cached lists are those of the project `projectKey` names.
    bool ListsAreOf(const std::string& projectKey) const;

    /// What a payload's `state`, `labels` or `assignees` can hold in one project, read from the server. Only `labels`
    /// can be empty: a project without labels.
    Result<std::vector<smatchet::plane::UserDisplayLookup>, TrackerError>
    FetchProjectOptions(const TrackerConfig& cfg, const std::string& projectId, const std::string& payloadKey);
    /// Keeps the names of a loaded list and the project it is of. The caller holds `planeCacheMutex_`.
    template <typename Options> void RememberListLocked(const Options& options, const std::string& projectId) {
        for (const auto& option : options) {
            seenOptions_[option.Id] = SeenOption{option.Name, projectId};
        }
    }
    /// True when an issue seen so far is of another project than the loaded lists.
    bool HasRowsOfOtherProject() const;
    enum class OptionOrigin { ThisProject, Unknown, OtherProject };
    /// Where state or label ids are from: this project when all are in its loaded lists, another one when at least one
    /// is known to be of another.
    OptionOrigin OriginOfOptions(const std::vector<std::string>& ids, const std::string& projectId) const;
    /// Keeps the names of the options of `field` that `ids` names.
    void RememberOptionNames(const TrackerField& field, const std::vector<std::string>& ids);
    /// Replaces each state or label id that is not in `known`, the options of the project a write goes to, with the id
    /// of the one option there that has its name. An error carries RequestNotSent, and WaitsForSetup while the name
    /// can still become known.
    TrackerError ResolveOtherProjectIds(const std::vector<smatchet::plane::UserDisplayLookup>& known, const char* noun,
                                        std::vector<std::string>& values) const;
    /// Replaces the names in `wire`'s `state`, `labels` and `assignees` with the ids they have in the project the body
    /// is sent to, and the ids of another project's states and labels likewise. `target` has no issue id for a create.
    /// An error carries RequestNotSent.
    TrackerError ResolveNamesInPlace(const TrackerConfig& cfg, const IssueTarget& target, nlohmann::json& wire);
    /// Refuses a label change in which one label can have been taken for another: an edit is made on joined text, where
    /// "a, b" and "a" share a part. So no label comes or goes that shares a part with another one the issue has or
    /// gets. Reads the issue only when a sent label shares a part with any label of its project, whose labels are
    /// `known`. An error carries RequestNotSent.
    TrackerError CheckLabelChange(const TrackerConfig& cfg, const IssueTarget& issue,
                                  const std::vector<smatchet::plane::UserDisplayLookup>& known,
                                  const std::vector<std::string>& ids) const;

    /// GET the one work item named by a visual key, workspace-wide, with assignees / labels / state / parent expanded.
    Result<nlohmann::json, TrackerError> FetchWorkItemByKey(const TrackerConfig& cfg, const std::string& visualKey,
                                                            const CancelCallback& shouldCancel = nullptr) const;

    /// The target of `issueKey` (a visual key or a UUID): from the loaded rows, else looked up by key. A UUID is in
    /// the active project. Runs inside the sending call, on a worker. A failure keeps its kind and sets
    /// RequestNotSent, since the write it is for was not sent.
    Result<IssueTarget, TrackerError> ResolveIssueTarget(const TrackerConfig& cfg, const std::string& issueKey,
                                                         const CancelCallback& shouldCancel = nullptr);

    /// Replaces a visual key in `wire["parent"]` with the parent's UUID.
    TrackerError ResolveParentInPlace(const TrackerConfig& cfg, nlohmann::json& wire);

    /// One write to an issue, with every name in it looked up.
    struct IssueWrite {
        bool Post = false; ///< a PATCH otherwise
        std::string Url;
        nlohmann::json Body;
    };
    /// The lookups and checks of UpdateIssueFields / AddIssueToSprint. They change nothing on the server.
    Result<IssueWrite, TrackerError> PrepareIssueUpdate(const TrackerConfig& cfg, const std::string& issueId,
                                                        const nlohmann::json& fields);
    Result<IssueWrite, TrackerError> PrepareIssueToCycle(const TrackerConfig& cfg, const std::string& issueKey,
                                                         const std::string& cycleId);
    TrackerError SendIssueWrite(const TrackerConfig& cfg, const IssueWrite& write);
    /// Sends `prepared` (or reports its error) between the two Backend Audit entries of `action`.
    TrackerError SendAudited(const TrackerConfig& cfg, const Result<IssueWrite, TrackerError>& prepared,
                             const char* action, const char* operation, const std::string& issueKey,
                             const nlohmann::json& auditData, const nlohmann::json& resultData);
    /// The POST of AddIssueCommentPlain, without the Backend Audit entries.
    TrackerError SendIssueComment(const TrackerConfig& cfg, const IssueTarget& target, const std::string& issueKey,
                                  const std::string& plainText);
    /// The create that `fields` asks for, and in `outProject` the project it goes to.
    Result<IssueWrite, TrackerError> PrepareIssueCreate(const TrackerConfig& cfg, const nlohmann::json& fields,
                                                        ProjectRef& outProject);
    /// Sends a prepared create, without the Backend Audit entries.
    Result<std::string, TrackerError> SendIssueCreate(const TrackerConfig& cfg, const ProjectRef& project,
                                                      const IssueWrite& write);

    /// Polled by the retry loop of a write and of its lookups, so a worker unwinds promptly at shutdown (#1529). Holds
    /// its own reference to the token, which keeps it alive across a backend swap. Empty when no token is installed.
    std::function<bool()> CancelCheck() const;
    /// CancelCheck that also answers true once `shouldCancel` does. It keeps a reference to a `shouldCancel` that is
    /// set.
    std::function<bool()> CancelCheckOr(const CancelCallback& shouldCancel) const;

    /// Adds the fields a draft fills in to `payload`; a field it leaves out or blank is not sent.
    TrackerError AddDraftFields(const IssueDraft& draft, const std::vector<TrackerField>& catalog,
                                nlohmann::json& payload);

    /// The ids behind the names or ids in `values`, checked against the loaded members / labels, or against
    /// `field`'s options before the first catalog load.
    Result<std::vector<std::string>> ResolveMemberIds(const TrackerField* field,
                                                      const std::vector<std::string>& values) const;
    Result<std::vector<std::string>> ResolveLabelIds(const TrackerField* field,
                                                     const std::vector<std::string>& values) const;

    /// ListProjectsTyped for the settings of a running operation, which can be newer than the saved ones it reads.
    ProjectListResult ListProjectsFor(const TrackerConfig& cfg, const CancelCallback& shouldCancel = nullptr);

    /// The project a sync with `cfg` reads: the one `viewQuery` or `cfg`'s query names, else the
    /// workspace's only one.
    /// "" when neither says. A project list that could not be read is an error with its kind.
    Result<std::string, TrackerError> SyncProject(const TrackerConfig& cfg, const std::string& viewQuery);

    /// The issues `issueKeys` name; one that does not exist is left out. With `outRefused` the keys of a project this
    /// account may not read go there; without it they are left out, and it is an error when that is all of them.
    Result<std::vector<CachedTicket>, TrackerError> ReadIssuesByKey(const TrackerConfig& cfg,
                                                                    const std::vector<std::string>& issueKeys,
                                                                    const CancelCallback& shouldCancel,
                                                                    std::vector<std::string>* outRefused);
    /// The issues of a view that names them, or the refusal of a view of another place. `view` is not NotNamed.
    Result<smatchet::named_view::NamedIssueRead, TrackerError>
    ReadNamedIssues(const TrackerConfig& cfg, const smatchet::named_view::NamedView& view,
                    const CancelCallback& shouldCancel);
    /// Makes the project of the first of `keys` that has a row the project of the view, for edits and lists. Only a
    /// sync of the view does so: the ticket monitor's read can end after another view was opened.
    void AdoptProjectOfNamedView(const TrackerConfig& cfg, const std::vector<std::string>& keys,
                                 const std::vector<CachedTicket>& rows, const CancelCallback& shouldCancel);

    /// The first step of a fetch: finds the project `projectKey` names and remembers it; with `ofView` it becomes the
    /// project of the view. `outUsers` gets the members loaded so far. False with the failure in `summary`.
    bool ResolveFetchProject(const std::string& planeApi, const TrackerConfig& cfg, const std::string& projectKey,
                             bool ofView, ProjectRef& outProject, std::vector<TrackerUser>& outUsers,
                             TrackerIssueFetchSummary& summary);

    /// Shared body behind every read of the issue list; `query` says which part of it. With a changed-since time the
    /// summary's FullSyncCompleted means that every issue changed since then was read.
    TrackerIssueFetchSummary FetchIssuesStreamedImpl(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                     const TrackerConfig* configOverride,
                                                     const ViewsStore* viewsOverride,
                                                     const smatchet::plane::ListQuery& query);
    /// The rows of `query`, or an error when the list may have a gap; `what` names the read in that error.
    Result<std::vector<CachedTicket>, TrackerError> FetchWholeList(const TrackerConfig& cfg, const ViewsStore& views,
                                                                   const smatchet::plane::ListQuery& query,
                                                                   const char* what);
    /// Project id -> its identifier ("SMT"), empty when unknown. `outFailed` becomes true when that is because the
    /// projects could not be listed. For one read: it keeps references to every argument but `own`.
    std::function<std::string(const std::string&)> IdentifierLookup(const TrackerConfig& cfg, const ProjectRef& own,
                                                                    const CancelCallback& shouldCancel,
                                                                    bool& outFailed);
    /// The row of the work item with this visual key, asked for by its own address.
    Result<CachedTicket, TrackerError> FetchRowByKey(const TrackerConfig& cfg, const std::string& issueKey,
                                                     const CancelCallback& shouldCancel);
    /// Asks for each of `issueKeys` by its own address after a walk that did not reach the end of the list. `servedKey`
    /// is an issue of that list. `outDecided` is false when it is still not known whether one of them exists; a request
    /// that failed is the error returned.
    TrackerError FetchRowsNotMet(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                 const std::string& servedKey, const CancelCallback& mustStop,
                                 std::vector<CachedTicket>& outTickets, bool& outDecided);
    /// Adds the work items `issueKeys` name in one project (empty: the view's) to `outTickets`; unknown keys are left
    /// out.
    TrackerError FetchKeysOfProject(const TrackerConfig& cfg, const std::string& project,
                                    const std::vector<std::string>& issueKeys, const CancelCallback& shouldCancel,
                                    std::vector<CachedTicket>& outTickets);
};
