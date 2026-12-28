// A field-catalog refresh started for a worker fills the pane it was started in, wherever focus is by the time the
// worker runs. Linked into SmatchetCommandsTests: it needs the real (headless) AppController, which only the
// posix-core-check archive provides.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Commands/IAppThreading.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridContextFieldCatalogOps.h"
#include "GridLiveContext.h"
#include "Tracker/TrackerFieldSchema.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

TrackerFieldCatalogResult OneFieldCatalog() {
    TrackerFieldCatalogResult result;
    TrackerField field;
    field.Id = "customfield_10001";
    field.Name = "Field customfield_10001";
    result.Fields.push_back(field);
    return result;
}

bool HasField(const std::vector<TrackerField>& fields, const std::string& id) {
    return std::any_of(fields.begin(), fields.end(), [&id](const TrackerField& f) { return f.Id == id; });
}

} // namespace

TEST_CASE("AppController::RefreshFieldCatalog fills the pane it was asked for after focus moves on") {
    // The new-issue draft and Quick Create start this on a worker: focus can move before the worker runs.
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    GridContextDepsAdapter adapter(app);
    auto backend = std::make_unique<smatchet_tests::FakeTrackerClient>();
    backend->SetFieldCatalogResult(OneFieldCatalog());
    smatchet_tests::FakeTrackerClient* const raw = backend.get();
    adapter.SetBackend(std::move(backend));
    const TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(app.EnsurePaneContextLive("paneB", ConfigManager::NormalizeViewsBackendKey(cfg.TrackerType)) != nullptr);

    const GridCatalogFetchLatch latch = app.LatchGridCatalogFetch();

    SUBCASE("the catalog lands in the first pane, not in the focused one") {
        app.SetFocusedPane("paneB");
        CHECK(app.RefreshFieldCatalog(latch, cfg, "PROJ"));
        CHECK_FALSE(HasField(*app.GetAvailableFields(), "customfield_10001"));
        app.SetFocusedPane(std::string("main"));
        CHECK(HasField(*app.GetAvailableFields(), "customfield_10001"));
        CHECK(app.IsFieldCatalogScopedToProject("PROJ"));
    }
    SUBCASE("a refresh started for a worker keeps the pane it was started in") {
        struct HeldThreading : IAppThreading {
            std::function<void()> Held;
            bool IsOnUiThread() const override { return true; }
            void PostToMainThread(std::function<void()>) override {}
            void LaunchBackgroundTask(std::function<void()> task) override { Held = std::move(task); }
        } threading;
        app.StartFieldCatalogRefresh(threading, cfg, "PROJ");
        app.SetFocusedPane("paneB");
        REQUIRE(threading.Held);
        CHECK(raw->FetchFieldCatalogCalls() == 0u);
        threading.Held();
        CHECK(raw->FetchFieldCatalogCalls() == 1u);
        CHECK_FALSE(HasField(*app.GetAvailableFields(), "customfield_10001"));
        app.SetFocusedPane(std::string("main"));
        CHECK(HasField(*app.GetAvailableFields(), "customfield_10001"));
    }
    SUBCASE("a tracker switch before the start fetches nothing") {
        auto next = std::make_unique<smatchet_tests::FakeTrackerClient>();
        smatchet_tests::FakeTrackerClient* const nextRaw = next.get();
        adapter.SetBackend(std::move(next));
        CHECK_FALSE(app.RefreshFieldCatalog(latch, cfg, "PROJ"));
        CHECK(raw->FetchFieldCatalogCalls() == 0u);
        CHECK(nextRaw->FetchFieldCatalogCalls() == 0u);
    }
    SUBCASE("a catalog clear before the start fetches nothing") {
        app.ClearFieldCatalogInMemory();
        CHECK_FALSE(app.RefreshFieldCatalog(latch, cfg, "PROJ"));
        CHECK(raw->FetchFieldCatalogCalls() == 0u);
    }
    SUBCASE("an empty latch does nothing") {
        CHECK_FALSE(app.RefreshFieldCatalog(GridCatalogFetchLatch(), cfg, "PROJ"));
        CHECK(raw->FetchFieldCatalogCalls() == 0u);
    }
}
