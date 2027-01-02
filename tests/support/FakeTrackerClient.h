#ifndef SMATCHET_TESTS_FAKE_TRACKER_CLIENT_H
#define SMATCHET_TESTS_FAKE_TRACKER_CLIENT_H

// FakeTrackerClient — scripted in-memory implementation of ITrackerBackend for the doctest rig.
// No HTTP, no SQLite, no threads — every method either:
//   * returns a pre-scripted response (`OnCreateIssue(...).ReturnKey("ABC-1")`), or
//   * fails with a pre-scripted error (`OnUpdateIssueFields(...).Fail("Server error 500")`), or
//   * falls back to a sensible default (empty result, success without side-effects).
//
// Every call is recorded so tests can assert "PUT called once with this payload" without
// needing a separate spy layer.
//
// AttachNetwork(&GlobalFakeNetwork()) makes every network-shaped call fail like a real outage
// while the switch is down.
//
// The class lives in tests/support/ and is header-only so test TUs can include it without
// CMake glue beyond `target_include_directories(... tests/support)`.

#include "FakeNetworkSwitch.h"
#include "ITrackerActivity.h"
#include "ITrackerBackend.h"
#include "IssueDraft.h"
#include "ITrackerCollaboration.h"
#include "ITrackerConnectivity.h"
#include "ITrackerFieldCatalog.h"
#include "ConfigManager.h" // ViewsStore (FetchIssues records the active view id)
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"
#include "SmatchetResult.h"
#include "Tracker/ParentHierarchyPure.h" // ParentKeyOf — FetchChildrenOfKeys filters by it
#include "RequestedDomainLog.h"          // every call records the domain it was made against

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace smatchet_tests {

/// One scripted result for an arbitrary call. Either succeeds with `Value` or fails by
/// setting `Error` (non-empty). Number-keyed (status_code) ignored for the high-level
/// ITrackerBackend surface — used only by call recordings to drive richer tests.
struct ScriptedReply {
    bool Ok = true;
    std::string Error;
    /// Structured kind for the failure (N12 item 13b). Kind None keeps the fake's historical
    /// InvalidRequest wrap so untouched suites see identical behaviour.
    TrackerError StructuredError;
    /// For BuildXPayload / FetchFieldCatalog / etc — the JSON payload returned.
    nlohmann::json Payload = nlohmann::json::object();
    /// For CreateIssue — the issue key to return on success (empty when Ok=false).
    std::string IssueKey;
};

struct ScriptedFetchResult {
    std::vector<CachedTicket> Tickets;
    bool FullSyncCompleted = true;
    std::string FetchError;
    // Structured twin — script realistic kinds so structured-classification consumers are
    // testable (retire-transport-error-text item 12). Kind None = unclassified legacy path.
    TrackerError FetchErrorStructured;
    std::string Warning;
};

struct CreateIssueCall {
    nlohmann::json Fields;
};

struct UpdateIssueFieldsCall {
    std::string IssueId;
    nlohmann::json Fields;
};

struct AddIssueToSprintCall {
    std::string IssueKey;
    std::string SprintId;
};

struct AttachFilesCall {
    std::string IssueKey;
    std::vector<std::string> Paths;
};

struct UploadAttachmentCall {
    std::string IssueKey;
    std::string Path;
};

struct UpdateFieldCall {
    std::string IssueId;
    std::string FieldId;
    std::vector<std::string> Values;
};

class FakeTrackerClient : public ITrackerBackend,
                          public ITrackerIssueReader,
                          public ITrackerConnectivity,
                          public ITrackerIssueMutations,
                          public ITrackerFieldCatalog,
                          public ITrackerCollaboration,
                          public ITrackerActivity {
  public:
    FakeTrackerClient() = default;
    explicit FakeTrackerClient(std::string trackerType) : trackerType_(std::move(trackerType)) {}

    // --- ITrackerBackend accessors -----------------------------------------------------------
    ITrackerIssueReader& Reader() override { return *this; }
    ITrackerConnectivity& Connectivity() override { return *this; }
    // EditMetaCacheService (#975 / AppController-decomp Phase 1) reaches the editmeta + per-project
    // component surface through backend->FieldCatalog(). The fake implements ITrackerFieldCatalog
    // itself, so hand back `this`; FetchIssueEditMeta / FetchProjectComponents below are scriptable.
    ITrackerFieldCatalog* FieldCatalog() override { return this; }
    ITrackerIssueMutations* Mutations() override { return this; }
    ITrackerCollaboration* Collaboration() override { return collaborationEnabled_ ? this : nullptr; }
    ITrackerActivity* Activity() override { return activityEnabled_ ? this : nullptr; }

    // --- Network switch (Quality Pillar 6 offline-first harness) --------------------------------
    void AttachNetwork(FakeNetworkSwitch* net) { network_ = net; }
    void EnableCollaboration(bool on) { collaborationEnabled_ = on; }
    void EnableActivity(bool on) { activityEnabled_ = on; }

    // --- Capability interface surface --------------------------------------------------------

    std::string GetTrackerType() const override { return trackerType_; }

    /// What RequestedDomainLog gets for a call made with `cfg`.
    virtual std::string AskedServer(const TrackerConfig& cfg) const { return cfg.Domain; }

    // --- Private helper for network gating ---
    bool NetworkDown(bool countCall = true) const {
        if (network_ != nullptr && network_->IsDown()) {
            if (countCall) {
                network_->NoteCallWhileDown();
            }
            return true;
        }
        return false;
    }

    TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& cfg) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown(false)) {
            return TrackerReachabilityProbeResult{network_->Mode() == FakeNetworkMode::ServiceUnavailable
                                                      ? TrackerReachabilityProbeKind::ServiceUnavailable
                                                      : TrackerReachabilityProbeKind::TransportDown,
                                                  "fake network down"};
        }
        ++probeReachabilityCalls_;
        return reachabilityResult_;
    }

    // Project listing: SetProjects scripts the list, SetListProjectsError a failure; unscripted it is Ok
    // and empty, like the interface default. Down-gated like every network call.
    ProjectListResult ListProjectsTyped() override {
        if (NetworkDown()) {
            return ProjectListResult::Err(network_->MakeError());
        }
        ++listProjectsCalls_;
        if (!listProjectsError_.IsOk()) {
            return ProjectListResult::Err(listProjectsError_);
        }
        return ProjectListResult::Ok(projects_);
    }

    std::vector<CachedTicket> FetchIssues(bool* outFullSyncCompleted = nullptr,
                                          const TrackerConfig* configOverride = nullptr,
                                          const ViewsStore* viewsOverride = nullptr,
                                          std::string* outFetchError = nullptr, std::string* outWarning = nullptr,
                                          TrackerError* outFetchErrorStructured = nullptr) override {
        if (configOverride != nullptr) {
            RequestedDomainLog::Record(AskedServer(*configOverride));
        }
        {
            std::lock_guard<std::mutex> lock(fetchIssuesLastRequestMutex_);
            fetchIssuesLastActiveViewId_ = viewsOverride != nullptr ? viewsOverride->ActiveViewId : std::string();
        }
        if (NetworkDown()) {
            TrackerError e = network_->MakeError();
            if (outFullSyncCompleted)
                *outFullSyncCompleted = false;
            if (outFetchError)
                *outFetchError = e.Detail;
            if (outFetchErrorStructured)
                *outFetchErrorStructured = e;
            if (outWarning)
                *outWarning = "";
            return {};
        }
        ++fetchIssuesCalls_;
        if (fetchIssuesThrows_) {
            throw std::runtime_error("scripted fetch throw");
        }
        if (!fetchQueue_.empty()) {
            ScriptedFetchResult r = std::move(fetchQueue_.front());
            fetchQueue_.pop_front();
            if (outFullSyncCompleted)
                *outFullSyncCompleted = r.FullSyncCompleted;
            if (outFetchError)
                *outFetchError = r.FetchError;
            if (outFetchErrorStructured)
                *outFetchErrorStructured = r.FetchErrorStructured;
            if (outWarning)
                *outWarning = r.Warning;
            return std::move(r.Tickets);
        }
        if (outFullSyncCompleted)
            *outFullSyncCompleted = fetchFullSyncCompleted_;
        if (outFetchError)
            *outFetchError = fetchError_;
        if (outFetchErrorStructured)
            *outFetchErrorStructured = fetchErrorStructured_;
        if (outWarning)
            *outWarning = fetchWarning_;
        return fetchTickets_;
    }

    /// Default: the base adapter over FetchIssues. With SetSlowStreamedPages armed, models a paged
    /// fetch whose every page is an in-flight request that ignores cancellation (a real HTTP call
    /// runs to completion or timeout); `shouldCancel` is only consulted BETWEEN pages, exactly
    /// like the Jira / GitHub pagination loops. Returns a partial (non-full) summary.
    TrackerIssueFetchSummary FetchIssuesStreamed(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                 const TrackerConfig* configOverride = nullptr,
                                                 const ViewsStore* viewsOverride = nullptr) override {
        if (slowStreamedPageCount_ <= 0) {
            return ITrackerIssueReader::FetchIssuesStreamed(onBatch, shouldCancel, configOverride, viewsOverride);
        }
        if (configOverride != nullptr) {
            RequestedDomainLog::Record(AskedServer(*configOverride));
        }
        TrackerIssueFetchSummary summary;
        for (int page = 0; page < slowStreamedPageCount_; ++page) {
            ++slowStreamedPagesStarted_;
            if (slowPageStartedCounter_) {
                ++*slowPageStartedCounter_;
            }
            std::this_thread::sleep_for(slowStreamedPageDelay_);
            if (shouldCancel && shouldCancel()) {
                break;
            }
        }
        return summary;
    }

    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& cfg,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& /*views*/) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<std::vector<CachedTicket>, TrackerError>::Err(network_->MakeError());
        }
        ++fetchIssuesForKeysCalls_;
        if (OnRereadBySync) {
            OnRereadBySync();
        }
        fetchIssuesForKeysLastKeys_ = issueKeys;
        if (OnFetchIssuesForKeys) {
            OnFetchIssuesForKeys();
        }
        {
            std::lock_guard<std::mutex> lock(fetchIssuesForKeysByKeyMutex_);
            for (const std::string& key : issueKeys) {
                ++fetchIssuesForKeysByKey_[key];
            }
        }
        if (std::find_first_of(issueKeys.begin(), issueKeys.end(), fetchIssuesForKeysRefusedKeys_.begin(),
                               fetchIssuesForKeysRefusedKeys_.end()) != issueKeys.end()) {
            // Jira's shape: one key it cannot see rejects the whole `key in (...)` batch.
            return Result<std::vector<CachedTicket>, TrackerError>::Err(
                TrackerErrorInvalidRequest("refused key in batch", 400));
        }
        if (!fetchIssuesForKeysOk_) {
            // A scripted structured error wins; the legacy string setter keeps its historical
            // InvalidRequest shape so untouched suites see identical behaviour.
            if (!fetchIssuesForKeysStructuredError_.IsOk()) {
                return Result<std::vector<CachedTicket>, TrackerError>::Err(fetchIssuesForKeysStructuredError_);
            }
            return Result<std::vector<CachedTicket>, TrackerError>::Err(
                TrackerErrorInvalidRequest(fetchIssuesForKeysError_));
        }
        // Filter the scripted ticket set down to the requested keys, like a real backend would.
        // This lets one SetFetchIssuesForKeysResult() call script a whole multi-hop ancestor
        // chain (e.g. epic + story + task) and have each hop's request come back with only the
        // tickets it actually asked for, instead of the full scripted set every time.
        std::vector<CachedTicket> matched;
        for (const CachedTicket& ticket : fetchIssuesForKeysTickets_) {
            if (std::find(issueKeys.begin(), issueKeys.end(), ticket.id) != issueKeys.end()) {
                matched.push_back(ticket);
            }
        }
        return Result<std::vector<CachedTicket>, TrackerError>::Ok(std::move(matched));
    }

    Result<std::vector<CachedTicket>, TrackerError> FetchChildrenOfKeys(const TrackerConfig& cfg,
                                                                        const std::vector<std::string>& parentKeys,
                                                                        const ViewsStore& /*views*/) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<std::vector<CachedTicket>, TrackerError>::Err(network_->MakeError());
        }
        ++fetchChildrenOfKeysCalls_;
        fetchChildrenOfKeysLastParentKeys_ = parentKeys;
        if (!fetchChildrenOfKeysOk_) {
            if (!fetchChildrenOfKeysStructuredError_.IsOk()) {
                return Result<std::vector<CachedTicket>, TrackerError>::Err(fetchChildrenOfKeysStructuredError_);
            }
            return Result<std::vector<CachedTicket>, TrackerError>::Err(
                TrackerErrorInvalidRequest(fetchChildrenOfKeysError_));
        }
        // Filter the scripted ticket set down to tickets whose OWN parent is one of the
        // requested keys — the downward mirror of FetchIssuesForKeys' by-id filter, so one
        // SetFetchChildrenOfKeysResult() call can script a whole descendant tree (epic + story +
        // task + subtask) and have each hop's request come back with only that hop's children.
        std::vector<CachedTicket> matched;
        for (const CachedTicket& ticket : fetchChildrenOfKeysTickets_) {
            const std::string parentKey = ParentHierarchyPure::ParentKeyOf(ticket);
            if (!parentKey.empty() && std::find(parentKeys.begin(), parentKeys.end(), parentKey) != parentKeys.end()) {
                matched.push_back(ticket);
            }
        }
        return Result<std::vector<CachedTicket>, TrackerError>::Ok(std::move(matched));
    }

    // --- delta-sync roster (scripted) --------------------------------------------------------
    bool SupportsVersionedRoster() const override { return rosterSupported_; }
    Result<TrackerRoster, TrackerError> FetchViewRoster(const TrackerConfig& cfg, const ViewsStore& /*views*/,
                                                        const CancelCallback& shouldCancel) override {
        lastRosterCancel_ = shouldCancel;
        RequestedDomainLog::Record(AskedServer(cfg));
        ++fetchRosterCalls_;
        if (onRoster_) {
            onRoster_(); // lets a test cancel the sync "while the roster request is in flight"
        }
        if (!rosterError_.IsOk()) {
            return Result<TrackerRoster, TrackerError>::Err(rosterError_);
        }
        return Result<TrackerRoster, TrackerError>::Ok(roster_);
    }
    // Hierarchy rosters are derived from the scripted keyed / children tickets (key + their `updated`), so one
    // script drives both the roster and the body download the delta walk chooses between.
    Result<TrackerRoster, TrackerError> FetchRosterForKeys(const TrackerConfig& cfg,
                                                           const std::vector<std::string>& keys,
                                                           const CancelCallback& /*shouldCancel*/) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        ++fetchRosterForKeysCalls_;
        if (!hierarchyRosterError_.IsOk()) {
            return Result<TrackerRoster, TrackerError>::Err(hierarchyRosterError_);
        }
        TrackerRoster roster;
        roster.Complete = true;
        for (const CachedTicket& t : fetchIssuesForKeysTickets_) {
            if (std::find(keys.begin(), keys.end(), t.id) != keys.end()) {
                TrackerRosterEntry e;
                e.Key = t.id;
                e.Updated = t.GetFieldValue("updated");
                roster.Entries.push_back(e);
            }
        }
        return Result<TrackerRoster, TrackerError>::Ok(roster);
    }
    Result<TrackerRoster, TrackerError> FetchChildRosterOfKeys(const TrackerConfig& cfg,
                                                               const std::vector<std::string>& parentKeys,
                                                               const CancelCallback& /*shouldCancel*/) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        ++fetchChildRosterCalls_;
        if (!hierarchyRosterError_.IsOk()) {
            return Result<TrackerRoster, TrackerError>::Err(hierarchyRosterError_);
        }
        TrackerRoster roster;
        roster.Complete = true;
        for (const CachedTicket& t : fetchChildrenOfKeysTickets_) {
            const std::string parentKey = ParentHierarchyPure::ParentKeyOf(t);
            if (!parentKey.empty() && std::find(parentKeys.begin(), parentKeys.end(), parentKey) != parentKeys.end()) {
                TrackerRosterEntry e;
                e.Key = t.id;
                e.Updated = t.GetFieldValue("updated");
                roster.Entries.push_back(e);
            }
        }
        return Result<TrackerRoster, TrackerError>::Ok(roster);
    }
    void SetHierarchyRosterError(TrackerError error) { hierarchyRosterError_ = std::move(error); }
    std::size_t FetchRosterForKeysCallCount() const { return fetchRosterForKeysCalls_; }
    std::size_t FetchChildRosterCallCount() const { return fetchChildRosterCalls_; }
    void SetRosterSupported(bool supported) { rosterSupported_ = supported; }
    void SetRoster(TrackerRoster roster) {
        roster_ = std::move(roster);
        rosterError_ = TrackerError::Ok();
    }
    void SetRosterError(TrackerError error) { rosterError_ = std::move(error); }
    void SetOnRoster(std::function<void()> hook) { onRoster_ = std::move(hook); }
    /// What the last FetchViewRoster call was given to stop it.
    const CancelCallback& LastRosterCancel() const { return lastRosterCancel_; }
    std::size_t FetchRosterCallCount() const { return fetchRosterCalls_; }

    /// Cancellable twins: forward to the plain call, then let a test hook run (typically to cancel the
    /// sync "mid-request") and record whether the token the service handed in reports cancelled.
    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesForKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                  const ViewsStore& views, const CancelCallback& shouldCancel) override {
        ++fetchIssuesForKeysCancellableCalls_;
        Result<std::vector<CachedTicket>, TrackerError> result = FetchIssuesForKeys(cfg, issueKeys, views);
        if (onKeyedFetch_) {
            onKeyedFetch_();
        }
        keyedFetchTokenReportedCancelled_ = shouldCancel && shouldCancel();
        if (onKeyedTokenSampled_) {
            onKeyedTokenSampled_(keyedFetchTokenReportedCancelled_);
        }
        return result;
    }
    Result<std::vector<CachedTicket>, TrackerError>
    FetchChildrenOfKeysReportingTruncation(const TrackerConfig& cfg, const std::vector<std::string>& parentKeys,
                                           const ViewsStore& views, const CancelCallback& shouldCancel,
                                           bool& truncated) override {
        Result<std::vector<CachedTicket>, TrackerError> result =
            FetchChildrenOfKeysCancellable(cfg, parentKeys, views, shouldCancel);
        truncated = fetchChildrenTruncated_;
        return result;
    }
    Result<std::vector<CachedTicket>, TrackerError>
    FetchChildrenOfKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& parentKeys,
                                   const ViewsStore& views, const CancelCallback& shouldCancel) override {
        ++fetchChildrenOfKeysCancellableCalls_;
        Result<std::vector<CachedTicket>, TrackerError> result = FetchChildrenOfKeys(cfg, parentKeys, views);
        if (onKeyedFetch_) {
            onKeyedFetch_();
        }
        keyedFetchTokenReportedCancelled_ = shouldCancel && shouldCancel();
        if (onKeyedTokenSampled_) {
            onKeyedTokenSampled_(keyedFetchTokenReportedCancelled_);
        }
        return result;
    }

    TrackerError UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) override {
        if (NetworkDown()) {
            return network_->MakeError();
        }
        UpdateIssueFieldsCall call;
        call.IssueId = issueId;
        call.Fields = fields;
        updateIssueFieldsCalls_.push_back(std::move(call));
        if (onUpdateIssueFields_) {
            onUpdateIssueFields_();
        }
        std::shared_future<void> hold;
        {
            std::lock_guard<std::mutex> lock(updateIssueFieldsHoldMutex_);
            hold = updateIssueFieldsHold_;
        }
        if (hold.valid()) {
            // On the edit worker: keeps the edit in flight until the test releases it. Bounded, so a test that
            // fails before its release reports that failure and does not hang the teardown join.
            hold.wait_for(std::chrono::seconds(30));
        }
        const ScriptedReply reply = NextOrDefault(updateIssueFieldsQueue_, defaultUpdateIssueFields_);
        if (!reply.Ok) {
            if (!reply.StructuredError.IsOk()) {
                return reply.StructuredError;
            }
            return TrackerErrorInvalidRequest(reply.Error);
        }
        return TrackerError::Ok();
    }

    TrackerError UpdateField(const std::string& issueId, const TrackerField& field,
                             const std::vector<std::string>& values) override {
        if (NetworkDown()) {
            return network_->MakeError();
        }
        UpdateFieldCall call;
        call.IssueId = issueId;
        call.FieldId = field.Id;
        call.Values = values;
        updateFieldCalls_.push_back(std::move(call));
        const ScriptedReply reply = NextOrDefault(updateFieldQueue_, defaultUpdateField_);
        if (!reply.Ok) {
            return TrackerErrorInvalidRequest(reply.Error);
        }
        return TrackerError::Ok();
    }

    Result<nlohmann::json, TrackerError> BuildFieldPayload(const TrackerField& /*field*/,
                                                           const std::vector<std::string>& values) override {
        ++buildFieldPayloadCalls_;
        if (!buildFieldPayloadOk_) {
            return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(buildFieldPayloadError_));
        }
        // Default: stuff values as an array under "values" — tests rarely care about the exact
        // shape here because the production ITrackerBackend impls own the wire format.
        nlohmann::json arr = nlohmann::json::array();
        std::copy(values.begin(), values.end(), std::back_inserter(arr));
        return Result<nlohmann::json, TrackerError>::Ok(nlohmann::json{{"values", std::move(arr)}});
    }

    TrackerBulkLimits BulkLimits; ///< what BulkFieldEditLimits answers; default: no bulk requests
    /// Answers BulkUpdateField. Unset: every issue is Applied.
    std::function<std::vector<TrackerBulkRowResult>(const std::vector<std::string>&, const std::function<bool()>&)>
        OnBulkUpdate;
    std::vector<std::vector<std::string>> BulkUpdateCalls; ///< the issue ids of each BulkUpdateField call

    TrackerBulkLimits BulkFieldEditLimits(const TrackerField& /*field*/,
                                          const std::vector<std::string>& /*values*/) const override {
        return BulkLimits;
    }
    std::vector<TrackerBulkRowResult> BulkUpdateField(const TrackerField& /*field*/,
                                                      const std::vector<std::string>& /*values*/,
                                                      const nlohmann::json& /*payload*/,
                                                      const std::vector<std::string>& issueIds,
                                                      const std::function<bool()>& shouldStop) override {
        BulkUpdateCalls.push_back(issueIds);
        return OnBulkUpdate ? OnBulkUpdate(issueIds, shouldStop)
                            : MakeTrackerBulkRows(issueIds, TrackerBulkRowState::Applied, TrackerError::Ok());
    }

    /// Default true: this fake stands in for Jira unless a test says otherwise.
    bool RequiresIssueType() const override { return requiresIssueType_; }
    bool ReplacesAllAssignees() const override { return replacesAllAssignees_; }

    Result<nlohmann::json, TrackerError> BuildCreatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& /*catalog*/) override {
        ++buildCreatePayloadCalls_;
        lastCreateFieldValues_ = draft.FieldValues;
        lastCreateParentKey_ = draft.ParentKey;
        if (!buildCreatePayloadOk_) {
            return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(buildCreatePayloadError_));
        }
        return Result<nlohmann::json, TrackerError>::Ok(buildCreatePayloadResult_);
    }

    Result<nlohmann::json, TrackerError> BuildUpdatePayload(const IssueDraft& /*draft*/,
                                                            const std::vector<TrackerField>& /*catalog*/) override {
        ++buildUpdatePayloadCalls_;
        if (!buildUpdatePayloadOk_) {
            return Result<nlohmann::json, TrackerError>::Err(TrackerErrorInvalidRequest(buildUpdatePayloadError_));
        }
        return Result<nlohmann::json, TrackerError>::Ok(buildUpdatePayloadResult_);
    }

    std::string ResolveDisplayValue(const std::string& /*fieldId*/, const TrackerField* /*field*/,
                                    const std::string& value) const override {
        return resolveDisplay_ ? resolveDisplay_(value) : value;
    }
    /// The form the tracker keeps a written value in. Unset: as written.
    void SetResolveDisplayValue(std::function<std::string(const std::string&)> fn) { resolveDisplay_ = std::move(fn); }

    /// Opt-in browse links (a fixture's "browseUrlBase"): empty keeps the default, a tracker with no link to give.
    void SetBrowseUrlBase(std::string base) { browseUrlBase_ = std::move(base); }
    std::string BuildBrowseUrl(const TrackerConfig& /*cfg*/, const std::string& issueKey) const override {
        return browseUrlBase_.empty() ? std::string() : browseUrlBase_ + issueKey;
    }

    /// Opt-in search page for a view query: empty keeps the default, a tracker without one. UI thread only.
    void SetQueryBrowseUrlBase(std::string base) { queryBrowseUrlBase_ = std::move(base); }
    std::string BuildQueryBrowseUrl(const TrackerConfig& /*cfg*/, const std::string& query) const override {
        return queryBrowseUrlBase_.empty() ? std::string() : queryBrowseUrlBase_ + query;
    }

    // --- ITrackerFieldCatalog editmeta + per-project component surface ------------------------
    // Used by EditMetaCacheService (AppController-decomp Phase 1). FetchIssueEditMeta is keyed by
    // issueId with a static fallback; FetchProjectComponents is keyed by projectKey. Both record
    // every call so tests can assert "fetched once" warm-coalescing semantics.

    Result<std::unordered_map<std::string, bool>, TrackerError>
    FetchIssueEditMeta(const TrackerConfig& cfg, const std::string& issueKeyOrId) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<std::unordered_map<std::string, bool>, TrackerError>::Err(network_->MakeError());
        }
        // The scripted answer is read under the lock, then the hook runs with the lock released: the answer is
        // already fixed when the hook interleaves (an Invalidate, a Refresh) with this "in-flight" fetch.
        ScriptedEditMeta answer;
        std::function<void(const std::string&)> hook;
        {
            std::lock_guard<std::mutex> lock(editMetaMutex_);
            ++fetchIssueEditMetaCalls_;
            fetchIssueEditMetaKeys_.push_back(issueKeyOrId);
            const auto perIssue = issueEditMetaByIssue_.find(issueKeyOrId);
            answer = perIssue != issueEditMetaByIssue_.end() ? perIssue->second : issueEditMetaDefault_;
            hook = fetchIssueEditMetaHook_;
        }
        if (hook) {
            hook(issueKeyOrId);
        }
        if (!answer.Ok) {
            return Result<std::unordered_map<std::string, bool>, TrackerError>::Err(
                TrackerErrorInvalidRequest(answer.Error));
        }
        return Result<std::unordered_map<std::string, bool>, TrackerError>::Ok(std::move(answer.FieldCanEdit));
    }

    Result<TrackerProjectComponents, TrackerError> FetchProjectComponents(const TrackerConfig& cfg,
                                                                          const std::string& projectKey) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<TrackerProjectComponents, TrackerError>::Err(network_->MakeError());
        }
        ++fetchProjectComponentsCalls_;
        fetchProjectComponentsKeys_.push_back(projectKey);
        const auto it = projectComponentsByKey_.find(projectKey);
        if (it != projectComponentsByKey_.end()) {
            const ScriptedComponents& s = it->second;
            if (!s.Ok) {
                return Result<TrackerProjectComponents, TrackerError>::Err(TrackerErrorInvalidRequest(s.Error));
            }
            return Result<TrackerProjectComponents, TrackerError>::Ok(s.Value);
        }
        if (!projectComponentsDefaultOk_) {
            return Result<TrackerProjectComponents, TrackerError>::Err(
                TrackerErrorInvalidRequest(projectComponentsDefaultError_));
        }
        return Result<TrackerProjectComponents, TrackerError>::Err(
            TrackerErrorInvalidRequest("no scripted components for project"));
    }

    // --- ITrackerFieldCatalog label list --------------------------------------------------------
    Result<std::vector<std::string>, TrackerError> FetchLabels(const TrackerConfig& cfg,
                                                               const std::string& projectKey) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<std::vector<std::string>, TrackerError>::Err(network_->MakeError());
        }
        std::lock_guard<std::mutex> lock(labelListMutex_);
        fetchLabelsKeys_.push_back(projectKey);
        if (!labelListError_.empty()) {
            return Result<std::vector<std::string>, TrackerError>::Err(TrackerErrorTransport(labelListError_));
        }
        return Result<std::vector<std::string>, TrackerError>::Ok(labelList_);
    }
    bool SupportsLabelList() const override { return labelListSupported_; }
    bool LabelListIsPerProject() const override { return labelListPerProject_; }
    /// Makes this tracker one with a label list; `perProject` as LabelListIsPerProject.
    void SetLabelList(std::vector<std::string> labels, bool perProject) {
        std::lock_guard<std::mutex> lock(labelListMutex_);
        labelListSupported_ = true;
        labelListPerProject_ = perProject;
        labelList_ = std::move(labels);
        labelListError_.clear();
    }
    /// Back to a tracker without a label list.
    void ClearLabelList() {
        std::lock_guard<std::mutex> lock(labelListMutex_);
        labelListSupported_ = false;
        labelListError_.clear();
    }
    void SetLabelListError(const std::string& error) {
        std::lock_guard<std::mutex> lock(labelListMutex_);
        labelListError_ = error;
    }
    std::vector<std::string> FetchLabelsKeys() const {
        std::lock_guard<std::mutex> lock(labelListMutex_);
        return fetchLabelsKeys_;
    }

    Result<std::string, TrackerError> CreateIssue(const nlohmann::json& fields) override {
        if (NetworkDown()) {
            return Result<std::string, TrackerError>::Err(network_->MakeError());
        }
        if (OnCreateIssue) {
            OnCreateIssue();
        }
        CreateIssueCall call;
        call.Fields = fields;
        createIssueCalls_.push_back(std::move(call));
        const ScriptedReply reply = NextOrDefault(createIssueQueue_, defaultCreateIssue_);
        if (!reply.Ok) {
            return Result<std::string, TrackerError>::Err(
                reply.StructuredError.IsOk() ? TrackerErrorInvalidRequest(reply.Error) : reply.StructuredError);
        }
        return Result<std::string, TrackerError>::Ok(reply.IssueKey);
    }

    Result<std::vector<std::pair<std::string, std::string>>, TrackerError>
    AttachFilesToIssue(const std::string& issueKey, const std::vector<std::string>& absolutePaths) override {
        if (NetworkDown()) {
            return Result<std::vector<std::pair<std::string, std::string>>, TrackerError>::Err(network_->MakeError());
        }
        AttachFilesCall call;
        call.IssueKey = issueKey;
        call.Paths = absolutePaths;
        attachFilesCalls_.push_back(std::move(call));
        if (!attachFilesOk_) {
            return Result<std::vector<std::pair<std::string, std::string>>, TrackerError>::Err(
                TrackerErrorInvalidRequest(attachFilesError_));
        }
        return Result<std::vector<std::pair<std::string, std::string>>, TrackerError>::Ok(attachFilesFailures_);
    }

    bool SupportsAttachments() const override { return supportsAttachments_; }

    /// Records every upload. A scripted reply (EnqueueUploadAttachmentResult) wins; otherwise the upload
    /// succeeds with the path's base name and on-disk size, and the file joins the issue's attachment list.
    Result<TrackerIssueAttachment, TrackerError> UploadIssueAttachment(const std::string& issueKey,
                                                                       const std::string& absolutePath) override {
        if (NetworkDown()) {
            return Result<TrackerIssueAttachment, TrackerError>::Err(network_->MakeError());
        }
        uploadAttachmentCalls_.push_back(UploadAttachmentCall{issueKey, absolutePath});
        uploadAttachmentCallCount_.fetch_add(1, std::memory_order_release);
        std::shared_future<void> hold;
        {
            std::lock_guard<std::mutex> lock(uploadAttachmentHoldMutex_);
            hold = uploadAttachmentHold_;
        }
        if (hold.valid()) {
            hold.wait(); // on the upload worker: keeps the upload in flight until the test releases it
        }
        TrackerIssueAttachment landed;
        const std::size_t slash = absolutePath.find_last_of("/\\");
        landed.FileName = slash == std::string::npos ? absolutePath : absolutePath.substr(slash + 1);
        std::ifstream sizeProbe(absolutePath, std::ios::binary | std::ios::ate);
        const std::streamoff size = sizeProbe ? static_cast<std::streamoff>(sizeProbe.tellg()) : 0;
        landed.SizeBytes = size > 0 ? static_cast<std::uint64_t>(size) : 0;
        landed.CreatedAtSec = uploadCreatedAtSec_;
        if (!uploadReplies_.empty()) {
            TrackerError scripted = uploadReplies_.front();
            uploadReplies_.pop_front();
            if (!scripted.IsOk()) {
                if (scripted.Kind == TrackerErrorKind::Transport && !scripted.RequestNotSent) {
                    listedAttachments_[issueKey].push_back(landed); // a lost reply: the file may have landed
                }
                return Result<TrackerIssueAttachment, TrackerError>::Err(std::move(scripted));
            }
        }
        landed.Id = std::to_string(++nextAttachmentId_);
        listedAttachments_[issueKey].push_back(landed);
        return Result<TrackerIssueAttachment, TrackerError>::Ok(landed);
    }

    Result<std::vector<TrackerIssueAttachment>, TrackerError>
    ListIssueAttachments(const std::string& issueKey) override {
        if (NetworkDown()) {
            return Result<std::vector<TrackerIssueAttachment>, TrackerError>::Err(network_->MakeError());
        }
        ++listAttachmentsCalls_;
        if (!listReplies_.empty()) {
            TrackerError scripted = listReplies_.front();
            listReplies_.pop_front();
            if (!scripted.IsOk()) {
                return Result<std::vector<TrackerIssueAttachment>, TrackerError>::Err(std::move(scripted));
            }
        }
        const auto it = listedAttachments_.find(issueKey);
        return Result<std::vector<TrackerIssueAttachment>, TrackerError>::Ok(
            it == listedAttachments_.end() ? std::vector<TrackerIssueAttachment>() : it->second);
    }

    TrackerError AddIssueToSprint(const std::string& issueKey, const std::string& sprintId) override {
        if (NetworkDown()) {
            return network_->MakeError();
        }
        AddIssueToSprintCall call;
        call.IssueKey = issueKey;
        call.SprintId = sprintId;
        addIssueToSprintCalls_.push_back(std::move(call));
        const ScriptedReply reply = NextOrDefault(addIssueToSprintQueue_, defaultAddIssueToSprint_);
        if (!reply.Ok) {
            return reply.StructuredError.IsOk() ? TrackerErrorInvalidRequest(reply.Error) : reply.StructuredError;
        }
        return TrackerError::Ok();
    }

    // --- ITrackerCollaboration (comments, worklog, watchers) -----------------------------------

    Result<TrackerFieldCatalogResult, TrackerError> FetchFieldCatalog(const TrackerConfig& cfg,
                                                                      const std::string& /*projectKey*/) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<TrackerFieldCatalogResult, TrackerError>::Err(network_->MakeError());
        }
        ++fetchFieldCatalogCalls_;
        if (fieldCatalogResult_.has_value()) {
            return Result<TrackerFieldCatalogResult, TrackerError>::Ok(fieldCatalogResult_.value());
        }
        return Result<TrackerFieldCatalogResult, TrackerError>::Err(
            TrackerErrorInvalidRequest("FetchFieldCatalog is not supported by this backend."));
    }

    Result<std::vector<TrackerFieldOption>, TrackerError>
    FetchIssueTransitions(const TrackerConfig& cfg, const std::string& issueKeyOrId) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<std::vector<TrackerFieldOption>, TrackerError>::Err(network_->MakeError());
        }
        ++fetchIssueTransitionsCalls_;
        if (issueTransitionsThrows_) {
            throw std::runtime_error("scripted transitions throw");
        }
        const auto it = issueTransitionsByIssueId_.find(issueKeyOrId);
        if (it != issueTransitionsByIssueId_.end()) {
            return Result<std::vector<TrackerFieldOption>, TrackerError>::Ok(it->second);
        }
        if (!issueTransitionsError_.IsOk()) {
            return Result<std::vector<TrackerFieldOption>, TrackerError>::Err(issueTransitionsError_);
        }
        return Result<std::vector<TrackerFieldOption>, TrackerError>::Err(
            TrackerErrorInvalidRequest("FetchIssueTransitions not scripted"));
    }

    bool SupportsIssueTransitions() const override { return supportsIssueTransitions_; }
    bool IssueEditMetaVariesPerIssue(const std::string& /*issueKeyOrId*/) const override {
        return editMetaVariesPerIssue_;
    }

    Result<std::vector<TrackerIssueComment>, TrackerError> FetchIssueComments(const std::string& issueKey) override {
        if (NetworkDown()) {
            return Result<std::vector<TrackerIssueComment>, TrackerError>::Err(network_->MakeError());
        }
        ++fetchIssueCommentsCalls_;
        if (OnRereadBySync) {
            OnRereadBySync();
        }
        if (!issueCommentsError_.IsOk()) {
            return Result<std::vector<TrackerIssueComment>, TrackerError>::Err(issueCommentsError_);
        }
        const auto it = issueCommentsByIssueKey_.find(issueKey);
        if (it != issueCommentsByIssueKey_.end()) {
            return Result<std::vector<TrackerIssueComment>, TrackerError>::Ok(it->second);
        }
        return Result<std::vector<TrackerIssueComment>, TrackerError>::Ok({});
    }

    // Read-only scripted maps below: set before the app starts using the client (the fixture's
    // Configure), then read from worker threads, so they need no lock.
    Result<std::vector<TrackerUser>, TrackerError> FetchIssueWatchers(const TrackerConfig& cfg,
                                                                      const std::string& issueKey) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<std::vector<TrackerUser>, TrackerError>::Err(network_->MakeError());
        }
        const auto it = issueWatchersByIssueKey_.find(issueKey);
        return Result<std::vector<TrackerUser>, TrackerError>::Ok(
            it != issueWatchersByIssueKey_.end() ? it->second : std::vector<TrackerUser>());
    }

    // --- ITrackerActivity (off unless EnableActivity) -------------------------------------------
    Result<std::vector<TrackerActivityEntry>, TrackerError>
    FetchUserActivity(const TrackerConfig& cfg, const std::string& /*accountId*/, const std::string& /*dayFrom*/,
                      const std::string& /*dayTo*/, const std::string& /*projectScope*/,
                      TrackerActivityProgress& /*progress*/, const ActivityCancelled& /*cancelled*/) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<std::vector<TrackerActivityEntry>, TrackerError>::Err(network_->MakeError());
        }
        return Result<std::vector<TrackerActivityEntry>, TrackerError>::Ok({});
    }

    Result<std::vector<TrackerUser>, TrackerError> FetchGroupMembers(const TrackerConfig& cfg,
                                                                     const std::string& groupName,
                                                                     const ActivityCancelled& /*cancelled*/) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<std::vector<TrackerUser>, TrackerError>::Err(network_->MakeError());
        }
        const auto it = groupMembersByGroup_.find(groupName);
        return Result<std::vector<TrackerUser>, TrackerError>::Ok(
            it != groupMembersByGroup_.end() ? it->second : std::vector<TrackerUser>());
    }

    Result<std::vector<std::string>, TrackerError>
    FetchUserGroupNames(const TrackerConfig& cfg, const std::string& accountId,
                        const ActivityCancelled& /*cancelled*/) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return Result<std::vector<std::string>, TrackerError>::Err(network_->MakeError());
        }
        const auto it = userGroupNamesByAccountId_.find(accountId);
        return Result<std::vector<std::string>, TrackerError>::Ok(
            it != userGroupNamesByAccountId_.end() ? it->second : std::vector<std::string>());
    }

    struct AddCommentCall {
        std::string IssueKey;
        std::string Body;
        std::string LinearApiKey; // of the config the comment was sent with
    };
    std::function<void()> OnCreateIssue;  // runs while an issue is being created
    std::function<void()> OnAddComment;   // runs while a comment is being sent
    std::function<void()> OnRereadBySync; // runs while a replay re-reads an issue or its comments

    TrackerError AddIssueCommentPlain(const TrackerConfig& cfg, const std::string& issueKey,
                                      const std::string& plainText) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return network_->MakeError();
        }
        AddCommentCall call;
        call.IssueKey = issueKey;
        call.Body = plainText;
        call.LinearApiKey = cfg.LinearApiKey;
        if (OnAddComment) {
            OnAddComment();
        }
        addCommentCalls_.push_back(std::move(call));
        addCommentCallCount_.fetch_add(1, std::memory_order_release);
        std::shared_future<void> hold;
        {
            std::lock_guard<std::mutex> lock(addCommentHoldMutex_);
            hold = addCommentHold_;
        }
        if (hold.valid()) {
            hold.wait(); // on the post worker: keeps the post in flight until the test releases it
        }
        return PopWriteReply(addCommentReplies_);
    }

    struct AddWorklogCall {
        std::string IssueKey;
        std::string TimeSpent;
        std::string TimeRemaining;
        std::string AdjustEstimate;
        std::string Description;
        std::string Started;
    };

    TrackerError AddWorklog(const TrackerConfig& cfg, const std::string& issueKey, const std::string& timeSpent,
                            const std::string& timeRemaining, const std::string& adjustEstimate,
                            const std::string& workDescription, const std::string& startedDate) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return network_->MakeError();
        }
        AddWorklogCall call;
        call.IssueKey = issueKey;
        call.TimeSpent = timeSpent;
        call.TimeRemaining = timeRemaining;
        call.AdjustEstimate = adjustEstimate;
        call.Description = workDescription;
        call.Started = startedDate;
        addWorklogCalls_.push_back(std::move(call));
        return PopWriteReply(addWorklogReplies_);
    }

    TrackerError AddIssueWatcher(const TrackerConfig& cfg, const std::string& issueKey) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        if (NetworkDown()) {
            return network_->MakeError();
        }
        addWatcherCalls_.push_back(issueKey);
        return PopWriteReply(addWatcherReplies_);
    }

    /// Default true, Jira's; SetSupportsWorklog/Watch(false) makes the fake a tracker without the feature.
    bool SupportsWorklog() const override { return supportsWorklog_; }
    bool SupportsWatch() const override { return supportsWatch_; }
    bool SupportsMentions() const override { return supportsMentions_.load(std::memory_order_acquire); }

    Result<std::vector<TrackerUser>, TrackerError> SearchUsersByQuery(const TrackerConfig& cfg,
                                                                      const std::string& query) override {
        RequestedDomainLog::Record(AskedServer(cfg));
        userSearchCallCount_.fetch_add(1, std::memory_order_release);
        if (NetworkDown()) {
            return Result<std::vector<TrackerUser>, TrackerError>::Err(network_->MakeError());
        }
        std::lock_guard<std::mutex> lock(userSearchMutex_);
        const auto it = userSearchResults_.find(query);
        return Result<std::vector<TrackerUser>, TrackerError>::Ok(
            it == userSearchResults_.end() ? std::vector<TrackerUser>() : it->second);
    }

    // --- Scripting helpers (call recording) --------------------------------------------------

    std::size_t CreateIssueCallCount() const { return createIssueCalls_.size(); }
    const std::vector<CreateIssueCall>& CreateIssueCalls() const { return createIssueCalls_; }

    std::size_t UpdateIssueFieldsCallCount() const { return updateIssueFieldsCalls_.size(); }
    const std::vector<UpdateIssueFieldsCall>& UpdateIssueFieldsCalls() const { return updateIssueFieldsCalls_; }

    std::size_t UpdateFieldCallCount() const { return updateFieldCalls_.size(); }
    const std::vector<UpdateFieldCall>& UpdateFieldCalls() const { return updateFieldCalls_; }

    std::size_t AddIssueToSprintCallCount() const { return addIssueToSprintCalls_.size(); }
    const std::vector<AddIssueToSprintCall>& AddIssueToSprintCalls() const { return addIssueToSprintCalls_; }

    std::size_t AttachFilesCallCount() const { return attachFilesCalls_.size(); }
    void SetSupportsAttachments(bool on) { supportsAttachments_ = on; }
    /// Next UploadIssueAttachment replies, in order; TrackerError::Ok() is a success. A Transport error without
    /// RequestNotSent also lists the file on the issue (the reply was lost after the file landed).
    void EnqueueUploadAttachmentResult(TrackerError error) { uploadReplies_.push_back(std::move(error)); }
    void EnqueueListAttachmentsResult(TrackerError error) { listReplies_.push_back(std::move(error)); }
    void SetUploadCreatedAtSec(std::int64_t sec) { uploadCreatedAtSec_ = sec; }
    const std::vector<UploadAttachmentCall>& UploadAttachmentCalls() const { return uploadAttachmentCalls_; }
    /// UploadIssueAttachment calls so far, safe to poll from another thread while an upload worker runs.
    std::size_t UploadAttachmentCallCount() const { return uploadAttachmentCallCount_.load(std::memory_order_acquire); }
    /// Keep each UploadIssueAttachment waiting (after it is recorded) until `gate` is ready, so a test can act
    /// while an upload is in flight. Pass a default-constructed future to stop holding.
    void HoldUploadAttachment(std::shared_future<void> gate) {
        std::lock_guard<std::mutex> lock(uploadAttachmentHoldMutex_);
        uploadAttachmentHold_ = std::move(gate);
    }
    std::size_t ListAttachmentsCallCount() const { return listAttachmentsCalls_; }
    std::vector<TrackerIssueAttachment>& ListedAttachments(const std::string& issueKey) {
        return listedAttachments_[issueKey];
    }
    const std::vector<AttachFilesCall>& AttachFilesCalls() const { return attachFilesCalls_; }

    std::size_t FetchIssueEditMetaCallCount() const {
        std::lock_guard<std::mutex> lock(editMetaMutex_);
        return fetchIssueEditMetaCalls_;
    }
    std::vector<std::string> FetchIssueEditMetaKeys() const {
        std::lock_guard<std::mutex> lock(editMetaMutex_);
        return fetchIssueEditMetaKeys_;
    }
    std::size_t FetchProjectComponentsCallCount() const { return fetchProjectComponentsCalls_; }
    const std::vector<std::string>& FetchProjectComponentsKeys() const { return fetchProjectComponentsKeys_; }

    std::size_t ProbeReachabilityCallCount() const { return probeReachabilityCalls_; }
    std::size_t FetchIssuesCallCount() const { return fetchIssuesCalls_; }
    /// The active view id the most recent FetchIssues call was handed ("" when none): lets a test show which views a
    /// session fetched with.
    std::string FetchIssuesLastActiveViewId() const {
        std::lock_guard<std::mutex> lock(fetchIssuesLastRequestMutex_);
        return fetchIssuesLastActiveViewId_;
    }
    std::size_t FetchIssuesForKeysCallCount() const { return fetchIssuesForKeysCalls_; }
    /// Calls that arrived through the cancellable entry points (the service must use these so the
    /// sync's cancel token reaches the HTTP layer), and whether the token handed to the most recent
    /// one reported cancelled once `SetOnKeyedFetch`'s hook had run.
    std::size_t FetchIssuesForKeysCancellableCallCount() const { return fetchIssuesForKeysCancellableCalls_; }
    std::size_t FetchChildrenOfKeysCancellableCallCount() const { return fetchChildrenOfKeysCancellableCalls_; }
    bool KeyedFetchTokenReportedCancelled() const { return keyedFetchTokenReportedCancelled_; }
    /// Hook run inside every cancellable keyed fetch, after the scripted result was computed and before
    /// the token is sampled - lets a test cancel the sync "while the request is in flight".
    void SetOnKeyedFetch(std::function<void()> hook) { onKeyedFetch_ = std::move(hook); }
    /// Runs after every cancellable keyed fetch sampled its token, with the sampled value: lets a test keep what
    /// the token said after this client is gone (a superseding request replaces the backend).
    void SetOnKeyedTokenSampled(std::function<void(bool)> hook) { onKeyedTokenSampled_ = std::move(hook); }
    std::size_t FetchChildrenOfKeysCallCount() const { return fetchChildrenOfKeysCalls_; }
    std::size_t BuildCreatePayloadCallCount() const { return buildCreatePayloadCalls_; }
    /// Field values of the last draft BuildCreatePayload was given. Read it once that create has settled.
    const std::unordered_map<std::string, std::string>& LastCreateFieldValues() const { return lastCreateFieldValues_; }
    const std::string& LastCreateParentKey() const { return lastCreateParentKey_; }
    std::size_t BuildUpdatePayloadCallCount() const { return buildUpdatePayloadCalls_; }
    std::size_t BuildFieldPayloadCallCount() const { return buildFieldPayloadCalls_; }

    // --- Scripting helpers (response setup) --------------------------------------------------
    // Pattern: queues are consumed FIFO; once empty the `default*_` reply is used (so a test
    // that scripts 3 5xx-then-200 sequences leaves the default at 200 for any extra retries).

    void EnqueueCreateIssueSuccess(const std::string& issueKey) {
        ScriptedReply r;
        r.Ok = true;
        r.IssueKey = issueKey;
        createIssueQueue_.push_back(std::move(r));
    }
    void EnqueueCreateIssueFailure(const std::string& error) {
        EnqueueCreateIssueFailure(TrackerErrorInvalidRequest(error));
    }
    void EnqueueCreateIssueFailure(const TrackerError& error) {
        ScriptedReply r;
        r.Ok = false;
        r.Error = error.Detail;
        r.StructuredError = error;
        createIssueQueue_.push_back(std::move(r));
    }
    void SetDefaultCreateIssueResult(bool ok, const std::string& issueKeyOrError) {
        defaultCreateIssue_.Ok = ok;
        if (ok) {
            defaultCreateIssue_.IssueKey = issueKeyOrError;
            defaultCreateIssue_.Error.clear();
        } else {
            defaultCreateIssue_.IssueKey.clear();
            defaultCreateIssue_.Error = issueKeyOrError;
        }
    }

    /// Drops the create and update replies still queued (a UI fixture queues its own), so the next one enqueued is
    /// next.
    void ClearIssueReplies() {
        createIssueQueue_.clear();
        updateIssueFieldsQueue_.clear();
    }
    /// Runs inside each UpdateIssueFields: what happens elsewhere while the request is under way.
    void SetOnUpdateIssueFields(std::function<void()> hook) { onUpdateIssueFields_ = std::move(hook); }
    void EnqueueUpdateIssueFieldsSuccess() {
        ScriptedReply r;
        r.Ok = true;
        updateIssueFieldsQueue_.push_back(std::move(r));
    }
    /// Script a failure with a realistic kind (N12 item 13b) — e.g. TrackerErrorServer(...).
    void EnqueueUpdateIssueFieldsError(TrackerError error) {
        ScriptedReply r;
        r.Ok = false;
        r.Error = error.Detail;
        r.StructuredError = std::move(error);
        updateIssueFieldsQueue_.push_back(std::move(r));
    }

    void EnqueueUpdateIssueFieldsFailure(const std::string& error) {
        ScriptedReply r;
        r.Ok = false;
        r.Error = error;
        updateIssueFieldsQueue_.push_back(std::move(r));
    }
    void SetDefaultUpdateIssueFieldsResult(bool ok, const std::string& error = std::string()) {
        defaultUpdateIssueFields_.Ok = ok;
        defaultUpdateIssueFields_.Error = error;
    }

    void EnqueueUpdateFieldSuccess() {
        ScriptedReply r;
        r.Ok = true;
        updateFieldQueue_.push_back(std::move(r));
    }
    void EnqueueUpdateFieldFailure(const std::string& error) {
        ScriptedReply r;
        r.Ok = false;
        r.Error = error;
        updateFieldQueue_.push_back(std::move(r));
    }
    void SetDefaultUpdateFieldResult(bool ok, const std::string& error = std::string()) {
        defaultUpdateField_.Ok = ok;
        defaultUpdateField_.Error = error;
    }

    void EnqueueAddIssueToSprintSuccess() {
        ScriptedReply r;
        r.Ok = true;
        addIssueToSprintQueue_.push_back(std::move(r));
    }
    void EnqueueAddIssueToSprintFailure(const std::string& error) {
        ScriptedReply r;
        r.Ok = false;
        r.Error = error;
        addIssueToSprintQueue_.push_back(std::move(r));
    }
    void EnqueueAddIssueToSprintError(TrackerError error) {
        ScriptedReply r;
        r.Ok = false;
        r.Error = error.Detail;
        r.StructuredError = std::move(error);
        addIssueToSprintQueue_.push_back(std::move(r));
    }
    void SetDefaultAddIssueToSprintResult(bool ok, const std::string& error = std::string()) {
        defaultAddIssueToSprint_.Ok = ok;
        defaultAddIssueToSprint_.Error = error;
    }

    void SetRequiresIssueType(bool value) { requiresIssueType_ = value; }
    void SetReplacesAllAssignees(bool value) { replacesAllAssignees_ = value; }
    void SetBuildCreatePayloadResult(bool ok, nlohmann::json payload, const std::string& error = std::string()) {
        buildCreatePayloadOk_ = ok;
        buildCreatePayloadResult_ = std::move(payload);
        buildCreatePayloadError_ = error;
    }
    void SetBuildUpdatePayloadResult(bool ok, nlohmann::json payload, const std::string& error = std::string()) {
        buildUpdatePayloadOk_ = ok;
        buildUpdatePayloadResult_ = std::move(payload);
        buildUpdatePayloadError_ = error;
    }
    void SetBuildFieldPayloadResult(bool ok, const std::string& error = std::string()) {
        buildFieldPayloadOk_ = ok;
        buildFieldPayloadError_ = error;
    }

    void SetAttachFilesResult(bool ok, std::vector<std::pair<std::string, std::string>> failures = {},
                              const std::string& error = std::string()) {
        attachFilesOk_ = ok;
        attachFilesFailures_ = std::move(failures);
        attachFilesError_ = error;
    }

    void SetFetchIssuesResult(std::vector<CachedTicket> tickets, bool fullSyncCompleted = true,
                              const std::string& fetchError = std::string(),
                              const std::string& warning = std::string()) {
        fetchTickets_ = std::move(tickets);
        fetchFullSyncCompleted_ = fullSyncCompleted;
        fetchError_ = fetchError;
        fetchErrorStructured_ = TrackerError::Ok();
        fetchWarning_ = warning;
    }

    /// Arm the slow paged FetchIssuesStreamed model: `pageCount` pages of `pageDelay` each.
    void SetSlowStreamedPages(int pageCount, std::chrono::milliseconds pageDelay) {
        slowStreamedPageCount_ = pageCount;
        slowStreamedPageDelay_ = pageDelay;
    }
    /// Pages the slow model has STARTED (each one an uncancellable in-flight request). Read from
    /// the test thread while the sync worker increments it, hence atomic.
    int SlowStreamedPagesStarted() const { return slowStreamedPagesStarted_.load(); }
    /// Also counts each slow page started into `counter`, for a test that only owns the factory, not the client.
    void SetOnSlowPageStarted(std::shared_ptr<std::atomic<int>> counter) {
        slowPageStartedCounter_ = std::move(counter);
    }

    /// Script the static-fallback fetch failure with a realistic kind
    /// (retire-transport-error-text item 12); Detail doubles as the string error.
    void SetFetchIssuesError(TrackerError error) {
        fetchError_ = error.Detail;
        fetchErrorStructured_ = std::move(error);
        fetchFullSyncCompleted_ = false;
    }
    /// FetchIssues throws std::runtime_error("scripted fetch throw"): the sync worker's exception path.
    /// Set before the sync starts (the worker reads it unguarded).
    void SetFetchIssuesThrows(bool throws) { fetchIssuesThrows_ = throws; }

    // Enqueue a sequenced fetch result consumed FIFO; once the queue is drained FetchIssues
    // falls back to the static SetFetchIssuesResult values. Lets fixture-backed scenarios
    // script "first fetch succeeds, second returns transport error" without resetting state.
    //
    // AUTO-STICKY: each enqueue also mirrors its values into the static fallback, so the LAST
    // enqueued result is re-served verbatim once the queue drains. Without this, an unscripted
    // re-fetch (one more FetchIssues than the test enqueued) fell back to the default
    // fetchTickets_={} + fetchFullSyncCompleted_=true pair — an empty FULL sync, which the
    // streaming-sync stale-pruner reads as "the server has zero tickets" and deletes the
    // grid the previous scripted fetch just populated. Sticky-on-last keeps that re-fetch
    // idempotent (same tickets, same full-sync flag) so it can never trigger stale-pruning.
    void EnqueueFetchResult(std::vector<CachedTicket> tickets, bool fullSyncCompleted = true,
                            const std::string& fetchError = std::string(), const std::string& warning = std::string()) {
        ScriptedFetchResult r;
        r.Tickets = tickets;
        r.FullSyncCompleted = fullSyncCompleted;
        r.FetchError = fetchError;
        r.Warning = warning;
        // Mirror into the static fallback BEFORE moving into the queue so the post-drain
        // re-fetch returns this (the latest) scripted result rather than the cold default.
        fetchTickets_ = std::move(tickets);
        fetchFullSyncCompleted_ = fullSyncCompleted;
        fetchError_ = fetchError;
        fetchWarning_ = warning;
        fetchQueue_.push_back(std::move(r));
    }
    /// EnqueueFetchResult with a structured error of a realistic kind beside the string one; the kind
    /// is mirrored into the sticky fallback like every other value of the last enqueued result.
    void EnqueueFetchResultWithError(std::vector<CachedTicket> tickets, bool fullSyncCompleted, TrackerError error,
                                     const std::string& warning = std::string()) {
        const std::string detail = error.Detail;
        EnqueueFetchResult(std::move(tickets), fullSyncCompleted, detail, warning);
        fetchQueue_.back().FetchErrorStructured = error;
        fetchErrorStructured_ = std::move(error);
    }

    /// Runs inside every FetchIssuesForKeys, on the calling thread: what the user does while the request is out.
    std::function<void()> OnFetchIssuesForKeys;
    void SetFetchIssuesForKeysResult(bool ok, std::vector<CachedTicket> tickets,
                                     const std::string& error = std::string()) {
        fetchIssuesForKeysOk_ = ok;
        fetchIssuesForKeysTickets_ = std::move(tickets);
        fetchIssuesForKeysError_ = error;
        fetchIssuesForKeysStructuredError_ = TrackerError::Ok();
    }
    /// Script the failure with a realistic kind (retire-transport-error-text item 12) — e.g.
    /// TrackerErrorTransport("timeout") — so structured-classification consumers are testable.
    void SetFetchIssuesForKeysError(TrackerError error) {
        fetchIssuesForKeysOk_ = false;
        fetchIssuesForKeysError_ = error.Detail;
        fetchIssuesForKeysStructuredError_ = std::move(error);
    }
    /// Every FetchIssuesForKeys batch that contains one of `issueKeys` fails with a 400, as Jira rejects a
    /// whole `key in (...)` query for one key it cannot browse. Empty clears it.
    void SetFetchIssuesForKeysRefusedKeys(std::vector<std::string> issueKeys) {
        fetchIssuesForKeysRefusedKeys_ = std::move(issueKeys);
    }
    const std::vector<std::string>& FetchIssuesForKeysLastKeys() const { return fetchIssuesForKeysLastKeys_; }
    /// How many FetchIssuesForKeys calls asked for `issueKey`. Safe while workers fetch: other app paths
    /// (sync hydration) call FetchIssuesForKeys concurrently, so a per-key count is what a test can pin.
    int FetchIssuesForKeysCallsFor(const std::string& issueKey) const {
        std::lock_guard<std::mutex> lock(fetchIssuesForKeysByKeyMutex_);
        const auto it = fetchIssuesForKeysByKey_.find(issueKey);
        return it == fetchIssuesForKeysByKey_.end() ? 0 : it->second;
    }
    /// The scripted success shape, so a test that scripts a failure can put the fixture's script back.
    bool FetchIssuesForKeysScriptedOk() const { return fetchIssuesForKeysOk_; }
    const std::vector<CachedTicket>& FetchIssuesForKeysScriptedTickets() const { return fetchIssuesForKeysTickets_; }

    void SetFetchChildrenOfKeysResult(bool ok, std::vector<CachedTicket> tickets,
                                      const std::string& error = std::string()) {
        fetchChildrenOfKeysOk_ = ok;
        fetchChildrenOfKeysTickets_ = std::move(tickets);
        fetchChildrenOfKeysError_ = error;
        fetchChildrenOfKeysStructuredError_ = TrackerError::Ok();
    }
    /// Script the children fetch as stopped by a page cap: FetchChildrenOfKeysReportingTruncation reports
    /// `truncated` while still returning the scripted rows.
    void SetFetchChildrenTruncated(bool truncated) { fetchChildrenTruncated_ = truncated; }
    /// Script the failure with a realistic kind (mirrors SetFetchIssuesForKeysError).
    void SetFetchChildrenOfKeysError(TrackerError error) {
        fetchChildrenOfKeysOk_ = false;
        fetchChildrenOfKeysError_ = error.Detail;
        fetchChildrenOfKeysStructuredError_ = std::move(error);
    }
    const std::vector<std::string>& FetchChildrenOfKeysLastParentKeys() const {
        return fetchChildrenOfKeysLastParentKeys_;
    }

    // EditMetaCacheService scripting: per-issue + default editmeta (field id -> can-edit map).
    // The editmeta scripting and counters are guarded (a warm worker fetches while the test thread scripts).
    void SetIssueEditMetaSuccess(const std::string& issueId, std::unordered_map<std::string, bool> fieldCanEdit) {
        ScriptedEditMeta s;
        s.Ok = true;
        s.FieldCanEdit = std::move(fieldCanEdit);
        std::lock_guard<std::mutex> lock(editMetaMutex_);
        issueEditMetaByIssue_[issueId] = std::move(s);
    }
    void SetIssueEditMetaFailure(const std::string& issueId, const std::string& error) {
        ScriptedEditMeta s;
        s.Ok = false;
        s.Error = error;
        std::lock_guard<std::mutex> lock(editMetaMutex_);
        issueEditMetaByIssue_[issueId] = std::move(s);
    }
    void SetDefaultIssueEditMetaSuccess(std::unordered_map<std::string, bool> fieldCanEdit) {
        std::lock_guard<std::mutex> lock(editMetaMutex_);
        issueEditMetaDefault_.Ok = true;
        issueEditMetaDefault_.FieldCanEdit = std::move(fieldCanEdit);
        issueEditMetaDefault_.Error.clear();
    }
    void SetDefaultIssueEditMetaFailure(const std::string& error) {
        std::lock_guard<std::mutex> lock(editMetaMutex_);
        issueEditMetaDefault_.Ok = false;
        issueEditMetaDefault_.FieldCanEdit.clear();
        issueEditMetaDefault_.Error = error;
    }
    /// Called with the issue id on every FetchIssueEditMeta, after its answer is fixed and with no fake lock held:
    /// a test interleaves a call into the service (Refresh, Invalidate) with the fetch that is "in flight".
    void SetFetchIssueEditMetaHook(std::function<void(const std::string&)> hook) {
        std::lock_guard<std::mutex> lock(editMetaMutex_);
        fetchIssueEditMetaHook_ = std::move(hook);
    }

    // Per-project component scripting (Options is what ProjectComponentsCacheService caches and saves).
    void SetProjectComponentsSuccess(const std::string& projectKey, std::vector<TrackerFieldOption> options,
                                     std::vector<TrackerComponent> components = {}) {
        ScriptedComponents s;
        s.Ok = true;
        s.Value.Options = std::move(options);
        s.Value.Components = std::move(components);
        projectComponentsByKey_[projectKey] = std::move(s);
    }
    void SetProjectComponentsFailure(const std::string& projectKey, const std::string& error) {
        ScriptedComponents s;
        s.Ok = false;
        s.Error = error;
        projectComponentsByKey_[projectKey] = std::move(s);
    }

    void SetProjects(std::vector<RemoteProject> projects) { projects_ = std::move(projects); }
    void SetListProjectsError(TrackerError error) { listProjectsError_ = std::move(error); }
    std::size_t ListProjectsCalls() const { return listProjectsCalls_; }

    void SetReachabilityResult(TrackerReachabilityProbeKind kind, const std::string& diagnostic = std::string()) {
        reachabilityResult_.Kind = kind;
        reachabilityResult_.Diagnostic = diagnostic;
    }
    /// The account a reachability check names (a Linear key's workspace and user).
    void SetReachabilityAccount(TrackerAccountIdentity account) { reachabilityResult_.Account = std::move(account); }

    // Collaboration scripting (new methods for S3)
    std::size_t FetchFieldCatalogCalls() const { return fetchFieldCatalogCalls_; }
    void SetFieldCatalogResult(TrackerFieldCatalogResult result) { fieldCatalogResult_ = result; }

    std::size_t FetchIssueTransitionsCalls() const { return fetchIssueTransitionsCalls_.load(); }
    void SetIssueTransitions(const std::string& issueId, std::vector<TrackerFieldOption> transitions) {
        issueTransitionsByIssueId_[issueId] = std::move(transitions);
    }
    void SetIssueTransitionsError(TrackerError error) { issueTransitionsError_ = std::move(error); }
    void SetIssueTransitionsThrows(bool throws) { issueTransitionsThrows_ = throws; }
    void SetSupportsIssueTransitions(bool on) { supportsIssueTransitions_ = on; }
    /// Default true (Jira's shape): a per-row fetch is worth it. False models a backend whose editmeta ignores
    /// the issue id (Plane, Linear), where one fetch per project and type is enough.
    void SetEditMetaVariesPerIssue(bool on) { editMetaVariesPerIssue_ = on; }

    std::size_t FetchIssueCommentsCalls() const { return fetchIssueCommentsCalls_; }
    void SetIssueComments(const std::string& issueKey, std::vector<TrackerIssueComment> comments) {
        issueCommentsByIssueKey_[issueKey] = std::move(comments);
    }
    void SetIssueCommentsError(TrackerError error) { issueCommentsError_ = std::move(error); }
    void SetIssueWatchers(const std::string& issueKey, std::vector<TrackerUser> watchers) {
        issueWatchersByIssueKey_[issueKey] = std::move(watchers);
    }
    void SetUserGroupNames(const std::string& accountId, std::vector<std::string> groupNames) {
        userGroupNamesByAccountId_[accountId] = std::move(groupNames);
    }
    void SetGroupMembers(const std::string& groupName, std::vector<TrackerUser> members) {
        groupMembersByGroup_[groupName] = std::move(members);
    }

    const std::vector<AddCommentCall>& AddCommentCalls() const { return addCommentCalls_; }
    /// AddIssueCommentPlain calls so far, safe to poll from another thread while a post worker runs.
    std::size_t AddCommentCallCount() const { return addCommentCallCount_.load(std::memory_order_acquire); }
    void EnqueueAddCommentResult(TrackerError error) { addCommentReplies_.push_back(std::move(error)); }
    /// Keep each AddIssueCommentPlain waiting (after it is recorded) until `gate` is ready, so a test can
    /// act while a post is in flight. Pass a default-constructed future to stop holding.
    void HoldAddComment(std::shared_future<void> gate) {
        std::lock_guard<std::mutex> lock(addCommentHoldMutex_);
        addCommentHold_ = std::move(gate);
    }
    /// Keep each UpdateIssueFields waiting (after it is recorded) until `gate` is ready, so a test can
    /// act while a field edit is in flight. Pass a default-constructed future to stop holding.
    void HoldUpdateIssueFields(std::shared_future<void> gate) {
        std::lock_guard<std::mutex> lock(updateIssueFieldsHoldMutex_);
        updateIssueFieldsHold_ = std::move(gate);
    }
    const std::vector<AddWorklogCall>& AddWorklogCalls() const { return addWorklogCalls_; }
    void EnqueueAddWorklogResult(TrackerError error) { addWorklogReplies_.push_back(std::move(error)); }
    void SetSupportsWorklog(bool on) { supportsWorklog_ = on; }
    void SetSupportsWatch(bool on) { supportsWatch_ = on; }
    void SetSupportsMentions(bool on) { supportsMentions_.store(on, std::memory_order_release); }
    /// What SearchUsersByQuery returns for exactly `query`; any other query finds nobody.
    void SetUserSearchResult(const std::string& query, std::vector<TrackerUser> users) {
        std::lock_guard<std::mutex> lock(userSearchMutex_);
        userSearchResults_[query] = std::move(users);
    }
    /// SearchUsersByQuery calls so far, those made while the network is down included. Safe from any thread.
    std::size_t UserSearchCallCount() const { return userSearchCallCount_.load(std::memory_order_acquire); }
    /// Issue keys AddIssueWatcher was called for, in order.
    const std::vector<std::string>& AddWatcherCalls() const { return addWatcherCalls_; }
    void EnqueueAddWatcherResult(TrackerError error) { addWatcherReplies_.push_back(std::move(error)); }

    // Whole-recorder reset (between test sub-cases that share a fixture).
    void ResetCalls() {
        createIssueCalls_.clear();
        updateIssueFieldsCalls_.clear();
        updateFieldCalls_.clear();
        addIssueToSprintCalls_.clear();
        attachFilesCalls_.clear();
        uploadAttachmentCalls_.clear();
        listAttachmentsCalls_ = 0;
        fetchQueue_.clear();
        probeReachabilityCalls_ = 0;
        fetchIssuesCalls_ = 0;
        fetchIssuesForKeysCalls_ = 0;
        {
            std::lock_guard<std::mutex> lock(fetchIssuesForKeysByKeyMutex_);
            fetchIssuesForKeysByKey_.clear();
        }
        fetchChildrenOfKeysCalls_ = 0;
        buildCreatePayloadCalls_ = 0;
        lastCreateFieldValues_.clear();
        buildUpdatePayloadCalls_ = 0;
        buildFieldPayloadCalls_ = 0;
        fetchFieldCatalogCalls_ = 0;
        fetchIssueTransitionsCalls_ = 0;
        fetchIssueCommentsCalls_ = 0;
        listProjectsCalls_ = 0;
        addCommentCalls_.clear();
        addCommentCallCount_.store(0, std::memory_order_release);
        addCommentReplies_.clear();
        addWorklogCalls_.clear();
        addWorklogReplies_.clear();
        addWatcherCalls_.clear();
        addWatcherReplies_.clear();
    }

  private:
    std::string browseUrlBase_;
    std::string queryBrowseUrlBase_;
    /// The next scripted reply for a collaboration write, else success.
    static TrackerError PopWriteReply(std::deque<TrackerError>& replies) {
        if (replies.empty()) {
            return TrackerError::Ok();
        }
        TrackerError reply = std::move(replies.front());
        replies.pop_front();
        return reply;
    }

    static ScriptedReply NextOrDefault(std::deque<ScriptedReply>& queue, const ScriptedReply& fallback) {
        if (queue.empty())
            return fallback;
        ScriptedReply r = std::move(queue.front());
        queue.pop_front();
        return r;
    }

    // Network switch (Quality Pillar 6 offline-first harness)
    FakeNetworkSwitch* network_ = nullptr;
    std::atomic<bool> collaborationEnabled_{false};

    std::string trackerType_ = "fake";

    // Reachability
    TrackerReachabilityProbeResult reachabilityResult_{TrackerReachabilityProbeKind::AuthenticatedReachable, ""};
    std::atomic<std::size_t> probeReachabilityCalls_{0};

    // FetchIssues — static fallback + sequenced queue (FIFO, drained before fallback)
    std::deque<ScriptedFetchResult> fetchQueue_;
    std::vector<CachedTicket> fetchTickets_;
    bool fetchFullSyncCompleted_ = true;
    std::string fetchError_;
    std::string fetchWarning_;
    std::size_t fetchIssuesCalls_ = 0;
    mutable std::mutex fetchIssuesLastRequestMutex_;
    std::string fetchIssuesLastActiveViewId_; // guarded by fetchIssuesLastRequestMutex_

    // FetchIssuesStreamed slow paged model (SetSlowStreamedPages); off while count <= 0.
    int slowStreamedPageCount_ = 0;
    std::chrono::milliseconds slowStreamedPageDelay_{0};
    std::atomic<int> slowStreamedPagesStarted_{0};
    std::shared_ptr<std::atomic<int>> slowPageStartedCounter_; // set before the sync starts; read by its worker

    // FetchIssuesForKeys
    bool fetchIssuesForKeysOk_ = true;
    std::vector<std::string> fetchIssuesForKeysRefusedKeys_;
    mutable std::mutex fetchIssuesForKeysByKeyMutex_;
    std::unordered_map<std::string, int> fetchIssuesForKeysByKey_; // guarded by fetchIssuesForKeysByKeyMutex_
    std::vector<CachedTicket> fetchIssuesForKeysTickets_;
    std::string fetchIssuesForKeysError_;
    TrackerError fetchIssuesForKeysStructuredError_;
    TrackerError fetchErrorStructured_;
    std::vector<std::string> fetchIssuesForKeysLastKeys_;
    std::size_t fetchIssuesForKeysCalls_ = 0;

    // FetchChildrenOfKeys — the downward mirror of FetchIssuesForKeys above.
    bool fetchChildrenOfKeysOk_ = true;
    std::vector<CachedTicket> fetchChildrenOfKeysTickets_;
    std::string fetchChildrenOfKeysError_;
    TrackerError fetchChildrenOfKeysStructuredError_;
    std::vector<std::string> fetchChildrenOfKeysLastParentKeys_;
    std::size_t fetchChildrenOfKeysCalls_ = 0;
    std::atomic<std::size_t> fetchIssuesForKeysCancellableCalls_{0};
    std::atomic<std::size_t> fetchChildrenOfKeysCancellableCalls_{0};
    bool fetchChildrenTruncated_ = false;
    std::atomic<bool> keyedFetchTokenReportedCancelled_{false};
    std::function<void()> onKeyedFetch_;
    std::function<void(bool)> onKeyedTokenSampled_;
    bool rosterSupported_ = false;
    TrackerRoster roster_;
    TrackerError rosterError_;
    std::function<void()> onRoster_;
    CancelCallback lastRosterCancel_;
    std::atomic<std::size_t> fetchRosterCalls_{0};
    std::atomic<std::size_t> fetchRosterForKeysCalls_{0};
    std::atomic<std::size_t> fetchChildRosterCalls_{0};
    TrackerError hierarchyRosterError_;

    // CreateIssue
    std::deque<ScriptedReply> createIssueQueue_;
    ScriptedReply defaultCreateIssue_ = [] {
        ScriptedReply r;
        r.IssueKey = "FAKE-1";
        return r;
    }();
    std::vector<CreateIssueCall> createIssueCalls_;

    // UpdateIssueFields
    std::deque<ScriptedReply> updateIssueFieldsQueue_;
    ScriptedReply defaultUpdateIssueFields_;
    std::vector<UpdateIssueFieldsCall> updateIssueFieldsCalls_;
    std::function<void()> onUpdateIssueFields_;
    std::function<std::string(const std::string&)> resolveDisplay_;

    // UpdateField
    std::deque<ScriptedReply> updateFieldQueue_;
    ScriptedReply defaultUpdateField_;
    std::vector<UpdateFieldCall> updateFieldCalls_;

    // AddIssueToSprint
    std::deque<ScriptedReply> addIssueToSprintQueue_;
    ScriptedReply defaultAddIssueToSprint_;
    std::vector<AddIssueToSprintCall> addIssueToSprintCalls_;

    // AttachFiles
    bool attachFilesOk_ = true;
    std::vector<std::pair<std::string, std::string>> attachFilesFailures_;
    std::string attachFilesError_;
    std::vector<AttachFilesCall> attachFilesCalls_;
    // Attachment upload / list
    bool supportsAttachments_ = true;
    std::deque<TrackerError> uploadReplies_;
    std::deque<TrackerError> listReplies_;
    std::vector<UploadAttachmentCall> uploadAttachmentCalls_;
    std::size_t listAttachmentsCalls_ = 0;
    std::int64_t uploadCreatedAtSec_ = 0;
    int nextAttachmentId_ = 0;
    std::map<std::string, std::vector<TrackerIssueAttachment>> listedAttachments_;

    // BuildXPayload
    bool requiresIssueType_ = true;
    bool replacesAllAssignees_ = false;
    bool buildCreatePayloadOk_ = true;
    nlohmann::json buildCreatePayloadResult_ = nlohmann::json::object();
    std::string buildCreatePayloadError_;
    std::size_t buildCreatePayloadCalls_ = 0;
    std::unordered_map<std::string, std::string> lastCreateFieldValues_;
    std::string lastCreateParentKey_;

    bool buildUpdatePayloadOk_ = true;
    nlohmann::json buildUpdatePayloadResult_ = nlohmann::json::object();
    std::string buildUpdatePayloadError_;
    std::size_t buildUpdatePayloadCalls_ = 0;

    bool buildFieldPayloadOk_ = true;
    std::string buildFieldPayloadError_;
    std::size_t buildFieldPayloadCalls_ = 0;

    // FetchIssueEditMeta — per-issue + default scripted maps (field id -> can-edit) + recording.
    struct ScriptedEditMeta {
        bool Ok = true;
        std::unordered_map<std::string, bool> FieldCanEdit;
        std::string Error;
    };
    std::unordered_map<std::string, ScriptedEditMeta> issueEditMetaByIssue_;
    ScriptedEditMeta issueEditMetaDefault_{false, {}, "FetchIssueEditMeta not scripted"};
    std::size_t fetchIssueEditMetaCalls_ = 0;
    std::vector<std::string> fetchIssueEditMetaKeys_;
    std::function<void(const std::string&)> fetchIssueEditMetaHook_;
    mutable std::mutex editMetaMutex_; // guards the five editmeta members above

    // FetchLabels: one scripted list + recording.
    mutable std::mutex labelListMutex_;
    bool labelListSupported_ = false;
    bool labelListPerProject_ = false;
    std::vector<std::string> labelList_;
    std::string labelListError_;
    std::vector<std::string> fetchLabelsKeys_;

    // FetchProjectComponents — per-project scripted result + recording.
    struct ScriptedComponents {
        bool Ok = true;
        TrackerProjectComponents Value;
        std::string Error;
    };
    std::unordered_map<std::string, ScriptedComponents> projectComponentsByKey_;
    bool projectComponentsDefaultOk_ = false;
    std::string projectComponentsDefaultError_ = "FetchProjectComponents not scripted";
    std::size_t fetchProjectComponentsCalls_ = 0;
    std::vector<std::string> fetchProjectComponentsKeys_;

    // ListProjectsTyped (Pillar 6)
    std::vector<RemoteProject> projects_;
    TrackerError listProjectsError_;
    std::size_t listProjectsCalls_ = 0;

    // FetchFieldCatalog (Pillar 6)
    Optional<TrackerFieldCatalogResult> fieldCatalogResult_;
    std::size_t fetchFieldCatalogCalls_ = 0;

    // FetchIssueTransitions (Pillar 6)
    std::unordered_map<std::string, std::vector<TrackerFieldOption>> issueTransitionsByIssueId_;
    TrackerError issueTransitionsError_;
    bool issueTransitionsThrows_ = false;
    bool fetchIssuesThrows_ = false;
    bool supportsIssueTransitions_ = false;
    bool editMetaVariesPerIssue_ = true;
    std::atomic<std::size_t> fetchIssueTransitionsCalls_{0}; // workers fetch concurrently in the TSan cases

    // FetchIssueComments (Pillar 6)
    std::unordered_map<std::string, std::vector<TrackerIssueComment>> issueCommentsByIssueKey_;
    TrackerError issueCommentsError_;
    std::size_t fetchIssueCommentsCalls_ = 0;

    // Watchers + the activity role's groups (Pillar 6)
    std::unordered_map<std::string, std::vector<TrackerUser>> issueWatchersByIssueKey_;
    bool activityEnabled_ = false;
    std::unordered_map<std::string, std::vector<std::string>> userGroupNamesByAccountId_;
    std::unordered_map<std::string, std::vector<TrackerUser>> groupMembersByGroup_;

    // Collaboration scripting (Pillar 6)
    std::vector<AddCommentCall> addCommentCalls_;
    std::deque<TrackerError> addCommentReplies_;
    std::atomic<std::size_t> addCommentCallCount_{0};
    std::mutex addCommentHoldMutex_;
    std::shared_future<void> addCommentHold_;
    std::atomic<std::size_t> uploadAttachmentCallCount_{0};
    std::mutex uploadAttachmentHoldMutex_;
    std::shared_future<void> uploadAttachmentHold_;
    std::mutex updateIssueFieldsHoldMutex_;
    std::shared_future<void> updateIssueFieldsHold_;
    bool supportsWorklog_ = true;
    std::atomic<bool> supportsWatch_{true};
    std::vector<AddWorklogCall> addWorklogCalls_;
    std::deque<TrackerError> addWorklogReplies_;
    std::vector<std::string> addWatcherCalls_;
    std::deque<TrackerError> addWatcherReplies_;
    std::atomic<bool> supportsMentions_{false};
    std::atomic<std::size_t> userSearchCallCount_{0};
    std::mutex userSearchMutex_;
    std::unordered_map<std::string, std::vector<TrackerUser>> userSearchResults_;
};

} // namespace smatchet_tests

#endif
