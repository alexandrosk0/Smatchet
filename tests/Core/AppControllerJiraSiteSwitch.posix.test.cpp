// AppController::ResyncPanesOffActiveJiraSite (#2446): after the active Jira site switches, every pane context still on
// the previous Jira site is re-armed to sync again on the new one, so no pane keeps one site's rows while its writes
// reach the other (the Jira client reads the saved configuration for every request). Panes of another tracker, panes
// already on the active site and (when asked) the focused pane are left alone, and nothing is cleared here: the
// re-sync's backend swap replaces the rows with the active site's cached ones (Pillar 6). Linked into
// SmatchetCommandsTests: it needs the real (headless) AppController, which only the posix-core-check archive provides.

#include <doctest/doctest.h>

#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/JiraBackendInstancesPure.h"
#include "ConfigManager.h"
#include "GridLiveContext.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

/// Two Jira sites, the second one active (the state right after the switch).
TrackerConfig TwoSitesSecondActive() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "first.atlassian.net";
    cfg.Email = "a@example.com";
    smatchet::jira_backends::EnsureHydrated(cfg);
    JiraBackendInstance extra;
    extra.Domain = "second.atlassian.net";
    REQUIRE(smatchet::jira_backends::AddExtra(cfg, extra));
    REQUIRE(smatchet::jira_backends::SelectActive(cfg, "second.atlassian.net"));
    return cfg;
}

/// A pane that already made its first sync on `key` and shows one row from it.
GridLiveContext* SyncedPane(AppController& app, const std::string& paneId, const std::string& kind,
                            const std::string& key) {
    GridLiveContext* const ctx = app.EnsurePaneContextLive(paneId, kind);
    REQUIRE(ctx != nullptr);
    ctx->SetCacheBackendKey(key);
    {
        std::lock_guard<std::mutex> lock(ctx->activeTicketsMutex_);
        CachedTicket row;
        row.id = "OLD-1";
        ctx->ActiveTickets.push_back(row);
        ctx->activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx->ActiveTickets);
    }
    ctx->initialSyncKicked = true;
    ctx->lastSyncedJql = "project = OLD";
    return ctx;
}

std::size_t RowCount(GridLiveContext& ctx) {
    std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
    return ctx.ActiveTickets.size();
}

} // namespace

TEST_CASE("Jira site switch (#2446): a non-focused pane on the previous Jira site is re-armed to sync on the new one") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const TrackerConfig cfg = TwoSitesSecondActive();
    const std::string oldSite = smatchet::cache_keys::JiraSiteCacheKey(cfg, "first.atlassian.net");
    const std::string newSite = smatchet::cache_keys::ActiveJiraSiteCacheKey(cfg);
    REQUIRE(oldSite != newSite);

    GridLiveContext* const stale = SyncedPane(app, "stale-jira", "Jira", oldSite);
    GridLiveContext* const current = SyncedPane(app, "current-jira", "Jira", newSite);
    GridLiveContext* const plane = SyncedPane(app, "plane", "Plane", "Plane@api.plane.so/ws");
    // The stale pane's last session failed on the old site: its retry window must not delay the new site's sync.
    stale->syncRetryAfter = std::chrono::steady_clock::now() + std::chrono::hours(1);

    CHECK(app.ResyncPanesOffActiveJiraSite(cfg, /*skipFocused=*/true) == 1u);

    // The pane on the previous site syncs again next frame (EnsurePaneLiveSyncStarted kicks an un-latched pane).
    CHECK_FALSE(stale->initialSyncKicked);
    CHECK(stale->lastSyncedJql.empty());
    CHECK(stale->syncRetryAfter == std::chrono::steady_clock::time_point());
    CHECK_FALSE(app.IsPaneSyncLive("stale-jira"));
    // Nothing is wiped here: the rows stay until the re-sync's backend swap replaces them (Pillar 6).
    CHECK(RowCount(*stale) == 1u);

    // A pane already on the active site and a pane of another tracker keep their sync.
    CHECK(current->initialSyncKicked);
    CHECK(current->lastSyncedJql == "project = OLD");
    CHECK(plane->initialSyncKicked);
    CHECK(plane->lastSyncedJql == "project = OLD");
}

TEST_CASE("Jira site switch (#2446): the focused pane is left to its caller's own sync only when asked") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig cfg = TwoSitesSecondActive();
    const std::string oldSite = smatchet::cache_keys::JiraSiteCacheKey(cfg, "first.atlassian.net");

    {
        AppController app;
        GridLiveContext* const focused = SyncedPane(app, "focused-jira", "Jira", oldSite);
        app.SetFocusedPane("focused-jira");
        // The caller syncs the focused pane itself (switchActiveJiraSite's SyncWithBackend): not re-armed twice.
        CHECK(app.ResyncPanesOffActiveJiraSite(cfg, /*skipFocused=*/true) == 0u);
        CHECK(focused->initialSyncKicked);
    }
    {
        AppController app;
        GridLiveContext* const focused = SyncedPane(app, "focused-jira", "Jira", oldSite);
        app.SetFocusedPane("focused-jira");
        // A switch that does not sync the focused pane (it was not a Jira pane when asked) re-arms it like the rest.
        CHECK(app.ResyncPanesOffActiveJiraSite(cfg, /*skipFocused=*/false) == 1u);
        CHECK_FALSE(focused->initialSyncKicked);
    }
}
