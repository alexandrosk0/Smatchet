// SmatchetProjectPicker::StartAllProjectsFetch runs the listing on a worker with a shared handle to the backend
// (ADR 0012). A live tracker swap while the tracker is still answering must leave the old backend usable until
// the listing returns. The worker's own share is checked before the swap; after it, only that the backend is
// still alive (the controller's list of retired backends holds it too). Linked into SmatchetCommandsTests: it
// needs the real (headless) AppController.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "GridContextDepsAdapter.h"
#include "ITrackerBackend.h"
#include "SmatchetProjectPicker.h"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

/// What the test watches from outside: the client itself may already be gone when it is asked.
struct Probe {
    std::promise<void> entered;
    std::promise<void> release;
    std::atomic<bool> destroyed{false};
    std::atomic<bool> aliveAfterSwap{false};
};

class SlowListBackend : public smatchet_tests::FakeTrackerClient {
  public:
    explicit SlowListBackend(std::shared_ptr<Probe> probe) : probe_(std::move(probe)) {}
    ~SlowListBackend() override { probe_->destroyed.store(true); }

    ProjectListResult ListProjectsTyped() override {
        const std::shared_ptr<Probe> probe = probe_; // outlives this object, should the swap free it
        probe->entered.set_value();
        probe->release.get_future().wait_for(std::chrono::seconds(30));
        if (probe->destroyed.load()) {
            return ProjectListResult::Ok({});
        }
        probe->aliveAfterSwap.store(true);
        return FakeTrackerClient::ListProjectsTyped();
    }

  private:
    std::shared_ptr<Probe> probe_;
};

bool WaitUntilDone(const SmatchetProjectPicker::State& state) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!state.fetchDone.load()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

} // namespace

TEST_CASE("SmatchetProjectPicker: a tracker swap during the listing leaves the old backend usable") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SmatchetProjectPicker::State state; // before the app: its worker writes here until ~AppController joins it
    AppController app;
    GridContextDepsAdapter adapter(app);

    const auto probe = std::make_shared<Probe>();
    auto slow = std::make_unique<SlowListBackend>(probe);
    RemoteProject project;
    project.key = "OLD";
    project.displayName = "Old tracker";
    slow->SetProjects({project});
    adapter.SetBackend(std::move(slow));

    const std::weak_ptr<ITrackerBackend> old = app.BackendShared();
    const long ownersBefore = old.use_count();

    SmatchetProjectPicker::StartAllProjectsFetch(state, app);
    const bool entered = probe->entered.get_future().wait_for(std::chrono::seconds(30)) == std::future_status::ready;
    REQUIRE(entered);
    CHECK(old.use_count() > ownersBefore); // the worker holds a share of its own
    adapter.SetBackend(std::make_unique<smatchet_tests::FakeTrackerClient>());
    probe->release.set_value();

    REQUIRE(WaitUntilDone(state));
    CHECK(probe->aliveAfterSwap.load());
    std::lock_guard<std::mutex> lk(state.fetchMutex);
    CHECK_FALSE(state.fetchFailed);
    // The pane kept its tracker key, so the list is still the one it asked for.
    REQUIRE(state.fetchedAll.Get().size() == 1u);
    CHECK(state.fetchedAll.Get().front().key == "OLD");
}
