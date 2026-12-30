#ifndef SMATCHET_GITHUB_CLIENT_H
#define SMATCHET_GITHUB_CLIENT_H

#include "GitHubClientHelpers.h"
#include "GitHubProjectsV2Pure.h" // ProjectV2Catalog — the per-client projects-v2 cache below
#include "ITrackerActivity.h"
#include "ITrackerBackend.h"
#include "ITrackerCollaboration.h"
#include "ITrackerConnectivity.h"
#include "ITrackerFieldCatalog.h"
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace smatchet {
namespace named_view {
struct NamedIssueRead;
struct NamedView;
} // namespace named_view
} // namespace smatchet

// GitHubClient — third tracker backend
// (docs/plans/shipped/github-tracker-backend.md). Tracker-only — does NOT implement
// the PR / check-run / GraphQL surface the deleted agentic flow used.
// Lifecycle: factory-owned `unique_ptr<GitHubClient>` per `Create("github")`
// call (same shape as JiraClient / PlaneClient). Ctor takes a baseUrl + PAT
// snapshot, but every request re-resolves credentials from the live
// TrackerConfig (cfg parameter where present, settled on-disk config on the
// cfg-less mutation paths — JiraClient's pattern) so a PAT entered or rotated
// in Preferences takes effect without recreating the client (issue #979).

// SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
class GitHubClient : public ITrackerBackend,
                     public ITrackerIssueReader,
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
    /// Whose server and token the requests use: those of the settings at that moment (#979), or the ones passed to the
    /// constructor, for a repository that is not the tracker's (a bug report, #3451).
    enum class Account { Settings, Own };
    GitHubClient(const std::string& baseUrl, const std::string& pat, Account account = Account::Settings);
    /// Bound to the server `cfg` names: a write is refused, unsent, once the settings name another one (#3444).
    explicit GitHubClient(const TrackerConfig& cfg);
    ~GitHubClient() override = default;

    // === interface overrides ===
    std::string GetTrackerType() const override;
    TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& cfg) override;
    std::vector<CachedTicket> FetchIssues(bool* outFullSyncCompleted, const TrackerConfig* configOverride,
                                          const ViewsStore* viewsOverride, std::string* outFetchError,
                                          std::string* outWarning,
                                          TrackerError* outFetchErrorStructured = nullptr) override;
    /// Latency fix — overrides the default single-batch
    /// `ITrackerIssueReader::FetchIssuesStreamed` so each GraphQL page is forwarded
    /// to `onBatch` as soon as it returns from GitHub. Without this override the
    /// grid stays empty until all 4 pages complete (~6s wall-clock); with it,
    /// each page lands in ActiveTickets ~1.5s sooner.
    TrackerIssueFetchSummary FetchIssuesStreamed(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                 const TrackerConfig* configOverride = nullptr,
                                                 const ViewsStore* viewsOverride = nullptr) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& cfg,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& views) override;

    /// Several keys are read together, 100 per request; the ones not read that way are looked up one by one.
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesForKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                  const ViewsStore& views, const CancelCallback& shouldCancel) override;

    /// Sub-issues, also from other repositories. Up to 100 for each issue, which is GitHub's own limit.
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError>
    FetchChildrenOfKeysReportingTruncation(const TrackerConfig& cfg, const std::vector<std::string>& parentKeys,
                                           const ViewsStore& views, const CancelCallback& shouldCancel,
                                           bool& truncated) override;

    // ---- ticket-change-monitor concrete overrides (ticket-change-monitor plan, deferred slice) ----
    // FetchIssuesChangedSince pushes a native `updated:>=<ISO>` window into the GraphQL search so an
    // idle probe is near-empty; ProbeIssueExists is a single `GET /issues/{n}` (404 → deleted).
    // FetchIssueKeysForView asks the search for keys only, and not for the project board.
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesChangedSince(const TrackerConfig& cfg, const ViewsStore& views, std::chrono::seconds window,
                            const std::vector<std::string>& salientFields) override;
    Result<std::vector<std::string>, TrackerError> FetchIssueKeysForView(const TrackerConfig& cfg,
                                                                         const ViewsStore& views) override;
    Result<bool, TrackerError> ProbeIssueExists(const TrackerConfig& cfg, const std::string& issueKey) override;
    /// From the timelines of the issues. A change on a project board is not among them.
    Result<std::vector<TrackerFieldChange>, TrackerError>
    FetchIssueFieldChanges(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                           const CancelCallback& shouldCancel) override;

    Result<TrackerFieldCatalogResult, TrackerError> FetchFieldCatalog(const TrackerConfig& cfg,
                                                                      const std::string& projectKey) override;
    std::string BuildBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const override;
    std::string BuildQueryBrowseUrl(const TrackerConfig& cfg, const std::string& query) const override;
    std::string BuildIssueKeyQuery(const std::string& issueKey) const override;
    TrackerError UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) override;
    bool ReplacesAllAssignees() const override { return true; }
    TrackerError UpdateField(const std::string& issueId, const TrackerField& field,
                             const std::vector<std::string>& values) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<nlohmann::json, TrackerError> BuildFieldPayload(const TrackerField& field,
                                                           const std::vector<std::string>& values) override;
    Result<nlohmann::json, TrackerError> BuildCreatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& catalog) override;
    std::string ResolveDisplayValue(const std::string& fieldId, const TrackerField* field,
                                    const std::string& value) const override;
    /// Every value the draft sets, the state included; what GitHub cannot edit is refused, not dropped.
    Result<nlohmann::json, TrackerError> BuildUpdatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& catalog) override;
    Result<std::string, TrackerError> CreateIssue(const nlohmann::json& fields) override;
    std::string ExtractProjectFromQuery(const std::string& query) const override;
    ProjectListResult ListProjectsTyped() override;
    /// GET /repos/{owner}/{repo}/labels (paged); `projectKey` is "owner/repo".
    Result<std::vector<std::string>, TrackerError> FetchLabels(const TrackerConfig& cfg,
                                                               const std::string& projectKey) override;
    bool SupportsLabelList() const override { return true; }
    bool LabelListIsPerProject() const override { return true; }
    // GitHub issues have no per-issue editmeta concept (no field-level permission API like
    // Jira's `/issue/{key}/editmeta`). All 6 native fields are editable when the PAT has
    // repo write scope. Return an all-`true` map for the static catalog so AppController
    // caches a positive result and stops re-fetching per UI frame.
    Result<std::unordered_map<std::string, bool>, TrackerError>
    FetchIssueEditMeta(const TrackerConfig& cfg, const std::string& issueKeyOrId) override;
    /// Only a commit row differs (read-only history); every other GitHub issue answers the same.
    bool IssueEditMetaVariesPerIssue(const std::string& issueKeyOrId) const override;

    // === ITrackerCollaboration overrides (issue-comments PR-A) ===
    /// Subscribes the signed-in user to an issue or a pull request.
    TrackerError AddIssueWatcher(const TrackerConfig& cfg, const std::string& issueKey) override;
    bool SupportsWatch() const override { return true; }
    /// Always an InvalidRequest, without a request: GitHub does not say who else watches an issue.
    Result<std::vector<TrackerUser>, TrackerError> FetchIssueWatchers(const TrackerConfig& cfg,
                                                                      const std::string& issueKey) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<TrackerIssueComment>, TrackerError> FetchIssueComments(const std::string& issueKey) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    TrackerError AddIssueCommentPlain(const TrackerConfig& cfg, const std::string& issueKey,
                                      const std::string& plainText) override;
    /// The people who can be assigned in the configured repository, matched by login or name. Defined in
    /// GitHubPeople.cpp.
    Result<std::vector<TrackerUser>, TrackerError> SearchUsersByQuery(const TrackerConfig& cfg,
                                                                      const std::string& query) override;
    /// A mention token is sent as `@login` (MentionTokensToLogins).
    bool SupportsMentions() const override { return true; }

    /**
     * Repo issue-events scan (GitHubActivityFeed) — one entry per event authored by
     * `accountId` inside the day window. Scope = cfg Owner/Repo, overridable by an
     * `owner/repo`-shaped projectScope.
     */
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<TrackerActivityEntry>, TrackerError>
    FetchUserActivity(const TrackerConfig& cfg, const std::string& accountId, const std::string& dayFrom,
                      const std::string& dayTo, const std::string& projectScope,
                      TrackerActivityProgress& progress) override;

    /**
     * Org-team membership probes against cfg.GitHubOwner (best-effort: a PAT without
     * read:org degrades to Ok-empty, never an error).
     */
    Result<std::vector<std::string>, TrackerError> FetchUserGroupNames(const TrackerConfig& cfg,
                                                                       const std::string& accountId) override;

    /** Members of an org team (matched case-insensitively on name or slug). */
    Result<std::vector<TrackerUser>, TrackerError> FetchGroupMembers(const TrackerConfig& cfg,
                                                                     const std::string& groupName) override;

    /** Raise the cancel flag for any in-flight FetchUserActivity run. */
    void ClearUserActivity() override;

  private:
    /// Issue #979 — resolve baseUrl + PAT for one request. `configOverride` non-null →
    /// the live cfg PAT is used unconditionally (empty = user cleared the credential;
    /// only the base URL falls back to the ctor snapshot); null → reads the settled
    /// on-disk config (mirrors JiraIssueMutation's per-request `ConfigManager::Load()`
    /// pattern on cfg-less call paths). Logs once whenever the resolved PAT byte-count
    /// changes so credential rotation is verifiable in logs alongside the ctor
    /// `pat_bytes=` line. Const because read paths call it; the log-dedup counter is
    /// `mutable` + atomic (called concurrently from the sync worker, the connectivity
    /// probe async, and the UI thread).
    smatchet::github::GitHubRequestAuth ResolveAuth(const TrackerConfig* configOverride) const;

    /// What a write needs, from the one configuration it uses throughout. Err, with nothing sent, when `cfg` names
    /// another server than the one this client was made for, where the same issue key is another issue, or no token.
    Result<smatchet::github::GitHubRequestAuth, TrackerError> WriteAuth(const TrackerConfig& cfg) const;

    /// The issues `issueKeys` name, in no given order. With `outMoved`, a key the server answers with a redirect goes
    /// there and issues that do not exist are left out; without it a redirect is an error, and so is an answer in which
    /// no issue exists.
    Result<std::vector<CachedTicket>, TrackerError> ReadIssuesByKey(const smatchet::github::GitHubRequestAuth& auth,
                                                                    const TrackerConfig& cfg,
                                                                    const std::vector<std::string>& issueKeys,
                                                                    const CancelCallback& shouldCancel,
                                                                    std::vector<std::string>* outMoved) const;
    /// The issues of a view that names them, or the refusal of a view of another place. `view` is not NotNamed.
    Result<smatchet::named_view::NamedIssueRead, TrackerError>
    ReadNamedIssues(const TrackerConfig& cfg, const smatchet::named_view::NamedView& view,
                    const CancelCallback& shouldCancel) const;

    /// Gives `assignee`, `labels` and `milestone` in `fields` the choices of the configured repository, whose issues
    /// the rows are (`projectKey` names it when none is configured). A list that cannot be read is taken from the saved
    /// catalog. Without any choices, or with too many for a picker, assignee and milestone stay text boxes.
    /// Ok carries a warning when a failure may pass, else "". Err only when GitHub cannot be reached and a catalog is
    /// saved: the caller restores that one, and a catalog would count as proof that GitHub answered. Defined in
    /// GitHubIssueSearch.cpp, with the other REST reads.
    static Result<std::string, TrackerError> AddRepositoryOptions(const TrackerConfig& cfg,
                                                                  const smatchet::github::GitHubRequestAuth& auth,
                                                                  const std::string& projectKey,
                                                                  std::vector<TrackerField>& fields);

    /// Projects v2 catalog for the configured owner + project number
    /// (docs/plans/shipped/github-projects-v2-fields.md). Fetched once per client, and
    /// again when the config anchor changes or on `refresh` (which falls back to the last one
    /// when the board cannot be reached); consumed by FetchFieldCatalog (column
    /// list), the fetch enrichment (value join), FetchIssueEditMeta (editability map —
    /// the editmeta cache is default-deny for ids it has never seen), and the
    /// UpdateIssueFields projects-v2 write path. Const because read paths call it; the
    /// cache is `mutable` under its own mutex (sync worker + UI thread + mutation paths
    /// all reach it). Returns Err when the project is unreachable/unknown — callers on
    /// read paths degrade with a warning; the write path surfaces the error.
    Result<smatchet::github::ProjectV2Catalog, TrackerError>
    EnsureProjectV2Catalog(const smatchet::github::GitHubRequestAuth& auth, const std::string& owner, int projectNumber,
                           bool refresh, const CancelCallback& shouldCancel = nullptr) const;

    /// Fetch the configured board's per-item field values (catalog + paginated items walk). `refreshCatalog`
    /// re-reads the board's field list first, so new fields and options appear without a restart. With
    /// `wantedKeys` the walk ends when all were found. Worker-thread only.
    Result<smatchet::github::ProjectV2BoardValues, TrackerError>
    FetchProjectV2BoardValues(const smatchet::github::GitHubRequestAuth& auth, const TrackerConfig& cfg,
                              bool refreshCatalog, const std::vector<std::string>& wantedKeys, std::string* outWarning,
                              const CancelCallback& shouldCancel) const;

    /// Adds the board values to issues that were not read by a view sync. Returns the error when the board
    /// could not be read this time; Ok without values when it is gone for good, and when none is configured.
    TrackerError AddProjectV2Values(const smatchet::github::GitHubRequestAuth& auth, const TrackerConfig& cfg,
                                    std::vector<CachedTicket>& tickets, const CancelCallback& shouldCancel) const;

    std::string baseUrl_; // ctor snapshot fallback for the base URL only (issue #979)
    std::string pat_;     // ctor snapshot; used for requests by Account::Own only, else for the log (issue #979)
    Account account_;
    std::string siteKey_; // cache key of the configuration the client was made with; empty = bound to no server
    mutable std::atomic<std::size_t> lastLoggedPatBytes_; // rotation-visibility log dedup (issue #979)

    /// True once ClearUserActivity was called after this call. Hand it to the requests of one User Info read.
    CancelCallback ActivityCancelProbe() const;
    // Counts the calls of ClearUserActivity, from any thread. A flag would need a reset, and one read starting would
    // then undo the cancel of another that is running (activity and groups load side by side).
    std::atomic<unsigned> activityCancels_{0};

    // Projects v2 catalog cache (see EnsureProjectV2Catalog). Guarded by pv2Mutex_.
    mutable std::mutex pv2Mutex_;
    mutable smatchet::github::ProjectV2Catalog pv2Catalog_;
    mutable bool pv2CatalogLoaded_ = false;
    mutable std::string pv2CatalogOwner_; // cache key: owner + number the cache was fetched for
    mutable int pv2CatalogNumber_ = 0;
};

#endif // SMATCHET_GITHUB_CLIENT_H
