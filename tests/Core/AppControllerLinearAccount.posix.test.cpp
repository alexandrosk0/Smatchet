// A Linear pane's first sync with a key nobody identified yet, through the real AppController: its panes ask once
// between them, the answer reaches the settings, and a pane keeps the cached rows it shows while Linear cannot be
// asked. Linked into SmatchetCommandsTests: only that binary has the real (headless) AppController.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "ISyncCache.h"
#include "ITrackerBackendFactory.h"
#include "LinearAccount.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace {

/// What every client of one test shares: how often Linear was asked, and the answer, held until it is let go.
struct Question {
    std::atomic<int> Asked{0};
    std::promise<TrackerReachabilityProbeResult> Reply;
    std::shared_future<TrackerReachabilityProbeResult> Answer{Reply.get_future().share()};
};

class AskedLinear : public smatchet_tests::FakeTrackerClient {
  public:
    explicit AskedLinear(std::shared_ptr<Question> question)
        : FakeTrackerClient("Linear"), question_(std::move(question)) {}

    TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& /*cfg*/) override {
        ++question_->Asked;
        if (question_->Answer.wait_for(std::chrono::seconds(20)) != std::future_status::ready) {
            return TrackerReachabilityProbeResult(); // a failed test must not hang on it
        }
        return question_->Answer.get();
    }

  private:
    std::shared_ptr<Question> question_;
};

class AskedLinearFactory : public ITrackerBackendFactory {
  public:
    explicit AskedLinearFactory(std::shared_ptr<Question> question) : question_(std::move(question)) {}
    std::unique_ptr<ITrackerBackend> Create(const std::string& /*trackerType*/, const TrackerConfig& /*cfg*/) override {
        return std::make_unique<AskedLinear>(question_);
    }

  private:
    std::shared_ptr<Question> question_;
};

TrackerConfig SavedLinearSettings() {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key";
    ConfigManager::Save(cfg);
    return ConfigManager::Load();
}

/// Runs frames until `done`, for at most 20 s.
bool FramesUntil(AppController& app, const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
        if (std::chrono::steady_clock::now() >= end) {
            return false;
        }
        app.mainThreadDispatcher.Drain();
        app.TickAllContexts();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

std::size_t RowCount(GridLiveContext& ctx) {
    std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
    return ctx.ActiveTickets.size();
}

/// Starts `app` on an in-memory cache that holds one row of the configured Linear team.
void StartWithOneCachedRow(AppController& app, const TrackerConfig& cfg, const std::shared_ptr<Question>& question) {
    app.SetBackendFactory(std::make_unique<AskedLinearFactory>(question));
    app.SetLegacyCacheImportEnabled(false);
    app.Initialize(":memory:", "Linear");
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CachedTicket row;
    row.id = "ENG-1";
    row.fieldValues["summary"] = "cached";
    GridContextDepsAdapter deps(app);
    deps.CacheShared()->SaveTicket(smatchet::cache_keys::TrackerCacheBackendKey(cfg), row);
}

} // namespace

TEST_CASE("Linear account: a new pane keeps its cached rows when Linear cannot be asked whose key it is") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig cfg = SavedLinearSettings();
    const auto question = std::make_shared<Question>();
    AppController app;
    StartWithOneCachedRow(app, cfg, question);
    GridLiveContext* const pane = app.EnsurePaneContextLive("second", "Linear");
    REQUIRE(pane != nullptr);
    app.EnsurePaneLiveSyncStarted("second", cfg, "");

    // The saved row is on screen while the question is still open.
    CHECK(FramesUntil(app, [&]() { return question->Asked.load() > 0 && RowCount(*pane) == 1u; }));
    CHECK(std::atomic_load(&pane->Backend) == nullptr);

    TrackerReachabilityProbeResult offline;
    offline.Kind = TrackerReachabilityProbeKind::TransportDown;
    question->Reply.set_value(offline);
    // The pane gets its client after the question; that must not take the row away.
    REQUIRE(FramesUntil(app, [&]() { return std::atomic_load(&pane->Backend) != nullptr; }));
    CHECK(RowCount(*pane) == 1u);
    CHECK(ConfigManager::Load().LinearAccounts.empty());
}

TEST_CASE("Linear account: two panes ask once between them, and the answer is in the settings") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig cfg = SavedLinearSettings();
    const auto question = std::make_shared<Question>();
    AppController app;
    StartWithOneCachedRow(app, cfg, question);
    GridLiveContext* const first = app.EnsurePaneContextLive("first", "Linear");
    GridLiveContext* const second = app.EnsurePaneContextLive("second", "Linear");
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    app.EnsurePaneLiveSyncStarted("first", cfg, "");
    app.EnsurePaneLiveSyncStarted("second", cfg, "");
    CHECK(FramesUntil(app, [&]() { return question->Asked.load() > 0; }));

    TrackerReachabilityProbeResult named;
    named.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
    named.Account.WorkspaceId = "org-1";
    named.Account.UserId = "user-1";
    question->Reply.set_value(named);
    REQUIRE(FramesUntil(app, [&]() {
        return std::atomic_load(&first->Backend) != nullptr && std::atomic_load(&second->Backend) != nullptr;
    }));

    CHECK(question->Asked.load() == 1);
    const TrackerConfig saved = ConfigManager::Load();
    REQUIRE(saved.LinearAccounts.size() == 1u);
    CHECK(saved.LinearAccounts.front().KeyHash == smatchet::linear_account::KeyHashOf("key"));
    CHECK(saved.LinearAccounts.front().IsIdentified());
}

TEST_CASE("Linear account: rows of the first team go when the pane's first client is for another site") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig cfg = SavedLinearSettings();
    const auto question = std::make_shared<Question>();
    AppController app;
    StartWithOneCachedRow(app, cfg, question);
    GridLiveContext* const pane = app.EnsurePaneContextLive("second", "Linear");
    REQUIRE(pane != nullptr);
    app.EnsurePaneLiveSyncStarted("second", cfg, "");
    REQUIRE(FramesUntil(app, [&]() { return question->Asked.load() > 0 && RowCount(*pane) == 1u; }));

    TrackerConfig other = cfg;
    other.LinearTeamKey = "OPS";
    app.SyncPaneWithBackend("second", &other, nullptr);
    TrackerReachabilityProbeResult offline;
    offline.Kind = TrackerReachabilityProbeKind::TransportDown;
    question->Reply.set_value(offline);
    REQUIRE(FramesUntil(app, [&]() { return std::atomic_load(&pane->Backend) != nullptr; }));
    CHECK(RowCount(*pane) == 0u);
    CHECK(pane->CacheBackendKeyCopy() == smatchet::cache_keys::TrackerCacheBackendKey(other));
}
