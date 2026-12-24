// The view.* commands against the production wiring: which query a switch syncs with (#3084). Linked into
// SmatchetCommandsTests. The controller is never initialized, so every thread counts as a worker: the command runs on
// one, the way an MCP call does, while the test's thread drains the dispatcher. The sync itself is a no-op; it takes
// its query from the session config, which is what is read here.

#include <doctest/doctest.h>

#include "../support/TestEnvGuard.h"

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/ViewCommands.h"
#include "ConfigManager.h"
#include "SmatchetUiSession.h"
#include "Views.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <future>
#include <string>

using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandSource;

namespace {

/// Puts back the session fields these cases change; the session is shared by every case of this binary.
struct SessionGuard {
    const TrackerConfig Config = g_ui.cfg;
    const bool Dirty = g_ui.viewsDirty;
    SessionGuard() = default;
    ~SessionGuard() {
        g_ui.cfg = Config;
        g_ui.viewsDirty = Dirty;
    }
    SessionGuard(const SessionGuard&) = delete;
    SessionGuard& operator=(const SessionGuard&) = delete;
};

/// Two Jira views, "a" (project = AAA, active and in the config) and "b" (project = BBB, its own fields).
struct TwoViews {
    smatchet_tests::TestEnvGuard Env;
    SessionGuard Session;
    AppController App;
    Views Store;

    TwoViews() {
        g_ui.cfg = TrackerConfig();
        g_ui.cfg.TrackerType = "Jira";
        g_ui.cfg.JqlQuery = "project = AAA";
        Store.EnsureLoaded(g_ui.cfg);
        ViewDefinition b;
        b.Name = "b";
        b.Jql = "project = BBB";
        b.Fields = {"priority"};
        REQUIRE(Store.Create(b));
        REQUIRE(Store.Activate(Store.GetStore().Views.front().Id));
        ConfigManager::Save(g_ui.cfg);
        smatchet::cmd::RegisterViewCommands(App, Store);
    }

    bool Run(const char* name, const nlohmann::json& args = nlohmann::json::object(), bool confirmed = false) {
        CommandContext ctx;
        ctx.Source = CommandSource::Mcp;
        ctx.ConfirmedDestructive = confirmed;
        std::future<bool> ok =
            std::async(std::launch::async, [&]() { return App.Commands().Dispatch(name, args, ctx).Ok; });
        while (ok.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) {
            App.DrainMainThreadOnce();
        }
        App.DrainMainThreadOnce(); // what the command posted without waiting
        return ok.get();
    }

    std::string SavedQuery(const std::string& id) const {
        const PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
        for (const ViewDefinition& v : disk.Backends.at("Jira").Views) {
            if (v.Id == id) {
                return v.Jql;
            }
        }
        return "<no such view>";
    }
};

} // namespace

TEST_CASE("view.next, view.previous and view.activate sync with the query of the view they switch to (#3084)") {
    TwoViews fx;
    SUBCASE("next") { CHECK(fx.Run("view.next")); }
    SUBCASE("previous") { CHECK(fx.Run("view.previous")); }
    SUBCASE("activate") { CHECK(fx.Run("view.activate", {{"id", "b"}})); }
    REQUIRE(fx.Store.GetStore().ActiveViewId == "b");
    CHECK(g_ui.cfg.JqlQuery == "project = BBB");
    CHECK(g_ui.cfg.SelectedFields == fx.Store.GetActiveView()->Fields);
    REQUIRE(g_ui.navHistory.Current() != nullptr);
    CHECK(g_ui.navHistory.Current()->Jql == "project = BBB");
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().JqlQuery == "project = BBB");
}

TEST_CASE("view.create with triggerSync syncs the new view's query (#3084)") {
    TwoViews fx;
    CHECK(fx.Run("view.create", {{"name", "c"}, {"jql", "project = CCC"}, {"triggerSync", true}}));
    CHECK(g_ui.cfg.JqlQuery == "project = CCC");
}

TEST_CASE("a column command does not save a search the user has not confirmed (#3120)") {
    TwoViews fx;
    const std::string id = fx.Store.GetStore().ActiveViewId;
    g_ui.viewsDirty = true;
    fx.Store.SetUnconfirmedQuery("searched");

    SUBCASE("width") { CHECK(fx.Run("view.set_column_width", {{"key", "id"}, {"width", 320}})); }
    SUBCASE("order") { CHECK(fx.Run("view.set_column_order", {{"order", {"id"}}})); }
    SUBCASE("of another view") { CHECK(fx.Run("view.set_column_width", {{"key", "id"}, {"width", 320}, {"id", "b"}})); }
    CHECK(fx.SavedQuery(id) == "project = AAA");
    CHECK(fx.Store.GetActiveView()->Jql == "searched");

    // Setting the query is a save of its own: the strip has nothing left to ask.
    CHECK(fx.Run("view.update", {{"jql", "searched"}}));
    CHECK(fx.SavedQuery(id) == "searched");
    CHECK_FALSE(g_ui.viewsDirty);
}

TEST_CASE("view.delete of another view keeps the active view and its unsaved search (#3085)") {
    TwoViews fx;
    const std::string id = fx.Store.GetStore().ActiveViewId;
    fx.Store.SetUnconfirmedQuery("searched");
    REQUIRE(fx.Run("view.delete", {{"id", "b"}}, /*confirmed=*/true));
    CHECK(fx.Store.GetStore().ActiveViewId == id);
    CHECK(fx.Store.GetActiveView()->Jql == "searched");
    CHECK(fx.Store.HasUnconfirmedQuery());
    CHECK(fx.SavedQuery(id) == "project = AAA");
}
