// TEST_COVERAGE_GAP_MAP.md Tier 3 — handler-BODY coverage for the facet-based
// Builtin/BuiltinCommands_*.cpp TUs inside the primary doctest rig. The scenario-lane
// sweep (CommandContractSweepScenario) and the Linux-only SmatchetCommandsTests dispatch
// harness exercise registration + the pre-handler pipeline against a real AppController;
// what neither delivers is these TUs in the OpenCppCoverage denominator with their
// handler bodies driven. The eight TUs linked here take narrow IApp* facets (or only
// IMainThreadPoster), so plain fake facets suffice — no AppController, no ImGui.
// Dispatch goes through the real CommandRegistry so the destructive-confirm gate,
// required-arg validation, and alias resolution run for real. Characterization tests —
// they pin CURRENT behaviour.

#include "../support/DataSyncFaultScope.h"
#include "../support/LinearTestAccounts.h"
#include "../support/ScopedEnvVar.h"
#include "../support/TestEnvGuard.h"

// Src-internal on purpose: the per-category registrars (RegisterTicketsCommands, …) are
// declared next to their only production consumers; this harness is the test-side consumer.
#include "../../Source/Core/src/Commands/Builtin/BuiltinCommands_Internal.h"
#include "../../Source/Core/src/Commands/Builtin/LuaLogCapture.h"

#include "Commands/BulkJobLog.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IAppThreading.h"
#include "Commands/IMainThreadPoster.h"
#include "Sync/SyncSessionStats.h"

#include "Config/JiraBackendInstancesPure.h"
#include "Config/TrackerConfigSaveQueue.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "ConfigManager_Internal.h"
#include "ITrackerCollaboration.h" // TrackerIssueVotes — FakeUsers::FetchIssueVotes returns Result<TrackerIssueVotes>
#include "Interfaces/IAppAttachments.h"
#include "Interfaces/IAppAutomation.h"
#include "Interfaces/IAppFields.h"
#include "Interfaces/IAppMeta.h"
#include "Interfaces/IAppOfflineQueue.h"
#include "Interfaces/IAppSync.h"
#include "Interfaces/IAppTicketData.h"
#include "Interfaces/IAppTicketMutations.h"
#include "Interfaces/IAppUsers.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "Logger.h"
#include "Persistence/FieldEditAuditSource.h"
#include "Sync/OfflineQueueTypes.h"
#include "Tracker/TrackerFieldSchema.h"
#include "VsyncControl.h"

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <limits>
#include <future>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandRegistry;
using smatchet::cmd::CommandResult;
using smatchet::cmd::CommandSource;
using smatchet::cmd::ErrorCode;

namespace {

std::shared_ptr<const std::vector<CachedTicket>> MakeSnapshot() {
    auto tickets = std::make_shared<std::vector<CachedTicket>>();
    CachedTicket a;
    a.id = "PROJ-1";
    a.fieldValues["summary"] = "First ticket";
    a.fieldValues["status"] = "Open";
    tickets->push_back(a);
    CachedTicket b;
    b.id = "PROJ-2";
    b.fieldValues["summary"] = "Second one";
    tickets->push_back(b);
    return tickets;
}

struct FakeTicketData : IAppTicketData {
    std::shared_ptr<const std::vector<CachedTicket>> Snapshot = MakeSnapshot();
    std::shared_ptr<const std::vector<CachedTicket>> GetActiveTicketsSnapshot() const override { return Snapshot; }
};

struct FakeUsers : IAppUsers {
    bool Fail = false;
    Result<std::vector<TrackerUser>> FetchIssueWatchers(const std::string&) const override {
        if (Fail) {
            return Result<std::vector<TrackerUser>>::Err("watchers boom");
        }
        TrackerUser u;
        u.AccountId = "w1";
        u.DisplayName = "Watcher One";
        std::vector<TrackerUser> out;
        out.push_back(u);
        return Result<std::vector<TrackerUser>>::Ok(std::move(out));
    }
    Result<TrackerIssueVotes> FetchIssueVotes(const std::string&) const override {
        if (Fail) {
            return Result<TrackerIssueVotes>::Err("votes boom");
        }
        TrackerUser u;
        u.AccountId = "v1";
        u.DisplayName = "Voter One";
        TrackerIssueVotes votes;
        votes.Voters.push_back(u);
        votes.VoteCount = 3;
        return Result<TrackerIssueVotes>::Ok(std::move(votes));
    }
    Result<std::vector<TrackerUser>> SearchUsersByQuery(const std::string&) const override {
        if (Fail) {
            return Result<std::vector<TrackerUser>>::Err("search boom");
        }
        TrackerUser u;
        u.AccountId = "s1";
        u.DisplayName = "Search Hit";
        u.EmailAddress = "hit@example.com";
        std::vector<TrackerUser> out;
        out.push_back(u);
        return Result<std::vector<TrackerUser>>::Ok(std::move(out));
    }
};

struct FakeSync : IAppSync {
    int SyncCalls = 0;
    int RecreateCalls = 0;
    int RefreshCalls = 0;
    int RefreshAsyncCalls = 0;
    std::string RecreateError;
    TrackerConnectivityState State = TrackerConnectivityState::AuthenticatedReachable;
    std::string SyncWarning = "stale view";
    std::string CatalogError;
    TrackerIssueFetchPack Pack;

    int FullSyncCalls = 0;
    void SyncWithBackend(const TrackerConfig*, const ViewsStore*) override { ++SyncCalls; }
    void SyncWithBackendMode(const TrackerConfig*, const ViewsStore*, smatchet::sync::SyncMode mode) override {
        ++SyncCalls;
        if (mode == smatchet::sync::SyncMode::Full) {
            ++FullSyncCalls;
        }
    }
    bool RecreateWipes = false; // a failing recreate that already deleted the cache files
    // The recreate finishes inside the call (a real one finishes later, on the UI thread); `RecreateRefusal` models a
    // refusal to start, `HoldRecreate` leaves it running so a test can finish it by hand.
    std::string RecreateRefusal;
    bool HoldRecreate = false;
    std::atomic<bool> Recreating{false};
    std::function<void(const smatchet::sync::CacheRecreateOutcome&)> HeldDone;
    void FinishRecreate() {
        smatchet::sync::CacheRecreateOutcome outcome;
        outcome.Ok = RecreateError.empty();
        outcome.Wiped = RecreateError.empty() || RecreateWipes;
        outcome.Error = RecreateError;
        Recreating = false;
        if (outcome.Ok) {
            // The contract of IAppSync::StartRecreateLocalCacheDatabase: the recreate itself starts the follow-up full
            // sync (AppController::FinishCacheRecreate_), so the command's completion must not.
            SyncWithBackendMode(nullptr, nullptr, smatchet::sync::SyncMode::Full);
        }
        auto done = std::move(HeldDone);
        if (done) {
            done(outcome);
        }
    }
    VoidResult
    StartRecreateLocalCacheDatabase(std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone) override {
        ++RecreateCalls;
        if (!RecreateRefusal.empty()) {
            return VoidResult::Err(RecreateRefusal);
        }
        HeldDone = std::move(onDone);
        Recreating = true; // after HeldDone: a thread that sees it may finish the recreate
        if (!HoldRecreate) {
            FinishRecreate();
        }
        return VoidOk();
    }
    bool IsLocalCacheRecreating() const override { return Recreating.load(); }
    std::string GetResolvedLocalCacheDbPath() const override { return "/tmp/fake-cache.db"; }
    void RefreshLocalData() override { ++RefreshCalls; }
    void RefreshLocalDataAsync() override { ++RefreshAsyncCalls; }
    TrackerIssueFetchPack FetchIssuesForActiveView(const TrackerConfig*, const ViewsStore*) override { return Pack; }
    TrackerConnectivityState GetLastTrackerConnectivityState() const override { return State; }
    std::string GetLastTicketSyncWarning() const override { return SyncWarning; }
    std::string GetFieldCatalogError() const override { return CatalogError; }
    smatchet::sync::SyncSessionStats GetLastSyncSessionStats() const override { return Stats; }

    smatchet::sync::SyncSessionStats Stats;
};

struct FakeOfflineQueue : IAppOfflineQueue {
    std::vector<bool> ReplayCalls; ///< the dryRun flag of each ReplayOfflineQueuesNow
    OfflineReplayStart Replay;
    std::vector<std::int64_t> DeletedCreateIds;
    std::vector<std::int64_t> DeletedEditIds;

    OfflineReplayStart ReplayOfflineQueuesNow(bool dryRun) override {
        ReplayCalls.push_back(dryRun);
        return Replay;
    }
    std::size_t GetPendingCreateCount() const override { return 1; }
    std::vector<PendingCreate> GetPendingCreates() const override {
        PendingCreate pc;
        pc.Id = 11;
        pc.Attempts = 2;
        pc.Payload = R"({"projectKey":"ENG","queuedAccount":"0123456789ab"})";
        return {pc};
    }
    std::vector<PendingFieldEditRecord> GetPendingFieldEdits() const override {
        PendingFieldEditRecord fe;
        fe.Id = 21;
        fe.IssueKey = "PROJ-9";
        fe.FieldId = "status";
        fe.Attempts = 1;
        return {fe};
    }
    std::vector<DeadPendingCreate> GetDeadPendingCreates() const override {
        DeadPendingCreate d;
        d.DeadId = 31;
        return {d};
    }
    std::vector<DeadPendingFieldEdit> GetDeadPendingFieldEdits() const override {
        DeadPendingFieldEdit d;
        d.DeadId = 41;
        return {d};
    }
    DeadLetterDeleteSummary DeleteDeadPendingCreates(const std::vector<std::int64_t>& deadIds) override {
        DeletedCreateIds = deadIds;
        DeadLetterDeleteSummary s;
        s.Deleted = static_cast<int>(deadIds.size());
        return s;
    }
    DeadFieldEditDeleteSummary DeleteDeadPendingFieldEdits(const std::vector<std::int64_t>& deadIds) override {
        DeletedEditIds = deadIds;
        DeadFieldEditDeleteSummary s;
        s.Deleted = static_cast<int>(deadIds.size());
        return s;
    }
};

struct FakeMeta : IAppMeta {
    mutable int QuitRequests = 0;
    mutable std::string OpenedUrl;
    std::string GetAppVersion() const override { return "9.9.9-test"; }
    std::string GetGitHubReleaseRepo() const override { return "owner/smatchet"; }
    void RequestAppQuit() const override { ++QuitRequests; }
    void OpenUrl(const std::string& url) const override { OpenedUrl = url; }
    mutable bool CheckedPrereleases = false;
    AppUpdateInfo CheckForAppUpdate(bool includePrerelease) const override {
        CheckedPrereleases = includePrerelease;
        AppUpdateInfo info;
        info.Ok = true;
        info.UpdateAvailable = true;
        info.CurrentVersion = "9.9.9";
        info.LatestVersion = "10.0.0";
        info.ReleaseUrl = "https://example.invalid/rel";
        return info;
    }
};

struct FakeAttachments : IAppAttachments {
    std::string OpenedUrl;
    std::string OpenedFilename;
    std::string OpenedMime;
    bool DownloadOk = true;
    AttachmentOpenOutcome Outcome = AttachmentOpenOutcome::OpenedInViewer;
    AttachmentOpenOutcome OpenAttachment(const std::string& url, const std::string& filename,
                                         const std::string& mimeType) override {
        OpenedUrl = url;
        OpenedFilename = filename;
        OpenedMime = mimeType;
        return Outcome;
    }
    bool DownloadAttachmentForPreview(const std::string&, const std::string&, const std::string&,
                                      std::string* outError) override {
        if (!DownloadOk && outError) {
            *outError = "disk full";
        }
        return DownloadOk;
    }
};

struct FakeMutations : IAppTicketMutations {
    TrackerField StatusField;
    PendingActionSubmitResult::Kind EditOutcome = PendingActionSubmitResult::Kind::Sent;
    PendingActionSubmitResult::Kind CommentOutcome = PendingActionSubmitResult::Kind::Sent;
    PendingActionSubmitResult::Kind WorklogOutcome = PendingActionSubmitResult::Kind::Sent;
    bool HeldForAccount = false; ///< a queued edit waits for its API key
    bool HeldForSite = false;    ///< a queued write waits for its server
    std::int64_t QueuedId = 77;
    bool CreateOk = true;
    std::string LastEditIssue;
    std::vector<std::string> LastEditValues;
    std::string LastWorklogTimeSpent;
    std::shared_ptr<const std::vector<CachedTicket>> Snapshot = MakeSnapshot();

    FakeMutations() {
        StatusField.Id = "status";
        StatusField.Name = "Status";
    }
    TrackerConnectivityState GetLastTrackerConnectivityState() const override {
        return TrackerConnectivityState::AuthenticatedReachable;
    }
    /// The quit lands after this many rows were sent (-1: never), as a bulk job sees it between rows.
    int ShutdownAfterSends = -1;
    std::vector<std::string> SentIds;              ///< SubmitFieldEditOrQueue calls, in order
    std::vector<std::string> QueuedWithoutSending; ///< QueueFieldEditWithoutSending calls, in order
    std::string QueueOnlyRefusal;                  ///< non-empty: QueueFieldEditWithoutSending refuses with it
    std::vector<std::string> RevertBases;          ///< SubmitFieldEditWithBase conflict bases, in order
    std::string PaneBackendKey;                    ///< the focused pane's tracker
    std::string PaneAccount;                       ///< the mark of its account
    std::string PaneId;                            ///< the focused pane
    std::uint64_t PaneGeneration = 0;              ///< its backend generation
    std::string FocusAfterFirstSend;               ///< non-empty: the user clicks this pane during the first edit
    mutable std::vector<std::string> FieldLookups; ///< the pane focused at every field lookup, in order
    std::vector<std::string> WrittenTo;            ///< the pane of every edit, comment, worklog and create, in order
    std::vector<std::string> CreatesQueuedFor;     ///< the tracker of every create queued for a named one
    bool IsShuttingDown() const override {
        return ShutdownAfterSends >= 0 && static_cast<int>(SentIds.size()) >= ShutdownAfterSends;
    }
    // A copy the caller owns: a handler that let the handle go before reading the field reads freed memory.
    std::shared_ptr<const TrackerField> FindFieldSnapshotById(const std::string& fieldId) const override {
        LookupsAfterSends.push_back(SentIds.size());
        FieldLookups.push_back(PaneId);
        if (fieldId == "status") {
            return std::make_shared<const TrackerField>(StatusField);
        }
        if (fieldId == "labels" && !LabelsField.Id.empty()) {
            return std::make_shared<const TrackerField>(LabelsField);
        }
        return nullptr;
    }
    TrackerField LabelsField;                           ///< the "labels" lookup; no id: not in the catalog
    mutable std::vector<std::size_t> LookupsAfterSends; ///< for each field lookup, how many edits were sent before it
    std::vector<std::vector<std::string>> SentValues;   ///< the values of each SentIds entry
    std::function<void(FakeMutations&)> AfterSend;      ///< runs after each sent edit, as a sync landing meanwhile
    static PendingActionSubmitResult Outcome(PendingActionSubmitResult::Kind kind, const char* rejection) {
        PendingActionSubmitResult r;
        r.K = kind;
        r.QueueId = kind == PendingActionSubmitResult::Kind::Queued ? 42 : 0;
        r.Error = kind == PendingActionSubmitResult::Kind::Failed ? rejection : "";
        return r;
    }
    PendingActionTarget LatchPendingActionTarget() const override {
        PendingActionTarget target;
        target.PaneId = PaneId;
        target.BackendKey = PaneBackendKey;
        target.QueuedAccount = PaneAccount;
        target.BackendGeneration = PaneGeneration;
        return target;
    }
    PendingActionTarget LatchPendingActionTargetForPane(const std::string& paneId) const override {
        PendingActionTarget target;
        target.PaneId = paneId;
        return target;
    }
    PendingActionSubmitResult SubmitFieldEditOrQueue(const PendingActionTarget& target, const std::string& issueId,
                                                     const TrackerField&,
                                                     const std::vector<std::string>& values) override {
        WrittenTo.push_back(target.PaneId);
        if (!FocusAfterFirstSend.empty()) {
            PaneId = FocusAfterFirstSend;
        }
        LastEditIssue = issueId;
        LastEditValues = values;
        SentIds.push_back(issueId);
        SentValues.push_back(values);
        if (AfterSend) {
            AfterSend(*this);
        }
        PendingActionSubmitResult r = Outcome(EditOutcome, "edit rejected");
        r.HeldForAccount = HeldForAccount;
        r.HeldForSite = HeldForSite;
        for (const std::string& value : values) {
            r.AppliedDisplay += (r.AppliedDisplay.empty() ? "" : ", ") + value;
        }
        r.HasAppliedDisplay = r.K != PendingActionSubmitResult::Kind::Failed;
        return r;
    }
    PendingActionSubmitResult SubmitFieldEditWithBase(const PendingActionTarget& target, const std::string& issueId,
                                                      const TrackerField& field, const std::vector<std::string>& values,
                                                      const std::string& base, bool queueOnly) override {
        RevertBases.push_back(base);
        return IAppTicketMutations::SubmitFieldEditWithBase(target, issueId, field, values, base, queueOnly);
    }
    PendingActionSubmitResult QueueFieldEditWithoutSending(const PendingActionTarget&, const std::string& issueId,
                                                           const TrackerField&,
                                                           const std::vector<std::string>&) override {
        QueuedWithoutSending.push_back(issueId);
        return QueueOnlyRefusal.empty() ? Outcome(PendingActionSubmitResult::Kind::Queued, "")
                                        : Outcome(PendingActionSubmitResult::Kind::Failed, QueueOnlyRefusal.c_str());
    }
    std::vector<UnrunFieldEditJob> UnrunJobs; ///< StashUnrunFieldEdits calls, in order
    void StashUnrunFieldEdits(UnrunFieldEditJob job) override { UnrunJobs.push_back(std::move(job)); }
    std::vector<UnrunWrite> UnrunWrites; ///< StashUnrunWrite calls, in order
    void StashUnrunWrite(UnrunWrite write) override { UnrunWrites.push_back(std::move(write)); }
    std::vector<TrackerConnectivityState> CommentConnectivity; ///< of each SubmitOrQueueComment's target
    PendingActionSubmitResult SubmitOrQueueComment(const PendingActionTarget& target, const std::string&,
                                                   const std::string&) override {
        CommentConnectivity.push_back(target.Connectivity);
        WrittenTo.push_back(target.PaneId);
        PendingActionSubmitResult r = Outcome(CommentOutcome, "comment rejected");
        r.HeldForSite = HeldForSite;
        return r;
    }
    PendingActionSubmitResult SubmitOrQueueWorklog(const PendingActionTarget& target, const std::string&,
                                                   const std::string& timeSpent, const std::string&, const std::string&,
                                                   const std::string&, const std::string&) override {
        WrittenTo.push_back(target.PaneId);
        LastWorklogTimeSpent = timeSpent;
        return Outcome(WorklogOutcome, "worklog rejected");
    }
    std::int64_t QueueCreateOffline(const IssueDraft& draft, const std::string& backendKey,
                                    std::string& outError) override {
        CreatesQueuedFor.push_back(backendKey);
        return QueueCreateOffline(draft, outError);
    }
    std::int64_t QueueCreateOffline(const IssueDraft&) override { return QueuedId; }
    std::int64_t QueueCreateOffline(const IssueDraft&, std::string& outError) override {
        outError = QueueRefusal;
        return QueuedId;
    }
    std::string QueueRefusal; // why a queue-offline create returned 0 (the recreating cache), empty for no reason
    std::future<IssueCreateResult> CreateIssueAsync(const IssueDraft&, smatchet::ui::CancelToken) override {
        return std::future<IssueCreateResult>(); // ticket.create must queue a create the tracker cannot take (#3093)
    }
    std::future<IssueCreateResult> CreateOrQueueIssueAsync(const IssueDraft& draft,
                                                           smatchet::ui::CancelToken) override {
        WrittenTo.push_back(PaneId);
        std::promise<IssueCreateResult> p;
        IssueCreateResult r;
        r.Ok = CreateOk;
        r.IssueKey = CreateOk ? draft.ProjectKey + "-100" : std::string();
        r.Error = CreateOk ? std::string() : "backend down";
        p.set_value(r);
        return p.get_future();
    }
    std::shared_ptr<const std::vector<CachedTicket>> GetActiveTicketsSnapshot() const override { return Snapshot; }
    bool RowsHidden = false; ///< as after a change to another Linear user
    bool RowsHiddenFromScript(const PendingActionTarget&) const override { return RowsHidden; }
};

struct FakeAutomation : IAppAutomation {
    std::string LastScript;
    std::vector<std::string> LastIds;
    bool LastProcessAll = false;
    int Calls = 0; ///< of RunAutoScript
    std::string LastFlatScript;
    std::string LastSetupScript;
    void RunAutoScript(const std::string& scriptPath, const std::vector<std::string>& selectedIds,
                       bool processAll) override {
        LastScript = scriptPath;
        LastIds = selectedIds;
        LastProcessAll = processAll;
        ++Calls;
    }
    void RunFlatScriptAsync(const std::string& scriptPath) override { LastFlatScript = scriptPath; }
    void RunLuaSetupScript(const std::string& scriptPath) override { LastSetupScript = scriptPath; }
    std::vector<std::string> GetLuaGlobalActionNames() const override { return {"alpha", "beta"}; }
    VoidResult ApproveLuaScript(const std::string& scriptName) override {
        LastApprovedScript = scriptName;
        return VoidOk();
    }
    VoidResult RevokeLuaScript(const std::string& scriptName) override {
        LastRevokedScript = scriptName;
        return VoidOk();
    }
    std::vector<std::string> ListApprovedLuaScriptPaths() const override { return ApprovedPaths; }
    std::string LastApprovedScript;
    std::string LastRevokedScript;
    std::vector<std::string> ApprovedPaths;
};

struct FakeFields : IAppFields {
    std::vector<TrackerField> Fields;
    std::string CatalogError;
    bool RefreshOk = true;
    int RefreshCalls = 0;
    bool IconFound = false;
    std::string IconTarget;
    mutable std::string LastIconFieldId;
    mutable std::string LastIconValue;

    FakeFields() {
        TrackerField prio;
        prio.Id = "priority";
        prio.Name = "Priority";
        prio.Type = "priority";
        TrackerField summary;
        summary.Id = "summary";
        summary.Name = "Summary";
        summary.Type = "string";
        Fields = {prio, summary};
    }
    std::shared_ptr<const std::vector<TrackerField>> GetAvailableFields() const override {
        return std::make_shared<std::vector<TrackerField>>(Fields);
    }
    std::shared_ptr<const TrackerField> FindFieldSnapshotById(const std::string& fieldId) const override {
        for (const TrackerField& f : Fields) {
            if (f.Id == fieldId) {
                return std::make_shared<const TrackerField>(f);
            }
        }
        return nullptr;
    }
    bool RefreshFieldCatalog(const TrackerConfig&) override {
        ++RefreshCalls;
        return RefreshOk;
    }
    std::string GetFieldCatalogError() const override { return CatalogError; }
    bool TryGetFieldIconMapTarget(const std::string& fieldId, const TrackerField*, const std::string& rawValue,
                                  std::string& outPathOrUrl) const override {
        LastIconFieldId = fieldId;
        LastIconValue = rawValue;
        if (IconFound) {
            outPathOrUrl = IconTarget;
        }
        return IconFound;
    }
};

// The doctest rig is single-threaded, so "already on the UI thread" is the truthful
// answer and RunOnUiThreadAsCommandResult runs its lambda inline — no dispatcher needed.
struct InlinePoster : IMainThreadPoster {
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { fn(); }
};

// A poster whose "am I the UI thread" answer can be flipped. The sync.* handlers hop through it
// (RunOnUiThread posts and waits, so running the closure inline satisfies the wait), and
// sync.fetch_active_view refuses to run when the caller IS the UI thread.
struct TogglePoster : IMainThreadPoster {
    bool OnUi = false;
    int Posts = 0;
    std::atomic<bool> Accepting{true}; // false models a host that has begun shutting down
    bool IsOnUiThread() const override { return OnUi; }
    bool AcceptsPosts() const override { return Accepting.load(); }
    void PostToMainThread(std::function<void()> fn) override {
        ++Posts;
        fn();
    }
};

// A worker-thread caller whose posted task has not run yet: kept, so a test can act in between.
struct HeldPostPoster : IMainThreadPoster {
    std::function<void()> Held;
    bool IsOnUiThread() const override { return false; }
    void PostToMainThread(std::function<void()> fn) override { Held = std::move(fn); }
};

// The one-shot in-process CLI: the command runs on the UI thread, but no frame loop ever drains the posted tasks,
// so the command has to pump the queue itself. `OnPump` models what the dispatcher would run (the recreate's
// completion); left empty it models a queue that never produces the outcome.
struct NoFrameLoopPoster : IMainThreadPoster {
    int Pumps = 0;
    std::function<void()> OnPump;
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { fn(); }
    bool HasFrameLoop() const override { return false; }
    void DrainMainThreadOnce() override {
        ++Pumps;
        if (OnPump) {
            OnPump();
        }
    }
};

// A command thread that is not the UI thread (the MCP / CLI-server shape): ticket.set_field_bulk runs its rows inline.
struct OffUiThreading : IAppThreading {
    bool IsOnUiThread() const override { return false; }
    void PostToMainThread(std::function<void()> fn) override { fn(); }
    void LaunchBackgroundTask(std::function<void()> task) override { task(); }
};

// The palette / Lua-action shape: on the UI thread with a frame loop, so ticket.set_field_bulk hands its rows to a
// worker. The launched task is kept, so a test can destroy it unrun the way a quit that came first does.
struct HeldTaskThreading : IAppThreading {
    std::function<void()> Held;
    bool IsOnUiThread() const override { return true; }
    bool HasFrameLoop() const override { return true; }
    void PostToMainThread(std::function<void()>) override {}
    void LaunchBackgroundTask(std::function<void()> task) override { Held = std::move(task); }
};

CommandContext AutomationCtx(bool confirmed = false, bool dryRun = false) {
    CommandContext ctx;
    ctx.Source = CommandSource::Cli; // automation source — the destructive gate is armed
    ctx.ConfirmedDestructive = confirmed;
    ctx.DryRun = dryRun;
    return ctx;
}

// config.* against a live config of its own; OnUi and Loaded pick the caller and the UI state.
struct LiveConfigRig {
    TogglePoster Poster;
    TrackerConfig Config = ConfigManager::Load();
    bool Loaded = true;
    std::vector<std::string> Applied; // keys reported to OnKeyApplied
    smatchet::cmd::builtin_detail::LiveConfig Live() {
        return {Poster, Config, Loaded, [this](const std::string& key) { Applied.push_back(key); }};
    }
};

// What the UI does on any unrelated settings change: write its whole copy.
void SaveUnrelatedChange(TrackerConfig& liveConfig) {
    liveConfig.FontSizePt = liveConfig.FontSizePt == 14 ? 15 : 14;
    ConfigManager::Save(liveConfig);
    ConfigManager::InvalidateCache();
}

// Logs at Info for a test, then empties the log and restores the level.
struct InfoLogScope {
    InfoLogScope() { Logger::Instance().SetMinLevel(LogLevel::Info); }
    ~InfoLogScope() {
        Logger::Instance().Clear();
        Logger::Instance().SetMinLevel(Saved);
    }
    InfoLogScope(const InfoLogScope&) = delete;
    InfoLogScope& operator=(const InfoLogScope&) = delete;
    const LogLevel Saved = Logger::Instance().GetMinLevel();
};

std::vector<std::string> WarningsContaining(const std::string& text) {
    std::vector<std::string> out;
    for (const LogEntry& entry : Logger::Instance().GetEntriesSnapshot()) {
        if (entry.level == LogLevel::Warn && entry.message.find(text) != std::string::npos) {
            out.push_back(entry.message);
        }
    }
    return out;
}

// The value of an allowlisted key as the file holds it.
nlohmann::json FileValue(const std::string& jsonKey) { return ConfigManager::LoadMergedConfigJson()[jsonKey]; }

// Keys whose new value must not reach the running UI: they wait for a restart, or the UI sets its own (the query).
bool IsFileOnlyOrRestartKey(const std::string& cmdKey) {
    static const std::vector<std::string> kKeys = {"domain",
                                                   "email",
                                                   "trackerType",
                                                   "planeUrl",
                                                   "mcpEnabled",
                                                   "planeWorkspaceSlug",
                                                   "mcpPort",
                                                   "mcpAllowRemote",
                                                   "mcpAllowLuaExecution",
                                                   "fieldCatalogRefreshTtlSec",
                                                   "jqlQuery"};
    return std::find(kKeys.begin(), kKeys.end(), cmdKey) != kKeys.end();
}

// Every key config.set accepts, read from its own refusal, so a key added later is covered too.
std::vector<std::string> AllowlistedKeys(CommandRegistry& reg) {
    const CommandResult r = reg.Dispatch("config.set", {{"key", "nope"}, {"value", "x"}}, AutomationCtx());
    std::istringstream in(r.Error.Hint.substr(std::string("Allowed: ").size()));
    std::vector<std::string> keys;
    for (std::string key; std::getline(in, key, ',');) {
        keys.push_back(key.front() == ' ' ? key.substr(1) : key);
    }
    return keys;
}

// A valid value for `jsonKey` that differs from `current`.
std::string OtherValue(const std::string& jsonKey, const nlohmann::json& current) {
    if (jsonKey == "vcs_feed_layout") {
        return "separate";
    }
    if (jsonKey == "tracker_type") {
        return "Plane";
    }
    if (ConfigManager::IsBoolConfigKey(jsonKey)) {
        return current.get<bool>() ? "false" : "true";
    }
    return ConfigManager::IsIntConfigKey(jsonKey) ? std::to_string(current.get<int>() + 60) : "debug";
}

} // namespace

TEST_CASE("tickets.* — snapshot projections, search, get, exists, legacy alias") {
    FakeTicketData data;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketsCommands(reg, data);
    const CommandContext ctx = AutomationCtx();

    {
        const CommandResult r = reg.Dispatch("tickets.list_active", {}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["total"] == 2);
        CHECK((*r.Data)["items"][0]["id"] == "PROJ-1");
        CHECK((*r.Data)["items"][0]["status"] == "Open");
        CHECK((*r.Data)["items"][1] == nlohmann::json({{"id", "PROJ-2"}, {"summary", "Second one"}}));
    }
    {
        // Legacy MCP tool name routes to the same handler.
        const CommandResult r = reg.Dispatch("list_active_tickets", {}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["total"] == 2);
    }
    {
        const CommandResult r = reg.Dispatch("tickets.search_active", {{"query", "second"}}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["total"] == 1);
        CHECK((*r.Data)["items"][0]["id"] == "PROJ-2");
    }
    {
        const CommandResult r = reg.Dispatch("tickets.get", {{"id", "PROJ-1"}}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["fields"]["summary"] == "First ticket");
    }
    {
        const CommandResult r = reg.Dispatch("tickets.get", {{"id", "PROJ-404"}}, ctx);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::NotFound);
    }
    {
        const CommandResult r = reg.Dispatch("tickets.exists", {{"id", "PROJ-2"}}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["exists"] == true);
    }
}

TEST_CASE("users.* — backend results propagate; a failed fetch is BackendError, not an empty ok") {
    FakeUsers users;
    CommandRegistry reg;
    smatchet::cmd::RegisterUsersCommands(reg, users);
    const CommandContext ctx = AutomationCtx();

    {
        const CommandResult r = reg.Dispatch("users.search", {{"query", "hit"}}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["items"][0]["email"] == "hit@example.com");
    }
    {
        const CommandResult r = reg.Dispatch("users.watchers", {{"ticketId", "PROJ-1"}}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["items"][0]["displayName"] == "Watcher One");
    }
    {
        const CommandResult r = reg.Dispatch("users.votes", {{"ticketId", "PROJ-1"}}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["voteCount"] == 3);
        CHECK((*r.Data)["voters"][0]["id"] == "v1");
    }
    users.Fail = true;
    for (const auto& call :
         std::vector<std::pair<std::string, nlohmann::json>>{{"users.search", {{"query", "hit"}}},
                                                             {"users.watchers", {{"ticketId", "PROJ-1"}}},
                                                             {"users.votes", {{"ticketId", "PROJ-1"}}}}) {
        const CommandResult r = reg.Dispatch(call.first, call.second, ctx);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::BackendError);
        CHECK(r.Error.Message.find("boom") != std::string::npos);
    }
}

TEST_CASE("cache.recreate words a failure by whether the cache files were already wiped") {
    FakeSync sync;
    TogglePoster poster;
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);

    sync.RecreateError = "Failed to reopen database: disk full";
    sync.RecreateWipes = false; // nothing was deleted
    const CommandResult untouched = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true));
    REQUIRE_FALSE(untouched.Ok);
    CHECK(untouched.Error.Message.find("was not recreated") != std::string::npos);
    CHECK(untouched.Error.Message.find("was wiped") == std::string::npos);

    sync.RecreateWipes = true; // the files are gone, the new database could not be set up
    const CommandResult wiped = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true));
    REQUIRE_FALSE(wiped.Ok);
    CHECK(wiped.Error.Code == ErrorCode::HandlerError);
    CHECK(wiped.Error.Message.find("was wiped") != std::string::npos);
    CHECK(wiped.Error.Message.find("disk full") != std::string::npos);
    CHECK(wiped.Error.Message.find("was not recreated") == std::string::npos);
    CHECK(sync.FullSyncCalls == 0); // no sync starts after a failure either way
}

TEST_CASE(
    "cache.recreate from the UI thread starts the recreate and returns at once; the sync follows its completion") {
    FakeSync sync;
    sync.HoldRecreate = true; // the real recreate finishes later, on the UI thread
    TogglePoster poster;
    poster.OnUi = true; // the command palette: this thread cannot wait for the outcome
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);

    const CommandResult r = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true));
    REQUIRE(r.Ok);
    CHECK((*r.Data)["started"] == true);
    CHECK((*r.Data)["completed"] == false);
    CHECK(sync.RecreateCalls == 1);
    CHECK(sync.IsLocalCacheRecreating());
    CHECK(sync.FullSyncCalls == 0); // nothing is re-fetched before the new database is in place

    sync.FinishRecreate();
    CHECK_FALSE(sync.IsLocalCacheRecreating());
    CHECK(sync.FullSyncCalls == 1);
}

TEST_CASE("cache.recreate from another thread waits for the outcome and reports whether the wipe happened") {
    FakeSync sync;
    sync.HoldRecreate = true;
    TogglePoster poster; // not on the UI thread: an MCP / CLI / Lua caller
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);

    CommandResult result;
    std::thread caller([&]() { result = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true)); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!sync.IsLocalCacheRecreating() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(sync.IsLocalCacheRecreating());
    sync.RecreateError = "Failed to open new database: disk full";
    sync.RecreateWipes = true; // the files are gone, the new database could not be set up
    sync.FinishRecreate();     // the UI thread's completion
    caller.join();

    REQUIRE_FALSE(result.Ok);
    CHECK(result.Error.Code == ErrorCode::HandlerError);
    CHECK(result.Error.Message.find("was wiped") != std::string::npos);
    CHECK(sync.FullSyncCalls == 0);
}

TEST_CASE("cache.recreate from another thread stops waiting once the host begins shutting down (#2306)") {
    // The outcome is delivered by a UI-thread post, which is a no-op after BeginShutdown; the MCP worker must not
    // hold the host's pool join for the whole 5-minute bound.
    FakeSync sync;
    sync.HoldRecreate = true;
    TogglePoster poster;
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);

    CommandResult result;
    std::thread caller([&]() { result = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true)); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!sync.IsLocalCacheRecreating() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(sync.IsLocalCacheRecreating());
    const auto shutdownAt = std::chrono::steady_clock::now();
    poster.Accepting.store(false);
    caller.join();
    const auto waitedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - shutdownAt).count();

    REQUIRE_FALSE(result.Ok);
    CHECK(result.Error.Code == ErrorCode::HandlerError);
    CHECK(result.Error.Message.find("shutting down") != std::string::npos);
    CHECK(waitedMs < 5000); // one 50 ms wait slice, with room for sanitizers
    sync.FinishRecreate();  // the late completion has no waiter left and must not throw
}

TEST_CASE("cache.recreate with no frame loop pumps the UI-thread queue until the outcome arrives") {
    // Smatchet.exe cmd cache.recreate --yes without MCP: the command runs on the thread that booted the app, nothing
    // drains the dispatcher, and the process exits right after. Returning "started" there left the recreate undone.
    FakeSync sync;
    sync.HoldRecreate = true;
    NoFrameLoopPoster poster;
    poster.OnPump = [&]() {
        if (poster.Pumps == 3) {
            sync.FinishRecreate(); // the dispatcher ran the worker's completion on the third pump
        }
    };
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);

    const CommandResult r = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true));
    REQUIRE(r.Ok);
    CHECK((*r.Data)["completed"] == true);
    CHECK((*r.Data)["wiped"] == true);
    CHECK(poster.Pumps == 3);
    CHECK(sync.RecreateCalls == 1);
    CHECK_FALSE(sync.IsLocalCacheRecreating());
    CHECK(sync.FullSyncCalls == 1); // the follow-up re-fetch started when the new database was ready
}

TEST_CASE("cache.recreate with no frame loop reports a failed recreate by whether the cache was wiped") {
    FakeSync sync;
    sync.HoldRecreate = true;
    sync.RecreateError = "Failed to open new database: disk full";
    sync.RecreateWipes = true;
    NoFrameLoopPoster poster;
    poster.OnPump = [&]() { sync.FinishRecreate(); };
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);

    const CommandResult r = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true));
    REQUIRE_FALSE(r.Ok);
    CHECK(r.Error.Message.find("was wiped") != std::string::npos);
    CHECK(sync.FullSyncCalls == 0);
}

TEST_CASE("cache.recreate with no frame loop fails, rather than claiming it started, when the queue never delivers") {
    // A poster that never drains to an outcome: the old code returned {started: true} with exit 0 and nothing wiped.
    FakeSync sync;
    sync.HoldRecreate = true; // the recreate never finishes
    NoFrameLoopPoster poster;
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.TimeoutMs = 60; // bound the wait

    const CommandResult r = reg.Dispatch("cache.recreate", {}, ctx);
    REQUIRE_FALSE(r.Ok);
    CHECK(r.Error.Code == ErrorCode::HandlerError);
    CHECK(r.Error.Message.find("did not finish") != std::string::npos);
    CHECK(r.Error.Message.find("no frame loop") != std::string::npos);
    CHECK(poster.Pumps >= 1); // it did pump while it waited
    CHECK(sync.RecreateCalls == 1);
    CHECK(sync.FullSyncCalls == 0);
}

TEST_CASE("cache.recreate reports a refusal to start as nothing changed") {
    FakeSync sync;
    sync.RecreateRefusal = "The local cache is already being recreated.";
    TogglePoster poster;
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);

    const CommandResult r = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true));
    REQUIRE_FALSE(r.Ok);
    CHECK(r.Error.Message.find("already being recreated") != std::string::npos);
    CHECK(r.Error.Message.find("was not recreated") != std::string::npos);
    CHECK(sync.FullSyncCalls == 0);
}

TEST_CASE(
    "sync.* / cache.recreate — trigger plumbing, destructive gate on cache.recreate, status mapping, fetch pack") {
    FakeSync sync;
    TogglePoster poster;
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);

    {
        const CommandResult r = reg.Dispatch("sync.incremental", {}, AutomationCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["triggered"] == true);
        CHECK(sync.SyncCalls == 1);
        CHECK(poster.Posts == 1); // hopped to the UI thread instead of running on the caller's thread
    }
    {
        // sync.full no longer wipes anything, so it needs no confirmation: it forces a Full re-download.
        const CommandResult r = reg.Dispatch("sync.full", {}, AutomationCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["triggered"] == true);
        CHECK(sync.RecreateCalls == 0);
        CHECK(sync.FullSyncCalls == 1);
        CHECK(sync.SyncCalls == 2);
        CHECK(poster.Posts == 2);
    }
    {
        const CommandResult r = reg.Dispatch("sync.full", {}, AutomationCtx(false, /*dryRun*/ true));
        REQUIRE(r.Ok);
        CHECK((*r.Data).contains("wouldDo"));
        CHECK(sync.FullSyncCalls == 1);
    }
    {
        // cache.recreate is the destructive wipe: an unconfirmed automation source is stopped by the registry
        // BEFORE the handler runs ...
        const CommandResult r = reg.Dispatch("cache.recreate", {}, AutomationCtx());
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ConfirmRequired);
        CHECK(sync.RecreateCalls == 0);
    }
    {
        const CommandResult r = reg.Dispatch("cache.recreate", {}, AutomationCtx(false, /*dryRun*/ true));
        REQUIRE(r.Ok);
        CHECK((*r.Data).contains("wouldDo"));
        CHECK(sync.RecreateCalls == 0);
    }
    {
        // ... a confirmed one whose wipe fails reports the failure and starts NO sync ...
        sync.RecreateError = "cache locked";
        const CommandResult r = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true));
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::HandlerError);
        CHECK(r.Error.Message.find("cache locked") != std::string::npos);
        CHECK(sync.RecreateCalls == 1);
        CHECK(sync.FullSyncCalls == 1);
        CHECK(sync.SyncCalls == 2);
    }
    {
        // ... and a confirmed one that wipes then re-fetches in full.
        sync.RecreateError.clear();
        const CommandResult r = reg.Dispatch("cache.recreate", {}, AutomationCtx(/*confirmed*/ true));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["triggered"] == true);
        CHECK_FALSE((*r.Data).contains("warning"));
        CHECK(sync.RecreateCalls == 2);
        CHECK(sync.FullSyncCalls == 2);
        CHECK(sync.SyncCalls == 3);
    }
    {
        const CommandResult r = reg.Dispatch("sync.refresh_local", {}, AutomationCtx());
        REQUIRE(r.Ok);
        // The UI-thread hop only resolves the pane; the SQLite read must not run inline.
        CHECK(sync.RefreshCalls == 0);
        CHECK(sync.RefreshAsyncCalls == 1);
        CHECK(poster.Posts == 5);
    }
    {
        const CommandResult r = reg.Dispatch("sync.tracker_status", {}, AutomationCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["state"] == "authenticated-reachable");
        CHECK((*r.Data)["syncWarning"] == "stale view");
        sync.State = TrackerConnectivityState::TransportDown;
        const CommandResult r2 = reg.Dispatch("sync.tracker_status", {}, AutomationCtx());
        REQUIRE(r2.Ok);
        CHECK((*r2.Data)["state"] == "transport-down");
    }
    {
        CachedTicket t;
        t.id = "PROJ-5";
        t.fieldValues["summary"] = "fetched";
        sync.Pack.Tickets.push_back(t);
        sync.Pack.FetchError = "partial page";
        // On the UI thread the blocking fetch is refused (Pillar 2) ...
        poster.OnUi = true;
        const CommandResult refused = reg.Dispatch("sync.fetch_active_view", {}, AutomationCtx());
        REQUIRE_FALSE(refused.Ok);
        CHECK(refused.Error.Code == ErrorCode::HandlerError);
        // ... and runs normally from a CLI / MCP thread.
        poster.OnUi = false;
        const CommandResult r = reg.Dispatch("sync.fetch_active_view", {}, AutomationCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["tickets"][0]["summary"] == "fetched");
        CHECK((*r.Data)["error"] == "partial page");
    }
    {
        sync.Stats.Valid = true;
        sync.Stats.Mode = "delta";
        sync.Stats.RosterSize = 120;
        sync.Stats.BodiesFetched = 3;
        sync.Stats.Unchanged = 117;
        sync.Stats.FallbackReason = "roster error";
        const CommandResult r = reg.Dispatch("sync.stats", {}, AutomationCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["valid"] == true);
        CHECK((*r.Data)["mode"] == "delta");
        CHECK((*r.Data)["rosterSize"] == 120);
        CHECK((*r.Data)["bodiesFetched"] == 3);
        CHECK((*r.Data)["unchanged"] == 117);
        CHECK((*r.Data)["fallbackReason"] == "roster error");
    }
}

TEST_CASE("offline.* — queue projections, replay ticks, dead-letter prune passes exact ids") {
    FakeOfflineQueue q;
    q.Replay.Started = true;
    q.Replay.Creates = 1;
    q.Replay.Actions = 2;
    CommandRegistry reg;
    smatchet::cmd::RegisterOfflineCommands(reg, q);

    {
        const CommandResult r = reg.Dispatch("offline.list_pending", {}, AutomationCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["creates"]["items"][0]["id"] == 11);
        CHECK((*r.Data)["creates"]["items"][0]["payload"] == R"({"projectKey":"ENG"})"); // the account mark stays out
        CHECK((*r.Data)["fieldEdits"]["items"][0]["ticketId"] == "PROJ-9");
    }
    {
        const CommandResult r = reg.Dispatch("offline.replay_now", {}, AutomationCtx(false, /*dryRun*/ true));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["wouldDo"]["pendingCreates"] == 1);
        CHECK(q.ReplayCalls == std::vector<bool>{true});
    }
    {
        const CommandResult r = reg.Dispatch("offline.replay_now", {}, AutomationCtx(/*confirmed*/ true));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["triggered"] == true);
        CHECK((*r.Data)["pendingActions"] == 2);
        CHECK_FALSE(r.Data->contains("reason"));
        CHECK(q.ReplayCalls == std::vector<bool>{true, false});
    }
    {
        // Nothing starts: the answer says so and why, it never claims a replay (#2989).
        q.Replay.Started = false;
        q.Replay.Reason = "read-only";
        q.Replay.Message = "Read-only mode is enabled in Preferences.";
        const CommandResult r = reg.Dispatch("offline.replay_now", {}, AutomationCtx(/*confirmed*/ true));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["triggered"] == false);
        CHECK((*r.Data)["reason"] == "read-only");
    }
    {
        const CommandResult r = reg.Dispatch("offline.prune_dead", {}, AutomationCtx(/*confirmed*/ true));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["deletedCreates"] == 1);
        CHECK((*r.Data)["deletedFieldEdits"] == 1);
        CHECK(q.DeletedCreateIds == std::vector<std::int64_t>{31});
        CHECK(q.DeletedEditIds == std::vector<std::int64_t>{41});
    }
}

TEST_CASE("app.* — version, gated quit, update check, read-only persist round-trip") {
    smatchet_tests::TestEnvGuard env; // app.set_readonly writes through the real ConfigManager
    FakeMeta meta;
    CommandRegistry reg;
    InlinePoster poster;
    TrackerConfig liveConfig;
    const bool liveConfigLoaded = true;
    smatchet::cmd::RegisterAppCommands(reg, meta, poster, liveConfig, liveConfigLoaded);

    {
        const CommandResult r = reg.Dispatch("app.version", {}, AutomationCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["version"] == "9.9.9-test");
        CHECK((*r.Data)["releaseRepo"] == "owner/smatchet");
        // build.agentDebug must be emitted UNCONDITIONALLY. It is the machine
        // surface that separates "no instrumented call site fired" from
        // "SMATCHET_AGENT_DEBUG never reached the compiler", so an absent key
        // restores exactly the ambiguity it exists to remove — and absence is
        // indistinguishable from false to a reader doing `.get<bool>()` on a
        // missing key. Presence + type is the property under test; whether the
        // value is true or false for a given target is pinned separately by
        // tests/Core/AboutInfo.test.cpp against GatherAboutInfo.
        REQUIRE(r.Data->contains("build"));
        const auto& build = (*r.Data)["build"];
        CHECK(build.contains("agentDebug"));
        CHECK(build["agentDebug"].is_boolean());
    }
    {
        const CommandResult r = reg.Dispatch("app.quit", {}, AutomationCtx());
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ConfirmRequired);
        CHECK(meta.QuitRequests == 0);
    }
    {
        const CommandResult r = reg.Dispatch("app.quit", {}, AutomationCtx(/*confirmed*/ true));
        REQUIRE(r.Ok);
        CHECK(meta.QuitRequests == 1);
    }
    {
        const CommandResult r = reg.Dispatch("app.check_updates", {}, AutomationCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["updateAvailable"] == true);
        CHECK((*r.Data)["latestVersion"] == "10.0.0");
        CHECK((*r.Data)["includesPrereleases"] == false);
        CHECK_FALSE(meta.CheckedPrereleases);
    }
    { // the channel is the one the Preferences button checks (#3501)
        TrackerConfig cfg = ConfigManager::Load();
        cfg.UpdateIncludePrerelease = true;
        ConfigManager::Save(cfg);
        const CommandResult r = reg.Dispatch("app.check_updates", {}, AutomationCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["includesPrereleases"] == true);
        CHECK(meta.CheckedPrereleases);
    }
    {
        const CommandResult dry =
            reg.Dispatch("app.set_readonly", {{"on", true}}, AutomationCtx(false, /*dryRun*/ true));
        REQUIRE(dry.Ok);
        CHECK((*dry.Data)["wouldDo"]["readOnlyMode"] == true);
        CHECK_FALSE(ConfigManager::Load().ReadOnlyMode); // dry-run must not persist
        CHECK_FALSE(liveConfig.ReadOnlyMode);            // nor touch the live copy

        const CommandResult r = reg.Dispatch("app.set_readonly", {{"on", true}}, AutomationCtx(/*confirmed*/ true));
        REQUIRE(r.Ok);
        CHECK(ConfigManager::Load().ReadOnlyMode);
    }
}

// The UI loads its config once and writes the whole copy back on any settings change, so a command that
// changed only the file was silently undone by the next unrelated change.
TEST_CASE("app.set_readonly survives the UI's next whole-config save") {
    smatchet_tests::TestEnvGuard env;
    FakeMeta meta;
    TogglePoster poster;
    CommandRegistry reg;
    TrackerConfig liveConfig = ConfigManager::Load();
    const bool loaded = true;
    smatchet::cmd::RegisterAppCommands(reg, meta, poster, liveConfig, loaded);

    for (const bool onUi : {true, false}) {
        poster.OnUi = onUi; // true: palette / toolbar; false: MCP / CLI / Lua worker
        for (const bool on : {true, false}) {
            CAPTURE(onUi);
            CAPTURE(on);
            REQUIRE(liveConfig.ReadOnlyMode != on);
            REQUIRE(reg.Dispatch("app.set_readonly", {{"on", on}}, AutomationCtx(/*confirmed*/ true)).Ok);
            CHECK(liveConfig.ReadOnlyMode == on);

            liveConfig.FontSizePt += 1; // an unrelated settings change
            ConfigManager::Save(liveConfig);
            ConfigManager::InvalidateCache();
            CHECK(ConfigManager::Load().ReadOnlyMode == on);
            CHECK(ConfigManager::Load().FontSizePt == liveConfig.FontSizePt);
        }
    }
}

TEST_CASE("app.set_readonly off the UI thread returns without waiting and wins over a UI save in between") {
    smatchet_tests::TestEnvGuard env;
    FakeMeta meta;
    HeldPostPoster poster;
    CommandRegistry reg;
    TrackerConfig liveConfig = ConfigManager::Load();
    const bool loaded = true;
    smatchet::cmd::RegisterAppCommands(reg, meta, poster, liveConfig, loaded);

    REQUIRE(reg.Dispatch("app.set_readonly", {{"on", true}}, AutomationCtx(/*confirmed*/ true)).Ok);
    REQUIRE(poster.Held);
    CHECK(ConfigManager::Load().ReadOnlyMode); // the write guards see it before any frame runs
    CHECK_FALSE(liveConfig.ReadOnlyMode);      // the UI's copy is never touched from this thread

    liveConfig.FontSizePt += 1;
    ConfigManager::Save(liveConfig); // a UI save gets in first, with the old mode in its copy
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().ReadOnlyMode); // the guards never see the old mode again
    CHECK(ConfigManager::Load().FontSizePt == liveConfig.FontSizePt);

    poster.Held();
    ConfigManager::InvalidateCache();
    CHECK(liveConfig.ReadOnlyMode);
    CHECK(ConfigManager::Load().ReadOnlyMode);
}

TEST_CASE("a held app.set_readonly post yields to a newer command or UI choice for the same key") {
    smatchet_tests::TestEnvGuard env;
    FakeMeta meta;
    HeldPostPoster worker;
    TogglePoster ui;
    ui.OnUi = true;
    TrackerConfig liveConfig = ConfigManager::Load();
    const bool loaded = true;
    CommandRegistry workerReg;
    smatchet::cmd::RegisterAppCommands(workerReg, meta, worker, liveConfig, loaded);
    CommandRegistry uiReg;
    smatchet::cmd::RegisterConfigCommands(uiReg, {ui, liveConfig, loaded, nullptr});

    REQUIRE(workerReg.Dispatch("app.set_readonly", {{"on", true}}, AutomationCtx(/*confirmed*/ true)).Ok);
    REQUIRE(worker.Held);
    SUBCASE("a palette config.set of the same key") {
        CommandContext palette;
        palette.Source = CommandSource::Palette;
        REQUIRE(uiReg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", "false"}}, palette).Ok);
    }
    SUBCASE("the menu toggled on and off again") {
        liveConfig.ReadOnlyMode = true;
        ConfigManager::Save(liveConfig);
        liveConfig.ReadOnlyMode = false;
        ConfigManager::Save(liveConfig);
    }
    worker.Held();
    CHECK_FALSE(liveConfig.ReadOnlyMode);
    ConfigManager::Save(liveConfig);
    ConfigManager::InvalidateCache();
    CHECK_FALSE(ConfigManager::Load().ReadOnlyMode);
}

TEST_CASE("after a command changed a live key, turning it back in the UI is saved") {
    smatchet_tests::TestEnvGuard env;
    FakeMeta meta;
    TogglePoster poster;
    CommandRegistry reg;
    TrackerConfig liveConfig = ConfigManager::Load();
    const bool loaded = true;
    smatchet::cmd::RegisterAppCommands(reg, meta, poster, liveConfig, loaded);
    REQUIRE(reg.Dispatch("app.set_readonly", {{"on", true}}, AutomationCtx(/*confirmed*/ true)).Ok);
    REQUIRE(liveConfig.ReadOnlyMode);
    liveConfig.ReadOnlyMode = false; // the command's old value, now chosen by the user
    ConfigManager::Save(liveConfig);
    ConfigManager::InvalidateCache();
    CHECK_FALSE(ConfigManager::Load().ReadOnlyMode);
}

// Stands in for the config-save worker's queue: one snapshot that stays queued until the test flushes it.
struct QueuedSnapshot {
    static TrackerConfig& Slot() {
        static TrackerConfig slot;
        return slot;
    }
    static bool& Queued() {
        static bool queued = false;
        return queued;
    }
    explicit QueuedSnapshot(const TrackerConfig& snapshot) {
        Slot() = snapshot;
        Queued() = true;
        smatchet::config_save_queue::SetTakePendingHook([](TrackerConfig& out) {
            const bool had = Queued();
            if (had) {
                out = Slot();
            }
            Queued() = false;
            return had;
        });
        smatchet::config_save_queue::SetPatchPendingHook([](const std::function<void(TrackerConfig&)>& patch) {
            if (Queued()) {
                patch(Slot());
            }
        });
    }
    ~QueuedSnapshot() {
        smatchet::config_save_queue::SetTakePendingHook(nullptr);
        smatchet::config_save_queue::SetPatchPendingHook(nullptr);
        Queued() = false;
    }
    QueuedSnapshot(const QueuedSnapshot&) = delete;
    QueuedSnapshot& operator=(const QueuedSnapshot&) = delete;
};

TEST_CASE("app.set_readonly wins over a UI snapshot that is still queued when the live copy takes the new mode") {
    smatchet_tests::TestEnvGuard env;
    FakeMeta meta;
    HeldPostPoster poster;
    CommandRegistry reg;
    TrackerConfig liveConfig = ConfigManager::Load();
    const bool loaded = true;
    smatchet::cmd::RegisterAppCommands(reg, meta, poster, liveConfig, loaded);
    REQUIRE(reg.Dispatch("app.set_readonly", {{"on", true}}, AutomationCtx(/*confirmed*/ true)).Ok);

    liveConfig.FontSizePt += 1;
    const QueuedSnapshot queued(liveConfig); // an unrelated change, with the old mode in its copy
    poster.Held();
    ConfigManager::FlushPendingTrackerSave(); // the worker writes it only now
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().FontSizePt == liveConfig.FontSizePt);
    CHECK(ConfigManager::Load().ReadOnlyMode);
}

TEST_CASE("the live copy never waits for another thread's config write: it takes the value in a later frame") {
    smatchet_tests::TestEnvGuard env;
    HeldPostPoster poster;
    TrackerConfig liveConfig = ConfigManager::Load();
    const bool loaded = true;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, {poster, liveConfig, loaded, nullptr});
    REQUIRE(reg.Dispatch("config.set", {{"key", "maxUserChanges"}, {"value", "77"}}, AutomationCtx()).Ok);
    const std::function<void()> first = poster.Held;
    poster.Held = nullptr;

    std::promise<void> writing;
    std::promise<void> finish;
    std::thread writer([&writing, &finish]() {
        ConfigManager::Update([&writing, &finish](TrackerConfig&) { // runs with the config write lock held
            writing.set_value();
            finish.get_future().wait();
        });
    });
    writing.get_future().wait();
    first();
    const bool reposted = static_cast<bool>(poster.Held);
    const int whileBusy = liveConfig.MaxUserChanges;
    finish.set_value();
    writer.join();

    REQUIRE(reposted);
    CHECK(whileBusy != 77);
    poster.Held();
    CHECK(liveConfig.MaxUserChanges == 77);
}

TEST_CASE("app.set_readonly keeps a key another command changed only in the file") {
    smatchet_tests::TestEnvGuard env;
    FakeMeta meta;
    TogglePoster poster;
    CommandRegistry reg;
    TrackerConfig liveConfig = ConfigManager::Load();
    const bool loaded = true;
    smatchet::cmd::RegisterAppCommands(reg, meta, poster, liveConfig, loaded);
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.Domain = "acme.atlassian.net"; }); // config.set's shape

    REQUIRE(reg.Dispatch("app.set_readonly", {{"on", true}}, AutomationCtx(/*confirmed*/ true)).Ok);
    CHECK(poster.Posts == 1);
    CHECK(liveConfig.ReadOnlyMode);
    CHECK(ConfigManager::Load().ReadOnlyMode);
    CHECK(ConfigManager::Load().Domain == "acme.atlassian.net");
}

TEST_CASE("app.set_readonly before the UI loaded its config leaves the other settings in the file alone") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.Domain = "acme.atlassian.net"; });
    FakeMeta meta;
    TogglePoster poster;
    CommandRegistry reg;
    TrackerConfig liveConfig; // still the defaults
    const bool loaded = false;
    smatchet::cmd::RegisterAppCommands(reg, meta, poster, liveConfig, loaded);

    REQUIRE(reg.Dispatch("app.set_readonly", {{"on", true}}, AutomationCtx(/*confirmed*/ true)).Ok);
    CHECK(poster.Posts == 1);
    CHECK(ConfigManager::Load().ReadOnlyMode);
    CHECK(ConfigManager::Load().Domain == "acme.atlassian.net");
}

TEST_CASE("attach.* — open forwards the triple; failed preview download is HandlerError") {
    FakeAttachments att;
    CommandRegistry reg;
    smatchet::cmd::RegisterAttachCommands(reg, att);
    const nlohmann::json args = {{"url", "https://t.example/a.png"}, {"filename", "a.png"}, {"mimeType", "image/png"}};

    {
        const CommandResult r = reg.Dispatch("attach.open", args, AutomationCtx(/*confirmed*/ true));
        REQUIRE(r.Ok);
        CHECK(att.OpenedUrl == "https://t.example/a.png");
        CHECK(att.OpenedFilename == "a.png");
        CHECK(att.OpenedMime == "image/png");
    }
    {
        const CommandResult r = reg.Dispatch("attach.download_preview", args, AutomationCtx());
        REQUIRE(r.Ok);
        att.DownloadOk = false;
        const CommandResult fail = reg.Dispatch("attach.download_preview", args, AutomationCtx());
        REQUIRE_FALSE(fail.Ok);
        CHECK(fail.Error.Code == ErrorCode::HandlerError);
        CHECK(fail.Error.Message.find("disk full") != std::string::npos);
    }
}

TEST_CASE("attach.open — says what became of the file, not just that it was asked to open") {
    FakeAttachments att;
    CommandRegistry reg;
    smatchet::cmd::RegisterAttachCommands(reg, att);
    const nlohmann::json args = {{"url", "https://t.example/a.exe"}, {"filename", "a.exe"}};
    const auto open = [&](AttachmentOpenOutcome outcome) {
        att.Outcome = outcome;
        return reg.Dispatch("attach.open", args, AutomationCtx(/*confirmed*/ true));
    };
    const CommandResult viewer = open(AttachmentOpenOutcome::OpenedInViewer);
    REQUIRE(viewer.Ok);
    CHECK(viewer.Data->at("opened") == true);
    CHECK(viewer.Data->at("outcome") == "viewer");
    CHECK(open(AttachmentOpenOutcome::OpenedInBrowser).Data->at("outcome") == "browser");
    const CommandResult folder = open(AttachmentOpenOutcome::ShownInFolder);
    REQUIRE(folder.Ok);
    CHECK(folder.Data->at("opened") == false);
    CHECK(folder.Data->at("outcome") == "folder");
    const CommandResult none = open(AttachmentOpenOutcome::NotOpened);
    REQUIRE_FALSE(none.Ok);
    CHECK(none.Error.Code == ErrorCode::HandlerError);
}

TEST_CASE("attach.open — a link the policy refuses fails visibly and is never opened") {
    FakeAttachments att;
    CommandRegistry reg;
    smatchet::cmd::RegisterAttachCommands(reg, att);
    const char* const refused[] = {"file:///etc/passwd", "a.png", "https://exa\xE2\x80\x8Bmple.com/a.png",
                                   "mailto:a@b.example?su\"b=x"}; // refused only once encoded
    const char* const reasons[] = {"scheme-not-allowed", "no-scheme", "deceptive-host", "mailto-attachment"};
    for (int i = 0; i < 4; ++i) {
        CAPTURE(refused[i]);
        const nlohmann::json args = {{"url", refused[i]}, {"filename", "a.png"}};
        const CommandResult r = reg.Dispatch("attach.open", args, AutomationCtx(/*confirmed*/ true));
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
        CHECK(r.Error.Message.find(reasons[i]) != std::string::npos);
        CHECK(att.OpenedUrl.empty());
    }
}

TEST_CASE("ticket.* mutations — catalog lookup, dry-run diff, worklog formatting, create paths") {
    FakeMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    const CommandContext yes = AutomationCtx(/*confirmed*/ true);

    {
        const nlohmann::json args = {{"id", "PROJ-1"}, {"field", "status"}, {"value", "Done"}};
        const CommandResult r = reg.Dispatch("ticket.set_field", args, yes);
        REQUIRE(r.Ok);
        CHECK(mut.LastEditIssue == "PROJ-1");
        CHECK(mut.LastEditValues == std::vector<std::string>{"Done"});
    }
    {
        // Dry-run reads the current value off the snapshot for the diff preview.
        const nlohmann::json args = {{"id", "PROJ-1"}, {"field", "status"}, {"value", "Done"}};
        const CommandResult r = reg.Dispatch("ticket.set_field", args, AutomationCtx(false, /*dryRun*/ true));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["wouldDo"]["from"] == "Open");
        CHECK((*r.Data)["wouldDo"]["to"] == "Done");
    }
    {
        const nlohmann::json args = {{"id", "PROJ-1"}, {"field", "nosuch"}, {"value", "x"}};
        const CommandResult r = reg.Dispatch("ticket.set_field", args, yes);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::NotFound);
    }
    {
        mut.EditOutcome = PendingActionSubmitResult::Kind::Failed;
        const nlohmann::json args = {{"id", "PROJ-1"}, {"field", "status"}, {"value", "Done"}};
        const CommandResult r = reg.Dispatch("ticket.set_field", args, yes);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::BackendError);
        CHECK(r.Error.Message.find("edit rejected") != std::string::npos);
        mut.EditOutcome = PendingActionSubmitResult::Kind::Sent;
    }
    {
        // Tracker unreachable: a field edit is saved to the offline queue and sent on reconnect —
        // a success whose envelope says so, for set_field, transition and each set_fields entry.
        mut.EditOutcome = PendingActionSubmitResult::Kind::Queued;
        const nlohmann::json args = {{"id", "PROJ-1"}, {"field", "status"}, {"value", "Done"}};
        const CommandResult s = reg.Dispatch("ticket.set_field", args, yes);
        REQUIRE(s.Ok);
        CHECK((*s.Data)["ok"] == true);
        CHECK((*s.Data)["queued"] == true);
        CHECK((*s.Data)["offlineId"] == 42);
        const CommandResult t = reg.Dispatch("ticket.transition", {{"id", "PROJ-1"}, {"toStatus", "Done"}}, yes);
        REQUIRE(t.Ok);
        CHECK((*t.Data)["queued"] == true);
        const nlohmann::json fields = {{"status", "Done"}};
        const CommandResult m = reg.Dispatch("ticket.set_fields", {{"id", "PROJ-1"}, {"fields", fields}}, yes);
        REQUIRE(m.Ok);
        CHECK((*m.Data)["results"]["status"]["ok"] == true);
        CHECK((*m.Data)["results"]["status"]["queued"] == true);
        CHECK((*m.Data)["results"]["status"]["error"] == "");
        CHECK_FALSE(s.Data->contains("message"));
        mut.HeldForAccount = true; // the tracker is reachable, but the API key was changed: say so
        const CommandResult held = reg.Dispatch("ticket.set_field", args, yes);
        REQUIRE(held.Ok);
        CHECK((*held.Data)["message"].get<std::string>().find("API key") != std::string::npos);
        mut.HeldForAccount = false;
        mut.HeldForSite = true;
        const CommandResult elsewhere = reg.Dispatch("ticket.set_field", args, yes);
        REQUIRE(elsewhere.Ok);
        CHECK((*elsewhere.Data)["message"].get<std::string>().find("another site") != std::string::npos);
        mut.HeldForSite = false;
        mut.EditOutcome = PendingActionSubmitResult::Kind::Sent;
    }
    {
        const CommandResult r = reg.Dispatch("ticket.add_comment", {{"id", "PROJ-1"}, {"body", "hi"}}, yes);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["ok"] == true);
        CHECK_FALSE(r.Data->contains("queued"));
        mut.CommentOutcome = PendingActionSubmitResult::Kind::Failed;
        const CommandResult fail = reg.Dispatch("ticket.add_comment", {{"id", "PROJ-1"}, {"body", "hi"}}, yes);
        REQUIRE_FALSE(fail.Ok);
        CHECK(fail.Error.Code == ErrorCode::BackendError);
        CHECK(fail.Error.Message.find("comment rejected") != std::string::npos);
        mut.CommentOutcome = PendingActionSubmitResult::Kind::Sent;
    }
    {
        // Tracker unreachable: the write is saved to the pending-action queue and posts on reconnect.
        // Still a success, and the envelope says it was queued and which queue row holds it.
        mut.CommentOutcome = PendingActionSubmitResult::Kind::Queued;
        const CommandResult c = reg.Dispatch("ticket.add_comment", {{"id", "PROJ-1"}, {"body", "hi"}}, yes);
        REQUIRE(c.Ok);
        CHECK((*c.Data)["ok"] == true);
        CHECK((*c.Data)["queued"] == true);
        CHECK((*c.Data)["offlineId"] == 42);
        CHECK_FALSE(c.Data->contains("message"));
        mut.HeldForSite = true; // the tracker is reachable, but the settings name another server: say so
        const CommandResult held = reg.Dispatch("ticket.add_comment", {{"id", "PROJ-1"}, {"body", "hi"}}, yes);
        REQUIRE(held.Ok);
        CHECK((*held.Data)["queued"] == true);
        CHECK((*held.Data)["message"].get<std::string>().find("another site") != std::string::npos);
        mut.HeldForSite = false;
        mut.WorklogOutcome = PendingActionSubmitResult::Kind::Queued;
        const CommandResult w = reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", 60}}, yes);
        REQUIRE(w.Ok);
        CHECK((*w.Data)["queued"] == true);
        CHECK((*w.Data)["offlineId"] == 42);
        CHECK((*w.Data)["timeSpent"] == "1m");
        mut.WorklogOutcome = PendingActionSubmitResult::Kind::Failed;
        const CommandResult wf = reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", 60}}, yes);
        REQUIRE_FALSE(wf.Ok);
        CHECK(wf.Error.Code == ErrorCode::BackendError);
        mut.CommentOutcome = PendingActionSubmitResult::Kind::Sent;
        mut.WorklogOutcome = PendingActionSubmitResult::Kind::Sent;
    }
    {
        // 5400 s -> "1h 30m"; 2700 s -> "45m".
        const CommandResult r = reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", 5400}}, yes);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["timeSpent"] == "1h 30m");
        reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", 2700}}, yes);
        CHECK(mut.LastWorklogTimeSpent == "45m");

        // #2054: the sub-minute remainder used to be dropped — 3630 s went to the tracker as "1h",
        // silently logging 30 s less than the caller asked for. Every non-zero component is emitted.
        reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", 3630}}, yes);
        CHECK(mut.LastWorklogTimeSpent == "1h 30s");
        reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", 3690}}, yes);
        CHECK(mut.LastWorklogTimeSpent == "1h 1m 30s");
        reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", 90}}, yes);
        CHECK(mut.LastWorklogTimeSpent == "1m 30s");

        // #2054: zero / negative are rejected as an argument error instead of being submitted as
        // timeSpent="0s" / "-30s" and coming back as an opaque backend rejection. The fake records
        // the last timeSpent it saw, so an unchanged value proves SubmitOrQueueWorklog was never reached.
        mut.LastWorklogTimeSpent = "sentinel";
        const CommandResult zero = reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", 0}}, yes);
        REQUIRE_FALSE(zero.Ok);
        CHECK(zero.Error.Code == ErrorCode::ValidationError);
        CHECK(mut.LastWorklogTimeSpent == "sentinel");

        const CommandResult neg = reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", -30}}, yes);
        REQUIRE_FALSE(neg.Ok);
        CHECK(neg.Error.Code == ErrorCode::ValidationError);
        CHECK(mut.LastWorklogTimeSpent == "sentinel");

        // An omitted `seconds` is caught earlier, by the registry's Required check.
        const CommandResult missing = reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}}, yes);
        REQUIRE_FALSE(missing.Ok);
        CHECK(missing.Error.Code == ErrorCode::MissingRequiredArg);
        CHECK(mut.LastWorklogTimeSpent == "sentinel");
    }
    {
        // Direct unit coverage of the shared formatter the handler delegates to (production symbol,
        // not a re-implementation) — including the boundaries the handler itself never reaches.
        using smatchet::cmd::builtin_detail::FormatWorklogTimeSpent;
        CHECK(FormatWorklogTimeSpent(3600) == "1h");
        CHECK(FormatWorklogTimeSpent(60) == "1m");
        CHECK(FormatWorklogTimeSpent(1) == "1s");
        CHECK(FormatWorklogTimeSpent(59) == "59s");
        CHECK(FormatWorklogTimeSpent(3661) == "1h 1m 1s");
        CHECK(FormatWorklogTimeSpent(7200) == "2h");
        // Non-positive is a programming error (the handler rejects it first) — never an empty or
        // negative timeSpent on the wire.
        CHECK(FormatWorklogTimeSpent(0) == "0s");
        CHECK(FormatWorklogTimeSpent(-30) == "0s");
    }
    {
        const CommandResult r = reg.Dispatch("ticket.transition", {{"id", "PROJ-1"}, {"toStatus", "Done"}}, yes);
        REQUIRE(r.Ok);
        CHECK(mut.LastEditValues == std::vector<std::string>{"Done"});
        CHECK_FALSE(r.Data->contains("queued"));
    }
    {
        const nlohmann::json fields = {{"status", "Done"}, {"nosuch", "x"}};
        const CommandResult r = reg.Dispatch("ticket.set_fields", {{"id", "PROJ-1"}, {"fields", fields}}, yes);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["results"]["status"]["ok"] == true);
        CHECK((*r.Data)["results"]["nosuch"]["ok"] == false);
    }
    {
        const nlohmann::json args = {{"projectKey", "PROJ"}, {"summary", "s"}, {"offline", true}};
        const CommandResult r = reg.Dispatch("ticket.create", args, yes);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["offlineId"] == 77);
        mut.QueuedId = 0;
        const CommandResult fail = reg.Dispatch("ticket.create", args, yes);
        CHECK(fail.Error.Code == ErrorCode::HandlerError);
        CHECK(fail.Error.Message == "Failed to queue offline create."); // no specific reason: the generic text
        mut.QueueRefusal = "The local database is being recreated, retry in a moment.";
        const CommandResult recreating = reg.Dispatch("ticket.create", args, yes);
        CHECK(recreating.Error.Code == ErrorCode::HandlerError);
        CHECK(recreating.Error.Message == mut.QueueRefusal); // the refusal reaches the caller
    }
    {
        const nlohmann::json args = {{"projectKey", "PROJ"}, {"summary", "s"}};
        const CommandResult r = reg.Dispatch("ticket.create", args, yes);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["issueKey"] == "PROJ-100");
        mut.CreateOk = false;
        const CommandResult fail = reg.Dispatch("ticket.create", args, yes);
        REQUIRE_FALSE(fail.Ok);
        CHECK(fail.Error.Code == ErrorCode::BackendError);
    }
}

namespace {

CachedTicket LabelledTicket(const std::string& id, const std::string& labels) {
    CachedTicket ticket;
    ticket.id = id;
    ticket.fieldValues["labels"] = labels;
    return ticket;
}

void UseLabelsField(FakeMutations& mut) {
    mut.LabelsField.Id = "labels";
    mut.LabelsField.Name = "Labels";
    mut.LabelsField.Family = TrackerFieldFamily::Labels;
}

nlohmann::json AddLabelArgs(std::initializer_list<const char*> ids) {
    nlohmann::json args = {{"field", "labels"}, {"mode", "add"}};
    args["values"] = nlohmann::json::array({"urgent"});
    args["ids"] = nlohmann::json::array();
    for (const char* id : ids) {
        args["ids"].push_back(id);
    }
    return args;
}

} // namespace

TEST_CASE("ticket.set_field_bulk add never replaces the labels of a ticket whose view does not load them (#3083)") {
    FakeMutations mut;
    UseLabelsField(mut);
    CachedTicket notLoaded; // a sync fetched the view's columns only, and Labels is not one of them
    notLoaded.id = "PROJ-1";
    notLoaded.fieldValues["status"] = "Open";
    mut.Snapshot = std::make_shared<const std::vector<CachedTicket>>(
        std::vector<CachedTicket>{notLoaded, LabelledTicket("PROJ-2", "")});
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);

    OffUiThreading worker;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &worker;
    const CommandResult r = reg.Dispatch("ticket.set_field_bulk", AddLabelArgs({"PROJ-1", "PROJ-2"}), ctx);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["skipped"] == 1);
    CHECK((*r.Data)["rows"][0]["state"] == "skipped");
    CHECK((*r.Data)["rows"][0]["message"].get<std::string>().find("does not load this field") != std::string::npos);
    CHECK(mut.SentIds == std::vector<std::string>{"PROJ-2"}); // loaded and empty: safe to merge
}

TEST_CASE("ticket.set_field_bulk add merges with the labels the ticket has when its row is sent (#3104)") {
    FakeMutations mut;
    UseLabelsField(mut);
    mut.Snapshot = std::make_shared<const std::vector<CachedTicket>>(
        std::vector<CachedTicket>{LabelledTicket("PROJ-1", "a"), LabelledTicket("PROJ-2", "b")});
    mut.AfterSend = [](FakeMutations& m) { // a sync brings a teammate's label while the job runs
        m.Snapshot = std::make_shared<const std::vector<CachedTicket>>(
            std::vector<CachedTicket>{LabelledTicket("PROJ-1", "a, urgent"), LabelledTicket("PROJ-2", "b, new")});
    };
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);

    OffUiThreading worker;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &worker;
    const CommandResult r = reg.Dispatch("ticket.set_field_bulk", AddLabelArgs({"PROJ-1", "PROJ-2"}), ctx);
    REQUIRE(r.Ok);
    REQUIRE(mut.SentValues.size() == 2);
    CHECK(mut.SentValues[1] == std::vector<std::string>{"b", "new", "urgent"});
}

TEST_CASE("a command from an MCP client runs under the MCP audit source, any other under its caller's") {
    CommandRegistry reg;
    std::string seen;
    smatchet::cmd::Command c;
    c.Name = "test.audit";
    c.Handler = [&seen](const nlohmann::json&, const CommandContext&) {
        seen = FieldEditAuditSource::Current();
        return CommandResult::Success(nlohmann::json::object());
    };
    reg.Register(std::move(c));

    CommandContext ctx;
    ctx.Source = smatchet::cmd::CommandSource::Mcp;
    REQUIRE(reg.Dispatch("test.audit", nlohmann::json::object(), ctx).Ok);
    CHECK(seen == "mcp");
    CHECK(std::string(FieldEditAuditSource::Current()) == "ui");

    ctx.Source = smatchet::cmd::CommandSource::Palette;
    REQUIRE(reg.Dispatch("test.audit", nlohmann::json::object(), ctx).Ok);
    CHECK(seen == "ui");

    // A script that an MCP client sent stays the client's.
    const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
    ctx.Source = smatchet::cmd::CommandSource::Lua;
    REQUIRE(reg.Dispatch("test.audit", nlohmann::json::object(), ctx).Ok);
    CHECK(seen == "mcp");
}

TEST_CASE("ticket.set_field_bulk takes an empty Lua table for values left out, not for a wish to clear the field") {
    FakeMutations mut;
    UseLabelsField(mut);
    mut.Snapshot =
        std::make_shared<const std::vector<CachedTicket>>(std::vector<CachedTicket>{LabelledTicket("PROJ-1", "a")});
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading worker;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &worker;

    nlohmann::json args = {{"ids", nlohmann::json::array({"PROJ-1"})},
                           {"field", "labels"},
                           {"values", nlohmann::json::object()}}; // what {} in Lua converts to
    CommandResult r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
    REQUIRE_FALSE(r.Ok);
    CHECK(r.Error.Code == ErrorCode::ValidationError);
    CHECK(mut.WrittenTo.empty());

    args["values"] = "{}"; // as text it came from someone who wrote it, not from an empty Lua table
    r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
    REQUIRE_FALSE(r.Ok);
    CHECK(r.Error.Code == ErrorCode::ValidationError);

    args["values"] = nlohmann::json::array({"a", nullptr}); // a hole in a Lua list: no label called "null"
    r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
    REQUIRE_FALSE(r.Ok);
    CHECK(r.Error.Code == ErrorCode::ValidationError);

    args["values"] = nlohmann::json::array({std::numeric_limits<double>::quiet_NaN()}); // 0/0 in Lua
    CHECK(reg.Dispatch("ticket.set_field_bulk", args, ctx).Error.Code == ErrorCode::ValidationError);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    r = reg.Dispatch("ticket.set_field", {{"id", "PROJ-1"}, {"field", "labels"}, {"value", nan}}, ctx);
    REQUIRE_FALSE(r.Ok);
    CHECK(r.Error.Code == ErrorCode::ValidationError);
    for (const bool dryRun : {false, true}) { // the preview refuses what the write would
        ctx.DryRun = dryRun;
        r = reg.Dispatch("ticket.set_fields", {{"id", "PROJ-1"}, {"fields", {{"labels", nullptr}}}}, ctx);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
    }
    ctx.DryRun = false;

    nlohmann::json noIds = args;
    noIds["values"] = nlohmann::json::array({"a"});
    noIds["ids"] = nlohmann::json::object();
    r = reg.Dispatch("ticket.set_field_bulk", noIds, ctx);
    REQUIRE_FALSE(r.Ok);
    CHECK(r.Error.Code == ErrorCode::MissingRequiredArg);
    CHECK(mut.WrittenTo.empty());

    args["values"] = nlohmann::json::array(); // a JSON list that is empty does clear it
    r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
    REQUIRE(r.Ok);
    CHECK(mut.WrittenTo.size() == 1);
}

TEST_CASE("ticket.set_field_bulk neither merges with nor compares rows that are hidden from its caller") {
    FakeMutations mut;
    UseLabelsField(mut);
    mut.RowsHidden = true;
    mut.Snapshot = std::make_shared<const std::vector<CachedTicket>>(
        std::vector<CachedTicket>{LabelledTicket("PROJ-1", "secret")});
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading worker;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &worker;

    nlohmann::json args = AddLabelArgs({"PROJ-1"});
    CommandResult r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["skipped"] == 1);
    CHECK(mut.SentIds.empty());

    args["mode"] = "replace"; // a right guess must look like any other value
    args["values"] = nlohmann::json::array({"secret"});
    r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["skipped"] == 0);
    CHECK(mut.SentIds == std::vector<std::string>{"PROJ-1"});
}

TEST_CASE("ticket.set_fields looks every field up before its first write (#3103)") {
    FakeMutations mut;
    UseLabelsField(mut);
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    const nlohmann::json fields = {{"labels", "x"}, {"status", "Done"}};
    const CommandResult r =
        reg.Dispatch("ticket.set_fields", {{"id", "PROJ-1"}, {"fields", fields}}, AutomationCtx(/*confirmed*/ true));
    REQUIRE(r.Ok);
    CHECK(mut.SentIds.size() == 2);
    CHECK(mut.LookupsAfterSends == std::vector<std::size_t>{0, 0});
}

TEST_CASE("ticket.set_fields fails when no field was written, and counts a partial failure (#3106)") {
    FakeMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    const CommandContext yes = AutomationCtx(/*confirmed*/ true);
    const nlohmann::json one = {{"status", "Done"}};
    const nlohmann::json unknown = {{"nosuch", "x"}};
    const nlohmann::json both = {{"status", "Done"}, {"nosuch", "x"}};

    const CommandResult partial = reg.Dispatch("ticket.set_fields", {{"id", "PROJ-1"}, {"fields", both}}, yes);
    REQUIRE(partial.Ok);
    CHECK((*partial.Data)["saved"] == 1);
    CHECK((*partial.Data)["failed"] == 1);
    CHECK((*partial.Data)["failures"] == "nosuch: field not found");

    const CommandResult none = reg.Dispatch("ticket.set_fields", {{"id", "PROJ-1"}, {"fields", unknown}}, yes);
    REQUIRE_FALSE(none.Ok);
    CHECK(none.Error.Code == ErrorCode::NotFound);

    mut.EditOutcome = PendingActionSubmitResult::Kind::Failed;
    const CommandResult rejected = reg.Dispatch("ticket.set_fields", {{"id", "PROJ-1"}, {"fields", one}}, yes);
    REQUIRE_FALSE(rejected.Ok);
    CHECK(rejected.Error.Code == ErrorCode::BackendError);
    REQUIRE(rejected.Error.Details);
    CHECK((*rejected.Error.Details)["results"]["status"]["error"] == "edit rejected");
}

TEST_CASE("no ticket write started on the UI thread sends anything there, and a quit loses none (#2826)") {
    smatchet_tests::TestEnvGuard env; // a profile with no setup is read-only
    FakeMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    HeldTaskThreading ui;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &ui;
    const nlohmann::json fields = {{"status", "Done"}};

    SUBCASE("field edits") {
        const std::vector<std::pair<std::string, nlohmann::json>> calls = {
            {"ticket.set_field", {{"id", "PROJ-1"}, {"field", "status"}, {"value", "Done"}}},
            {"ticket.transition", {{"id", "PROJ-1"}, {"toStatus", "Done"}}},
            {"ticket.set_fields", {{"id", "PROJ-1"}, {"fields", fields}}}};
        for (std::size_t i = 0; i < calls.size(); ++i) {
            CAPTURE(calls[i].first);
            const CommandResult r = reg.Dispatch(calls[i].first, calls[i].second, ctx);
            CAPTURE(r.Error.Message);
            REQUIRE(r.Ok);
            CHECK((*r.Data)["started"] == true);
            CHECK((*r.Data)["id"] == "PROJ-1");
            REQUIRE(ui.Held);
            CHECK(mut.SentIds.empty());
            ui.Held = nullptr; // the quit destroys the task unrun
            CHECK(mut.UnrunJobs.size() == i + 1);
        }
        CHECK(mut.SentIds.empty());
    }
    SUBCASE("a comment and a worklog are handed over as writes that queue without a request") {
        REQUIRE(reg.Dispatch("ticket.add_comment", {{"id", "PROJ-1"}, {"body", "hi"}}, ctx).Ok);
        ui.Held = nullptr;
        REQUIRE(reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", 60}}, ctx).Ok);
        CHECK(mut.LastWorklogTimeSpent.empty());
        ui.Held = nullptr;
        CHECK(mut.CommentConnectivity.empty());
        REQUIRE(mut.UnrunWrites.size() == 2);
        mut.CommentOutcome = PendingActionSubmitResult::Kind::Queued;
        CHECK(mut.UnrunWrites[0].QueueOffline());
        CHECK(mut.CommentConnectivity ==
              std::vector<TrackerConnectivityState>{TrackerConnectivityState::TransportDown});
    }
    SUBCASE("two writes run in the order they were made, on one worker") {
        REQUIRE(reg.Dispatch("ticket.set_field", {{"id", "PROJ-1"}, {"field", "status"}, {"value", "A"}}, ctx).Ok);
        const std::function<void()> worker = std::move(ui.Held);
        ui.Held = nullptr;
        REQUIRE(reg.Dispatch("ticket.transition", {{"id", "PROJ-2"}, {"toStatus", "B"}}, ctx).Ok);
        CHECK_FALSE(ui.Held); // no second worker that could overtake the first
        worker();
        CHECK(mut.SentIds == std::vector<std::string>{"PROJ-1", "PROJ-2"});
    }
}

TEST_CASE("offline.* never touch the database on the UI thread (#2985)") {
    FakeOfflineQueue q;
    CommandRegistry reg;
    smatchet::cmd::RegisterOfflineCommands(reg, q);
    HeldTaskThreading ui;
    for (const bool dryRun : {true, false}) {
        CommandContext ctx = AutomationCtx(/*confirmed*/ true, dryRun);
        ctx.Threading = &ui;
        for (const char* name : {"offline.list_pending", "offline.replay_now", "offline.prune_dead"}) {
            CAPTURE(name);
            if (dryRun && std::string(name) == "offline.list_pending") {
                continue; // read-only: it has no dry run
            }
            const std::size_t replays = q.ReplayCalls.size();
            const CommandResult r = reg.Dispatch(name, {}, ctx);
            REQUIRE(r.Ok);
            CHECK((*r.Data)["started"] == true);
            CHECK(q.ReplayCalls.size() == replays);
            CHECK(q.DeletedCreateIds.empty());
            REQUIRE(ui.Held);
            const std::function<void()> work = std::move(ui.Held);
            ui.Held = nullptr;
            work();
        }
    }
    CHECK(q.DeletedCreateIds == std::vector<std::int64_t>{31});
}

TEST_CASE("sync.fetch_active_view fails when nothing was fetched because of an error (#3102)") {
    FakeSync sync;
    TogglePoster poster;
    CommandRegistry reg;
    smatchet::cmd::RegisterSyncCommands(reg, sync, poster);

    sync.Pack.FetchError = "Could not resolve host";
    sync.Pack.FetchErrorTransient = true;
    const CommandResult failed = reg.Dispatch("sync.fetch_active_view", {}, AutomationCtx());
    REQUIRE_FALSE(failed.Ok);
    CHECK(failed.Error.Code == ErrorCode::BackendError);
    CHECK(failed.Error.Message == "Could not resolve host");
    REQUIRE(failed.Error.Details);
    CHECK((*failed.Error.Details)["transient"] == true);

    sync.Pack = TrackerIssueFetchPack();
    const CommandResult empty = reg.Dispatch("sync.fetch_active_view", {}, AutomationCtx());
    REQUIRE(empty.Ok); // a view that really has no tickets
    CHECK((*empty.Data)["tickets"].empty());
}

TEST_CASE("a number argument with trailing text is refused, not cut (#3110)") {
    CommandRegistry reg;
    smatchet::cmd::Command c;
    c.Name = "test.number";
    c.Params.resize(2);
    c.Params[0].Name = "i";
    c.Params[0].Type = smatchet::cmd::ParamType::Int;
    c.Params[1].Name = "n";
    c.Params[1].Type = smatchet::cmd::ParamType::Number;
    c.Handler = [](const nlohmann::json& args, const CommandContext&) { return CommandResult::Success(args); };
    reg.Register(std::move(c));

    for (const char* text : {"60min", "1h", "1e3", "12 3", "", "x"}) {
        CAPTURE(text);
        const CommandResult r = reg.Dispatch("test.number", {{"i", text}}, AutomationCtx());
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
    }
    for (const char* text : {"1.5h", "2,5", "abc"}) {
        CAPTURE(text);
        CHECK_FALSE(reg.Dispatch("test.number", {{"n", text}}, AutomationCtx()).Ok);
    }
    const CommandResult ok = reg.Dispatch("test.number", {{"i", " 60 "}, {"n", "1e3\n"}}, AutomationCtx());
    REQUIRE(ok.Ok);
    CHECK((*ok.Data)["i"] == 60);
    CHECK((*ok.Data)["n"] == 1000.0);
}

TEST_CASE("list arguments are published as arrays (#3108)") {
    FakeMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    const nlohmann::json bulk = reg.FindLocked("ticket.set_field_bulk")->BuildJsonSchema()["properties"];
    CHECK(bulk["ids"]["type"] == "array");
    CHECK(bulk["ids"]["items"].is_object());
    CHECK(bulk["values"]["type"] == "array");
    const nlohmann::json fields = reg.FindLocked("ticket.set_fields")->BuildJsonSchema()["properties"];
    CHECK(fields["fields"]["type"] == "object");
}

TEST_CASE("a result that is not UTF-8 is repaired, not lost (#3101)") {
    const CommandResult r = CommandResult::Success({{"line", "cut \xC3"}});
    const nlohmann::json wire = r.ToWireJson("debug.log_tail");
    CHECK_THROWS(wire.dump());
    CHECK(smatchet::cmd::DumpWireJson(wire).find("cut \xEF\xBF\xBD") != std::string::npos);
}

TEST_CASE("a Success whose data reports a failure is recognised (#3109)") {
    std::string error;
    const auto reports = [&error](nlohmann::json data) {
        return smatchet::cmd::ReportsFailure(CommandResult::Success(std::move(data)), error);
    };
    CHECK(reports({{"ok", false}, {"error", "Update check failed"}}));
    CHECK(error == "Update check failed");
    CHECK(reports({{"ok", false}}));
    CHECK(error.empty());
    CHECK_FALSE(reports({{"error", "timeout"}})); // sync.stats: how the last sync ended
    CHECK_FALSE(reports({{"ok", true}, {"error", "a note"}}));
    CHECK_FALSE(reports({{"error", ""}}));
    CHECK_FALSE(reports({{"started", true}}));
    CHECK_FALSE(reports(nlohmann::json::array()));

    using smatchet::cmd::AnswerAsText;
    CHECK(AnswerAsText({{"debug", false}, {"version", "1.2"}}, 240) == "debug: false, version: 1.2");
    const nlohmann::json nestedFirst = {{"build", {{"type", std::string(300, 'x')}}}, {"version", "1.2"}};
    CHECK(AnswerAsText(nestedFirst, 60).find("version: 1.2, build: ") == 0);
    CHECK(AnswerAsText({{"text", std::string(500, 'x')}}, 40).size() == 40 + 3); // the "..."
}

TEST_CASE("the log collectors of debug.lua_log_test drop a line that comes after the command (#3099)") {
    smatchet::cmd::LuaLogCapture capture;
    std::vector<std::string> log;
    std::vector<std::string> errors;
    capture.Log("a");
    capture.Error("b");
    capture.Finish(log, errors);
    CHECK(log == std::vector<std::string>{"a"});
    CHECK(errors == std::vector<std::string>{"b"});
    capture.Log("late");
    capture.Error("late");
    capture.Finish(log, errors);
    CHECK(log.empty());
    CHECK(errors.empty());
}

TEST_CASE("the commands that ask a server leave the UI thread (#3092)") {
    FakeUsers users;
    FakeAttachments attachments;
    FakeFields fields;
    FakeMeta meta;
    CommandRegistry reg;
    smatchet::cmd::RegisterUsersCommands(reg, users);
    smatchet::cmd::RegisterAttachCommands(reg, attachments);
    smatchet::cmd::RegisterFieldsCommands(reg, fields);
    InlinePoster poster;
    TrackerConfig liveConfig;
    const bool liveConfigLoaded = true;
    smatchet::cmd::RegisterAppCommands(reg, meta, poster, liveConfig, liveConfigLoaded);
    HeldTaskThreading ui;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &ui;
    const std::vector<std::pair<std::string, nlohmann::json>> calls = {
        {"users.search", {{"query", "hit"}}},
        {"users.watchers", {{"ticketId", "PROJ-1"}}},
        {"users.votes", {{"ticketId", "PROJ-1"}}},
        {"attach.download_preview", {{"url", "https://t.example/a"}, {"filename", "a.png"}}},
        {"fields.refresh_catalog", nlohmann::json::object()},
        {"app.check_updates", nlohmann::json::object()}};
    for (const auto& call : calls) {
        CAPTURE(call.first);
        const CommandResult r = reg.Dispatch(call.first, call.second, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["started"] == true);
        REQUIRE(ui.Held);
        ui.Held();
        ui.Held = nullptr;
    }
    CHECK(fields.RefreshCalls == 1);
}

// A toolbar button or a shortcut runs a confirmed command on a worker; by then the user may have clicked another pane.
TEST_CASE("ticket.* — a command confirmed for one pane never writes to a pane focused since") {
    FakeMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading worker;
    mut.PaneId = "left";
    mut.PaneBackendKey = "Jira|left.example";
    CommandContext ctx;
    ctx.Threading = &worker;
    ctx.ConfirmedDestructive = true;
    ctx.ConfirmedTarget = std::make_shared<const PendingActionTarget>(mut.LatchPendingActionTarget());

    const nlohmann::json comment = {{"id", "PROJ-1"}, {"body", "hi"}};
    const nlohmann::json worklog = {{"id", "PROJ-1"}, {"seconds", 60}};
    const nlohmann::json queuedCreate = {{"projectKey", "PROJ"}, {"summary", "s"}, {"offline", true}};
    const nlohmann::json fields = {{"status", "Done"}};
    const nlohmann::json ids = {"PROJ-1"};
    const std::vector<std::pair<std::string, nlohmann::json>> readsThePane = {
        {"ticket.set_field", {{"id", "PROJ-1"}, {"field", "status"}, {"value", "Done"}}},
        {"ticket.transition", {{"id", "PROJ-1"}, {"toStatus", "Done"}}},
        {"ticket.set_fields", {{"id", "PROJ-1"}, {"fields", fields}}},
        {"ticket.set_field_bulk", {{"ids", ids}, {"field", "status"}, {"value", "Done"}}},
        {"ticket.create", {{"projectKey", "PROJ"}, {"summary", "s"}}},
    };

    // Same pane: everything runs there.
    for (const auto& command : readsThePane) {
        CAPTURE(command.first);
        mut.WrittenTo.clear();
        CHECK(reg.Dispatch(command.first, command.second, ctx).Ok);
        CHECK(mut.WrittenTo == std::vector<std::string>{"left"});
    }

    mut.PaneId = "right";
    mut.PaneBackendKey = "Jira|right.example";
    // What needs only the target still goes to the confirmed pane.
    mut.WrittenTo.clear();
    mut.CreatesQueuedFor.clear();
    CHECK(reg.Dispatch("ticket.add_comment", comment, ctx).Ok);
    CHECK(reg.Dispatch("ticket.add_worklog", worklog, ctx).Ok);
    CHECK(mut.WrittenTo == std::vector<std::string>{"left", "left"});
    CHECK(reg.Dispatch("ticket.create", queuedCreate, ctx).Ok);
    CHECK(mut.CreatesQueuedFor == std::vector<std::string>{"Jira|left.example"});
    // What reads the focused pane's fields or issues is refused.
    mut.WrittenTo.clear();
    for (const auto& command : readsThePane) {
        CAPTURE(command.first);
        const CommandResult r = reg.Dispatch(command.first, command.second, ctx);
        CHECK_FALSE(r.Ok);
        CHECK(r.Error.Message.find("nothing was written") != std::string::npos);
    }
    CHECK(mut.WrittenTo.empty());

    // A field the other tracker does not have is no reason to ask for a catalog refresh.
    const nlohmann::json unknown = {{"id", "PROJ-1"}, {"field", "nosuch"}, {"value", "x"}};
    CHECK(reg.Dispatch("ticket.set_field", unknown, ctx).Error.Message.find("nothing was written") !=
          std::string::npos);

    // The same pane, moved to another tracker, connection or account meanwhile, is not what the user confirmed either.
    const auto refused = [&]() {
        return !reg.Dispatch(readsThePane[0].first, readsThePane[0].second, ctx).Ok && mut.WrittenTo.empty();
    };
    mut.PaneId = "left";
    CHECK(refused());
    mut.PaneBackendKey = "Jira|left.example";
    mut.PaneGeneration = 1;
    CHECK(refused());
    mut.PaneGeneration = 0;
    mut.PaneAccount = "another";
    CHECK(refused());
    mut.PaneAccount.clear();
    CHECK_FALSE(refused()); // back to what was confirmed
    mut.WrittenTo.clear();

    // No confirmed pane (command line, MCP, palette): the focused one, as before.
    ctx.ConfirmedTarget = nullptr;
    CHECK(reg.Dispatch("ticket.add_comment", comment, ctx).Ok);
    CHECK(mut.WrittenTo == std::vector<std::string>{"left"});
}

TEST_CASE("ticket.set_fields — every field is read before the first send, in the pane it is written to") {
    FakeMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    mut.PaneId = "left";
    mut.FocusAfterFirstSend = "right";
    const nlohmann::json fields = {{"nosuch", "x"}, {"status", "Done"}, {"zz", "y"}};
    const CommandResult r =
        reg.Dispatch("ticket.set_fields", {{"id", "PROJ-1"}, {"fields", fields}}, AutomationCtx(/*confirmed*/ true));
    REQUIRE(r.Ok);
    CHECK((*r.Data)["results"]["status"]["ok"] == true);
    CHECK((*r.Data)["results"]["zz"]["ok"] == false);
    CHECK(mut.WrittenTo == std::vector<std::string>{"left"});
    CHECK(mut.FieldLookups == std::vector<std::string>{"left", "left", "left"});
}

// #2697: a quit mid-job must not lose the rows not sent yet. They go to the offline queue with no network request, in
// order, and replay on the next start; a row the queue refuses is reported as failed with the reason, never skipped.
TEST_CASE("ticket.set_field_bulk — a quit queues the rows not sent yet, in order, without sending them") {
    FakeMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading threading;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &threading;
    const nlohmann::json args = {{"ids", nlohmann::json::array({"PROJ-1", "PROJ-2", "PROJ-3", "PROJ-4"})},
                                 {"field", "status"},
                                 {"value", "Done"}};

    SUBCASE("rows after the quit are queued in order and none of them is sent") {
        mut.ShutdownAfterSends = 1;
        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
        REQUIRE(r.Ok);
        CHECK(mut.SentIds == std::vector<std::string>{"PROJ-1"});
        CHECK(mut.QueuedWithoutSending == std::vector<std::string>{"PROJ-2", "PROJ-3", "PROJ-4"});
        const nlohmann::json& rows = (*r.Data)["rows"];
        REQUIRE(rows.size() == 4);
        CHECK(rows[0]["state"] == "saved");
        for (std::size_t i = 1; i < rows.size(); ++i) {
            CHECK(rows[i]["state"] == "queued");
            CHECK(rows[i]["offlineId"] == 42);
        }
        CHECK((*r.Data)["saved"] == 1);
        CHECK((*r.Data)["queued"] == 3);
        CHECK((*r.Data)["skipped"] == 0);
    }
    SUBCASE("a quit before the first row queues every row and sends none") {
        mut.ShutdownAfterSends = 0;
        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
        REQUIRE(r.Ok);
        CHECK(mut.SentIds.empty());
        CHECK(mut.QueuedWithoutSending == std::vector<std::string>{"PROJ-1", "PROJ-2", "PROJ-3", "PROJ-4"});
        CHECK((*r.Data)["queued"] == 4);
    }
    SUBCASE("a row the queue refuses (read-only mode, a field it cannot hold) is failed with the reason") {
        mut.ShutdownAfterSends = 2;
        mut.QueueOnlyRefusal = "Read-only mode is enabled in Preferences.";
        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
        REQUIRE(r.Ok);
        CHECK(mut.SentIds == std::vector<std::string>{"PROJ-1", "PROJ-2"});
        CHECK(mut.QueuedWithoutSending == std::vector<std::string>{"PROJ-3", "PROJ-4"});
        const nlohmann::json& rows = (*r.Data)["rows"];
        REQUIRE(rows.size() == 4);
        CHECK(rows[2]["state"] == "failed");
        CHECK(rows[2]["message"].get<std::string>().find("Read-only mode") != std::string::npos);
        CHECK((*r.Data)["failed"] == 2);
        CHECK((*r.Data)["skipped"] == 0);
    }
    SUBCASE("a row planning skipped stays skipped, quit or not, and is neither sent nor queued") {
        // A closed status list, so planning can tell PROJ-1 (cached as Open) already holds the value.
        mut.StatusField.Family = TrackerFieldFamily::Status;
        TrackerFieldOption open;
        open.Id = "1";
        open.Value = "Open";
        TrackerFieldOption done;
        done.Id = "2";
        done.Value = "Done";
        mut.StatusField.AllowedValueOptions = {open, done};
        mut.ShutdownAfterSends = 0;
        const nlohmann::json same = {
            {"ids", nlohmann::json::array({"PROJ-1", "PROJ-404"})}, {"field", "status"}, {"value", "Open"}};
        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", same, ctx);
        REQUIRE(r.Ok);
        CHECK(mut.SentIds.empty());
        CHECK(mut.QueuedWithoutSending == std::vector<std::string>{"PROJ-404"});
        const nlohmann::json& rows = (*r.Data)["rows"];
        REQUIRE(rows.size() == 2);
        CHECK(rows[0]["state"] == "skipped");
        CHECK(rows[0]["message"] == "already has this value");
        CHECK(rows[1]["state"] == "queued");
    }
}

// Records what goes out together, and answers one issue as sent but not confirmed.
struct BatchRecordingMutations : FakeMutations {
    std::vector<std::vector<std::string>> BatchIds;
    std::vector<std::vector<std::string>> BatchValues;
    std::string UnconfirmedId;
    std::size_t ChunkSize = 50; ///< what one request takes
    std::size_t FieldEditBulkChunkSize(const PendingActionTarget&, const TrackerField&,
                                       const std::vector<std::string>&) const override {
        return ChunkSize;
    }
    void SubmitFieldEditBatch(const PendingActionTarget& target, const TrackerField& field,
                              const std::vector<std::string>& values, const std::vector<std::string>& issueIds,
                              const std::function<void(std::size_t, PendingActionSubmitResult&&)>& onRow) override {
        BatchIds.push_back(issueIds);
        BatchValues.push_back(values);
        IAppTicketMutations::SubmitFieldEditBatch(
            target, field, values, issueIds, [&](std::size_t i, PendingActionSubmitResult&& result) {
                if (issueIds[i] == UnconfirmedId) {
                    result = Outcome(PendingActionSubmitResult::Kind::Failed, "Not confirmed.");
                    result.Unconfirmed = true;
                }
                onRow(i, std::move(result));
            });
    }
};

TEST_CASE("ticket.set_field_bulk — tickets that get one value go out together, and an unconfirmed one says so") {
    BatchRecordingMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading threading;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &threading;
    mut.UnconfirmedId = "PROJ-2";
    const CommandResult r = reg.Dispatch(
        "ticket.set_field_bulk",
        {{"ids", nlohmann::json::array({"PROJ-1", "PROJ-2", "PROJ-3"})}, {"field", "status"}, {"value", "Done"}}, ctx);
    REQUIRE(r.Ok);
    REQUIRE(mut.BatchIds.size() == 1);
    CHECK(mut.BatchIds[0] == std::vector<std::string>{"PROJ-1", "PROJ-2", "PROJ-3"});
    CHECK(mut.BatchValues[0] == std::vector<std::string>{"Done"});
    const nlohmann::json& rows = (*r.Data)["rows"];
    REQUIRE(rows.size() == 3);
    CHECK(rows[0]["state"] == "saved");
    CHECK(rows[1]["id"] == "PROJ-2");
    CHECK(rows[1]["state"] == "unconfirmed");
    CHECK(rows[1]["message"].get<std::string>().find("Not confirmed.") != std::string::npos);
    CHECK(rows[2]["state"] == "saved");
    CHECK((*r.Data)["saved"] == 2);
    CHECK((*r.Data)["unconfirmed"] == 1);
    CHECK((*r.Data)["failed"] == 0);
}

TEST_CASE("ticket.set_field_bulk — a queued row says when it waits for its API key or server") {
    FakeMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading threading;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &threading;
    mut.EditOutcome = PendingActionSubmitResult::Kind::Queued;
    for (const bool site : {false, true}) {
        CAPTURE(site);
        mut.HeldForAccount = !site;
        mut.HeldForSite = site;
        const CommandResult r =
            reg.Dispatch("ticket.set_field_bulk",
                         {{"ids", nlohmann::json::array({"PROJ-1"})}, {"field", "status"}, {"value", "Done"}}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["rows"][0]["state"] == "queued");
        const std::string message = (*r.Data)["rows"][0]["message"].get<std::string>();
        CHECK(message.find(site ? "another site" : "API key") != std::string::npos);
    }
}

TEST_CASE("ticket.set_field_bulk — add mode sends only neighbours with the same resulting set together") {
    BatchRecordingMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading threading;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &threading;
    mut.StatusField.Id = "labels"; // still looked up as "status"; the id is what makes it a labels field
    mut.StatusField.Family = TrackerFieldFamily::Labels;
    const auto tickets = std::make_shared<std::vector<CachedTicket>>();
    const std::vector<std::pair<std::string, std::string>> held = {
        {"PROJ-1", "red"}, {"PROJ-2", "red"}, {"PROJ-3", "red"}, {"PROJ-4", "blue"}, {"PROJ-5", "red"}};
    for (const std::pair<std::string, std::string>& one : held) {
        CachedTicket ticket;
        ticket.id = one.first;
        ticket.fieldValues["status"] = one.second;
        tickets->push_back(ticket);
    }
    mut.Snapshot = tickets;
    // PROJ-404 is not loaded: it is skipped, and does not split the group around it.
    const nlohmann::json ids = nlohmann::json::array({"PROJ-1", "PROJ-2", "PROJ-404", "PROJ-3", "PROJ-4", "PROJ-5"});
    const CommandResult r = reg.Dispatch(
        "ticket.set_field_bulk",
        {{"ids", ids}, {"field", "status"}, {"values", nlohmann::json::array({"extra"})}, {"mode", "add"}}, ctx);
    REQUIRE(r.Ok);
    using Strings = std::vector<std::string>;
    CHECK(mut.BatchIds == std::vector<Strings>{{"PROJ-1", "PROJ-2", "PROJ-3"}, Strings{"PROJ-4"}, Strings{"PROJ-5"}});
    CHECK(mut.BatchValues == std::vector<Strings>{{"extra", "red"}, {"blue", "extra"}, {"extra", "red"}});
    const nlohmann::json& rows = (*r.Data)["rows"];
    REQUIRE(rows.size() == 6);
    CHECK(rows[2]["id"] == "PROJ-404");
    CHECK(rows[2]["state"] == "skipped");
    CHECK(rows[4]["id"] == "PROJ-4");
    CHECK((*r.Data)["saved"] == 5);
}

TEST_CASE("ticket.set_field_bulk — add mode plans each request again right before it goes out (#3104)") {
    BatchRecordingMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading threading;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &threading;
    mut.StatusField.Id = "labels"; // still looked up as "status"; the id is what makes it a labels field
    mut.StatusField.Family = TrackerFieldFamily::Labels;
    const auto show = [&mut](const char* third) {
        const auto tickets = std::make_shared<std::vector<CachedTicket>>();
        for (const char* id : {"PROJ-1", "PROJ-2", "PROJ-3"}) {
            CachedTicket ticket;
            ticket.id = id;
            ticket.fieldValues["status"] = ticket.id == "PROJ-3" ? third : "red";
            tickets->push_back(ticket);
        }
        mut.Snapshot = tickets;
    };
    show("red");
    mut.AfterSend = [&show](FakeMutations&) { show("blue"); }; // a sync brings another label in while the job runs
    using Strings = std::vector<std::string>;
    std::vector<Strings> together;
    SUBCASE("two tickets per request") {
        mut.ChunkSize = 2;
        together = {{"PROJ-1", "PROJ-2"}, Strings{"PROJ-3"}};
    }
    SUBCASE("a tracker without a bulk request") {
        mut.ChunkSize = 0;
        together = {};
    }
    const nlohmann::json ids = nlohmann::json::array({"PROJ-1", "PROJ-2", "PROJ-3"});
    REQUIRE(
        reg.Dispatch("ticket.set_field_bulk",
                     {{"ids", ids}, {"field", "status"}, {"values", nlohmann::json::array({"extra"})}, {"mode", "add"}},
                     ctx)
            .Ok);
    CHECK(mut.BatchIds == together);
    CHECK(mut.SentIds == Strings{"PROJ-1", "PROJ-2", "PROJ-3"});
    CHECK(mut.LastEditValues == Strings{"blue", "extra"}); // the label is kept
}

// Every edit is queued because its send failed on the network.
struct LosesNetwork : BatchRecordingMutations {
    std::vector<bool> Tried; ///< per ticket: was it to be sent, not only queued
    PendingActionSubmitResult SubmitFieldEditOrQueue(const PendingActionTarget& target, const std::string& issueId,
                                                     const TrackerField& field,
                                                     const std::vector<std::string>& values) override {
        Tried.push_back(target.Connectivity != TrackerConnectivityState::TransportDown);
        PendingActionSubmitResult r = FakeMutations::SubmitFieldEditOrQueue(target, issueId, field, values);
        r.K = PendingActionSubmitResult::Kind::Queued;
        r.QueuedAfterNetworkFailure = true;
        return r;
    }
};

TEST_CASE("ticket.revert_bulk — after a send that failed on the network the rest is queued without a request") {
    LosesNetwork mut;
    mut.StatusField.Family = TrackerFieldFamily::Text;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading threading;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &threading;
    const auto show = [&mut](const char* status) {
        const auto tickets = std::make_shared<std::vector<CachedTicket>>();
        for (const char* id : {"PROJ-1", "PROJ-2", "PROJ-3"}) {
            CachedTicket ticket;
            ticket.id = id;
            ticket.fieldValues["status"] = status;
            tickets->push_back(ticket);
        }
        mut.Snapshot = tickets;
    };
    show("Open");
    const nlohmann::json ids = nlohmann::json::array({"PROJ-1", "PROJ-2", "PROJ-3"});
    REQUIRE(reg.Dispatch("ticket.set_field_bulk", {{"ids", ids}, {"field", "status"}, {"value", "Done"}}, ctx).Ok);
    show("Done");
    mut.Tried.clear();
    const CommandResult r = reg.Dispatch("ticket.revert_bulk", {{"jobId", 1}}, ctx);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["queued"] == 3);
    CHECK(mut.RevertBases == std::vector<std::string>{"Done", "Done", "Done"});
    CHECK(mut.Tried == std::vector<bool>{true, false, false});
}

TEST_CASE("ticket.set_field_bulk — after a send that failed on the network the rest is queued without a request") {
    LosesNetwork mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading threading;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &threading;
    mut.StatusField.Id = "labels";
    mut.StatusField.Family = TrackerFieldFamily::Labels;
    mut.ChunkSize = 1;
    const auto tickets = std::make_shared<std::vector<CachedTicket>>();
    for (const char* id : {"PROJ-1", "PROJ-2", "PROJ-3"}) {
        CachedTicket ticket;
        ticket.id = id;
        ticket.fieldValues["status"] = "red";
        tickets->push_back(ticket);
    }
    mut.Snapshot = tickets;
    const CommandResult r = reg.Dispatch("ticket.set_field_bulk",
                                         {{"ids", nlohmann::json::array({"PROJ-1", "PROJ-2", "PROJ-3"})},
                                          {"field", "status"},
                                          {"values", nlohmann::json::array({"extra"})},
                                          {"mode", "add"}},
                                         ctx);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["queued"] == 3);
    CHECK(mut.Tried == std::vector<bool>{true, false, false}); // one wait for the network, not one per ticket
}

TEST_CASE("ticket.set_field_bulk — a background job a quit destroys unrun hands its rows to the shutdown (#2700)") {
    FakeMutations mut;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    HeldTaskThreading threading;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &threading;
    // A closed status list, so planning can tell PROJ-1 (cached as Open) already holds the value and skips it.
    mut.StatusField.Family = TrackerFieldFamily::Status;
    TrackerFieldOption open;
    open.Id = "1";
    open.Value = "Open";
    mut.StatusField.AllowedValueOptions = {open};
    const nlohmann::json args = {
        {"ids", nlohmann::json::array({"PROJ-404", "PROJ-1", "PROJ-405"})}, {"field", "status"}, {"value", "Open"}};

    const CommandResult r = reg.Dispatch("ticket.set_field_bulk", args, ctx);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["started"] == true);
    REQUIRE(threading.Held);
    CHECK(mut.UnrunJobs.empty()); // the task may still run: nothing is handed over yet

    SUBCASE("destroyed unrun: every row planning kept goes to the shutdown in order, none sent or queued now") {
        threading.Held = nullptr;
        REQUIRE(mut.UnrunJobs.size() == 1);
        const UnrunFieldEditJob& job = mut.UnrunJobs[0];
        REQUIRE(job.Field);
        CHECK(job.Field->Id == "status");
        REQUIRE(job.Rows.size() == 2); // PROJ-1 already holds the value
        CHECK(job.Rows[0].IssueId == "PROJ-404");
        CHECK(job.Rows[1].IssueId == "PROJ-405");
        CHECK(job.Rows[0].Values == std::vector<std::string>{"Open"});
        CHECK(mut.SentIds.empty());
        CHECK(mut.QueuedWithoutSending.empty());
    }
    SUBCASE("run: the job writes its rows itself and hands nothing to the shutdown") {
        threading.Held();
        threading.Held = nullptr;
        CHECK(mut.SentIds == std::vector<std::string>{"PROJ-404", "PROJ-405"});
        CHECK(mut.UnrunJobs.empty());
    }
}

namespace {

// ticket.set_field_bulk then ticket.revert_bulk against one registry: a free-text "status" field, PROJ-1 cached
// as "Open", PROJ-404 not cached.
struct RevertRig {
    FakeMutations Mut;
    CommandRegistry Reg;
    OffUiThreading Threading;
    CommandContext Ctx = AutomationCtx(/*confirmed*/ true);
    RevertRig() {
        Mut.StatusField.Family = TrackerFieldFamily::Text;
        smatchet::cmd::RegisterTicketMutationCommands(Reg, Mut);
        Ctx.Threading = &Threading;
    }
    CommandResult Set(const char* value) {
        const nlohmann::json args = {
            {"ids", nlohmann::json::array({"PROJ-1", "PROJ-404"})}, {"field", "status"}, {"value", value}};
        return Reg.Dispatch("ticket.set_field_bulk", args, Ctx);
    }
    CommandResult Revert(int jobId) { return Reg.Dispatch("ticket.revert_bulk", {{"jobId", jobId}}, Ctx); }
    void ShowStatus(const char* status) {
        auto tickets = std::make_shared<std::vector<CachedTicket>>(*Mut.Snapshot);
        tickets->front().fieldValues["status"] = status;
        Mut.Snapshot = tickets;
    }
};

struct RefusingThreading : HeldTaskThreading {
    void LaunchBackgroundTask(std::function<void()>) override { throw std::runtime_error("no thread"); }
};

} // namespace

TEST_CASE("ticket.revert_bulk — confirmed for one pane, refused in another one of the same tracker") {
    RevertRig rig;
    rig.Mut.PaneId = "left";
    REQUIRE(rig.Set("Done").Ok);
    rig.Ctx.ConfirmedTarget = std::make_shared<const PendingActionTarget>(rig.Mut.LatchPendingActionTarget());

    rig.Mut.WrittenTo.clear();
    rig.Mut.PaneId = "right";
    const CommandResult refused = rig.Revert(1);
    CHECK_FALSE(refused.Ok);
    CHECK(refused.Error.Message.find("nothing was written") != std::string::npos);
    CHECK(rig.Mut.WrittenTo.empty());

    rig.Mut.PaneId = "left"; // the refusal did not use the job up
    CHECK(rig.Revert(1).Ok);
    CHECK(rig.Mut.WrittenTo == std::vector<std::string>{"left"});
}

TEST_CASE("ticket.revert_bulk — writes each previous value back against the value the job wrote") {
    RevertRig rig;
    const CommandResult set = rig.Set("Done");
    REQUIRE(set.Ok);
    CHECK((*set.Data)["jobId"] == 1);

    const CommandResult r = rig.Revert(1);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["jobId"] == 2);
    CHECK(rig.Mut.LastEditIssue == "PROJ-1");
    CHECK(rig.Mut.LastEditValues == std::vector<std::string>{"Open"});
    CHECK(rig.Mut.RevertBases == std::vector<std::string>{"Done"});
    CHECK((*r.Data)["saved"] == 1);
    CHECK((*r.Data)["skipped"] == 1); // PROJ-404 was not cached, so its previous value is unknown
    CHECK((*r.Data)["rows"][1]["message"].get<std::string>().find("previous value") != std::string::npos);

    SUBCASE("a job reverts once") {
        const CommandResult again = rig.Revert(1);
        REQUIRE_FALSE(again.Ok);
        CHECK(again.Error.Code == ErrorCode::NotFound);
    }
    SUBCASE("a revert is itself a job that can be reverted") {
        const CommandResult back = rig.Revert(2);
        REQUIRE(back.Ok);
        CHECK(rig.Mut.LastEditValues == std::vector<std::string>{"Done"});
        CHECK(rig.Mut.RevertBases == std::vector<std::string>{"Done", "Open"});
    }
}

TEST_CASE("ticket.set_field_bulk — a job started before the rows were hidden goes on merging with them") {
    FakeMutations mut;
    UseLabelsField(mut);
    mut.Snapshot = std::make_shared<const std::vector<CachedTicket>>(
        std::vector<CachedTicket>{LabelledTicket("PROJ-1", "a"), LabelledTicket("PROJ-2", "b")});
    mut.AfterSend = [](FakeMutations& m) { // the settings name another user, and a last sync result came in
        m.RowsHidden = true;
        m.Snapshot = std::make_shared<const std::vector<CachedTicket>>(
            std::vector<CachedTicket>{LabelledTicket("PROJ-1", "a, urgent"), LabelledTicket("PROJ-2", "b, new")});
    };
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, mut);
    OffUiThreading worker;
    CommandContext ctx = AutomationCtx(/*confirmed*/ true);
    ctx.Threading = &worker;
    REQUIRE(reg.Dispatch("ticket.set_field_bulk", AddLabelArgs({"PROJ-1", "PROJ-2"}), ctx).Ok);
    REQUIRE(mut.SentValues.size() == 2);
    CHECK(mut.SentValues[1] == std::vector<std::string>{"b", "new", "urgent"});
}

TEST_CASE("ticket.revert_bulk — skips the rows that are hidden from its caller") {
    RevertRig rig;
    REQUIRE(rig.Set("Done").Ok);
    const std::size_t sent = rig.Mut.SentIds.size();
    REQUIRE(sent > 0);
    rig.Mut.RowsHidden = true;
    const CommandResult r = rig.Revert(1);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["skipped"] == sent);
    CHECK(rig.Mut.SentIds.size() == sent);
}

TEST_CASE("ticket.revert_bulk — dry run, a changed row, another tracker and a quit") {
    RevertRig rig;
    rig.Mut.PaneBackendKey = "jira-a";
    REQUIRE(rig.Set("Done").Ok);
    rig.Mut.SentIds.clear();

    SUBCASE("a dry run reports the rows and keeps the job") {
        rig.Ctx.DryRun = true;
        const CommandResult dry = rig.Revert(1);
        REQUIRE(dry.Ok);
        const nlohmann::json& rows = (*dry.Data)["wouldDo"]["rows"];
        CHECK(rows[0]["from"] == "Done");
        CHECK(rows[0]["to"] == nlohmann::json::array({"Open"}));
        CHECK(rig.Mut.SentIds.empty());
        rig.Ctx.DryRun = false;
        CHECK(rig.Revert(1).Ok);
    }
    SUBCASE("a row that shows something else now is left alone") {
        rig.ShowStatus("Blocked");
        const CommandResult r = rig.Revert(1);
        REQUIRE(r.Ok);
        CHECK(rig.Mut.SentIds.empty());
        CHECK((*r.Data)["rows"][0]["state"] == "skipped");
        CHECK((*r.Data)["rows"][0]["message"].get<std::string>().find("changed since") != std::string::npos);
    }
    SUBCASE("a pane on another tracker is refused and the job is kept") {
        rig.Mut.PaneBackendKey = "jira-b";
        const CommandResult r = rig.Revert(1);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
        CHECK(rig.Mut.SentIds.empty());
        rig.Mut.PaneBackendKey = "jira-a";
        CHECK(rig.Revert(1).Ok);
    }
    SUBCASE("another account of the same tracker is refused and the job is kept") {
        rig.Mut.PaneAccount = "first workspace";
        REQUIRE(rig.Set("Blocked").Ok); // job 2 names its account
        rig.Mut.SentIds.clear();
        rig.Mut.PaneAccount = "second workspace";
        const CommandResult r = rig.Revert(2);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
        CHECK(rig.Mut.SentIds.empty());
        rig.Mut.PaneAccount = "first workspace";
        CHECK(rig.Revert(2).Ok);
    }
    SUBCASE("once the app is closing the rows are queued without a request") {
        rig.Mut.ShutdownAfterSends = 0;
        const CommandResult r = rig.Revert(1);
        REQUIRE(r.Ok);
        CHECK(rig.Mut.SentIds.empty());
        CHECK(rig.Mut.QueuedWithoutSending == std::vector<std::string>{"PROJ-1"});
        CHECK(rig.Mut.RevertBases == std::vector<std::string>{"Done"});
    }
    SUBCASE("an unknown job id is not found") {
        const CommandResult r = rig.Revert(99);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::NotFound);
    }
}

TEST_CASE("ticket.revert_bulk (#3421) — a Linear job written before its workspace was known can still be reverted") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key";
    RevertRig rig;
    rig.Mut.PaneBackendKey = smatchet::cache_keys::UnprovenLinearCacheKey(cfg);
    rig.Mut.PaneAccount = smatchet::cache_keys::QueuedAccountMark(cfg, rig.Mut.PaneBackendKey);
    REQUIRE(rig.Set("Done").Ok);
    rig.Mut.SentIds.clear();

    const smatchet::linear_account::LinearAccount known =
        smatchet_tests::ReadOlderRows(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1"));
    cfg.LinearAccounts = {known};
    ConfigManager::Save(cfg);
    REQUIRE(ConfigManager::RememberLinearAccount(known));
    rig.Mut.PaneBackendKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    rig.Mut.PaneAccount = smatchet::cache_keys::QueuedAccountMark(cfg, rig.Mut.PaneBackendKey);
    SUBCASE("the pane shows the workspace of the API key") {
        CHECK(rig.Revert(1).Ok);
        CHECK(rig.Mut.SentIds == std::vector<std::string>{"PROJ-1"});
    }
    SUBCASE("the pane shows another workspace") {
        rig.Mut.PaneBackendKey += "0";
        CHECK_FALSE(rig.Revert(1).Ok);
        CHECK(rig.Mut.SentIds.empty());
    }
}

TEST_CASE("ticket.revert_bulk — rows it cannot write stay under the job, rich text is never written back") {
    RevertRig rig;

    SUBCASE("a refused row reverts on the next try") {
        REQUIRE(rig.Set("Done").Ok);
        rig.Mut.EditOutcome = PendingActionSubmitResult::Kind::Failed;
        const CommandResult refused = rig.Revert(1);
        REQUIRE(refused.Ok);
        CHECK((*refused.Data)["failed"] == 1);
        rig.Mut.EditOutcome = PendingActionSubmitResult::Kind::Sent;
        const CommandResult again = rig.Revert(1);
        REQUIRE(again.Ok);
        CHECK((*again.Data)["saved"] == 1);
        CHECK(rig.Mut.LastEditValues == std::vector<std::string>{"Open"});
    }
    SUBCASE("a row no longer loaded is not overwritten unseen") {
        REQUIRE(rig.Set("Done").Ok);
        rig.ShowStatus("Done");
        const std::shared_ptr<const std::vector<CachedTicket>> loaded = rig.Mut.Snapshot;
        rig.Mut.Snapshot = std::make_shared<std::vector<CachedTicket>>();
        rig.Mut.SentIds.clear();
        const CommandResult r = rig.Revert(1);
        REQUIRE(r.Ok);
        CHECK(rig.Mut.SentIds.empty());
        CHECK((*r.Data)["rows"][0]["message"].get<std::string>().find("not loaded") != std::string::npos);
        rig.Mut.Snapshot = loaded;
        CHECK(rig.Revert(1).Ok);
        CHECK(rig.Mut.SentIds == std::vector<std::string>{"PROJ-1"});
    }
    SUBCASE("a field the view never fetched is not reverted to blank") {
        auto tickets = std::make_shared<std::vector<CachedTicket>>(*rig.Mut.Snapshot);
        tickets->front().fieldValues.erase("status");
        rig.Mut.Snapshot = tickets;
        REQUIRE(rig.Set("Done").Ok);
        rig.Mut.SentIds.clear();
        const CommandResult r = rig.Revert(1);
        REQUIRE(r.Ok);
        CHECK(rig.Mut.SentIds.empty());
        CHECK((*r.Data)["skipped"] == 2);
    }
    SUBCASE("a rich-text field is skipped") {
        rig.Mut.StatusField.Type = "doc";
        REQUIRE(rig.Set("Done").Ok);
        rig.Mut.SentIds.clear();
        const CommandResult r = rig.Revert(1);
        REQUIRE(r.Ok);
        CHECK(rig.Mut.SentIds.empty());
        CHECK((*r.Data)["skipped"] == 2);
    }
}

TEST_CASE("ticket.revert_bulk — a multi value in another order is not a change") {
    RevertRig rig;
    rig.Mut.StatusField.Family = TrackerFieldFamily::SelectMulti;
    for (const char* name : {"Alpha", "Beta", "Gamma"}) {
        TrackerFieldOption option;
        option.Id = std::string(1, name[0]);
        option.Value = name;
        rig.Mut.StatusField.AllowedValueOptions.push_back(option);
    }
    rig.ShowStatus("Alpha");
    const nlohmann::json args = {
        {"ids", nlohmann::json::array({"PROJ-1"})}, {"field", "status"}, {"values", nlohmann::json::array({"B", "G"})}};
    REQUIRE(rig.Reg.Dispatch("ticket.set_field_bulk", args, rig.Ctx).Ok);
    rig.ShowStatus("Gamma, Beta"); // the tracker's own order, by name
    const CommandResult r = rig.Revert(1);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["saved"] == 1);
    CHECK(rig.Mut.LastEditValues == std::vector<std::string>{"A"});
}

TEST_CASE("ticket.revert_bulk — a date-time shown in another zone is not a change") {
    RevertRig rig;
    rig.Mut.StatusField.Type = "datetime";
    REQUIRE(rig.Set("2026-01-05T10:00:00.000+0100").Ok);
    rig.ShowStatus("2026-01-05T09:00:00.000Z");
    const CommandResult r = rig.Revert(1);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["saved"] == 1);
    CHECK(rig.Mut.LastEditValues == std::vector<std::string>{"Open"});
}

TEST_CASE("ticket.set_field_bulk — a job that wrote nothing returns no jobId") {
    RevertRig rig;
    rig.Mut.EditOutcome = PendingActionSubmitResult::Kind::Failed;
    const CommandResult r = rig.Set("Done");
    REQUIRE(r.Ok);
    CHECK_FALSE(r.Data->contains("jobId"));
}

TEST_CASE("BulkJobLog — the oldest finished job goes past the job limit, a running one stays") {
    smatchet::cmd::BulkJobLog log;
    const auto rows = [](std::size_t bytes) {
        smatchet::cmd::BulkJobRow row;
        row.Id = "PROJ-1";
        row.Wrote.assign(bytes, 'x');
        return std::vector<smatchet::cmd::BulkJobRow>{row};
    };
    const std::uint64_t running = log.Open("jira", "", "summary");
    const std::uint64_t oldest = log.Open("jira", "", "summary");
    log.Finish(oldest, rows(1));
    std::uint64_t newest = 0;
    for (std::size_t i = 1; i < smatchet::cmd::kMaxBulkJobs; ++i) {
        newest = log.Open("jira", "", "summary");
        log.Finish(newest, rows(1));
    }
    smatchet::cmd::BulkJobRecord out;
    CHECK(log.Read(oldest, out) == smatchet::cmd::BulkJobLog::Lookup::Unknown);
    CHECK(log.Read(running, out) == smatchet::cmd::BulkJobLog::Lookup::Running);

    const std::uint64_t huge = log.Open("jira", "", "summary");
    log.Finish(huge, rows(smatchet::cmd::kMaxBulkJobBytes));
    CHECK(log.Read(huge, out) == smatchet::cmd::BulkJobLog::Lookup::Unknown);
    CHECK(log.Read(newest, out) == smatchet::cmd::BulkJobLog::Lookup::Found);

    // An older job that finishes last and takes the log over its bytes is the one dropped: Finish says so.
    const std::uint64_t slow = log.Open("jira", "", "summary");
    const std::uint64_t quick = log.Open("jira", "", "summary");
    CHECK(log.Finish(quick, rows(smatchet::cmd::kMaxBulkJobBytes / 3 * 2)));
    CHECK_FALSE(log.Finish(slow, rows(smatchet::cmd::kMaxBulkJobBytes / 3 * 2)));
    CHECK(log.Read(quick, out) == smatchet::cmd::BulkJobLog::Lookup::Found);
}

TEST_CASE("ticket.revert_bulk — a background job reverts only once it has finished") {
    RevertRig rig;
    HeldTaskThreading held;
    rig.Ctx.Threading = &held;
    const CommandResult set = rig.Set("Done");
    REQUIRE(set.Ok);
    CHECK((*set.Data)["started"] == true);
    CHECK((*set.Data)["jobId"] == 1);
    rig.Ctx.Threading = &rig.Threading;

    const CommandResult early = rig.Revert(1);
    REQUIRE_FALSE(early.Ok);
    CHECK(early.Error.Message.find("still running") != std::string::npos);

    held.Held();
    SUBCASE("finished: it reverts") {
        const CommandResult r = rig.Revert(1);
        REQUIRE(r.Ok);
        CHECK(rig.Mut.LastEditValues == std::vector<std::string>{"Open"});
    }
    SUBCASE("a revert that cannot start leaves the job to try again") {
        RefusingThreading refusing;
        rig.Ctx.Threading = &refusing;
        CHECK_FALSE(rig.Revert(1).Ok);
        rig.Ctx.Threading = &rig.Threading;
        CHECK(rig.Revert(1).Ok);
    }
}

TEST_CASE("ticket.revert_bulk — a write that was started before it is not overwritten") {
    smatchet_tests::TestEnvGuard env; // a profile with no setup is read-only
    RevertRig rig;
    REQUIRE(rig.Set("Done").Ok);
    rig.ShowStatus("Done");
    HeldTaskThreading held; // the palette: both commands wait for one worker, in order
    rig.Ctx.Threading = &held;
    const nlohmann::json edit = {{"id", "PROJ-1"}, {"field", "status"}, {"value", "Blocked"}};
    REQUIRE(rig.Reg.Dispatch("ticket.set_field", edit, rig.Ctx).Ok);
    const CommandResult revert = rig.Revert(1); // planned while the ticket still shows Done
    REQUIRE(revert.Ok);
    CHECK((*revert.Data)["started"] == true);
    rig.Mut.SentIds.clear();
    rig.Mut.AfterSend = [&rig](FakeMutations&) { rig.ShowStatus("Blocked"); };
    REQUIRE(held.Held);
    held.Held();
    CHECK(rig.Mut.SentIds == std::vector<std::string>{"PROJ-1"});
    CHECK(rig.Mut.LastEditValues == std::vector<std::string>{"Blocked"});
    CHECK(rig.Mut.RevertBases.empty());
    rig.Mut.AfterSend = nullptr;
    rig.Ctx.Threading = &rig.Threading;
    rig.ShowStatus("Done"); // the row was not written, so the job still reverts
    CHECK(rig.Revert(1).Ok);
    CHECK(rig.Mut.LastEditValues == std::vector<std::string>{"Open"});
}

TEST_CASE("ticket.revert_bulk — a ticket that left the view while the revert waited is skipped") {
    smatchet_tests::TestEnvGuard env;
    RevertRig rig;
    REQUIRE(rig.Set("Done").Ok);
    rig.ShowStatus("Done");
    HeldTaskThreading held;
    rig.Ctx.Threading = &held;
    REQUIRE(rig.Revert(1).Ok);
    rig.Mut.SentIds.clear();
    const auto shown = rig.Mut.Snapshot;
    rig.Mut.Snapshot = std::make_shared<std::vector<CachedTicket>>();
    REQUIRE(held.Held);
    held.Held();
    CHECK(rig.Mut.SentIds.empty());
    rig.Ctx.Threading = &rig.Threading;
    rig.Mut.Snapshot = shown; // back in view: the job still reverts
    CHECK(rig.Revert(1).Ok);
    CHECK(rig.Mut.LastEditValues == std::vector<std::string>{"Open"});
}

TEST_CASE("automation.* — id extraction shapes, empty-script guard, inline reload, globals") {
    FakeAutomation autom;
    InlinePoster poster;
    CommandRegistry reg;
    smatchet::cmd::RegisterAutomationCommands(reg, autom, poster);
    const CommandContext ctx = AutomationCtx();

    {
        const nlohmann::json args = {{"script", "Auto.lua"}, {"ids", nlohmann::json::array({"A-1", 7})}};
        const CommandResult r = reg.Dispatch("automation.run-script", args, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["idCount"] == 2);
        CHECK(autom.LastIds == std::vector<std::string>{"A-1", "7"});
    }
    {
        // A bare (non-JSON) string for the Json-typed `ids` param is rejected by the
        // registry's coercion (ParseBounded of the string's CONTENT) before the handler runs.
        const nlohmann::json args = {{"script", "Auto.lua"}, {"ids", "B-1, B-2"}};
        const CommandResult r = reg.Dispatch("automation.run-script", args, ctx);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
    }
    {
        // The handler's comma/space-separated convenience shape is reachable with JSON-string
        // quoting (the CLI --ids '"B-1, B-2"' form): coercion yields a json string, which
        // ExtractIds splits.
        const nlohmann::json args = {{"script", "Auto.lua"}, {"ids", "\"B-1, B-2\""}};
        const CommandResult r = reg.Dispatch("automation.run-script", args, ctx);
        REQUIRE(r.Ok);
        CHECK(autom.LastIds == std::vector<std::string>{"B-1", "B-2"});
    }
    {
        // Ids that cannot be read are refused. Taken for "none", they would run the script on every ticket here.
        autom.LastProcessAll = false;
        const nlohmann::json unreadable[] = {nlohmann::json::array({18446744073709551615ull}), // not as -1
                                             nlohmann::json{{"id", "A-1"}},
                                             nlohmann::json(7),
                                             nlohmann::json(true),
                                             nlohmann::json::array({nlohmann::json{{"id", "A-1"}}}),
                                             nlohmann::json::array({"A-1", nullptr}),
                                             nlohmann::json("\" , \"")};
        for (const nlohmann::json& ids : unreadable) {
            CAPTURE(ids.dump());
            const nlohmann::json args = {{"script", "Auto.lua"}, {"ids", ids}, {"process_all", true}};
            const CommandResult r = reg.Dispatch("automation.run-script", args, ctx);
            REQUIRE_FALSE(r.Ok);
            CHECK(r.Error.Code == ErrorCode::ValidationError);
        }
        CHECK_FALSE(autom.LastProcessAll);
    }
    {
        // An empty Lua table arrives as {}: no ids.
        const nlohmann::json args = {{"script", "Auto.lua"}, {"ids", nlohmann::json::object()}};
        REQUIRE(reg.Dispatch("automation.run-script", args, ctx).Ok);
        CHECK(autom.LastIds.empty());
    }
    {
        // Null, {} and "" beside process_all: an id that Lua could not convert looks like that. Not every ticket.
        const int calls = autom.Calls;
        for (const nlohmann::json& ids : {nlohmann::json(), nlohmann::json::object(), nlohmann::json("\"\"")}) {
            CAPTURE(ids.dump());
            const nlohmann::json args = {{"script", "Auto.lua"}, {"ids", ids}, {"process_all", true}};
            const CommandResult r = reg.Dispatch("automation.run-script", args, ctx);
            REQUIRE_FALSE(r.Ok);
            CHECK(r.Error.Code == ErrorCode::ValidationError);
        }
        CHECK(autom.Calls == calls);
        // Left out, or a list that is empty, still means every ticket.
        nlohmann::json all = {{"script", "Auto.lua"}, {"process_all", true}};
        REQUIRE(reg.Dispatch("automation.run-script", all, ctx).Ok);
        CHECK(autom.LastProcessAll);
        autom.LastProcessAll = false;
        all["ids"] = nlohmann::json::array();
        REQUIRE(reg.Dispatch("automation.run-script", all, ctx).Ok);
        CHECK(autom.LastProcessAll);
    }
    {
        // Named tickets win over process_all. Lua's whole numbers arrive as floats.
        const nlohmann::json args = {
            {"script", "Auto.lua"}, {"ids", nlohmann::json::array({"A-1", 7.0})}, {"process_all", true}};
        const CommandResult r = reg.Dispatch("automation.run-script", args, ctx);
        REQUIRE(r.Ok);
        CHECK(autom.LastIds == std::vector<std::string>{"A-1", "7"});
        CHECK_FALSE(autom.LastProcessAll);
        CHECK((*r.Data)["processAll"] == false);
    }
    {
        const nlohmann::json args = {{"script", "Auto.lua"}, {"process_all", true}};
        const CommandResult r = reg.Dispatch("automation.run-script", args, ctx);
        REQUIRE(r.Ok);
        CHECK(autom.LastProcessAll);
    }
    {
        // A present-but-empty script clears required-arg validation and hits the handler's guard.
        const CommandResult r = reg.Dispatch("automation.run-script", {{"script", ""}}, ctx);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::MissingRequiredArg);
    }
    {
        const CommandResult r = reg.Dispatch("automation.run-flat", {{"script", "Flat.lua"}}, ctx);
        REQUIRE(r.Ok);
        CHECK(autom.LastFlatScript == "Flat.lua");
    }
    {
        const CommandResult r = reg.Dispatch("automation.reload-hooks", {}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["reloaded"] == "SmatchetHooks.lua");
        CHECK(autom.LastSetupScript == "SmatchetHooks.lua");
    }
    {
        const CommandResult r = reg.Dispatch("automation.list-globals", {}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["count"] == 2);
        CHECK((*r.Data)["actions"][1] == "beta");
    }
    {
        // lua.approve-script / lua.revoke-script route through the VoidResult member-fn-pointer
        // helper (RegisterLuaScriptConsentCommand) after the #21 AppController public-API flip:
        // the success path reaches the fake, and the empty-script guard fails before dispatch.
        const CommandResult ok = reg.Dispatch("lua.approve-script", {{"script", "Hooks.lua"}}, ctx);
        REQUIRE(ok.Ok);
        CHECK((*ok.Data)["approved"] == "Hooks.lua");
        CHECK(autom.LastApprovedScript == "Hooks.lua");

        const CommandResult rev = reg.Dispatch("lua.revoke-script", {{"script", "Hooks.lua"}}, ctx);
        REQUIRE(rev.Ok);
        CHECK((*rev.Data)["revoked"] == "Hooks.lua");
        CHECK(autom.LastRevokedScript == "Hooks.lua");

        const CommandResult empty = reg.Dispatch("lua.approve-script", {{"script", ""}}, ctx);
        REQUIRE_FALSE(empty.Ok);
        CHECK(empty.Error.Code == ErrorCode::MissingRequiredArg);
    }
}

TEST_CASE("lua script approvals: only the person at this computer approves; every caller revokes and lists" *
          doctest::test_suite("[high-risk]")) {
    struct Caller {
        CommandSource Source;
        bool FromLocalCommandLine;
        bool Approves;
    };
    const Caller callers[] = {{CommandSource::Mcp, false, false},   {CommandSource::Lua, false, false},
                              {CommandSource::Mcp, true, true}, // the instance `--spawn` started
                              {CommandSource::Cli, false, true},    {CommandSource::Palette, false, true},
                              {CommandSource::Unreal, false, true}, {CommandSource::Internal, false, true}};
    for (const Caller& caller : callers) {
        CAPTURE(smatchet::cmd::CommandSourceString(caller.Source));
        CAPTURE(caller.FromLocalCommandLine);
        FakeAutomation autom;
        InlinePoster poster;
        CommandRegistry reg;
        smatchet::cmd::RegisterAutomationCommands(reg, autom, poster);
        CommandContext ctx;
        ctx.Source = caller.Source;
        ctx.FromLocalCommandLine = caller.FromLocalCommandLine;
        // Neither a confirmation nor the MCP Lua setting lets a remote caller approve.
        for (const bool confirmed : {false, true}) {
            for (const bool mcpLuaAllowed : {false, true}) {
                CAPTURE(confirmed);
                CAPTURE(mcpLuaAllowed);
                ctx.ConfirmedDestructive = confirmed;
                ctx.McpLuaAllowed = mcpLuaAllowed;
                autom.LastApprovedScript.clear();
                const CommandResult r = reg.Dispatch("lua.approve-script", {{"script", "Hooks.lua"}}, ctx);
                CHECK(r.Ok == caller.Approves);
                CHECK(autom.LastApprovedScript == (caller.Approves ? "Hooks.lua" : ""));
                if (!caller.Approves) {
                    CHECK(r.Error.Code == ErrorCode::Forbidden);
                }
            }
        }
        // Taking trust away, or reading the list, never lets a script run.
        CHECK(reg.Dispatch("lua.revoke-script", {{"script", "Hooks.lua"}}, ctx).Ok);
        CHECK(autom.LastRevokedScript == "Hooks.lua");
        CHECK(reg.Dispatch("lua.list-script-approvals", {}, ctx).Ok);
    }
}

TEST_CASE("registry pre-handler pipeline — unknown command and missing required arg") {
    FakeTicketData data;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketsCommands(reg, data);

    {
        const CommandResult r = reg.Dispatch("tickets.nosuch", {}, AutomationCtx());
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::UnknownCommand);
    }
    {
        const CommandResult r = reg.Dispatch("tickets.get", {}, AutomationCtx());
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::MissingRequiredArg);
    }
}

TEST_CASE("commands.* — registry introspection over the real registered catalog") {
    // Meta takes no app object — it introspects the CommandRegistry it registers into. Seed
    // the registry with a couple of other builtins so list/search/recents have real rows.
    FakeTicketData data;
    CommandRegistry reg;
    smatchet::cmd::RegisterMetaCommands(reg);
    smatchet::cmd::RegisterTicketsCommands(reg, data);
    const CommandContext ctx = AutomationCtx();

    {
        const CommandResult r = reg.Dispatch("commands.list", {{"category", "tickets"}}, ctx);
        REQUIRE(r.Ok);
        // Every returned row is in the requested category.
        for (const auto& item : (*r.Data)["items"]) {
            CHECK(item["name"].get<std::string>().rfind("tickets.", 0) == 0);
        }
        CHECK((*r.Data)["total"].get<int>() >= 4);
    }
    {
        const CommandResult r = reg.Dispatch("commands.search", {{"query", "list_active"}}, ctx);
        REQUIRE(r.Ok);
        // Fuzzy search returns bare command-name strings (PaginateString); one must match.
        bool found = false;
        for (const auto& item : (*r.Data)["items"]) {
            if (item.get<std::string>().find("list_active") != std::string::npos) {
                found = true;
            }
        }
        CHECK(found);
    }
    {
        // Successful dispatches DO get recorded (Dispatch → RecordDispatch), so on this
        // registry recents already holds the earlier list/search calls, newest-first.
        const CommandResult r = reg.Dispatch("commands.recents", {}, ctx);
        REQUIRE(r.Ok);
        REQUIRE(r.Data->contains("items"));
        const auto& items = (*r.Data)["items"];
        REQUIRE(items.size() >= 2);
        CHECK(items[0] == "commands.search"); // most recent successful dispatch first
        CHECK(items[1] == "commands.list");
    }
}

TEST_CASE("commands.recents — fresh registry with no dispatches yields an empty list") {
    // A default-constructed registry loads nothing from disk (LoadRecents runs only under
    // AppController), so recents is a well-formed EMPTY envelope until a command dispatches.
    CommandRegistry reg;
    smatchet::cmd::RegisterMetaCommands(reg);
    const CommandResult r = reg.Dispatch("commands.recents", {}, AutomationCtx());
    REQUIRE(r.Ok);
    REQUIRE(r.Data->contains("items"));
    CHECK((*r.Data)["items"].empty());
    CHECK((*r.Data)["total"] == 0);
}

TEST_CASE("config.* — allowlist gate, dry-run preview, and persisted round-trip") {
    smatchet_tests::TestEnvGuard env; // config.set / tickets.monitor persist via ConfigManager
    CommandRegistry reg;
    LiveConfigRig rig;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const CommandContext ctx = AutomationCtx();

    {
        const CommandResult r = reg.Dispatch("config.path", {}, ctx);
        REQUIRE(r.Ok);
        CHECK(r.Data->contains("userData"));
        CHECK((*r.Data)["env"].contains("observed"));
    }
    {
        // A key outside the config.set allowlist is a ValidationError (never written).
        const CommandResult r = reg.Dispatch("config.set", {{"key", "nope"}, {"value", "x"}}, ctx);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
    }
    {
        // Dry-run previews the cmd-key → json-key mapping without writing.
        const CommandResult r =
            reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "9999"}}, AutomationCtx(false, /*dryRun*/ true));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["wouldDo"]["jsonKey"] == "mcp_port");
        CHECK((*r.Data)["wouldDo"]["value"] == 9999);
    }
    {
        // Real write round-trips: config.get reads back the value config.set persisted.
        const CommandResult w = reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8123"}}, ctx);
        REQUIRE(w.Ok);
        CHECK((*w.Data)["written"] == true);
        const CommandResult g = reg.Dispatch("config.get", {{"key", "mcpPort"}}, ctx);
        REQUIRE(g.Ok);
        CHECK((*g.Data)["mcpPort"] == 8123);
    }
    {
        // config.reload triggers a disk re-read (cache flush); it reports success.
        const CommandResult r = reg.Dispatch("config.reload", {}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["triggered"] == true);
    }
    {
        // tickets.monitor status is a read-only projection of the two monitor prefs.
        const CommandResult r = reg.Dispatch("tickets.monitor", {{"action", "status"}}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["action"] == "status");
        CHECK(r.Data->contains("enabled"));
        CHECK(r.Data->contains("intervalSec"));
    }
}

namespace {

// A person edits smatchet_config.json in a text editor.
void EditFileByHand(const std::string& jsonKey, const nlohmann::json& value) {
    nlohmann::json j = ConfigManager::LoadMergedConfigJson();
    j[jsonKey] = value;
    std::ofstream out(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc);
    out << j.dump(4);
    REQUIRE(out.good());
}

struct ReloadRig : LiveConfigRig {
    CommandRegistry Reg;
    ReloadRig() {
        smatchet::cmd::RegisterConfigCommands(Reg, Live());
        SaveUnrelatedChange(Config); // the file now holds every key
        Config = ConfigManager::Load();
    }
    CommandResult Reload(const CommandContext& ctx = AutomationCtx()) { return Reg.Dispatch("config.reload", {}, ctx); }
};

} // namespace

TEST_CASE("config.get reads back every key config.set takes") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    const CommandResult all = rig.Reg.Dispatch("config.get", {}, AutomationCtx());
    REQUIRE(all.Ok);
    for (const std::string& key : AllowlistedKeys(rig.Reg)) {
        CAPTURE(key);
        const CommandResult dry =
            rig.Reg.Dispatch("config.set", {{"key", key}, {"value", "1"}}, AutomationCtx(false, /*dryRun*/ true));
        REQUIRE(dry.Ok);
        const nlohmann::json stored = FileValue((*dry.Data)["wouldDo"]["jsonKey"].get<std::string>());
        const CommandResult one = rig.Reg.Dispatch("config.get", {{"key", key}}, AutomationCtx());
        CHECK(one.Ok);
        if (one.Ok) {
            CHECK((*one.Data)[key] == stored);
        }
        CHECK(all.Data->contains(key));
    }
}

TEST_CASE("config.reload gives the running app what was edited into the file") {
    for (const bool onUi : {true, false}) {
        CAPTURE(onUi);
        smatchet_tests::TestEnvGuard env;
        ReloadRig rig;
        rig.Poster.OnUi = onUi;
        EditFileByHand("max_user_changes", 77);
        const CommandResult r = rig.Reload();
        REQUIRE(r.Ok);
        CHECK((*r.Data)["changed"] == nlohmann::json::array({"maxUserChanges"}));
        CHECK(rig.Config.MaxUserChanges == 77);
        CHECK(rig.Applied == std::vector<std::string>{"max_user_changes"});
        CHECK(ConfigManager::Load().MaxUserChanges == 77);
        SaveUnrelatedChange(rig.Config); // and the next whole save keeps it
        CHECK(FileValue("max_user_changes") == 77);
        const CommandResult again = rig.Reload();
        REQUIRE(again.Ok);
        CHECK((*again.Data)["changed"] == nlohmann::json::array());
    }
}

TEST_CASE("config.reload says so when it cannot apply the file") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;

    SUBCASE("a key that waits for a restart was edited: nothing is half applied") {
        EditFileByHand("max_user_changes", 77);
        EditFileByHand("plane_url", "https://plane.example.test");
        const std::string runs = ConfigManager::Load().PlaneUrl;
        const int changesBefore = rig.Config.MaxUserChanges;
        const CommandResult r = rig.Reload(AutomationCtx(/*confirmed*/ true));
        CHECK_FALSE(r.Ok);
        CHECK(r.Error.Message.find("planeUrl") != std::string::npos);
        CHECK(rig.Config.MaxUserChanges == changesBefore);
        CHECK(ConfigManager::Load().PlaneUrl == runs);
        CHECK(FileValue("plane_url") == "https://plane.example.test");
    }
    SUBCASE("a tracker login was edited: this window still shows the old one") {
        EditFileByHand("github_owner", "other-owner");
        const CommandResult r = rig.Reload(AutomationCtx(/*confirmed*/ true));
        CHECK_FALSE(r.Ok);
        CHECK(r.Error.Message.find("github") != std::string::npos);
        CHECK(ConfigManager::Load().GitHubOwner != "other-owner");
    }
    SUBCASE("another Jira site was made the active one") {
        rig.Config.Domain = "first.atlassian.net";
        rig.Config.JiraBackends.clear();
        for (const char* domain : {"first.atlassian.net", "second.atlassian.net"}) {
            JiraBackendInstance site;
            site.Domain = domain;
            rig.Config.JiraBackends.push_back(site);
        }
        rig.Config.ActiveJiraDomain = "first.atlassian.net";
        SaveUnrelatedChange(rig.Config);
        rig.Config = ConfigManager::Load();
        REQUIRE(rig.Config.Domain == "first.atlassian.net");
        EditFileByHand("active_jira_domain", "second.atlassian.net");
        CHECK_FALSE(rig.Reload(AutomationCtx(/*confirmed*/ true)).Ok);
        CHECK(ConfigManager::Load().Domain == "first.atlassian.net");
    }
    SUBCASE("the file is broken") {
        std::ofstream(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc) << "{ not json";
        const TrackerConfig before = rig.Config;
        CHECK_FALSE(rig.Reload().Ok);
        CHECK(rig.Config.MaxUserChanges == before.MaxUserChanges);
        CHECK(rig.Applied.empty());
    }
    SUBCASE("a change this caller may not make itself") {
        rig.Config.ReadOnlyMode = true;
        SaveUnrelatedChange(rig.Config);
        rig.Config = ConfigManager::Load();
        REQUIRE(rig.Config.ReadOnlyMode);
        EditFileByHand("read_only_mode", false);
        CommandContext mcp = AutomationCtx(/*confirmed*/ true);
        mcp.Source = CommandSource::Mcp;
        const CommandResult r = rig.Reload(mcp);
        CHECK_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::Forbidden);
        CHECK(ConfigManager::Load().ReadOnlyMode);
        const CommandResult unconfirmed = rig.Reload(); // the command line without --yes
        CHECK_FALSE(unconfirmed.Ok);
        CHECK(unconfirmed.Error.Code == ErrorCode::ConfirmRequired);
        CHECK(rig.Config.ReadOnlyMode);
    }
}

TEST_CASE("config.reload keeps a change the user has not saved yet") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    EditFileByHand("max_user_changes", 77);
    EditFileByHand("user_activity_day_window", 9);
    rig.Config.MaxUserChanges = 123; // typed in the User Info window; the save is still waiting
    REQUIRE(rig.Reload().Ok);
    CHECK(rig.Config.MaxUserChanges == 123);
    CHECK(rig.Config.UserActivityDayWindow == 9);
    SaveUnrelatedChange(rig.Config);
    CHECK(FileValue("max_user_changes") == 123);
    CHECK(FileValue("user_activity_day_window") == 9);
}

TEST_CASE("config.reload gives the window the file's value even when a load already read it") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    EditFileByHand("max_user_changes", 77);
    ConfigManager::InvalidateCache();
    REQUIRE(ConfigManager::Load().MaxUserChanges == 77); // a worker was first
    REQUIRE(rig.Config.MaxUserChanges != 77);
    REQUIRE(rig.Reload().Ok);
    CHECK(rig.Config.MaxUserChanges == 77);
}

TEST_CASE("config.reload: a setting it does not apply takes effect nowhere") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    std::size_t count = 0;
    const smatchet::limits::LimitDescriptor& limit = smatchet::limits::Descriptors(count)[0];
    const int running = smatchet::limits::Get().*(limit.member);
    REQUIRE(running != limit.maxValue);
    EditFileByHand("max_user_changes", 77);
    EditFileByHand("bugreport_relay_url", "https://relay.example.test");
    EditFileByHand("annotate_allow_custom_commands", true);
    EditFileByHand("limits", {{limit.key, limit.maxValue}});
    const CommandResult r = rig.Reload();
    REQUIRE(r.Ok);
    CHECK((*r.Data)["changed"] == nlohmann::json::array({"maxUserChanges"}));
    REQUIRE(r.Data->contains("notApplied"));
    const TrackerConfig loaded = ConfigManager::Load();
    CHECK(loaded.MaxUserChanges == 77);
    CHECK(loaded.BugReportRelayUrl != "https://relay.example.test"); // the relay key must not go to another host
    CHECK_FALSE(loaded.AnnotateAllowCustomCommands);
    CHECK(smatchet::limits::Get().*(limit.member) == running);
    EditFileByHand("max_user_changes", 78); // nobody checked this one
    CHECK(ConfigManager::Load().MaxUserChanges == 77);
}

TEST_CASE("config.reload: a save between the read and the window's next frame does not stop it") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    HeldPostPoster poster;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, {poster, rig.Config, rig.Loaded, nullptr});
    EditFileByHand("max_user_changes", 77);
    EditFileByHand("user_activity_day_window", 9);
    REQUIRE(reg.Dispatch("config.reload", {}, AutomationCtx()).Ok);
    EditFileByHand("user_activity_day_window", 11);
    TrackerConfig shown = rig.Config;
    SaveUnrelatedChange(shown);
    REQUIRE(FileValue("user_activity_day_window") == 11);
    REQUIRE(poster.Held);
    {
        // Another save is writing: the window tries again in a later frame.
        std::lock_guard<std::mutex> busy(smatchet::config_detail::GetConfigRmwMutexRef());
        const std::function<void()> first = std::move(poster.Held);
        poster.Held = nullptr;
        std::thread([&first]() { first(); }).join();
        CHECK(rig.Config.MaxUserChanges != 77);
    }
    REQUIRE(poster.Held);
    poster.Held();
    CHECK(rig.Config.MaxUserChanges == 77);
    CHECK(rig.Config.UserActivityDayWindow != 9); // a newer value is in the file
}

TEST_CASE("config.reload leaves a key that the environment sets") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedEnvVars vars;
    vars.Set("SMATCHET_LOG_LEVEL", "error");
    ReloadRig rig;
    const std::string shown = rig.Config.LogMinLevel;
    EditFileByHand("log_min_level", "debug");
    EditFileByHand("max_user_changes", 77);
    REQUIRE(rig.Reload().Ok);
    CHECK(rig.Config.LogMinLevel == shown);
    CHECK(rig.Config.MaxUserChanges == 77);
    SaveUnrelatedChange(rig.Config);
    CHECK(FileValue("log_min_level") == "debug"); // and the person's own choice stays in the file
}

TEST_CASE("config.reload with a restart key that the environment sets and the user changed here") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedEnvVars vars;
    vars.Set("SMATCHET_MCP_PORT", "9911");
    ReloadRig rig;
    REQUIRE(rig.Config.McpPort == 9911);
    rig.Config.McpPort = 9000;
    SaveUnrelatedChange(rig.Config);
    REQUIRE(FileValue("mcp_port") == 9000);
    EditFileByHand("max_user_changes", 77);
    const CommandResult r = rig.Reload();
    CHECK_MESSAGE(r.Ok, r.Error.Message);
    CHECK(rig.Config.MaxUserChanges == 77);
}

TEST_CASE("config.reload after config.set of a restart key reloads the rest") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    rig.Config.Domain = "old.atlassian.net";
    rig.Config.ApiToken = "jira-token"; // the next start drops it, because it belongs to the old site
    rig.Config.PlaneUrl = "https://plane.example.test";
    rig.Config.PlaneApiKey = "plane-key";
    SaveUnrelatedChange(rig.Config);
    rig.Config = ConfigManager::Load();
    std::string key;
    std::string value;
    SUBCASE("a port") {
        key = "mcpPort";
        value = "8123";
    }
    SUBCASE("the Jira site") {
        key = "domain";
        value = "new.atlassian.net";
    }
    SUBCASE("the Plane address") {
        key = "planeUrl";
        value = "https://other.example.test";
    }
    const CommandContext confirmed = AutomationCtx(/*confirmed*/ true);
    REQUIRE(rig.Reg.Dispatch("config.set", {{"key", key}, {"value", value}}, confirmed).Ok);
    EditFileByHand("max_user_changes", 77);
    const CommandResult r = rig.Reload();
    CHECK_MESSAGE(r.Ok, r.Error.Message);
    CHECK(rig.Config.MaxUserChanges == 77);
    CHECK(rig.Config.Domain == "old.atlassian.net");
    CHECK(rig.Config.PlaneUrl == "https://plane.example.test");
}

TEST_CASE("config.reload after a save has already taken in the edited file") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    EditFileByHand("max_user_changes", 77);

    SUBCASE("the window gets the value and the answer names it, once") {
        SaveUnrelatedChange(rig.Config);
        REQUIRE(ConfigManager::Load().MaxUserChanges == 77);
        REQUIRE(rig.Config.MaxUserChanges != 77);
        const CommandResult r = rig.Reload();
        REQUIRE(r.Ok);
        CHECK((*r.Data)["changed"] == nlohmann::json::array({"maxUserChanges"}));
        CHECK(rig.Config.MaxUserChanges == 77);
        const CommandResult again = rig.Reload();
        REQUIRE(again.Ok);
        CHECK((*again.Data)["changed"] == nlohmann::json::array());
    }
    SUBCASE("a restart key is still named and nothing is applied") {
        EditFileByHand("plane_url", "https://plane.example.test");
        SaveUnrelatedChange(rig.Config);
        const CommandResult r = rig.Reload(AutomationCtx(/*confirmed*/ true));
        CHECK_FALSE(r.Ok);
        CHECK(r.Error.Message.find("planeUrl") != std::string::npos);
        CHECK(rig.Config.MaxUserChanges != 77);
    }
    SUBCASE("a remote caller is still refused") {
        rig.Config.ReadOnlyMode = true;
        SaveUnrelatedChange(rig.Config);
        EditFileByHand("read_only_mode", false);
        SaveUnrelatedChange(rig.Config);
        CommandContext mcp = AutomationCtx(/*confirmed*/ true);
        mcp.Source = CommandSource::Mcp;
        CHECK_FALSE(rig.Reload(mcp).Ok);
        CHECK(rig.Config.ReadOnlyMode);
    }
    SUBCASE("a restart key that was set back is no reason to refuse") {
        const nlohmann::json before = FileValue("tracker_type");
        EditFileByHand("tracker_type", "Plane");
        SaveUnrelatedChange(rig.Config);
        CHECK_FALSE(rig.Reload(AutomationCtx(/*confirmed*/ true)).Ok);
        EditFileByHand("tracker_type", before);
        SaveUnrelatedChange(rig.Config);
        const CommandResult r = rig.Reload();
        CHECK_MESSAGE(r.Ok, r.Error.Message);
        CHECK(rig.Config.MaxUserChanges == 77);
    }
    SUBCASE("a token pasted in plain text is noticed") {
        EditFileByHand("token", "pasted-token");
        SaveUnrelatedChange(rig.Config);
        CHECK_FALSE(rig.Reload(AutomationCtx(/*confirmed*/ true)).Ok);
    }
    SUBCASE("only a load took it in") {
        EditFileByHand("plane_url", "https://plane.example.test");
        ConfigManager::InvalidateCache();
        REQUIRE(ConfigManager::Load().PlaneUrl == "https://plane.example.test");
        CHECK_FALSE(rig.Reload(AutomationCtx(/*confirmed*/ true)).Ok);
    }
    SUBCASE("config.set of the same key") {
        SaveUnrelatedChange(rig.Config);
        REQUIRE(rig.Reg.Dispatch("config.set", {{"key", "maxUserChanges"}, {"value", "90"}}, AutomationCtx()).Ok);
        const CommandResult r = rig.Reload();
        REQUIRE(r.Ok);
        CHECK((*r.Data)["changed"] == nlohmann::json::array());
        CHECK(rig.Config.MaxUserChanges == 90);
    }
    SUBCASE("what the user changed here since is not reported") {
        SaveUnrelatedChange(rig.Config);
        rig.Config.MaxUserChanges = 88;
        SaveUnrelatedChange(rig.Config);
        const CommandResult r = rig.Reload();
        REQUIRE(r.Ok);
        CHECK((*r.Data)["changed"] == nlohmann::json::array());
        CHECK(rig.Config.MaxUserChanges == 88);
    }
}

TEST_CASE("config.reload: what it gave the window is no change of the window's own") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    EditFileByHand("max_user_changes", 77);
    REQUIRE(rig.Reload().Ok);
    REQUIRE(rig.Config.MaxUserChanges == 77);
    EditFileByHand("max_user_changes", 80);
    SaveUnrelatedChange(rig.Config);
    CHECK(FileValue("max_user_changes") == 80);
}

TEST_CASE("config.reload reaches a save that is still queued") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    const QueuedSnapshot queued(rig.Config);
    EditFileByHand("max_user_changes", 77);
    REQUIRE(rig.Reload().Ok);
    CHECK(QueuedSnapshot::Slot().MaxUserChanges == 77);
}

TEST_CASE("config.reload after a save that failed compares with what the next save stored") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    const std::string path = ConfigManager::GetConfigPath();
    const std::string aside = path + ".aside";
    const std::string email = rig.Config.Email;
    REQUIRE(std::rename(path.c_str(), aside.c_str()) == 0);
    ghc::filesystem::create_directory(path); // a folder in the file's place: the write fails
    rig.Config.Email = "other@example.test";
    SaveUnrelatedChange(rig.Config);
    ghc::filesystem::remove_all(path);
    REQUIRE(std::rename(aside.c_str(), path.c_str()) == 0);
    REQUIRE(FileValue("email") == email);

    rig.Config.Email = email;
    SaveUnrelatedChange(rig.Config);
    EditFileByHand("max_user_changes", 77);
    const CommandResult r = rig.Reload();
    CHECK_MESSAGE(r.Ok, r.Error.Message);
    CHECK(rig.Config.MaxUserChanges == 77);
}

TEST_CASE("config.reload after config.set of a key the window does not take") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    REQUIRE(rig.Reg.Dispatch("config.set", {{"key", "jqlQuery"}, {"value", "project = NEW"}}, AutomationCtx()).Ok);
    const CommandResult r = rig.Reload();
    REQUIRE(r.Ok);
    CHECK((*r.Data)["changed"] == nlohmann::json::array());
    CHECK_FALSE(r.Data->contains("notApplied"));
}

TEST_CASE("config.reload after config.set before the window had its settings") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    rig.Loaded = false;
    REQUIRE(rig.Reg.Dispatch("config.set", {{"key", "maxUserChanges"}, {"value", "90"}}, AutomationCtx()).Ok);
    rig.Config = ConfigManager::Load();
    rig.Loaded = true;
    REQUIRE(rig.Config.MaxUserChanges == 90);
    REQUIRE(rig.Reload().Ok);
    const CommandResult again = rig.Reload();
    REQUIRE(again.Ok);
    CHECK((*again.Data)["changed"] == nlohmann::json::array());
}

TEST_CASE("config.reload switches vsync of the running window") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    const bool before = smatchet::vsync::Enabled();
    const bool wanted = !rig.Config.VsyncEnabled;
    smatchet::vsync::SetEnabled(!wanted);
    EditFileByHand("vsync_enabled", wanted);
    const CommandResult r = rig.Reload();
    const bool now = smatchet::vsync::Enabled();
    smatchet::vsync::SetEnabled(before);
    REQUIRE(r.Ok);
    CHECK(now == wanted);
}

TEST_CASE("config.reload before the window has loaded its settings leaves them to that load") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    rig.Loaded = false;
    const int before = rig.Config.MaxUserChanges;
    EditFileByHand("max_user_changes", 77);
    REQUIRE(rig.Reload().Ok);
    CHECK(rig.Config.MaxUserChanges == before);
    CHECK(rig.Applied.empty());
    CHECK(ConfigManager::Load().MaxUserChanges == 77);
}

TEST_CASE("config.reload on the UI thread reads the file on a worker") {
    smatchet_tests::TestEnvGuard env;
    ReloadRig rig;
    rig.Poster.OnUi = false; // as the worker sees it
    HeldTaskThreading ui;
    CommandContext palette;
    palette.Source = CommandSource::Palette;
    palette.Threading = &ui;
    EditFileByHand("max_user_changes", 77);
    const CommandResult r = rig.Reload(palette);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["started"] == true);
    CHECK(rig.Config.MaxUserChanges != 77);
    REQUIRE(ui.Held);
    ui.Held();
    CHECK(rig.Config.MaxUserChanges == 77);
}

// The UI loads its config once and writes the whole copy back on any settings change, so a command that changed only
// the file was silently undone by the next unrelated change.
TEST_CASE("config.set survives the UI's next whole-config save for every allowlisted key") {
    for (const bool onUi : {true, false}) {
        smatchet_tests::TestEnvGuard env;
        LiveConfigRig rig;
        rig.Poster.OnUi = onUi; // true: palette; false: MCP / CLI / Lua worker
        CommandRegistry reg;
        smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
        SaveUnrelatedChange(rig.Config); // the file now holds every key
        const bool vsyncBefore = smatchet::vsync::Enabled();
        const std::vector<std::string> keys = AllowlistedKeys(reg);
        REQUIRE(keys.size() >= 30);
        for (const std::string& key : keys) {
            CAPTURE(onUi);
            CAPTURE(key);
            const CommandResult dry =
                reg.Dispatch("config.set", {{"key", key}, {"value", "1"}}, AutomationCtx(false, /*dryRun*/ true));
            REQUIRE(dry.Ok);
            const std::string jsonKey = (*dry.Data)["wouldDo"]["jsonKey"].get<std::string>();
            const TrackerConfig liveBefore = rig.Config;
            const std::string value = OtherValue(jsonKey, FileValue(jsonKey));
            const CommandResult set =
                reg.Dispatch("config.set", {{"key", key}, {"value", value}},
                             AutomationCtx(/*confirmed*/ key == "readOnlyMode" || key == "logMinLevel" ||
                                           key == "logTrackerHttpBodies" || key == "mcpAllowRemote" ||
                                           key == "mcpAllowLuaExecution" || key == "domain" || key == "planeUrl" ||
                                           key == "trackerType"));
            REQUIRE(set.Ok);
            const nlohmann::json expected = (*set.Data)["value"];

            // A live key reaches the UI's copy at once; a restart key must not, or the UI would act on half of it.
            TrackerConfig probe = liveBefore;
            CHECK(ConfigManager::CopyConfigKey(jsonKey, rig.Config, probe) == !IsFileOnlyOrRestartKey(key));
            CHECK((!rig.Applied.empty() && rig.Applied.back() == jsonKey) == !IsFileOnlyOrRestartKey(key));

            for (int save = 0; save < 2; ++save) {
                SaveUnrelatedChange(rig.Config);
                CHECK(FileValue(jsonKey) == expected);
                CHECK(ConfigManager::Load().FontSizePt == rig.Config.FontSizePt);
            }
        }
        smatchet::vsync::SetEnabled(vsyncBefore);
    }
}

TEST_CASE("tickets.monitor survives the UI's next whole-config save") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    for (const char* action : {"off", "on", "off"}) {
        CAPTURE(action);
        const bool on = std::string(action) == "on";
        REQUIRE(reg.Dispatch("tickets.monitor", {{"action", action}}, AutomationCtx()).Ok);
        CHECK(rig.Config.TicketChangeMonitorEnabled == on);
        SaveUnrelatedChange(rig.Config);
        CHECK(ConfigManager::Load().TicketChangeMonitorEnabled == on);
    }
}

TEST_CASE("config.set gives the live config the clamped value a load would, and applies it without waiting") {
    smatchet_tests::TestEnvGuard env;
    HeldPostPoster poster;
    TrackerConfig liveConfig = ConfigManager::Load();
    const bool loaded = true;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, {poster, liveConfig, loaded, nullptr});

    REQUIRE(
        reg.Dispatch("config.set", {{"key", "ticketChangeMonitorIntervalSec"}, {"value", "5"}}, AutomationCtx()).Ok);
    REQUIRE(poster.Held);
    CHECK(liveConfig.TicketChangeMonitorIntervalSec != 30); // the UI's copy is never touched from this thread
    ConfigManager::Save(liveConfig);                        // a UI save with the old value gets in first
    poster.Held();
    ConfigManager::InvalidateCache();
    CHECK(liveConfig.TicketChangeMonitorIntervalSec == 30);
    CHECK(ConfigManager::Load().TicketChangeMonitorIntervalSec == 30);
}

TEST_CASE("config.set before the UI loaded its config leaves the other settings in the file alone") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.GitHubOwner = "acme"; });
    LiveConfigRig rig;
    rig.Config = TrackerConfig(); // still the defaults
    rig.Loaded = false;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "maxUserChanges"}, {"value", "77"}}, AutomationCtx()).Ok);
    CHECK(rig.Applied.empty());
    CHECK(ConfigManager::Load().MaxUserChanges == 77);
    CHECK(ConfigManager::Load().GitHubOwner == "acme");
}

TEST_CASE("config.set of a restart key yields to a later choice made in the UI") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    const int oldPort = rig.Config.McpPort;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const auto setPort = [&](int port) {
        REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", std::to_string(port)}}, AutomationCtx()).Ok);
    };

    setPort(8001);
    setPort(8002); // set twice before any save: the live copy still holds the first old value
    SaveUnrelatedChange(rig.Config);
    CHECK(ConfigManager::LoadSaved().McpPort == 8002);

    rig.Config.McpPort = 9000; // Preferences
    SaveUnrelatedChange(rig.Config);
    CHECK(ConfigManager::LoadSaved().McpPort == 9000);
    rig.Config.McpPort = oldPort; // and back again: the command's value must not return
    SaveUnrelatedChange(rig.Config);
    CHECK(ConfigManager::LoadSaved().McpPort == oldPort);

    setPort(8003);
    setPort(oldPort); // a command that puts the running value back leaves nothing waiting
    SaveUnrelatedChange(rig.Config);
    CHECK(ConfigManager::LoadSaved().McpPort == oldPort);
}

TEST_CASE("config.set of a restart key keeps the running value for this process's own loads") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.Domain = "old.atlassian.net"; });
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "domain"}, {"value", "new.atlassian.net"}},
                         AutomationCtx(/*confirmed*/ true))
                .Ok);

    // A tracker call loads the config per request: it must not reach the new site from the old site's grid.
    CHECK(ConfigManager::Load().Domain == "old.atlassian.net");
    CHECK(ConfigManager::LoadSaved().Domain == "new.atlassian.net");
    const CommandResult get = reg.Dispatch("config.get", {{"key", "domain"}}, AutomationCtx());
    REQUIRE(get.Ok);
    CHECK((*get.Data)["domain"] == "new.atlassian.net");

    ConfigManager::Update([](TrackerConfig& cfg) { cfg.WindowX = 5; }); // the window bounds saved at exit
    SaveUnrelatedChange(rig.Config);
    CHECK(FileValue("domain") == "new.atlassian.net");

    rig.Config.Domain = "picked.atlassian.net"; // a site entered in Preferences is used at once
    SaveUnrelatedChange(rig.Config);
    CHECK(ConfigManager::Load().Domain == "picked.atlassian.net");
}

TEST_CASE("config.set from two waiting workers: only the last one reaches the live config") {
    smatchet_tests::TestEnvGuard env;
    HeldPostPoster poster;
    TrackerConfig liveConfig = ConfigManager::Load();
    const int before = liveConfig.MaxUserChanges;
    const bool loaded = true;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, {poster, liveConfig, loaded, nullptr});
    REQUIRE(reg.Dispatch("config.set", {{"key", "maxUserChanges"}, {"value", "77"}}, AutomationCtx()).Ok);
    const std::function<void()> first = poster.Held;
    REQUIRE(reg.Dispatch("config.set", {{"key", "maxUserChanges"}, {"value", "88"}}, AutomationCtx()).Ok);
    first();
    CHECK(liveConfig.MaxUserChanges == before);
    CHECK(ConfigManager::Load().MaxUserChanges == 88); // and the file never went back to the first value
    poster.Held();
    CHECK(liveConfig.MaxUserChanges == 88);
}

TEST_CASE("config.set domain keeps the first Jira site's new host while an extra site is active") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) {
        cfg.Domain = "first.atlassian.net";
        JiraBackendInstance extra;
        extra.Domain = "second.atlassian.net";
        smatchet::jira_backends::AddExtra(cfg, extra);
        cfg.JiraBackends[0].Domain = cfg.Domain;
        cfg.ActiveJiraDomain = extra.Domain;
    });
    LiveConfigRig rig;
    REQUIRE(rig.Config.Domain == "second.atlassian.net");
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "domain"}, {"value", "new.atlassian.net"}},
                         AutomationCtx(/*confirmed*/ true))
                .Ok);
    SaveUnrelatedChange(rig.Config);
    CHECK(FileValue("domain") == "new.atlassian.net");
    CHECK(ConfigManager::Load().Domain == "second.atlassian.net");
}

TEST_CASE("config.set readOnlyMode takes the confirmation app.set_readonly does") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    rig.Config.ReadOnlyMode = true;
    ConfigManager::Save(rig.Config);
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());

    const CommandResult refused =
        reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", "false"}}, AutomationCtx());
    REQUIRE_FALSE(refused.Ok);
    CHECK(refused.Error.Code == ErrorCode::ConfirmRequired);
    CHECK(rig.Config.ReadOnlyMode); // the open window's guard stays up
    CHECK(ConfigManager::LoadSaved().ReadOnlyMode);
    CHECK(
        reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", "false"}}, AutomationCtx(false, /*dryRun*/ true))
            .Ok);

    REQUIRE(reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", "false"}}, AutomationCtx(/*confirmed*/ true))
                .Ok);
    CHECK_FALSE(rig.Config.ReadOnlyMode);

    CommandContext palette; // the user at the keyboard
    palette.Source = CommandSource::Palette;
    REQUIRE(reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", "true"}}, palette).Ok);
    CHECK(rig.Config.ReadOnlyMode);
}

TEST_CASE("config.set of a log key takes a confirmation from automation") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const bool bodiesBefore = rig.Config.LogTrackerHttpBodies;
    const std::string levelBefore = rig.Config.LogMinLevel;

    const CommandResult bodies =
        reg.Dispatch("config.set", {{"key", "logTrackerHttpBodies"}, {"value", "true"}}, AutomationCtx());
    REQUIRE_FALSE(bodies.Ok);
    CHECK(bodies.Error.Code == ErrorCode::ConfirmRequired);
    const CommandResult level =
        reg.Dispatch("config.set", {{"key", "logMinLevel"}, {"value", "trace"}}, AutomationCtx());
    REQUIRE_FALSE(level.Ok);
    CHECK(level.Error.Code == ErrorCode::ConfirmRequired);
    CHECK(rig.Config.LogTrackerHttpBodies == bodiesBefore); // the open window logs as before
    CHECK(rig.Config.LogMinLevel == levelBefore);
    CHECK(ConfigManager::LoadSaved().LogTrackerHttpBodies == bodiesBefore);

    REQUIRE(reg.Dispatch("config.set", {{"key", "logTrackerHttpBodies"}, {"value", "true"}},
                         AutomationCtx(/*confirmed*/ true))
                .Ok);
    CHECK(rig.Config.LogTrackerHttpBodies);
    CommandContext palette; // the user at the keyboard
    palette.Source = CommandSource::Palette;
    REQUIRE(reg.Dispatch("config.set", {{"key", "logMinLevel"}, {"value", "debug"}}, palette).Ok);
    CHECK(rig.Config.LogMinLevel == "debug");
}

TEST_CASE("config.set turning on the MCP LAN bind or run_lua takes a confirmation from automation (#2801)") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    CommandContext palette; // the user at the keyboard
    palette.Source = CommandSource::Palette;

    const std::vector<std::pair<std::string, std::string>> keys = {{"mcpAllowRemote", "mcp_allow_remote"},
                                                                   {"mcpAllowLuaExecution", "mcp_allow_lua_execution"}};
    for (const std::pair<std::string, std::string>& key : keys) {
        CAPTURE(key.first);
        const auto set = [&](const std::string& value, const CommandContext& ctx) {
            return reg.Dispatch("config.set", {{"key", key.first}, {"value", value}}, ctx);
        };
        // Off needs no confirmation: it only narrows what the server exposes.
        REQUIRE(set("false", AutomationCtx()).Ok);
        CHECK(FileValue(key.second) == false);

        for (const CommandSource source : {CommandSource::Cli, CommandSource::Mcp, CommandSource::Lua}) {
            CommandContext ctx = AutomationCtx();
            ctx.Source = source;
            // The command line is asked to confirm. An MCP client or a script is refused outright: it
            // would be confirming its own request to widen what it can reach.
            const ErrorCode expected = source == CommandSource::Cli ? ErrorCode::ConfirmRequired : ErrorCode::Forbidden;
            for (const char* on : {"true", "on", "1"}) { // every accepted spelling
                CAPTURE(on);
                const CommandResult refused = set(on, ctx);
                REQUIRE_FALSE(refused.Ok);
                CHECK(refused.Error.Code == expected);
                if (source != CommandSource::Cli) {
                    ctx.ConfirmedDestructive = true; // its own "yes" changes nothing
                    CHECK(set(on, ctx).Error.Code == ErrorCode::Forbidden);
                    ctx.DryRun = true; // and a preview does not promise it either
                    CHECK(set(on, ctx).Error.Code == ErrorCode::Forbidden);
                    ctx.ConfirmedDestructive = false;
                    ctx.DryRun = false;
                }
            }
        }
        CHECK(FileValue(key.second) == false); // nothing was saved for the next start

        CommandContext dry = AutomationCtx();
        dry.DryRun = true;
        CHECK(set("true", dry).Ok); // a dry run writes nothing, so it stays unconfirmed
        CHECK(FileValue(key.second) == false);

        REQUIRE(set("true", AutomationCtx(/*confirmed*/ true)).Ok);
        CHECK(FileValue(key.second) == true);
        REQUIRE(set("off", AutomationCtx()).Ok);
        REQUIRE(set("true", palette).Ok);
        CHECK(FileValue(key.second) == true);
    }
}

TEST_CASE("config.set logs a warning naming who turned the MCP LAN bind or run_lua on (#2801)") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const InfoLogScope logScope;
    // The warnings about a key turned on, one per saved change.
    const auto warnings = []() { return WarningsContaining("turned on for the next start"); };

    for (const std::string key : {"mcpAllowRemote", "mcpAllowLuaExecution"}) {
        CAPTURE(key);
        const auto set = [&](const std::string& value, const CommandContext& ctx) {
            Logger::Instance().Clear();
            return reg.Dispatch("config.set", {{"key", key}, {"value", value}}, ctx).Ok;
        };
        // The callers that can turn it on: the command line and the user at the keyboard. An MCP client and
        // a script cannot (the test above), so they never produce this line.
        const std::vector<std::pair<CommandSource, std::string>> sources = {{CommandSource::Cli, "source=cli"},
                                                                            {CommandSource::Palette, "source=palette"}};
        for (const CommandSource remote : {CommandSource::Mcp, CommandSource::Lua}) {
            CommandContext ctx = AutomationCtx(/*confirmed*/ true);
            ctx.Source = remote;
            REQUIRE_FALSE(set("true", ctx));
            CHECK(warnings().empty());
        }
        for (const std::pair<CommandSource, std::string>& source : sources) {
            CAPTURE(source.second);
            CommandContext ctx = AutomationCtx(/*confirmed*/ true);
            ctx.Source = source.first;
            REQUIRE(set("true", ctx));
            const std::vector<std::string> logged = warnings();
            REQUIRE(logged.size() == 1u);
            CHECK(logged[0].find("'" + key + "'") != std::string::npos);
            CHECK(logged[0].find(source.second) != std::string::npos);
        }
        // Nothing was turned on: off, a dry run, a refusal, a failed write.
        REQUIRE(set("false", AutomationCtx()));
        CHECK(warnings().empty());
        CommandContext dry = AutomationCtx();
        dry.DryRun = true;
        REQUIRE(set("true", dry));
        CHECK(warnings().empty());
        REQUIRE_FALSE(set("true", AutomationCtx()));
        CHECK(warnings().empty());
        {
            smatchet_tests::DataSyncFaultScope fault;
            REQUIRE_FALSE(set("true", AutomationCtx(/*confirmed*/ true)));
        }
        CHECK(warnings().empty());
    }
    Logger::Instance().Clear();
}

TEST_CASE("config.set of the tracker site or type: refused to MCP and Lua, confirmed by the command line, free in the "
          "palette") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const InfoLogScope logScope;
    struct SiteKey {
        std::string Cmd;
        std::string Json;
        std::string Value;
    };
    const std::vector<SiteKey> keys = {{"domain", "domain", "new.example.com"},
                                       {"planeUrl", "plane_url", "https://plane.example.com"},
                                       {"trackerType", "tracker_type", "Plane"}};
    for (const SiteKey& key : keys) {
        CAPTURE(key.Cmd);
        const nlohmann::json args = {{"key", key.Cmd}, {"value", key.Value}};
        const nlohmann::json original = FileValue(key.Json);
        const auto set = [&](CommandContext ctx, CommandSource source, bool fromLocalCommandLine) {
            ctx.Source = source;
            ctx.FromLocalCommandLine = fromLocalCommandLine;
            Logger::Instance().Clear();
            return reg.Dispatch("config.set", args, ctx);
        };
        // The command line itself, and the instance it starts with --spawn, which it reaches over MCP.
        const std::vector<std::pair<CommandSource, std::string>> commandLine = {{CommandSource::Cli, "source=cli"},
                                                                                {CommandSource::Mcp, "source=mcp"}};
        const auto warnings = [&key]() { return WarningsContaining("config.set: '" + key.Cmd + "' changed"); };
        // An MCP client or a script: refused whatever it passes, so its own confirmation cannot redirect the token.
        for (const CommandSource source : {CommandSource::Mcp, CommandSource::Lua}) {
            for (const bool confirmed : {false, true}) {
                CAPTURE(confirmed);
                const CommandResult refused = set(AutomationCtx(confirmed), source, /*fromLocalCommandLine=*/false);
                REQUIRE_FALSE(refused.Ok);
                CHECK(refused.Error.Code == ErrorCode::Forbidden);
                CHECK(FileValue(key.Json) == original);
                CHECK(warnings().empty());
            }
        }
        for (const std::pair<CommandSource, std::string>& source : commandLine) {
            CAPTURE(source.second);
            const CommandResult refused = set(AutomationCtx(), source.first, /*fromLocalCommandLine=*/true);
            REQUIRE_FALSE(refused.Ok);
            CHECK(refused.Error.Code == ErrorCode::ConfirmRequired);
            CHECK(set(AutomationCtx(/*confirmed*/ false, /*dryRun*/ true), source.first, true).Ok);
            CHECK(FileValue(key.Json) == original); // neither wrote anything
            CHECK(warnings().empty());
        }
        for (const std::pair<CommandSource, std::string>& source : commandLine) {
            CAPTURE(source.second);
            REQUIRE(set(AutomationCtx(/*confirmed*/ true), source.first, /*fromLocalCommandLine=*/true).Ok);
            CHECK(FileValue(key.Json) == key.Value);
            const std::vector<std::string> logged = warnings();
            REQUIRE(logged.size() == 1u);
            CHECK(logged[0].find(source.second) != std::string::npos);
        }
        CHECK(set(AutomationCtx(), CommandSource::Palette, false).Ok); // the user at the keyboard
    }
}

TEST_CASE("config.set of the site leaves the stored token out of the next start until it is entered again") {
    smatchet_tests::TestEnvGuard env;
    struct Backend {
        std::string Cmd;
        std::string TrackerConfig::*Url;
        std::string TrackerConfig::*Token;
        std::string Site;
    };
    const std::vector<Backend> backends = {
        {"domain", &TrackerConfig::Domain, &TrackerConfig::ApiToken, "https://old.example.com"},
        {"planeUrl", &TrackerConfig::PlaneUrl, &TrackerConfig::PlaneApiKey, "https://api.plane.so"}};
    for (const Backend& b : backends) {
        CAPTURE(b.Cmd);
        ConfigManager::Update([&b](TrackerConfig& cfg) {
            cfg.*b.Url = b.Site;
            cfg.*b.Token = "stored-token";
        });
        LiveConfigRig rig;
        CommandRegistry reg;
        smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
        const auto setSite = [&](const std::string& site) {
            REQUIRE(
                reg.Dispatch("config.set", {{"key", b.Cmd}, {"value", site}}, AutomationCtx(/*confirmed*/ true)).Ok);
        };
        setSite("https://new.example.com");

        CHECK(ConfigManager::Load().*b.Token == "stored-token"); // the running app still talks to the old site
        CHECK((ConfigManager::LoadSaved().*b.Token).empty());    // what the next start loads
        SaveUnrelatedChange(rig.Config);                         // a whole-config save does not move the token over
        CHECK((ConfigManager::LoadSaved().*b.Token).empty());
        CHECK(ConfigManager::LoadSaved().*b.Url == "https://new.example.com");

        setSite(b.Site); // the token was kept, not deleted
        CHECK(ConfigManager::LoadSaved().*b.Token == "stored-token");
    }
}

TEST_CASE("a pending restart key keeps its running value when the save that would settle it fails") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    const int running = rig.Config.McpPort;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8001"}}, AutomationCtx()).Ok);

    rig.Config.McpPort = 9000; // Preferences
    {
        smatchet_tests::DataSyncFaultScope fault;
        ConfigManager::Save(rig.Config); // fails: the file still holds 8001
    }
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().McpPort == running); // the command's value never reaches this process
    SaveUnrelatedChange(rig.Config);
    CHECK(ConfigManager::Load().McpPort == 9000);
}

TEST_CASE("config.set of a restart key leaves a snapshot queued meanwhile to the worker") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    const int running = rig.Config.McpPort;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8001"}}, AutomationCtx()).Ok);

    // The UI queues a Preferences snapshot while the second command holds the write lock: the command's first take
    // finds nothing, a second one would find it.
    static int takes = 0;
    static TrackerConfig snapshot;
    takes = 0;
    snapshot = rig.Config;
    snapshot.McpPort = 9000;
    smatchet::config_save_queue::SetTakePendingHook([](TrackerConfig& out) {
        if (++takes == 2) {
            out = snapshot;
            return true;
        }
        return false;
    });
    const bool ok = reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8002"}}, AutomationCtx()).Ok;
    smatchet::config_save_queue::SetTakePendingHook(nullptr);
    REQUIRE(ok);
    CHECK(takes == 1);
    CHECK(ConfigManager::Load().McpPort == running);
    CHECK(ConfigManager::LoadSaved().McpPort == 8002);
}

TEST_CASE("config.set jqlQuery keeps its value however the active view's query changes the live config") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.JqlQuery = "project = A"; });
    LiveConfigRig rig;
    rig.Config.JqlQuery = "project = B"; // the active view's query
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "jqlQuery"}, {"value", "project = C"}}, AutomationCtx()).Ok);
    SaveUnrelatedChange(rig.Config);
    CHECK(FileValue("jql") == "project = C");
    rig.Config.JqlQuery = "project = D"; // another view
    SaveUnrelatedChange(rig.Config);
    CHECK(FileValue("jql") == "project = C");
}

TEST_CASE("config.set jqlQuery of the saved value is kept while the active view shows another query") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.JqlQuery = "project = A"; });
    LiveConfigRig rig;
    rig.Config.JqlQuery = "project = B"; // the active view's query, not saved yet
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "jqlQuery"}, {"value", "project = A"}}, AutomationCtx()).Ok);
    SaveUnrelatedChange(rig.Config);
    CHECK(FileValue("jql") == "project = A");
}

TEST_CASE("config.get never waits for another thread's config write") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    for (const bool restartPending : {false, true}) {
        CAPTURE(restartPending);
        if (restartPending) {
            REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8123"}}, AutomationCtx()).Ok);
        }
        (void)ConfigManager::Load(); // the palette's cache is warm
        std::promise<void> writing;
        std::promise<void> finish;
        std::thread writer([&writing, &finish]() {
            ConfigManager::Update([&writing, &finish](TrackerConfig&) { // holds the config write lock
                writing.set_value();
                finish.get_future().wait();
            });
        });
        writing.get_future().wait();
        std::future<CommandResult> get = std::async(
            std::launch::async, [&reg]() { return reg.Dispatch("config.get", {{"key", "mcpPort"}}, AutomationCtx()); });
        const bool returned = get.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
        finish.set_value(); // lets a regressed, waiting config.get finish too
        writer.join();
        CHECK(returned);
        const CommandResult got = get.get();
        REQUIRE(got.Ok);
        if (restartPending) {
            CHECK((*got.Data)["mcpPort"] == 8123);
        }
    }
}

TEST_CASE("config.get with a restart value pending reads the file only once per write") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8124"}}, AutomationCtx()).Ok);
    REQUIRE(reg.Dispatch("config.get", {{"key", "mcpPort"}}, AutomationCtx()).Ok); // reads the file once
    std::unique_lock<std::mutex> ioLock(smatchet::config_detail::GetIoMutexRef()); // as a file write in progress
    std::future<CommandResult> get = std::async(
        std::launch::async, [&reg]() { return reg.Dispatch("config.get", {{"key", "mcpPort"}}, AutomationCtx()); });
    const bool returned = get.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
    ioLock.unlock(); // lets a regressed, waiting config.get finish too
    CHECK(returned);
    const CommandResult got = get.get();
    REQUIRE(got.Ok);
    CHECK((*got.Data)["mcpPort"] == 8124);
}

// Preferences shows a restart key at its running value. Saving the group there is the user's choice for that value.
// Loads see the choice only with the save that writes it, never before the rest of that save.
TEST_CASE("a Preferences save of a restart key drops the value a command wrote for it once it lands") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.McpAllowLuaExecution = true; });
    LiveConfigRig rig;
    REQUIRE(rig.Config.McpAllowLuaExecution);
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const std::vector<std::string> mcpKeys = {"mcp_enabled", "mcp_port", "mcp_allow_remote", "mcp_allow_lua_execution"};

    SUBCASE("turned off in Preferences while a command's off waits for the restart") {
        REQUIRE(reg.Dispatch("config.set", {{"key", "mcpAllowLuaExecution"}, {"value", "false"}}, AutomationCtx()).Ok);
        REQUIRE(ConfigManager::Load().McpAllowLuaExecution); // the running value
        rig.Config.McpAllowLuaExecution = false;
        ConfigManager::ChooseConfigKeys(rig.Config, mcpKeys);
        CHECK(ConfigManager::Load().McpAllowLuaExecution); // until its save lands
    }
    SUBCASE("toggled on and off before the save while a command's on waits") {
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.McpAllowLuaExecution = false; });
        rig.Config.McpAllowLuaExecution = false;
        REQUIRE(reg.Dispatch("config.set", {{"key", "mcpAllowLuaExecution"}, {"value", "true"}},
                             AutomationCtx(/*confirmed*/ true))
                    .Ok);
        ConfigManager::ChooseConfigKeys(rig.Config, mcpKeys);    // the checkbox shows off
        CHECK_FALSE(ConfigManager::Load().McpAllowLuaExecution); // the running value
    }
    SaveUnrelatedChange(rig.Config);
    CHECK_FALSE(ConfigManager::LoadSaved().McpAllowLuaExecution);
    CHECK_FALSE(ConfigManager::Load().McpAllowLuaExecution);
    SaveUnrelatedChange(rig.Config); // and the command's value does not come back
    CHECK_FALSE(ConfigManager::LoadSaved().McpAllowLuaExecution);
}

TEST_CASE("a Preferences choice ends with the next whole save, and a later command replaces it") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.TrackerType = "Jira"; });
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());

    ConfigManager::ChooseConfigKeys(rig.Config, {"tracker_type"}); // Save & Sync
    rig.Config.TrackerType = "Plane";                              // then a pane switch, before that save
    SaveUnrelatedChange(rig.Config);
    CHECK(ConfigManager::Load().TrackerType == "Plane");

    const int running = rig.Config.McpPort;
    ConfigManager::ChooseConfigKeys(rig.Config, {"mcp_port"});
    REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8005"}}, AutomationCtx()).Ok);
    CHECK(ConfigManager::Load().McpPort == running);
    SaveUnrelatedChange(rig.Config);
    CHECK(ConfigManager::LoadSaved().McpPort == 8005);
}

TEST_CASE("config.set of a key with a Preferences choice not saved yet survives the save of that choice") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    SUBCASE("the first command for the key") {}
    SUBCASE("a key a command already left pending") {
        REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8001"}}, AutomationCtx()).Ok);
    }
    const int saved = ConfigManager::Load().McpPort;
    rig.Config.McpPort = 9000; // edited in Preferences; its debounced save is not queued yet
    ConfigManager::ChooseConfigKeys(rig.Config, {"mcp_port"});
    REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8005"}}, AutomationCtx()).Ok);
    CHECK(ConfigManager::Load().McpPort == saved); // the choice is not saved yet
    SaveUnrelatedChange(rig.Config);               // the debounced save, before the command's live apply runs
    CHECK(ConfigManager::LoadSaved().McpPort == 8005);
    CHECK(ConfigManager::Load().McpPort == 9000); // what the process now runs
}

TEST_CASE("the later of two commands over an unsaved Preferences choice survives the save of that choice") {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const int running = ConfigManager::Load().McpPort;
    rig.Config.McpPort = 9000; // edited in Preferences; its debounced save is not queued yet
    ConfigManager::ChooseConfigKeys(rig.Config, {"mcp_port"});
    REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8005"}}, AutomationCtx()).Ok);
    REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8010"}}, AutomationCtx()).Ok);
    CHECK(ConfigManager::Load().McpPort == running);
    SaveUnrelatedChange(rig.Config); // the debounced save
    CHECK(ConfigManager::LoadSaved().McpPort == 8010);
    CHECK(ConfigManager::Load().McpPort == 9000);
}

TEST_CASE("new credentials saved in Preferences for the current site never go to a site a command left pending") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) {
        cfg.TrackerType = "Jira";
        cfg.Domain = "old.atlassian.net";
    });
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "domain"}, {"value", "other.example.com"}},
                         AutomationCtx(/*confirmed*/ true))
                .Ok);

    rig.Config.ApiToken = "rotated-token"; // Save & Sync for the site Preferences shows
    ConfigManager::ChooseConfigKeys(rig.Config,
                                    {"domain", "email", "tracker_type", "plane_url", "plane_workspace_slug"});
    SaveUnrelatedChange(rig.Config);
    const TrackerConfig saved = ConfigManager::LoadSaved();
    CHECK(saved.Domain == "old.atlassian.net");
    CHECK(saved.ApiToken == "rotated-token");
}

TEST_CASE("a site chosen in Preferences reaches loads only with the credentials saved for it") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) {
        cfg.TrackerType = "Jira";
        cfg.Domain = "old.atlassian.net";
        cfg.ApiToken = "old-token";
    });
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    SUBCASE("no command waits for the restart") {}
    SUBCASE("a command left another site waiting for the restart") {
        REQUIRE(reg.Dispatch("config.set", {{"key", "domain"}, {"value", "other.example.com"}},
                             AutomationCtx(/*confirmed*/ true))
                    .Ok);
    }
    rig.Config.Domain = "new.atlassian.net"; // Save & Sync, its debounced save not written yet
    rig.Config.ApiToken = "new-token";
    ConfigManager::ChooseConfigKeys(rig.Config,
                                    {"domain", "email", "tracker_type", "plane_url", "plane_workspace_slug"});
    const TrackerConfig before = ConfigManager::Load();
    CHECK(before.Domain == "old.atlassian.net");
    CHECK(before.ApiToken == "old-token");
    // A command writing the chosen site itself, before that save, does not publish it early either, nor does a retry.
    for (int attempt = 0; attempt < 2; ++attempt) {
        CAPTURE(attempt);
        REQUIRE(reg.Dispatch("config.set", {{"key", "domain"}, {"value", "new.atlassian.net"}},
                             AutomationCtx(/*confirmed*/ true))
                    .Ok);
        CHECK(ConfigManager::Load().Domain == "old.atlassian.net");
    }
    SaveUnrelatedChange(rig.Config);
    const TrackerConfig after = ConfigManager::Load();
    CHECK(after.Domain == "new.atlassian.net");
    CHECK(after.ApiToken == "new-token");
}

TEST_CASE("a load during the save that settles a waiting site reads one side of that save") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) {
        cfg.TrackerType = "Jira";
        cfg.Domain = "old.atlassian.net";
        cfg.ApiToken = "old-token";
    });
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    REQUIRE(reg.Dispatch("config.set", {{"key", "domain"}, {"value", "other.example.com"}},
                         AutomationCtx(/*confirmed*/ true))
                .Ok);
    rig.Config.Domain = "new.atlassian.net"; // Save & Sync
    rig.Config.ApiToken = "new-token";
    ConfigManager::ChooseConfigKeys(rig.Config,
                                    {"domain", "email", "tracker_type", "plane_url", "plane_workspace_slug"});
    ConfigManager::InvalidateCache();

    // Stop the save inside its window: the new file written, the running site not retired yet.
    std::promise<void> inWindow;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<bool> hooked{false};
    smatchet::config_detail::SetSettleWindowWrittenHookForTest([&inWindow, &hooked, released] {
        if (!hooked.exchange(true)) { // the first window only
            inWindow.set_value();
            released.wait();
        }
    });
    struct HookReset {
        ~HookReset() { smatchet::config_detail::SetSettleWindowWrittenHookForTest(nullptr); }
    } hookReset;
    std::future<void> save = std::async(std::launch::async, [&rig] { SaveUnrelatedChange(rig.Config); });
    std::future<TrackerConfig> load;
    const bool reached = inWindow.get_future().wait_for(std::chrono::seconds(10)) == std::future_status::ready;
    if (reached) {
        load = std::async(std::launch::async, [] { return ConfigManager::Load(); });
        CHECK(load.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout); // waits for the save
    }
    release.set_value();
    save.get();
    REQUIRE(reached);
    const TrackerConfig read = load.get();
    CHECK(read.Domain == "new.atlassian.net");
    CHECK(read.ApiToken == "new-token");
    bool stillSettling = true;
    smatchet::config_detail::RunningValuesSeq(stillSettling);
    CHECK_FALSE(stillSettling);
}

TEST_CASE("config.set rejects a non-integer for an integer key, and a damaged int never resets the fields after it") {
    smatchet_tests::TestEnvGuard env;
    CommandRegistry reg;
    LiveConfigRig rig;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const CommandContext ctx = AutomationCtx();
    REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8123"}}, ctx).Ok);
    REQUIRE(reg.Dispatch("config.set", {{"key", "maxUserChanges"}, {"value", "77"}}, ctx).Ok);
    const int ttlBefore = ConfigManager::Load().LookupCacheTtlSec;

    for (const char* bad : {"abc", "3.5", "\"7\"", "true", "99999999999", "18446744073709551615"}) {
        const CommandResult r = reg.Dispatch("config.set", {{"key", "lookupCacheTtlSec"}, {"value", bad}}, ctx);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
    }
    const TrackerConfig unchanged = ConfigManager::LoadSaved();
    CHECK(unchanged.LookupCacheTtlSec == ttlBefore);
    CHECK(unchanged.McpPort == 8123);
    CHECK(unchanged.MaxUserChanges == 77);

    // A damaged file (hand-edited): one bad integer costs only itself, whatever its position in the table.
    ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["window_x"] = "abc"; });
    const TrackerConfig damaged = ConfigManager::LoadSaved();
    CHECK(damaged.McpPort == 8123);
    CHECK(damaged.MaxUserChanges == 77);
    CHECK(damaged.LookupCacheTtlSec == ttlBefore);
}

TEST_CASE("config.set refuses a non-boolean for a boolean key and keeps the text of a string key as typed") {
    smatchet_tests::TestEnvGuard env;
    CommandRegistry reg;
    LiveConfigRig rig;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const CommandContext ctx = AutomationCtx(/*confirmed*/ true); // readOnlyMode takes --yes
    REQUIRE(reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", "false"}}, ctx).Ok);

    for (const char* bad : {"yes", "42", "3.5", "\"maybe\"", "[]"}) {
        const CommandResult r = reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", bad}}, ctx);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
    }
    CHECK_FALSE(ConfigManager::Load().ReadOnlyMode); // the refused writes changed nothing

    // The spellings the vsync key takes work for the other boolean keys too.
    for (const char* on : {"on", "true", "1", "\"true\""}) {
        REQUIRE(reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", "false"}}, ctx).Ok);
        REQUIRE(reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", on}}, ctx).Ok);
        CHECK(ConfigManager::Load().ReadOnlyMode);
        CHECK(ConfigManager::LoadMergedConfigJson().at("read_only_mode").is_boolean());
    }

    // A string key takes the text as typed: 123 and true are not stored as a number and a boolean.
    for (const char* text : {"123", "true", "{\"a\":1}"}) {
        REQUIRE(reg.Dispatch("config.set", {{"key", "jqlQuery"}, {"value", text}}, ctx).Ok);
        REQUIRE(ConfigManager::LoadMergedConfigJson().at("jql").is_string());
        CHECK(ConfigManager::LoadMergedConfigJson().at("jql").get<std::string>() == text);
        CHECK(ConfigManager::Load().JqlQuery == text);
    }
}

TEST_CASE("config.set vsync takes the boolean spellings, stores a real boolean and applies it live") {
    // vsync has no normalisation of its own: it goes through the same boolean check as every boolean key.
    smatchet_tests::TestEnvGuard env;
    CommandRegistry reg;
    LiveConfigRig rig;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const CommandContext ctx = AutomationCtx();
    const bool before = smatchet::vsync::Enabled();

    for (const char* off : {"off", "false", "0", "\"false\"", "\"off\""}) {
        smatchet::vsync::SetEnabled(true);
        const CommandResult r = reg.Dispatch("config.set", {{"key", "vsync"}, {"value", off}}, ctx);
        REQUIRE(r.Ok);
        CHECK_FALSE(smatchet::vsync::Enabled()); // applied live
        CHECK(ConfigManager::LoadMergedConfigJson().at("vsync_enabled").is_boolean());
        CHECK_FALSE(ConfigManager::Load().VsyncEnabled);
    }
    for (const char* on : {"on", "true", "1", "\"true\""}) {
        smatchet::vsync::SetEnabled(false);
        REQUIRE(reg.Dispatch("config.set", {{"key", "vsync"}, {"value", on}}, ctx).Ok);
        CHECK(smatchet::vsync::Enabled());
        CHECK(ConfigManager::Load().VsyncEnabled);
    }
    for (const char* bad : {"maybe", "5", "3.5", "[]"}) {
        const CommandResult r = reg.Dispatch("config.set", {{"key", "vsync"}, {"value", bad}}, ctx);
        REQUIRE_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
        CHECK(r.Error.Message.find("must be a boolean") != std::string::npos);
    }
    smatchet::vsync::SetEnabled(before);
}

TEST_CASE("a hand-edited mistyped boolean, string or float costs only its own field, whatever its position") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::UpdateConfigJson([](nlohmann::json& j) {
        j["domain"] = "acme.atlassian.net";
        j["mcp_port"] = 8123;
    });
    const TrackerConfig defaults = TrackerConfig();
    ConfigManager::UpdateConfigJson([](nlohmann::json& j) {
        j["read_only_mode"] = "maybe"; // a string where a boolean belongs
        j["email"] = 7;                // a number where a string belongs
        j["show_log_window"] = nullptr;
    });

    const TrackerConfig loaded = ConfigManager::Load();

    CHECK(loaded.ReadOnlyMode == defaults.ReadOnlyMode);
    CHECK(loaded.Email == defaults.Email);
    CHECK(loaded.ShowLogWindow == defaults.ShowLogWindow);
    CHECK(loaded.Domain == "acme.atlassian.net"); // before the damaged keys in the table
    CHECK(loaded.McpPort == 8123);                // after them
}

TEST_CASE("config.set takes an integral float like the load does (60.0) and still refuses a fraction (3.5)") {
    smatchet_tests::TestEnvGuard env;
    CommandRegistry reg;
    LiveConfigRig rig;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());
    const CommandContext ctx = AutomationCtx();
    REQUIRE(reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "8123"}}, ctx).Ok);

    const CommandResult accepted = reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "60.0"}}, ctx);
    REQUIRE(accepted.Ok);
    CHECK(ConfigManager::LoadSaved().McpPort == 60);
    // Stored as the integer 60, not the float: the file stays in the shape the int table writes.
    CHECK(ConfigManager::LoadMergedConfigJson().at("mcp_port").is_number_integer());

    const CommandResult refused = reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "3.5"}}, ctx);
    REQUIRE_FALSE(refused.Ok);
    CHECK(refused.Error.Code == ErrorCode::ValidationError);
    CHECK(ConfigManager::LoadSaved().McpPort == 60); // the refused write changed nothing
}

TEST_CASE("a hand-edited integral float for an integer key still loads; a fractional or out-of-range one is ignored") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::UpdateConfigJson([](nlohmann::json& j) {
        j["mcp_port"] = 8123.0;      // integral float: accepted as 8123
        j["max_user_changes"] = 3.5; // fractional: keeps its default
        j["window_x"] = 1e30;        // far out of int range: keeps its default
        j["window_y"] = -250.0;      // negative integral float
    });
    const TrackerConfig defaults = TrackerConfig();
    const TrackerConfig loaded = ConfigManager::Load();
    CHECK(loaded.McpPort == 8123);
    CHECK(loaded.MaxUserChanges == defaults.MaxUserChanges);
    CHECK(loaded.WindowX == defaults.WindowX);
    CHECK(loaded.WindowY == -250);
}

TEST_CASE("fields.* — catalog listing/pagination, get lookup, refresh plumbing, icon resolution") {
    smatchet_tests::TestEnvGuard env; // fields.refresh_catalog reads ConfigManager::Load()
    FakeFields fields;
    CommandRegistry reg;
    smatchet::cmd::RegisterFieldsCommands(reg, fields);
    const CommandContext ctx = AutomationCtx();

    {
        // list_available projects id/name/type and honours the pagination window.
        const CommandResult r = reg.Dispatch("fields.list_available", {}, ctx);
        REQUIRE(r.Ok);
        REQUIRE((*r.Data)["items"].size() == 2);
        CHECK((*r.Data)["items"][0]["id"] == "priority");
        CHECK((*r.Data)["items"][0]["type"] == "priority");
        CHECK((*r.Data)["items"][1]["name"] == "Summary");

        const CommandResult paged = reg.Dispatch("fields.list_available", {{"limit", 1}, {"offset", 1}}, ctx);
        REQUIRE(paged.Ok);
        REQUIRE((*paged.Data)["items"].size() == 1);
        CHECK((*paged.Data)["items"][0]["id"] == "summary");
    }
    {
        // get resolves a known id; an unknown id is a NotFound failure, not an empty ok.
        const CommandResult hit = reg.Dispatch("fields.get", {{"id", "priority"}}, ctx);
        REQUIRE(hit.Ok);
        CHECK((*hit.Data)["name"] == "Priority");

        const CommandResult miss = reg.Dispatch("fields.get", {{"id", "ghost"}}, ctx);
        REQUIRE_FALSE(miss.Ok);
        CHECK(miss.Error.Code == ErrorCode::NotFound);
    }
    {
        // refresh_catalog forwards to the facet and reports ok + the live field count.
        fields.RefreshOk = true;
        const CommandResult r = reg.Dispatch("fields.refresh_catalog", {}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["ok"] == true);
        CHECK((*r.Data)["fieldCount"] == 2);
        CHECK(fields.RefreshCalls == 1);

        // A failed refresh surfaces the facet's catalog error string.
        fields.RefreshOk = false;
        fields.CatalogError = "backend unreachable";
        const CommandResult bad = reg.Dispatch("fields.refresh_catalog", {}, ctx);
        REQUIRE(bad.Ok); // the command succeeds; the failure rides in the payload
        CHECK((*bad.Data)["ok"] == false);
        CHECK((*bad.Data)["error"] == "backend unreachable");

        // A refresh dropped because the pane moved on records no catalog error; the payload still says why.
        fields.CatalogError.clear();
        const CommandResult dropped = reg.Dispatch("fields.refresh_catalog", {}, ctx);
        REQUIRE(dropped.Ok);
        CHECK((*dropped.Data)["ok"] == false);
        CHECK_FALSE((*dropped.Data)["error"].get<std::string>().empty());
    }
    {
        // icon_for passes the field+value pair through and echoes the resolved target.
        fields.IconFound = true;
        fields.IconTarget = "/icons/prio-high.png";
        const CommandResult r = reg.Dispatch("fields.icon_for", {{"field", "priority"}, {"value", "High"}}, ctx);
        REQUIRE(r.Ok);
        CHECK((*r.Data)["found"] == true);
        CHECK((*r.Data)["pathOrUrl"] == "/icons/prio-high.png");
        CHECK((*r.Data)["field"] == "priority");
        CHECK((*r.Data)["value"] == "High");
        CHECK(fields.LastIconFieldId == "priority");
        CHECK(fields.LastIconValue == "High");

        // A miss yields found=false with an empty path (never the stale target).
        fields.IconFound = false;
        const CommandResult miss = reg.Dispatch("fields.icon_for", {{"field", "summary"}, {"value", "x"}}, ctx);
        REQUIRE(miss.Ok);
        CHECK((*miss.Data)["found"] == false);
        CHECK((*miss.Data)["pathOrUrl"] == "");
    }
}

// ---------------------------------------------------------------------------
// What an MCP client or a Lua script may never do, whatever it passes as confirmation.
// ---------------------------------------------------------------------------

TEST_CASE("a local-user-only command never runs for an MCP client or a script" * doctest::test_suite("[high-risk]")) {
    CommandRegistry reg;
    int runs = 0;
    smatchet::cmd::Command c;
    c.Name = "test.local_only";
    c.Category = "test";
    c.Summary = "local only";
    c.Destructive = true;
    c.DryRunSupported = true;
    c.LocalUserOnly = true;
    c.Handler = [&runs](const nlohmann::json&, const CommandContext&) {
        ++runs;
        return CommandResult::Success(nlohmann::json::object());
    };
    reg.Register(std::move(c));

    const auto dispatch = [&reg](CommandSource source, bool confirmed, bool dryRun, bool localCommandLine) {
        CommandContext ctx;
        ctx.Source = source;
        ctx.ConfirmedDestructive = confirmed;
        ctx.DryRun = dryRun;
        ctx.FromLocalCommandLine = localCommandLine;
        return reg.Dispatch("test.local_only", nlohmann::json::object(), ctx);
    };

    for (const CommandSource remote : {CommandSource::Mcp, CommandSource::Lua}) {
        // Unconfirmed: the same answer every destructive command gives, so nothing is revealed early.
        CHECK(dispatch(remote, false, false, false).Error.Code == ErrorCode::ConfirmRequired);
        // Confirmed by the caller itself: refused, and the hint does not suggest a flag.
        const CommandResult refused = dispatch(remote, true, false, false);
        REQUIRE_FALSE(refused.Ok);
        CHECK(refused.Error.Code == ErrorCode::Forbidden);
        CHECK(refused.Error.Hint.find("--yes") == std::string::npos);
        // A dry run is refused too.
        CHECK(dispatch(remote, false, true, false).Error.Code == ErrorCode::Forbidden);
        CHECK(dispatch(remote, true, true, false).Error.Code == ErrorCode::Forbidden);
    }
    CHECK(runs == 0);

    // The person at this computer: the palette, the command line, the Unreal console, in-process code,
    // and the command line's own ephemeral instance (MCP on the wire).
    for (const CommandSource local :
         {CommandSource::Cli, CommandSource::Palette, CommandSource::Unreal, CommandSource::Internal}) {
        CHECK(dispatch(local, true, false, false).Ok);
    }
    CHECK(dispatch(CommandSource::Mcp, true, false, true).Ok);
    CHECK(runs == 5);
    // The confirm gate still applies to them.
    CHECK(dispatch(CommandSource::Cli, false, false, false).Error.Code == ErrorCode::ConfirmRequired);
    CHECK(dispatch(CommandSource::Mcp, false, false, true).Error.Code == ErrorCode::ConfirmRequired);
    CHECK(runs == 5);
}

TEST_CASE("config.set: an MCP client or a script cannot repoint the connection or widen its own reach" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;
    LiveConfigRig rig;
    CommandRegistry reg;
    smatchet::cmd::RegisterConfigCommands(reg, rig.Live());

    struct Change {
        const char* Key;
        const char* JsonKey;
        const char* Value;
    };
    // Each of these sends the saved credentials somewhere else, opens the app to more callers, drops the
    // guard that keeps automation read-only, or copies ticket content into the log.
    const Change refused[] = {{"domain", "domain", "evil.example.com"},
                              {"email", "email", "someone@example.com"},
                              {"trackerType", "tracker_type", "Plane"},
                              {"planeUrl", "plane_url", "https://evil.example.com"},
                              {"planeWorkspaceSlug", "plane_workspace_slug", "other"},
                              {"mcpEnabled", "mcp_enabled", "true"},
                              {"mcpPort", "mcp_port", "8123"},
                              {"mcpAllowRemote", "mcp_allow_remote", "true"},
                              {"mcpAllowLuaExecution", "mcp_allow_lua_execution", "on"},
                              {"readOnlyMode", "read_only_mode", "false"},
                              {"logTrackerHttpBodies", "log_tracker_http_bodies", "1"}};
    // The narrowing direction of the same keys, and ordinary settings, stay open.
    const Change allowed[] = {{"mcpEnabled", "mcp_enabled", "false"},
                              {"mcpAllowRemote", "mcp_allow_remote", "false"},
                              {"mcpAllowLuaExecution", "mcp_allow_lua_execution", "off"},
                              {"readOnlyMode", "read_only_mode", "true"},
                              {"logTrackerHttpBodies", "log_tracker_http_bodies", "0"},
                              {"showPerformance", "show_performance_window", "true"},
                              {"maxUserChanges", "max_user_changes", "42"}};

    for (const CommandSource remote : {CommandSource::Mcp, CommandSource::Lua}) {
        CommandContext ctx = AutomationCtx(/*confirmed*/ true); // its own confirmation, already attached
        ctx.Source = remote;
        for (const Change& change : refused) {
            CAPTURE(change.Key);
            const nlohmann::json before = FileValue(change.JsonKey);
            const CommandResult r = reg.Dispatch("config.set", {{"key", change.Key}, {"value", change.Value}}, ctx);
            REQUIRE_FALSE(r.Ok);
            CHECK(r.Error.Code == ErrorCode::Forbidden);
            CHECK(FileValue(change.JsonKey) == before); // nothing was written
            CommandContext dry = ctx;
            dry.DryRun = true;
            CHECK(reg.Dispatch("config.set", {{"key", change.Key}, {"value", change.Value}}, dry).Error.Code ==
                  ErrorCode::Forbidden);
        }
        for (const Change& change : allowed) {
            CAPTURE(change.Key);
            CHECK(reg.Dispatch("config.set", {{"key", change.Key}, {"value", change.Value}}, ctx).Ok);
        }
    }

    // The command line (confirmed where a key asks for it) and its own ephemeral instance still can.
    CommandContext cli = AutomationCtx(/*confirmed*/ true);
    CommandContext spawned = cli;
    spawned.Source = CommandSource::Mcp;
    spawned.FromLocalCommandLine = true;
    for (const Change& change : refused) {
        CAPTURE(change.Key);
        CHECK(reg.Dispatch("config.set", {{"key", change.Key}, {"value", change.Value}}, cli).Ok);
        CHECK(reg.Dispatch("config.set", {{"key", change.Key}, {"value", change.Value}}, spawned).Ok);
    }
}
