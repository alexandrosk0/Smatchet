// Rows the app itself saves for a pane (a created issue, a Bulk Import prefetch) must show there although the pane's
// last sync did not list them (#2982, #2983), and a queued row is resolved with the options of its own tracker (#2979).
// Real headless AppController: the pane-scoped cache read and the pane map are what these cases pin.

#include <doctest/doctest.h>

#include "Config/CacheBackendKeyPure.h"
#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "ISyncCache.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "OfflineQueueService.h"
#include "StagedCopyLeases.h"
#include "Sync/TicketSyncService.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

const char* const kKey = "Jira@saved-issue.example";

/// Counts the keyed reads across threads.
class CountingClient : public smatchet_tests::FakeTrackerClient {
  public:
    std::function<void()> OnCreate; ///< runs while a create is out
    Result<std::string, TrackerError> CreateIssue(const nlohmann::json& fields) override {
        if (OnCreate) {
            OnCreate();
        }
        return FakeTrackerClient::CreateIssue(fields);
    }
    std::function<void()> OnListed; ///< runs on the sync's worker once it has the listing, before the app gets it
    std::vector<CachedTicket> FetchIssues(bool* outFullSyncCompleted, const TrackerConfig* configOverride,
                                          const ViewsStore* viewsOverride, std::string* outFetchError,
                                          std::string* outWarning, TrackerError* outFetchErrorStructured) override {
        std::vector<CachedTicket> listed = FakeTrackerClient::FetchIssues(
            outFullSyncCompleted, configOverride, viewsOverride, outFetchError, outWarning, outFetchErrorStructured);
        if (OnListed) {
            OnListed();
        }
        return listed;
    }
    std::shared_ptr<std::atomic<int>> Reads = std::make_shared<std::atomic<int>>(0);
    explicit CountingClient(const std::string& type = "Jira") : FakeTrackerClient(type) {
        SetBuildCreatePayloadResult(true, nlohmann::json::object());
    }
    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& cfg,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& views) override {
        Result<std::vector<CachedTicket>, TrackerError> result =
            FakeTrackerClient::FetchIssuesForKeys(cfg, issueKeys, views);
        ++*Reads;
        return result;
    }
};

CachedTicket Row(const std::string& id, const std::string& summary) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = summary;
    return t;
}

bool Shows(const GridLiveContext& pane, const std::string& id) {
    const std::shared_ptr<const std::vector<CachedTicket>> rows = pane.ActiveTicketsSnapshot();
    return rows && std::any_of(rows->begin(), rows->end(), [&id](const CachedTicket& t) { return t.id == id; });
}

template <typename Pred> bool WaitUntil(Pred done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

IssueDraft Draft() {
    IssueDraft draft;
    draft.ProjectKey = "PROJ";
    draft.IssueTypeId = "10001";
    draft.IssueTypeName = "Story";
    draft.FieldValues["summary"] = "X";
    return draft;
}

/// A controller with one focused pane whose last sync listed A-1 only, and a second pane on the same site.
struct Rig {
    smatchet_tests::OfflineQueueTestEnvGuard Env;
    AppController App;
    std::shared_ptr<CountingClient> Client = std::make_shared<CountingClient>();
    GridLiveContext* Pane = nullptr;
    GridLiveContext* Other = nullptr;

    Rig() {
        App.SetLegacyCacheImportEnabled(false);
        App.Initialize(":memory:", "Jira");
        REQUIRE(App.WaitForLocalCacheOpen(std::chrono::seconds(20)));
        Pane = Open("mine", Client);
        Other = Open("other", Client);
        App.SetFocusedPane("mine");
        const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(App).CacheShared();
        REQUIRE(cache);
        cache->SaveTickets(kKey, {Row("A-1", "one"), Row("B-1", "sibling")});
        GridContextDepsAdapter(App, *Pane).PublishOwnedTicketIds({"A-1"});
        GridContextDepsAdapter(App, *Other).PublishOwnedTicketIds({"B-1"});
        App.RefreshLocalData();
        REQUIRE(Shows(*Pane, "A-1"));
        REQUIRE_FALSE(Shows(*Pane, "B-1"));
    }

    GridLiveContext* Open(const std::string& id, const std::shared_ptr<CountingClient>& client) {
        GridLiveContext* const pane = App.EnsurePaneContextLive(id, "Jira");
        REQUIRE(pane != nullptr);
        (void)pane->InstallBackend(client, kKey);
        return pane;
    }
};

} // namespace

TEST_CASE("Create: the draft's staged files are leased from the submit on, not only once the worker runs") {
    Rig rig;
    const std::string id(32, 'a');
    IssueDraft draft = Draft();
    StagedAttachment file;
    file.StagedId = id;
    file.FileName = "a.png";
    draft.StagedAttachments.push_back(file);
    smatchet::staging::StagedCopyLeases& leases = GridContextDepsAdapter(rig.App).StagedLeases();
    const auto leased = [&leases] {
        std::set<std::string> out;
        leases.AddLeased(out);
        return out;
    };
    const std::set<std::string> theFile{id};

    SUBCASE("a sent create") {
        // A create with files is sent only from a pane on the site the settings name.
        (void)rig.Pane->InstallBackend(rig.Client, smatchet::cache_keys::ActiveJiraSiteCacheKey(ConfigManager::Load()));
        rig.Client->EnqueueCreateIssueSuccess("PROJ-9");
        // A deletion is running: the submit returns all the same, and the worker waits before it opens the files.
        std::unique_lock<std::mutex> deletion = leases.LockForDeletion();
        std::future<IssueCreateResult> create = rig.App.CreateIssueAsync(draft);
        CHECK(leased() == theFile);
        deletion.unlock();
        CHECK(create.get().Ok);
        CHECK(leased().empty()); // nothing may keep the copies of a created issue
    }
    SUBCASE("a refused create keeps them until its result is dropped") {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.ReadOnlyMode = true;
        ConfigManager::Save(cfg);
        {
            const IssueCreateResult refused = rig.App.CreateIssueAsync(draft).get();
            CHECK_FALSE(refused.Ok);
            CHECK(leased() == theFile);
        }
        CHECK(leased().empty());
    }
}

TEST_CASE("Saved issue: a created issue shows at once in the pane it was created from (#2982)") {
    Rig rig;
    rig.Client->EnqueueCreateIssueSuccess("PROJ-9");
    std::future<IssueCreateResult> create = rig.App.CreateIssueAsync(Draft());
    SUBCASE("the pane keeps the focus") {}
    SUBCASE("the focus moves while the create runs") { rig.App.SetFocusedPane("other"); }
    REQUIRE(create.get().Ok);
    CHECK(Shows(*rig.Pane, "PROJ-9"));
    CHECK_FALSE(Shows(*rig.Other, "PROJ-9"));
    // It belongs to the pane now: a later refresh keeps it, and still shows no sibling's row.
    rig.App.SetFocusedPane("mine");
    rig.App.RefreshLocalData();
    CHECK(Shows(*rig.Pane, "PROJ-9"));
    CHECK_FALSE(Shows(*rig.Pane, "B-1"));
}

// Such a pane has no recorded ids to add the issue to, and starts from what the other panes of its site hold (#3169).
TEST_CASE("Saved issue: a created issue shows in a pane that has not synced yet") {
    Rig rig;
    GridLiveContext* const fresh = rig.Open("fresh", rig.Client);
    rig.App.SetFocusedPane("fresh");
    rig.Client->EnqueueCreateIssueSuccess("PROJ-9");
    REQUIRE(rig.App.CreateIssueAsync(Draft()).get().Ok);
    CHECK(Shows(*fresh, "PROJ-9"));
    rig.App.RefreshLocalData();
    CHECK(Shows(*fresh, "PROJ-9"));
    CHECK_FALSE(Shows(*rig.Other, "PROJ-9"));
}

TEST_CASE("Saved issue: an offline create sent later shows in the pane that replayed it (#2982)") {
    Rig rig;
    rig.Client->EnqueueCreateIssueSuccess("PROJ-9");
    REQUIRE(rig.App.QueueCreateOffline(Draft()) > 0);
    REQUIRE(WaitUntil([&]() { return !rig.App.GetOfflineQueueSnapshot()->PendingCreates.empty(); }));
    rig.App.RetryOfflineQueuesNow();
    CHECK(WaitUntil([&]() {
        rig.App.TickOfflineCreates();
        return Shows(*rig.Pane, "PROJ-9");
    }));
    CHECK(rig.Client->CreateIssueCallCount() == 1u);
}

TEST_CASE("Saved issue: an offline create sent later gets the tracker's own fields without a sync (#3511)") {
    Rig rig;
    CachedTicket onTracker = Row("PROJ-9", "X");
    onTracker.fieldValues["status"] = "To Do";
    rig.Client->SetFetchIssuesForKeysResult(true, {onTracker});
    rig.Client->EnqueueCreateIssueSuccess("PROJ-9");
    REQUIRE(rig.App.QueueCreateOffline(Draft()) > 0);
    REQUIRE(WaitUntil([&]() { return !rig.App.GetOfflineQueueSnapshot()->PendingCreates.empty(); }));
    rig.App.RetryOfflineQueuesNow();
    CHECK(WaitUntil([&]() {
        rig.App.TickOfflineCreates();
        const std::shared_ptr<const std::vector<CachedTicket>> rows = rig.Pane->ActiveTicketsSnapshot();
        return rows && std::any_of(rows->begin(), rows->end(), [](const CachedTicket& t) {
                   return t.id == "PROJ-9" && t.GetFieldValue("status") == "To Do";
               });
    }));
    REQUIRE(WaitUntil([&]() { return !rig.App.IsBulkImportPrefetchInFlight("PROJ-9"); }));
    CHECK(rig.Client->Reads->load() == 1);
    CHECK_FALSE(Shows(*rig.Other, "PROJ-9"));
}

namespace {

/// A full sync of one pane that stops after the tracker has answered with A-1, until `Finish`.
struct HeldSync {
    Rig& Base;
    GridLiveContext& Pane;
    GridContextDepsAdapter Adapter;
    std::promise<void> Release;
    std::atomic<bool> Listed{false};
    bool Released = false;

    HeldSync(Rig& rig, GridLiveContext& pane) : Base(rig), Pane(pane), Adapter(rig.App, pane) {
        Base.Client->SetFetchIssuesResult({Row("A-1", "one")});
        const std::shared_future<void> released = Release.get_future().share();
        Base.Client->OnListed = [this, released]() {
            Listed.store(true);
            (void)released.wait_for(std::chrono::seconds(20));
        };
        Pane.ticketSync_ = std::make_unique<TicketSyncService>(Adapter);
        Start();
        REQUIRE(WaitUntil([this]() { return Listed.load(); }));
    }
    ~HeldSync() {
        Let();
        Pane.ticketSync_.reset(); // before the adapter it reads
    }
    HeldSync(const HeldSync&) = delete;
    HeldSync& operator=(const HeldSync&) = delete;

    void Start() {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "Jira";
        cfg.Domain = "saved-issue.example";
        const ViewsStore views;
        Base.App.SyncWithBackendMode(&cfg, &views, smatchet::sync::SyncMode::Full);
    }
    void Let() {
        if (!Released) {
            Released = true;
            Release.set_value();
        }
    }
    bool Finish() {
        Let();
        return WaitUntil([this]() {
            Base.App.mainThreadDispatcher.Drain();
            Base.App.TickStreamingApply();
            return !Base.App.IsSyncPendingOrActive();
        });
    }
};

} // namespace

TEST_CASE("Saved issue: a sync that listed the issues before a new one was sent keeps the new one") {
    Rig rig;
    GridLiveContext* pane = rig.Pane;
    bool queued = false;
    SUBCASE("a queued create") { queued = true; }
    SUBCASE("a queued create, in a pane that has not synced yet") {
        queued = true;
        pane = rig.Open("fresh", rig.Client);
        rig.App.SetFocusedPane("fresh");
    }
    SUBCASE("a direct create") {}
    CachedTicket onTracker = Row("PROJ-9", "X");
    onTracker.fieldValues["status"] = "To Do";
    rig.Client->SetFetchIssuesForKeysResult(true, {onTracker});
    rig.Client->EnqueueCreateIssueSuccess("PROJ-9");
    const auto showsStatus = [&]() {
        const std::shared_ptr<const std::vector<CachedTicket>> rows = pane->ActiveTicketsSnapshot();
        return rows && std::any_of(rows->begin(), rows->end(), [](const CachedTicket& t) {
                   return t.id == "PROJ-9" && t.GetFieldValue("status") == "To Do";
               });
    };

    HeldSync sync(rig, *pane);
    if (queued) {
        REQUIRE(rig.App.QueueCreateOffline(Draft()) > 0);
        REQUIRE(WaitUntil([&]() { return !rig.App.GetOfflineQueueSnapshot()->PendingCreates.empty(); }));
        rig.App.RetryOfflineQueuesNow();
    } else {
        REQUIRE(rig.App.CreateIssueAsync(Draft()).get().Ok);
    }
    REQUIRE(WaitUntil([&]() {
        rig.App.TickOfflineCreates();
        return showsStatus();
    }));

    REQUIRE(sync.Finish());
    CHECK(showsStatus());
    CHECK(Shows(*pane, "A-1"));
    rig.App.RefreshLocalData(); // it was recorded as this pane's too
    CHECK(showsStatus());
    CHECK_FALSE(Shows(*rig.Other, "PROJ-9"));

    // The next sync lists the view after the issue was created: not in the answer means not in the view.
    sync.Start();
    REQUIRE(sync.Finish());
    CHECK(Shows(*pane, "A-1"));
    CHECK_FALSE(Shows(*pane, "PROJ-9"));
}

// The issue is stored and noted, but not in the grid yet, when the sync replaces the pane's recorded ids.
TEST_CASE("Saved issue: a sync that ends while a new issue is being shown records it too") {
    Rig rig;
    GridContextDepsAdapter adapter(rig.App, *rig.Pane);
    adapter.CacheShared()->SaveTickets(kKey, {Row("PROJ-9", "X")});
    {
        std::lock_guard<std::mutex> lock(rig.Pane->activeTicketsMutex_);
        rig.Pane->addedDuringSync_.insert("PROJ-9");
    }
    adapter.PublishOwnedTicketIds({"A-1"});
    rig.App.RefreshLocalData();
    CHECK(Shows(*rig.Pane, "A-1"));
    CHECK(Shows(*rig.Pane, "PROJ-9"));

    adapter.ResetLocallyAddedIds(); // the next session
    adapter.PublishOwnedTicketIds({"A-1"});
    rig.App.RefreshLocalData();
    CHECK(Shows(*rig.Pane, "A-1"));
    CHECK_FALSE(Shows(*rig.Pane, "PROJ-9"));
}

TEST_CASE("Saved issue: an offline create stays shown with its draft fields when reading it back fails") {
    Rig rig;
    rig.Client->SetFetchIssuesForKeysError(TrackerErrorTransport("timeout"));
    rig.Client->EnqueueCreateIssueSuccess("PROJ-9");
    REQUIRE(rig.App.QueueCreateOffline(Draft()) > 0);
    REQUIRE(WaitUntil([&]() { return !rig.App.GetOfflineQueueSnapshot()->PendingCreates.empty(); }));
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(WaitUntil([&]() {
        rig.App.TickOfflineCreates();
        return rig.Client->Reads->load() > 0;
    }));
    REQUIRE(WaitUntil([&]() { return !rig.App.IsBulkImportPrefetchInFlight("PROJ-9"); }));
    REQUIRE(Shows(*rig.Pane, "PROJ-9"));
    const std::shared_ptr<const std::vector<CachedTicket>> rows = rig.Pane->ActiveTicketsSnapshot();
    for (const CachedTicket& t : *rows) {
        if (t.id == "PROJ-9") {
            CHECK(t.GetFieldValue("summary") == "X");
        }
    }
}

TEST_CASE("Saved issue: created issues are not read back for a pane that changed its tracker") {
    Rig rig;
    LatchedReplayBackend latched;
    latched.CacheKey = kKey;
    latched.PaneId = "mine";
    latched.Generation = rig.Pane->LatchBackend().Generation;
    const std::shared_ptr<CountingClient> second = std::make_shared<CountingClient>();
    (void)rig.Pane->InstallBackend(second, "Jira@second.example");
    GridContextDepsAdapter(rig.App, *rig.Pane).ShowCreatedIssues(latched, {"PROJ-9"});
    CHECK_FALSE(rig.App.IsBulkImportPrefetchInFlight("PROJ-9"));
    CHECK(rig.Client->Reads->load() == 0);
    CHECK(second->Reads->load() == 0);
}

TEST_CASE("Saved issue: an updated issue outside the view is not added to it (#2982)") {
    Rig rig;
    rig.Client->SetBuildUpdatePayloadResult(true, nlohmann::json{{"summary", "X"}});
    rig.Client->SetFetchIssuesForKeysResult(true, {Row("OUT-5", "X")});
    IssueDraft update = Draft();
    update.ExistingIssueKey = "OUT-5";
    REQUIRE(rig.App.CreateIssueAsync(update).get().Ok);
    CHECK(rig.Client->UpdateIssueFieldsCallCount() == 1u);
    REQUIRE(
        WaitUntil([&]() { return rig.Client->Reads->load() == 1 && !rig.App.IsBulkImportPrefetchInFlight("OUT-5"); }));
    rig.App.RefreshLocalData();
    CHECK(Shows(*rig.Pane, "A-1"));
    CHECK_FALSE(Shows(*rig.Pane, "OUT-5"));
}

TEST_CASE("Saved issue: a create that fails is queued with the account it was submitted with (#2882)") {
    Rig rig;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.LinearTeamId.clear();
    cfg.LinearApiKey = "first-workspace";
    ConfigManager::Save(cfg);
    const std::string key = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear");
    const std::string submittedWith = smatchet::cache_keys::QueuedAccountMark(cfg, key);
    REQUIRE_FALSE(submittedWith.empty());
    const std::shared_ptr<CountingClient> linear = std::make_shared<CountingClient>("Linear");
    (void)rig.Pane->InstallBackend(linear, key);
    TrackerError unsent = TrackerErrorTransport("no connection");
    unsent.RequestNotSent = true;
    linear->EnqueueCreateIssueFailure(unsent);
    linear->OnCreate = [cfg]() mutable { // the key is replaced while the request is out
        cfg.LinearApiKey = "second-workspace";
        ConfigManager::Save(cfg);
    };
    const IssueCreateResult result = rig.App.CreateOrQueueIssueAsync(Draft()).get();
    REQUIRE(result.QueuedOfflineId > 0);
    const std::vector<PendingCreate> rows = GridContextDepsAdapter(rig.App).CacheShared()->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Payload.find(submittedWith) != std::string::npos);
}

TEST_CASE("Saved issue: Bulk Import asks for a key outside the view once, not every frame (#2983)") {
    Rig rig;
    rig.Client->SetFetchIssuesForKeysResult(true, {Row("OUT-1", "outside the view")});
    std::string key = "OUT-1";
    SUBCASE("an issue the tracker has: its row arrives") {}
    SUBCASE("a key the tracker does not know") { key = "GONE-1"; }
    const std::vector<std::string> keys{key};

    rig.App.PrefetchIssueTicketsForKeys(keys);
    REQUIRE(WaitUntil([&]() { return !rig.App.IsBulkImportPrefetchInFlight(key); }));
    if (key == "OUT-1") {
        CHECK(WaitUntil([&]() { return Shows(*rig.Pane, key); }));
    }
    for (int frame = 0; frame < 50; ++frame) { // the window asks on every frame it is drawn
        rig.App.PrefetchIssueTicketsForKeys(keys);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(WaitUntil([&]() { return !rig.App.IsBulkImportPrefetchInFlight(key); }));
    CHECK(rig.Client->Reads->load() == 1);

    // A re-read after a write (a worklog on an issue outside the view) does not add the issue to the view.
    rig.Client->SetFetchIssuesForKeysResult(true, {Row("OUT-2", "outside the view"), Row("A-1", "reread")});
    rig.App.PrefetchIssueTicketsForKeys({"OUT-2", "A-1"}, true);
    CHECK(WaitUntil([&]() { // both rows are shown, or not, in one step
        const std::shared_ptr<const std::vector<CachedTicket>> rows = rig.Pane->ActiveTicketsSnapshot();
        return rows && std::any_of(rows->begin(), rows->end(), [](const CachedTicket& t) {
                   return t.id == "A-1" && t.GetFieldValue("summary") == "reread";
               });
    }));
    CHECK(rig.Client->Reads->load() == 2);
    CHECK_FALSE(Shows(*rig.Pane, "OUT-2"));

    // Asking for the newest values of a known row is another purpose, and always sends.
    rig.App.PrefetchIssueTicketsForKeys(keys, true);
    CHECK(WaitUntil([&]() { return rig.Client->Reads->load() == 3; }));
    REQUIRE(WaitUntil([&]() { return !rig.App.IsBulkImportPrefetchInFlight(key); }));
}

TEST_CASE("Saved issue: a re-read of a key without a row waits, and one of a known row always sends") {
    Rig rig;
    rig.Client->SetFetchIssuesForKeysResult(true, {Row("A-1", "one")});
    const auto reread = [&rig](const std::string& key) {
        rig.App.PrefetchIssueTicketsForKeys({key}, true);
        REQUIRE(WaitUntil([&]() { return !rig.App.IsBulkImportPrefetchInFlight(key); }));
        return rig.Client->Reads->load();
    };
    CHECK(reread("GONE-1") == 1); // deleted on the tracker
    CHECK(reread("GONE-1") == 1); // some callers ask on every frame
    CHECK(reread("A-1") == 2);
    CHECK(reread("A-1") == 3);
}

TEST_CASE("Saved issue: a queued row's options come from an open pane on its own site (#2979)") {
    Rig rig;
    const std::shared_ptr<CountingClient> second = std::make_shared<CountingClient>();
    (void)rig.Other->InstallBackend(second, "Jira@second.example");
    TrackerField field;
    field.Id = "priority";
    {
        std::lock_guard<std::mutex> lock(rig.Other->fieldCatalog.availableFieldsMutex_);
        rig.Other->fieldCatalog.AvailableFields = std::make_shared<const std::vector<TrackerField>>(1u, field);
    }
    const GridContextDepsAdapter adapter(rig.App); // follows the focus, which is on the first site
    const QueuedRowTracker found = adapter.TrackerForQueuedRow("Jira@second.example");
    REQUIRE(found.Fields);
    REQUIRE(found.Fields->size() == 1u);
    CHECK(found.Fields->front().Id == "priority");
    CHECK(found.Mutations.get() == second->Mutations());

    const QueuedRowTracker own = adapter.TrackerForQueuedRow(kKey);
    REQUIRE(own.Fields);
    CHECK(own.Fields->empty());
    CHECK_FALSE(adapter.TrackerForQueuedRow("Jira@closed.example").Fields);
    CHECK_FALSE(adapter.TrackerForQueuedRow(std::string()).Fields);
}

TEST_CASE("offline queue rows: a panel action runs on a worker and reports on the UI thread (#2984)") {
    Rig rig;
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(rig.App).CacheShared();
    OfflineRowActionRequest request;
    for (int i = 0; i < 2; ++i) {
        cache->ArchivePendingCreate(cache->EnqueuePendingCreate(kKey, "{}"), "test", "refused");
    }
    for (const DeadPendingCreate& dead : cache->LoadDeadPendingCreates()) {
        request.DeleteDeadCreates.push_back(dead.DeadId);
    }
    request.DeleteDeadCreates.push_back(9001);
    int calls = 0;
    OfflineRowActionResult result;
    std::thread::id reportedOn;
    rig.App.RunOfflineRowActionAsync(std::move(request), [&](const OfflineRowActionResult& done) {
        ++calls;
        result = done;
        reportedOn = std::this_thread::get_id();
    });
    CHECK(calls == 0); // the caller went on; the answer comes with a later frame
    REQUIRE(WaitUntil([&]() {
        rig.App.DrainMainThreadOnce();
        return calls != 0;
    }));
    CHECK(calls == 1);
    CHECK(result.Done == 2);
    CHECK(result.Failed == 1);
    CHECK(reportedOn == std::this_thread::get_id());
    CHECK(cache->LoadDeadPendingCreates().empty());
}

TEST_CASE("offline queue rows: a panel action that cannot start answers at once that every row failed (#2984)") {
    AppController app; // no queue yet
    OfflineRowActionRequest request;
    request.DeleteDeadCreates = {1, 2, 3};
    int calls = 0;
    app.RunOfflineRowActionAsync(std::move(request), [&](const OfflineRowActionResult& done) {
        ++calls;
        CHECK(done.Done == 0);
        CHECK(done.Failed == 3);
    });
    CHECK(calls == 1);
}

namespace {

/// Queues an edit of A-1's summary and marks it conflicted.
std::int64_t QueueConflict(Rig& rig, const std::shared_ptr<ISyncCache>& cache) {
    std::string err;
    const std::int64_t id =
        rig.App.QueueFieldEditOffline("A-1", "summary", R"({"summary":"mine"})", err, std::string());
    REQUIRE(err.empty());
    REQUIRE(id > 0);
    cache->MarkFieldEditConflict(id, R"({"kind":"scalar","mine":"mine","theirs":"theirs"})");
    return id;
}

FieldEditResolution UseMine(std::int64_t id) {
    FieldEditResolution mine;
    mine.Id = id;
    mine.Kind = "scalar_mine";
    return mine;
}

} // namespace

TEST_CASE("offline queue rows: a conflict is resolved on a worker and answered on the UI thread (#2984)") {
    Rig rig;
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(rig.App).CacheShared();
    const std::int64_t id = QueueConflict(rig, cache);
    const auto resolve = [&](std::int64_t row) {
        int calls = 0;
        bool requeued = false;
        std::thread::id answeredOn;
        rig.App.ResolveFieldEditConflictAsync(UseMine(row), [&](bool ok) {
            ++calls;
            requeued = ok;
            answeredOn = std::this_thread::get_id();
        });
        CHECK(calls == 0); // the caller went on
        REQUIRE(WaitUntil([&]() {
            rig.App.DrainMainThreadOnce();
            return calls != 0;
        }));
        CHECK(calls == 1);
        CHECK(answeredOn == std::this_thread::get_id());
        return requeued;
    };
    CHECK_FALSE(resolve(id + 9000)); // a row that is not there is not resolved
    REQUIRE(cache->LoadPendingFieldEdits().size() == 1u);
    CHECK(cache->LoadPendingFieldEdits().front().HasMergeConflict);
    CHECK(resolve(id));
    CHECK_FALSE(cache->LoadPendingFieldEdits().front().HasMergeConflict);

    AppController closed; // no queue yet: answered in the call
    int calls = 0;
    closed.ResolveFieldEditConflictAsync(UseMine(id), [&](bool ok) {
        ++calls;
        CHECK_FALSE(ok);
    });
    CHECK(calls == 1);
}
