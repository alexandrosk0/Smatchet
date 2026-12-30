#ifndef TRACKER_JIRA_CLIENT_H
#define TRACKER_JIRA_CLIENT_H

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

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

/** Result of GET /rest/api/3/myself with probe timeouts (periodic connectivity monitor). */
class JiraClient : public ITrackerBackend,
                   public smatchet::tracker::StreamedIssueReader,
                   public ITrackerConnectivity,
                   public ITrackerFieldCatalog,
                   public ITrackerIssueMutations,
                   public ITrackerCollaboration,
                   public ITrackerActivity {
  public:
    /// Bound to no site: every request goes to the site its configuration names.
    JiraClient() = default;
    /// Bound to the Jira site live in `cfg` (#2734): writes, and the reads that decide one, keep going to that site
    /// with the credentials saved for it after the user switches the active site. Bound to no site when `cfg` names
    /// none.
    explicit JiraClient(const TrackerConfig& cfg);

    ITrackerIssueReader& Reader() override;
    ITrackerConnectivity& Connectivity() override;
    ITrackerFieldCatalog* FieldCatalog() override;
    ITrackerIssueMutations* Mutations() override;
    ITrackerCollaboration* Collaboration() override;
    ITrackerActivity* Activity() override;
    bool SupportsMentions() const override { return true; }
    bool SupportsWorklog() const override { return true; }
    bool SupportsWatch() const override { return true; }
    std::string GetTrackerType() const override { return "Jira"; }
    TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& cfg) override;
    bool FetchUsers(const TrackerConfig& cfg, std::vector<TrackerUser>& outUsers, std::string& outError);

    void SetMutationCancelToken(std::shared_ptr<std::atomic<bool>> token) override;
    TrackerError UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) override;
    Result<nlohmann::json, TrackerError> BuildFieldPayload(const TrackerField& field,
                                                           const std::vector<std::string>& values) override;
    Result<nlohmann::json, TrackerError> BuildCreatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& catalog) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<nlohmann::json, TrackerError> BuildUpdatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& catalog) override;
    std::string ResolveDisplayValue(const std::string& fieldId, const TrackerField* field,
                                    const std::string& value) const override;

    // POST /rest/api/3/issue with {"fields": <fields>}; Ok = new key (e.g. PROJ-42).
    Result<std::string, TrackerError> CreateIssue(const nlohmann::json& fields) override;

    /**
     * Multipart upload to /rest/api/3/issue/{key}/attachments (X-Atlassian-Token: no-check).
     * Per-file failures are collected in the Ok payload and do not abort the remaining uploads.
     * Ok = the per-file failures list (empty when every file uploaded); Err = a hard failure.
     */
    Result<std::vector<std::pair<std::string, std::string>>, TrackerError>
    AttachFilesToIssue(const std::string& issueKey, const std::vector<std::string>& absolutePaths) override;

    bool SupportsAttachments() const override { return true; }
    bool RequiresIssueType() const override { return true; }
    /// One multipart POST to /rest/api/3/issue/{key}/attachments, capped at the lower of
    /// attachment_upload_max_mib and the site's own limit (read once per client from /attachment/meta).
    Result<TrackerIssueAttachment, TrackerError> UploadIssueAttachment(const std::string& issueKey,
                                                                       const std::string& absolutePath) override;
    /// GET /rest/api/3/issue/{key}?fields=attachment.
    Result<std::vector<TrackerIssueAttachment>, TrackerError>
    ListIssueAttachments(const std::string& issueKey) override;

    TrackerError AddIssueToSprint(const std::string& issueKey, const std::string& sprintId) override;

    /// Jira Cloud's bulk edit: POST /rest/api/3/bulk/issues/fields, then its background task. For labels, priority,
    /// assignee, components, versions and select fields, set to a value.
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    TrackerBulkLimits BulkFieldEditLimits(const TrackerField& field,
                                          const std::vector<std::string>& values) const override;
    std::vector<TrackerBulkRowResult> BulkUpdateField(const TrackerField& field, const std::vector<std::string>& values,
                                                      const nlohmann::json& payload,
                                                      const std::vector<std::string>& issueIds,
                                                      const std::function<bool()>& shouldStop) override;

    bool FetchFieldCatalog(const TrackerConfig& cfg, const std::string& projectKey,
                           std::vector<TrackerField>& outFields, std::vector<TrackerComponent>& outComponents,
                           std::vector<TrackerIssueTypeCreateMeta>& outIssueTypeMeta, std::string& outError,
                           TrackerError* outClassified = nullptr);

    Result<TrackerFieldCatalogResult, TrackerError> FetchFieldCatalog(const TrackerConfig& cfg,
                                                                      const std::string& projectKey) override;

    /** GET /rest/api/3/project/{key}/component (paged) — components valid for ONE project.
     * Returns the components + their dropdown options together (no out-vectors). Used to warm
     * the per-project component map for cross-project grid views. Options are sorted by
     * lower-case value then id. */
    Result<TrackerProjectComponents, TrackerError> FetchProjectComponents(const TrackerConfig& cfg,
                                                                          const std::string& projectKey) override;

    /** GET /rest/api/3/label (paged) — every label in use on the site, cut at labels::kMaxListedLabels. */
    Result<std::vector<std::string>, TrackerError> FetchLabels(const TrackerConfig& cfg,
                                                               const std::string& projectKey) override;
    bool SupportsLabelList() const override { return true; }

    std::string BuildBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const override;

    /**
     * GET /rest/api/3/issue/{issueKeyOrId}/editmeta
     * Fills outFieldIdCanEdit: field id -> true if Jira lists an edit operation (set/add/remove).
     */
    Result<std::unordered_map<std::string, bool>, TrackerError>
    FetchIssueEditMeta(const TrackerConfig& cfg, const std::string& issueKeyOrId) override;
    std::string BuildQueryBrowseUrl(const TrackerConfig& cfg, const std::string& query) const override;
    std::string BuildIssueKeyQuery(const std::string& issueKey) const override;

    /** GET /rest/api/3/issue/{issueKeyOrId}/transitions — Ok = available transition target statuses. */
    Result<std::vector<TrackerFieldOption>, TrackerError>
    FetchIssueTransitions(const TrackerConfig& cfg, const std::string& issueKeyOrId) override;

    bool SupportsIssueTransitions() const override { return true; }
    /// Jira's editmeta follows the issue's workflow status and the caller's permissions on that issue.
    bool IssueEditMetaVariesPerIssue(const std::string& /*issueKeyOrId*/) const override { return true; }

    /** GET /rest/api/3/issue/{issueKey}/watchers — Ok = watcher display names / account ids. */
    Result<std::vector<TrackerUser>, TrackerError> FetchIssueWatchers(const TrackerConfig& cfg,
                                                                      const std::string& issueKey) override;

    /** POST /rest/api/3/issue/{issueKey}/watchers — adds the authenticated user as a watcher. */
    TrackerError AddIssueWatcher(const TrackerConfig& cfg, const std::string& issueKey) override;

    /**
     * GET /rest/api/3/issue/{issueKey}/votes — Ok = TrackerIssueVotes (voters + count + has-voted +
     * voters-array-present). If `voters` is missing (e.g. permissions), Voters stays empty and
     * VotersArrayInResponse is false.
     */
    Result<TrackerIssueVotes, TrackerError> FetchIssueVotes(const TrackerConfig& cfg,
                                                            const std::string& issueKey) override;

    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    TrackerIssueFetchSummary FetchIssuesStreamed(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                 const TrackerConfig* configOverride = nullptr,
                                                 const ViewsStore* viewsOverride = nullptr) override;

    /**
     * Search by explicit issue keys (same field selection as FetchIssues for `viewStore`).
     * Used to hydrate the local cache when bulk-import rows reference issues outside the current JQL.
     */
    /// One `search/jql?expand=changelog` request per batch of keys; every field's changes, attributed.
    Result<std::vector<TrackerFieldChange>, TrackerError>
    FetchIssueFieldChanges(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                           const CancelCallback& shouldCancel) override;

    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& cfg,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& viewStore) override;

    /// FetchIssuesForKeys with `shouldCancel` threaded into every HTTP attempt (retry/backoff included),
    /// so a superseded sync's parent walk stops inside the request instead of at its timeout.
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesForKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                  const ViewsStore& viewStore, const CancelCallback& shouldCancel) override;

    /**
     * Search for issues whose `parent` is one of `parentKeys` (JQL `parent in (...)`) — the
     * downward mirror of FetchIssuesForKeys, used to hydrate a visible ticket's children (e.g.
     * an epic's stories, a story's subtasks) into the local cache.
     */
    Result<std::vector<CachedTicket>, TrackerError> FetchChildrenOfKeys(const TrackerConfig& cfg,
                                                                        const std::vector<std::string>& parentKeys,
                                                                        const ViewsStore& viewStore) override;

    /// FetchChildrenOfKeys with `shouldCancel` threaded into every page request (see above).
    Result<std::vector<CachedTicket>, TrackerError>
    FetchChildrenOfKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& parentKeys,
                                   const ViewsStore& viewStore, const CancelCallback& shouldCancel) override;

    /// The children fetch; `truncated` is set when the per-batch page cap or a missing nextPageToken
    /// stopped a batch before Jira's last page.
    Result<std::vector<CachedTicket>, TrackerError>
    FetchChildrenOfKeysReportingTruncation(const TrackerConfig& cfg, const std::vector<std::string>& parentKeys,
                                           const ViewsStore& viewStore, const CancelCallback& shouldCancel,
                                           bool& truncated) override;

    /// Delta-sync roster: the view's JQL with `fields=updated` only (no bodies, no changelog), paged like the
    /// full fetch. Complete only when every page was read.
    bool SupportsVersionedRoster() const override { return true; }
    Result<TrackerRoster, TrackerError> FetchViewRoster(const TrackerConfig& cfg, const ViewsStore& views,
                                                        const CancelCallback& shouldCancel) override;

    /// Delta parent / child walks: `key in (...)` / `parent in (...)` with fields=updated, 40 keys per request.
    Result<TrackerRoster, TrackerError> FetchRosterForKeys(const TrackerConfig& cfg,
                                                           const std::vector<std::string>& keys,
                                                           const CancelCallback& shouldCancel) override;
    Result<TrackerRoster, TrackerError> FetchChildRosterOfKeys(const TrackerConfig& cfg,
                                                               const std::vector<std::string>& parentKeys,
                                                               const CancelCallback& shouldCancel) override;

    // ---- ticket-change-monitor concrete overrides (ticket-change-monitor plan, deferred slice) ----
    // Server-side change probe + keys-only membership + existence GET, replacing the heavy
    // full-fetch defaults on ITrackerIssueReader with native Jira queries.
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesChangedSince(const TrackerConfig& cfg, const ViewsStore& views, std::chrono::seconds window,
                            const std::vector<std::string>& salientFields) override;
    Result<std::vector<std::string>, TrackerError> FetchIssueKeysForView(const TrackerConfig& cfg,
                                                                         const ViewsStore& views) override;
    Result<bool, TrackerError> ProbeIssueExists(const TrackerConfig& cfg, const std::string& issueKey) override;

    /** GET /rest/api/3/user/search — for matching Perforce users to Jira accounts. */
    Result<std::vector<TrackerUser>, TrackerError> SearchUsersByQuery(const TrackerConfig& cfg,
                                                                      const std::string& query) override;

    /** GET /rest/api/3/user/bulk — resolve accountIds to users (query search cannot). */
    Result<std::vector<TrackerUser>, TrackerError>
    FetchUsersByAccountIds(const TrackerConfig& cfg, const std::vector<std::string>& accountIds) override;

    /** POST /rest/api/3/issue/{key}/comment with Atlassian Document Format body. */
    TrackerError AddIssueCommentPlain(const TrackerConfig& cfg, const std::string& issueKey,
                                      const std::string& plainText) override;

    /** GET /rest/api/3/issue/{key}/comment — paginated; ADF body → plain text. */
    Result<std::vector<TrackerIssueComment>, TrackerError> FetchIssueComments(const std::string& issueKey) override;

    TrackerError AddWorklog(const TrackerConfig& cfg, const std::string& issueKey, const std::string& timeSpent,
                            const std::string& timeRemaining, const std::string& adjustEstimate,
                            const std::string& workDescription, const std::string& startedDate) override;

    /**
     * Best-effort group names for a user (Cloud may return 403; then the Ok list is empty).
     * ITrackerActivity override (relocated from ITrackerCollaboration — one home per capability).
     */
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<std::string>, TrackerError>
    FetchUserGroupNames(const TrackerConfig& cfg, const std::string& accountId,
                        const ActivityCancelled& cancelled = nullptr) override;

    /** GET /rest/api/3/group/member (paged) — members of a named Jira group. */
    Result<std::vector<TrackerUser>, TrackerError>
    FetchGroupMembers(const TrackerConfig& cfg, const std::string& groupName,
                      const ActivityCancelled& cancelled = nullptr) override;

    /**
     * JQL `assignee WAS / reporter WAS` discovery + changelog scan (JiraActivityFeed) —
     * one entry per user-authored changelog item inside the day window.
     */
    Result<std::vector<TrackerActivityEntry>, TrackerError>
    FetchUserActivity(const TrackerConfig& cfg, const std::string& accountId, const std::string& dayFrom,
                      const std::string& dayTo, const std::string& projectScope, TrackerActivityProgress& progress,
                      const ActivityCancelled& cancelled = nullptr) override;

    /** End the FetchUserActivity that is running. */
    void ClearUserActivity() override;

    /** Move/add an issue to a sprint via Jira Agile API. `outClassified` (if non-null) receives the
     *  TrackerError kind classified at the failure site — auth / invalid-request / guarded
     *  HTTP-status — so IsRetryable() consumers keep transport-ness. */
    bool AddIssueToSprint(const TrackerConfig& cfg, const std::string& issueKey, const std::string& sprintId,
                          std::string& outError, TrackerError* outClassified = nullptr);

    std::string ExtractProjectFromQuery(const std::string& query) const override;

    /**
     * GET /rest/api/3/project — list projects visible to the current credentials.
     * Caches result in-memory for 5 minutes (per-instance). A failure logs WARN, returns its
     * classified error (Transport when the host is unreachable) and never poisons the cache.
     * If the API returns >200 entries, only the first 200 are kept.
     */
    ProjectListResult ListProjectsTyped() override;

    /** Drop the cached project list so the next ListProjectsTyped() refetches. */
    void InvalidateListProjectsCache();

    // Per-instance project-list cache (5 min TTL). Mutated under listProjectsMutex_.
  private:
    /// Normalized host of the site this client is bound to; empty when bound to none. Never changes, so any thread
    /// may read it.
    const std::string siteHost_;
    /// The site and account the client was built for, as a cache key.
    const std::string accountKey_;
    /// The configuration to send a site-bound request with: `cfg` itself while it names this client's site, else
    /// `storage` filled with this site selected. When the site is no longer configured, or now has another account,
    /// `outError` is set (Transport, RequestNotSent: the write can wait in the offline queue under its own site) and
    /// nothing may be sent.
    const TrackerConfig& SiteConfig(const TrackerConfig& cfg, TrackerConfig& storage, TrackerError& outError) const;
    /// SiteConfig, and an Auth error when the chosen configuration has no domain or API token.
    const TrackerConfig& AuthedSiteConfig(const TrackerConfig& cfg, TrackerConfig& storage,
                                          TrackerError& outError) const;

    std::vector<RemoteProject> cachedProjects_;
    std::int64_t cachedProjectsAtUnix_ = 0;
    /// The site and account the cached list was read for: this list follows the active site, not `siteHost_`,
    /// so a list is served only to the site and account that fetched it.
    std::string cachedProjectsSite_;
    std::mutex listProjectsMutex_;

    smatchet::tracker::ActivityCancelCounter activityCancels_; // ends the running FetchUserActivity

    /// The site and account for which Jira refused a bulk edit (no "Make bulk changes" permission, or no such
    /// endpoint). Not saved, since an admin can grant it at any time. Any thread, guarded by bulkEditRefusedMutex_.
    std::string bulkEditRefusedFor_;
    mutable std::mutex bulkEditRefusedMutex_;
    bool IsBulkEditRefused(const std::string& siteKey) const;

    // Shutdown/abort cancel token shared with AppController. Set via SetMutationCancelToken; when
    // raised, an in-flight UpdateIssueFields HTTP retry loop aborts promptly so an automation
    // worker blocked in a mutation unwinds at shutdown (mutation-path twin of the search-path
    // cancel plumbing, #1529). A shared_ptr<atomic<bool>> so the token outlives a backend swap.
    std::shared_ptr<std::atomic<bool>> mutationCancel_;

    // The site's attachment settings (GET /rest/api/3/attachment/meta), read on the first upload to a site and
    // kept while uploads target that site; a transport failure leaves it unread so the next upload asks again.
    // `attachmentMetaSite_` is the normalized base URL the settings were read from: an upload to any other site
    // reads again. Guarded by attachmentMetaMutex_.
    std::mutex attachmentMetaMutex_;
    std::string attachmentMetaSite_;
    bool attachmentMetaRead_ = false;
    bool attachmentsEnabled_ = true;
    std::uint64_t attachmentSiteLimitBytes_ = 0;
    /// The effective per-file upload cap in bytes; false with `outError` when the site turned attachments off.
    bool ResolveAttachmentUploadCap(const TrackerConfig& cfg, std::uint64_t& outCapBytes, std::string& outError);

    // UpdateIssueFields sub-paths — split to keep the public orchestrator within size caps.
    // `outClassified` (if non-null) receives the TrackerError kind classified at each failure site:
    // guarded HTTP-status for the HTTP branches, Parse for unreadable responses, InvalidRequest for
    // local validation — so IsRetryable() consumers keep transport-ness.
    bool UpdateIssueFieldsViaTransition(const std::string& issueId, const nlohmann::json& statusValue,
                                        const std::string& base, const cpr::Header& headers, const std::string& auditOp,
                                        std::string& outError, const std::function<bool()>& cancelled,
                                        TrackerError* outClassified = nullptr);
    bool UpdateIssueFieldsViaPut(const std::string& issueId, const nlohmann::json& fieldsAudited,
                                 const std::string& base, const cpr::Header& headers, const std::string& auditOp,
                                 std::string& outError, const std::function<bool()>& cancelled,
                                 TrackerError* outClassified = nullptr);
};

#endif
