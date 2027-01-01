#ifndef SMATCHET_LINEAR_CLIENT_H
#define SMATCHET_LINEAR_CLIENT_H

#include "ITrackerActivity.h"
#include "ITrackerBackend.h"
#include "ITrackerCollaboration.h"
#include "ITrackerConnectivity.h"
#include "ITrackerFieldCatalog.h"
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"
#include "Tracker/ActivityCancelCounter.h"
#include "LinearClientHelpers.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace smatchet {
namespace named_view {
struct NamedIssueRead;
struct NamedView;
} // namespace named_view
} // namespace smatchet

// LinearClient — fourth tracker backend (docs/plans/linear-tracker-backend.md).
// Linear's API is GraphQL at https://api.linear.app/graphql (POST only); personal
// API keys authenticate via a raw Authorization header (no "Bearer").
// Lifecycle mirrors GitHubClient: factory-owned `unique_ptr<LinearClient>` per
// `Create("linear")`. The ctor snapshots baseUrl + apiKey, but every request
// re-resolves credentials from the live TrackerConfig (issue #979) so a key
// entered/rotated in Preferences takes effect without recreating the client.
// Slice 3 wires the mutation surface: issueUpdate/issueCreate/commentCreate are
// live (LinearIssueMutation.cpp).

// SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
class LinearClient : public ITrackerBackend,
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
    ITrackerCollaboration* Collaboration() override; // comments: post and read
    ITrackerActivity* Activity() override;
    /// A client tied to no team: it uses whatever configuration each request is given.
    LinearClient(const std::string& baseUrl, const std::string& apiKey);
    /// A client of the team `cfg` names. While the configuration names another one, its reads by key and its writes
    /// are refused unsent with a Transport error, so a queued one waits instead of landing in the other team.
    explicit LinearClient(const TrackerConfig& cfg);
    ~LinearClient() override = default;

    // === ITrackerConnectivity ===
    std::string GetTrackerType() const override; // "Linear"
    TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& cfg) override;
    std::string ExtractProjectFromQuery(const std::string& query) const override;
    ProjectListResult ListProjectsTyped() override; // Linear teams

    // === ITrackerIssueReader ===
    std::vector<CachedTicket> FetchIssues(bool* outFullSyncCompleted, const TrackerConfig* configOverride,
                                          const ViewsStore* viewsOverride, std::string* outFetchError,
                                          std::string* outWarning,
                                          TrackerError* outFetchErrorStructured = nullptr) override;
    TrackerIssueFetchSummary FetchIssuesStreamed(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                 const TrackerConfig* configOverride = nullptr,
                                                 const ViewsStore* viewsOverride = nullptr) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& cfg,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& views) override;
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesForKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                  const ViewsStore& views, const CancelCallback& shouldCancel) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError>
    FetchChildrenOfKeysReportingTruncation(const TrackerConfig& cfg, const std::vector<std::string>& parentKeys,
                                           const ViewsStore& views, const CancelCallback& shouldCancel,
                                           bool& truncated) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesChangedSince(const TrackerConfig& cfg, const ViewsStore& views, std::chrono::seconds window,
                            const std::vector<std::string>& salientFields) override;
    Result<std::vector<std::string>, TrackerError> FetchIssueKeysForView(const TrackerConfig& cfg,
                                                                         const ViewsStore& views) override;
    /// False only for an issue in Linear's trash; an issue Linear does not show is an Err, which keeps its cached row.
    Result<bool, TrackerError> ProbeIssueExists(const TrackerConfig& cfg, const std::string& issueKey) override;
    Result<std::vector<TrackerFieldChange>, TrackerError>
    FetchIssueFieldChanges(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                           const CancelCallback& shouldCancel) override;
    std::string ResolveDisplayValue(const std::string& fieldId, const TrackerField* field,
                                    const std::string& value) const override;
    std::string BuildBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const override;
    std::string BuildIssueKeyQuery(const std::string& issueKey) const override;

    // === ITrackerFieldCatalog ===
    Result<TrackerFieldCatalogResult, TrackerError> FetchFieldCatalog(const TrackerConfig& cfg,
                                                                      const std::string& projectKey) override;
    // Linear has no per-issue editmeta/permission API: a fixed answer, without a request.
    Result<std::unordered_map<std::string, bool>, TrackerError>
    FetchIssueEditMeta(const TrackerConfig& cfg, const std::string& issueKeyOrId) override;

    // === ITrackerIssueMutations (slice 3: issueUpdate / issueCreate — LinearIssueMutation.cpp) ===
    TrackerError UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<nlohmann::json, TrackerError> BuildFieldPayload(const TrackerField& field,
                                                           const std::vector<std::string>& values) override;
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    Result<nlohmann::json, TrackerError> BuildCreatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& catalog) override;
    /// Every value the draft sets, the status included; what Linear cannot edit is refused, not dropped.
    Result<nlohmann::json, TrackerError> BuildUpdatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& catalog) override;
    Result<std::string, TrackerError> CreateIssue(const nlohmann::json& fields) override;
    // One value for many issues with issueBatchUpdate (LinearIssueBatchMutation.cpp).
    TrackerBulkLimits BulkFieldEditLimits(const TrackerField& field,
                                          const std::vector<std::string>& values) const override;
    std::vector<TrackerBulkRowResult> BulkUpdateField(const TrackerField& field, const std::vector<std::string>& values,
                                                      const nlohmann::json& payload,
                                                      const std::vector<std::string>& issueIds,
                                                      const std::function<bool()>& shouldStop) override;

    // === ITrackerActivity overrides (LinearActivityFeed.cpp) ===
    // SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
    /// Read from the issues of the configured team; `projectScope` is ignored. `accountId` has to be the person's id: a
    /// name alone is refused, since it could match nobody or somebody else.
    Result<std::vector<TrackerActivityEntry>, TrackerError>
    FetchUserActivity(const TrackerConfig& cfg, const std::string& accountId, const std::string& dayFrom,
                      const std::string& dayTo, const std::string& projectScope, TrackerActivityProgress& progress,
                      const ActivityCancelled& cancelled = nullptr) override;
    /// The person's teams, as "Name (KEY)".
    Result<std::vector<std::string>, TrackerError>
    FetchUserGroupNames(const TrackerConfig& cfg, const std::string& accountId,
                        const ActivityCancelled& cancelled = nullptr) override;
    Result<std::vector<TrackerUser>, TrackerError>
    FetchGroupMembers(const TrackerConfig& cfg, const std::string& groupName,
                      const ActivityCancelled& cancelled = nullptr) override;
    void ClearUserActivity() override;

    // === ITrackerCollaboration overrides (slice 3: commentCreate) ===
    TrackerError AddIssueCommentPlain(const TrackerConfig& cfg, const std::string& issueKey,
                                      const std::string& plainText) override;
    Result<std::vector<TrackerIssueComment>, TrackerError> FetchIssueComments(const std::string& issueKey) override;
    /// The people of the workspace who can be assigned and mentioned, by full name, display name or the start of their
    /// email. Defined in LinearPeople.cpp, with the mention helpers below.
    Result<std::vector<TrackerUser>, TrackerError> SearchUsersByQuery(const TrackerConfig& cfg,
                                                                      const std::string& query) override;
    /// A mention token is sent as the person's profile address, which Linear makes a mention of.
    bool SupportsMentions() const override { return true; }
    /// Subscribes the owner of the API key. Watching twice changes nothing.
    TrackerError AddIssueWatcher(const TrackerConfig& cfg, const std::string& issueKey) override;
    bool SupportsWatch() const override { return true; }
    Result<std::vector<TrackerUser>, TrackerError> FetchIssueWatchers(const TrackerConfig& cfg,
                                                                      const std::string& issueKey) override;

  private:
    /// Issue #979 — resolve apiUrl + apiKey for one request. `configOverride`
    /// non-null → the live cfg key is authoritative (empty = user cleared it);
    /// null → reads the settled on-disk config. Const because read paths call it;
    /// the rotation-visibility log counter is mutable + atomic.
    smatchet::linear::LinearRequestAuth ResolveAuth(const TrackerConfig* configOverride) const;

    /// ResolveAuth for a request that belongs to this client's team: refused (RequestNotSent) when `cfg` names another
    /// one, and an Auth error without an API key.
    Result<smatchet::linear::LinearRequestAuth, TrackerError> SiteAuth(const TrackerConfig& cfg) const;

    /// The issues of a view that names them, or the refusal of a view of another place. `view` is not NotNamed;
    /// `auth` is the SiteAuth of `cfg`.
    static Result<smatchet::named_view::NamedIssueRead, TrackerError>
    ReadNamedIssues(const smatchet::linear::LinearRequestAuth& auth, const TrackerConfig& cfg,
                    const smatchet::named_view::NamedView& view, const CancelCallback& shouldCancel);

    /// The UUID of the team named by `teamKeyOrId`: the configured team for its own key, its id or an empty name,
    /// without a request when its UUID is configured; any other team is looked up. Worker threads only.
    Result<std::string, TrackerError> ResolveTeamId(const smatchet::linear::LinearRequestAuth& auth,
                                                    const TrackerConfig& cfg, const std::string& teamKeyOrId) const;

    using ProfileAddresses = std::unordered_map<std::string, std::string>; // account id -> profile address
    void RememberProfileAddresses(const ProfileAddresses& addresses);
    /// `markdown` with the mention tokens of people seen in this session as profile addresses, for showing. Makes no
    /// request.
    std::string WithKnownMentions(const std::string& markdown) const;
    /// `markdown` as Linear takes it. The mentioned people are looked up in one request, and whoever Linear does not
    /// know becomes a plain name. An Err has RequestNotSent: the write the text is for was not sent. Worker threads
    /// only.
    Result<std::string, TrackerError> MentionsForSending(const smatchet::linear::LinearRequestAuth& auth,
                                                         const std::string& markdown);
    /// MentionsForSending for the `description` of an issue input, if it has one.
    TrackerError PutMentionsIn(const smatchet::linear::LinearRequestAuth& auth, nlohmann::json& issueInput);

    std::string baseUrl_; // ctor snapshot fallback for the API URL only (#979)
    std::string apiKey_;  // ctor snapshot: for the log (#979), and whose site a client without a team is of
    // The team this client belongs to, as a cache key and as configured then; empty when tied to none.
    std::string siteKey_;
    std::string teamId_;
    std::string teamKey_;
    mutable std::atomic<std::size_t> lastLoggedKeyBytes_;
    // Only for showing a text just sent. Workers write it, the UI thread reads it.
    mutable std::mutex profileAddressesMutex_;
    ProfileAddresses profileAddresses_;
    smatchet::tracker::ActivityCancelCounter activityCancels_; // ends the running FetchUserActivity
};

#endif // SMATCHET_LINEAR_CLIENT_H
