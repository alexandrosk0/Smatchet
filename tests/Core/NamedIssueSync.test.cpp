// The sync of a view that names its issues (Tracker/NamedIssueView.h): the pane ends with exactly those issues however
// the read ends, the ids it recorded for the view before survive a failed read, and nothing else in the cache changes.
// Each case starts in a pane that shows an ordinary view, with a row of another pane in the shared cache.

#include "../support/FakeTicketSyncDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/TestEnvGuard.h"

#include "Config/CacheBackendKeyPure.h"
#include "NamedIssueView.h"
#include "Sync/ChangeMonitorRosterProbe.h"
#include "TicketSyncService.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace named_view = smatchet::named_view;
using named_view::NamedIssueRead;
using smatchet_tests::FakeTicketSyncDeps;
using smatchet_tests::FakeTrackerClient;

namespace {

using Ids = std::vector<std::string>;
using ReadResult = Result<NamedIssueRead, TrackerError>;

const char* const kPlace = "github.com/o/r";

CachedTicket Row(const std::string& id, const std::string& summary) {
    CachedTicket row;
    row.id = id;
    row.fieldValues["summary"] = summary;
    row.fieldValues["parent"] = "o/r#99"; // a parent and children to walk to
    return row;
}

/// A GitHub client that answers a named view from a script, as the real one does.
class NamedClient : public FakeTrackerClient {
  public:
    NamedClient() : FakeTrackerClient("github") {}
    std::function<ReadResult()> Answer;
    int Walks = 0;
    std::atomic<int> Reads{0};

    TrackerIssueFetchSummary FetchIssuesStreamed(const BatchCallback& onBatch, const CancelCallback& /*shouldCancel*/,
                                                 const TrackerConfig* cfg, const ViewsStore* /*views*/) override {
        ++Reads;
        TrackerIssueFetchSummary summary;
        const named_view::NamedView view = named_view::ReadNamedView("GitHub", cfg->JqlQuery);
        const TrackerError refused = named_view::CheckNamedView(view, kPlace);
        named_view::PublishNamedIssues(view.Keys, refused.IsOk() ? Answer() : ReadResult::Err(refused), onBatch,
                                       summary);
        return summary;
    }
    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& cfg, const Ids& keys,
                                                                       const ViewsStore& views) override {
        ++Walks;
        return FakeTrackerClient::FetchIssuesForKeys(cfg, keys, views);
    }
    Result<std::vector<CachedTicket>, TrackerError> FetchChildrenOfKeys(const TrackerConfig& cfg, const Ids& keys,
                                                                        const ViewsStore& views) override {
        ++Walks;
        return FakeTrackerClient::FetchChildrenOfKeys(cfg, keys, views);
    }
    Result<Ids, TrackerError> FetchIssueKeysForView(const TrackerConfig& /*cfg*/,
                                                    const ViewsStore& /*views*/) override {
        TrackerError none = TrackerErrorInvalidRequest("The view names its issues.");
        none.RequestNotSent = true;
        return Result<Ids, TrackerError>::Err(none);
    }
};

struct Rig {
    smatchet_tests::TestEnvGuard Env;
    FakeTicketSyncDeps Deps;
    NamedClient* Client = nullptr;
    TrackerConfig Cfg;
    ViewsStore Views;
    TicketSyncService Sync{Deps};

    Rig() {
        std::unique_ptr<NamedClient> client(new NamedClient());
        Client = client.get();
        Deps.SetBackend(std::move(client));
        Deps.ReadsSoFar = [this] { return Client->Reads.load(); };
        Cfg.TrackerType = "GitHub";
        Cfg.JqlQuery = named_view::BuildNamedQuery("GitHub", {"o/r#1", "o/r#2", "o/r#3"}, kPlace);
        Deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(Cfg);
        // The ordinary view this pane showed, one of whose issues is also named, and a row of another pane.
        Show({Row("o/r#50", "old view"), Row("o/r#3", "saved 3"), Row("o/r#1", "saved 1")});
        Deps.CacheImpl->SaveTicket(Deps.CacheBackendKeyImpl, Row("o/r#77", "another pane"));
        Deps.OwnedIds = {"o/r#50"};
    }
    void Show(const std::vector<CachedTicket>& rows) {
        Deps.ActiveTicketsImpl = rows;
        for (const CachedTicket& row : rows) {
            Deps.CacheImpl->SaveTicket(Deps.CacheBackendKeyImpl, row);
        }
    }
    void Run(smatchet::sync::SyncMode mode = smatchet::sync::SyncMode::Delta) {
        Sync.SyncWithBackend(&Cfg, &Views, mode);
        for (int i = 0; i < 2000 && Sync.HasPendingWork(); ++i) {
            Sync.TickStreamingApply();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE_FALSE(Sync.HasPendingWork());
        // Whatever happened: no cached row is gone, and no sync claimed to know the whole tracker.
        CHECK(Deps.CacheImpl->DeleteTicketsCallCount() == 0);
        CachedTicket row;
        CHECK(Deps.CacheImpl->TryGetTicket(Deps.CacheBackendKeyImpl, "o/r#77", row));
        CHECK(Deps.CacheImpl->TryGetTicket(Deps.CacheBackendKeyImpl, "o/r#50", row));
        CHECK(Deps.ViewListedPublishes == 0);
        CHECK(Deps.ViewListingCompletions.empty());
        CHECK(Client->Walks == 0);
        CHECK(Sync.LastSessionStats().Mode == "full");
        CHECK(Sync.LastSessionStats().FallbackReason.empty()); // full from the start, never a delta that gave up
    }
    Ids Shown() const {
        Ids ids;
        for (const CachedTicket& row : Deps.ActiveTicketsImpl) {
            ids.push_back(row.id);
        }
        return ids;
    }
    std::string Summary(const std::string& id) const {
        for (const CachedTicket& row : Deps.ActiveTicketsImpl) {
            if (row.id == id) {
                return row.GetFieldValue("summary");
            }
        }
        return std::string();
    }
};

ReadResult Answered(const Ids& ids, const Ids& unanswered = Ids()) {
    NamedIssueRead read;
    for (const std::string& id : ids) {
        read.Rows.push_back(Row(id, "new " + id));
    }
    read.Unanswered = unanswered;
    return ReadResult::Ok(std::move(read));
}

} // namespace

TEST_CASE("Named sync: every issue came back") {
    Rig rig;
    rig.Client->Answer = [] { return Answered({"o/r#3", "o/r#1", "o/r#2"}); };
    rig.Run();
    CHECK(rig.Shown() == Ids({"o/r#1", "o/r#2", "o/r#3"})); // the order of the query
    CHECK(rig.Summary("o/r#1") == "new o/r#1");
    CHECK(rig.Deps.OwnedIds == Ids({"o/r#1", "o/r#2", "o/r#3"}));
    REQUIRE(rig.Deps.AskedViews.size() == 1); // the pane knows the view before anything is read for it
    CHECK(rig.Deps.AskedViews[0].Jql == rig.Cfg.JqlQuery);
    CHECK(rig.Deps.AskedViews[0].ReadsBefore == 0);
    REQUIRE(rig.Deps.NamedAnswers.size() == 1);
    CHECK(rig.Deps.NamedAnswers[0].Absent.empty());
    CHECK(rig.Sync.LastSessionStats().Completed);
    CHECK(rig.Sync.LastSessionStats().BodiesFetched == 3);
    CHECK(rig.Deps.LastTrackerTicketSyncWarning.empty());
}

TEST_CASE("Named sync: an issue the tracker does not have leaves the pane") {
    Rig rig;
    rig.Client->Answer = [] { return Answered({"o/r#1", "o/r#2"}); };
    rig.Run();
    CHECK(rig.Shown() == Ids({"o/r#1", "o/r#2"}));
    CHECK(rig.Deps.OwnedIds == Ids({"o/r#1", "o/r#2"}));
    CHECK(rig.Sync.LastSessionStats().Completed);
    CHECK(rig.Sync.LastSessionStats().BodiesFetched == 2);
}

TEST_CASE("Named sync: an issue without an answer keeps its saved row") {
    Rig rig;
    rig.Client->Answer = [] { return Answered({"o/r#2"}, {"O/r#3"}); };
    rig.Run();
    CHECK(rig.Shown() == Ids({"o/r#2", "o/r#3"})); // #1 was answered as missing
    CHECK(rig.Summary("o/r#3") == "saved 3");
    CHECK(rig.Deps.OwnedIds == Ids({"o/r#2", "o/r#3"}));
    REQUIRE(rig.Deps.NamedAnswers.size() == 1); // the pane is told of the missing issue, not of the unanswered one
    CHECK(rig.Deps.NamedAnswers[0].Absent == Ids({"o/r#1"}));
    CHECK(rig.Deps.NamedAnswers[0].Jql == rig.Cfg.JqlQuery);
    CHECK_FALSE(rig.Sync.LastSessionStats().Completed);
    CHECK(rig.Deps.LastTrackerTicketSyncWarning.find("1 of 3") != std::string::npos);
}

TEST_CASE("Named sync: no issue at all is no answer, however often it comes") {
    Rig rig;
    rig.Client->Answer = [] { return Answered({}); };
    for (int round = 0; round < 3; ++round) {
        rig.Deps.ClockOffsetSec += 120;
        rig.Run(smatchet::sync::SyncMode::Full);
        CHECK(rig.Shown() == Ids({"o/r#1", "o/r#3"}));
        CHECK(rig.Deps.OwnedIds == Ids({"o/r#50"}));
        CHECK(rig.Deps.NamedAnswers.empty());
        CHECK_FALSE(rig.Sync.LastSessionStats().Completed);
        CHECK_FALSE(rig.Deps.LastTrackerTicketSyncWarning.empty());
    }
}

TEST_CASE("Named sync: a failed read leaves the saved issues of this view and no row of the view before") {
    Rig rig;
    SUBCASE("no network") {
        rig.Client->Answer = [] { return ReadResult::Err(TrackerErrorTransport("no network")); };
        rig.Run();
        CHECK(rig.Sync.LastSessionStats().ErrorKind == TrackerErrorKind::Transport);
    }
    SUBCASE("an answer that cannot be read") {
        rig.Client->Answer = [] { return ReadResult::Err(TrackerErrorParse("another issue came back")); };
        rig.Run();
        CHECK(rig.Sync.LastSessionStats().ErrorKind == TrackerErrorKind::Parse);
    }
    SUBCASE("the tracker refuses the request") {
        rig.Client->Answer = [] { return ReadResult::Err(TrackerErrorInvalidRequest("HTTP 422", 422)); };
        rig.Run();
    }
    SUBCASE("the read throws") {
        rig.Client->Answer = []() -> ReadResult { throw std::runtime_error("broken"); };
        // The statistics have no mode then, so this case does not use Run.
        rig.Sync.SyncWithBackend(&rig.Cfg, &rig.Views);
        for (int i = 0; i < 2000 && rig.Sync.HasPendingWork(); ++i) {
            rig.Sync.TickStreamingApply();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE_FALSE(rig.Sync.HasPendingWork());
    }
    CHECK(rig.Shown() == Ids({"o/r#1", "o/r#3"}));
    CHECK(rig.Summary("o/r#1") == "saved 1");
    CHECK(rig.Deps.OwnedIds == Ids({"o/r#50"})); // what the pane falls back on after a switch back
    CHECK_FALSE(rig.Sync.LastSessionStats().Completed);
    CHECK_FALSE(rig.Sync.LastSessionStats().Error.empty());
}

TEST_CASE("Named sync: a view of another place or with a changed query shows nothing") {
    Rig rig;
    int asked = 0;
    rig.Client->Answer = [&asked] {
        ++asked;
        return Answered({"o/r#1"});
    };
    SUBCASE("another place") {
        rig.Cfg.JqlQuery = named_view::BuildNamedQuery("GitHub", {"o/r#1"}, "git.acme.com/o/r");
    }
    bool reachesClient = true;
    SUBCASE("a changed query") {
        rig.Cfg.JqlQuery += " OR status = Open";
        reachesClient = false; // the sync itself refuses it, whatever the client would do
    }
    rig.Run();
    CHECK(rig.Client->Reads == (reachesClient ? 1 : 0));
    CHECK(asked == 0);
    CHECK(rig.Shown().empty());
    CHECK(rig.Deps.OwnedIds == Ids({"o/r#50"}));
    CHECK_FALSE(rig.Sync.LastSessionStats().Completed);
    CHECK(rig.Sync.LastSessionStats().Error.find("Nothing was sent") != std::string::npos);
}

TEST_CASE("Named sync: the monitor takes no list for an answer") {
    // The client has no list of keys to give for such a view: nothing can leave it.
    Rig rig;
    CHECK(smatchet::sync::ComputeMembershipRemovals(*rig.Client, rig.Cfg, rig.Views, {"o/r#1"}, "main").empty());
}

TEST_CASE("Named sync: the answer wins over a cached copy that looks newer") {
    // Another workspace can have an issue with the same key, and its copy says nothing about this one.
    Rig rig;
    rig.Client->SetRosterSupported(true);
    CachedTicket cached = Row("o/r#1", "saved 1");
    cached.fieldValues["updated"] = "2026-12-20T10:00:00Z";
    rig.Show({cached});
    rig.Client->Answer = [] {
        NamedIssueRead read;
        read.Rows = {Row("o/r#1", "new 1")};
        read.Rows.front().fieldValues["updated"] = "2026-12-01T10:00:00Z";
        return ReadResult::Ok(std::move(read));
    };
    rig.Run();
    CHECK(rig.Summary("o/r#1") == "new 1");
    CachedTicket stored;
    REQUIRE(rig.Deps.CacheImpl->TryGetTicket(rig.Deps.CacheBackendKeyImpl, "o/r#1", stored));
    CHECK(stored.GetFieldValue("summary") == "new 1");
}

TEST_CASE("Named sync: an ordinary view asked for meanwhile keeps its own mode") {
    Rig rig;
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    std::atomic<bool> reading{false};
    rig.Client->Answer = [&reading, released] {
        reading.store(true);
        released.wait();
        return Answered({"o/r#1"});
    };
    rig.Sync.SyncWithBackend(&rig.Cfg, &rig.Views, smatchet::sync::SyncMode::Delta);
    for (int i = 0; i < 5000 && !reading.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    rig.Cfg.JqlQuery = "status = Open";
    rig.Sync.SyncWithBackend(&rig.Cfg, &rig.Views, smatchet::sync::SyncMode::Delta);
    // The pane is told at once, although this sync waits for the running one to end.
    const std::size_t asked = rig.Deps.AskedViews.size();
    const std::string lastAsked = rig.Deps.AskedViews.empty() ? std::string() : rig.Deps.AskedViews.back().Jql;
    release.set_value();
    for (int i = 0; i < 5000 && rig.Sync.HasPendingWork(); ++i) {
        rig.Sync.TickStreamingApply();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(reading.load());
    CHECK(asked == 2);
    CHECK(lastAsked == "status = Open");
    CHECK(rig.Deps.NamedAnswers.empty()); // the answer of a view that is no longer asked for
    REQUIRE_FALSE(rig.Sync.HasPendingWork());
    // This client has no list of keys for a delta sync, so a delta gives a reason for reading everything.
    CHECK_FALSE(rig.Sync.LastSessionStats().FallbackReason.empty());
}
