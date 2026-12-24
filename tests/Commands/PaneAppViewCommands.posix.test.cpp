// The pane and app-view commands, config.set / config.reload on the UI thread and the grid stress scenario against a
// live UI session. Linked into SmatchetCommandsTests, which has the UI session code.

#include <doctest/doctest.h>

#include "../../Source/Core/src/Commands/Builtin/BuiltinCommands_Internal.h"

#include "../support/DataSyncFaultScope.h"
#include "../support/TestEnvGuard.h"

#include "Commands/AppViewCommands.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IMainThreadPoster.h"
#include "Commands/PaneCommands.h"
#include "Commands/Scenarios/IScenario.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "GridPane.h"
#include "Interfaces/IAppCommands.h"
#include "Interfaces/IAppScenarioHost.h"
#include "SmatchetGridPaneWindows.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetLiveConfigKey.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandRegistry;
using smatchet::cmd::CommandResult;
using smatchet::cmd::CommandSource;

std::unique_ptr<smatchet::cmd::IScenario> MakeInteractiveGridStressScenario();

namespace {

/// The palette's shape: the caller is on the UI thread, and a frame loop drains the posts later (Drain).
struct UiPoster : IMainThreadPoster {
    bool IsOnUiThread() const override { return std::this_thread::get_id() == Ui; }
    void PostToMainThread(std::function<void()> fn) override {
        std::lock_guard<std::mutex> lock(Mutex);
        Posts.push_back(std::move(fn));
    }
    void Drain() {
        std::vector<std::function<void()>> posts;
        {
            std::lock_guard<std::mutex> lock(Mutex);
            posts.swap(Posts);
        }
        for (const std::function<void()>& fn : posts) {
            fn();
        }
    }
    const std::thread::id Ui = std::this_thread::get_id();
    std::mutex Mutex;
    std::vector<std::function<void()>> Posts;
};

struct Registry : IAppCommands {
    CommandRegistry& Commands() override { return Reg; }
    const CommandRegistry& Commands() const override { return Reg; }
    CommandRegistry Reg;
};

CommandContext PaletteCtx() {
    CommandContext ctx;
    ctx.Source = CommandSource::Palette;
    return ctx;
}

GridPane MakePane(const std::string& id) {
    GridPane p;
    p.id = id;
    p.title = id;
    p.backendKey = "Jira";
    p.viewId = "v-" + id;
    return p;
}

/// pane.* over a session of its own with one pane.
struct PaneRig {
    smatchet_tests::TestEnvGuard Env;
    UiPoster Poster;
    Registry App;
    std::unique_ptr<UiDrawSession> D = std::make_unique<UiDrawSession>();
    PaneRig() {
        D->cfg.TrackerType = "Jira";
        D->gridPanes = {MakePane("main")};
        D->focusedPaneId = "main";
        smatchet::cmd::RegisterPaneCommands(App, Poster, *D);
    }
    CommandResult Run(const char* name, const nlohmann::json& args = nlohmann::json::object()) {
        return App.Reg.Dispatch(name, args, PaletteCtx());
    }
    /// The host's part of a frame: apply the latch, then promote. Returns the view the applied request asked for.
    std::string NextFrame() {
        const std::string view = D->paneAddRequest.targetViewId;
        D->paneAddRequest = PaneAddRequest{};
        SmatchetGridPaneWindows::PromoteQueuedPaneAdd(*D);
        return view;
    }
};

/// Holds the config-save worker inside a task until released, so a case can look at the state in between.
class HeldWorker {
  public:
    HeldWorker() {
        smatchet::config_save::Start();
        REQUIRE(smatchet::config_save::RunTask([this]() {
            std::unique_lock<std::mutex> lock(mutex_);
            released_.wait(lock, [this]() { return open_; });
        }));
    }
    ~HeldWorker() { Finish(); }
    HeldWorker(const HeldWorker&) = delete;
    HeldWorker& operator=(const HeldWorker&) = delete;
    /// Lets the worker go on and waits until everything queued ran.
    void Finish() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            open_ = true;
        }
        released_.notify_all();
        smatchet::config_save::Stop();
    }

  private:
    std::mutex mutex_;
    std::condition_variable released_;
    bool open_ = false;
};

/// config.* over a live config of its own, called on the UI thread.
struct ConfigRig {
    smatchet_tests::TestEnvGuard Env;
    UiPoster Poster;
    TrackerConfig Config;
    bool Loaded = true;
    bool UnsavedEdits = false;
    std::vector<std::string> Applied;
    CommandRegistry Reg;
    ConfigRig() {
        ConfigManager::Save(ConfigManager::Load());
        ConfigManager::InvalidateCache();
        Config = ConfigManager::Load();
        smatchet::cmd::RegisterConfigCommands(Reg, {Poster, Config, Loaded,
                                                    [this](const std::string& key) { Applied.push_back(key); },
                                                    [this]() { return UnsavedEdits; }});
    }
    static nlohmann::json OnDisk(const char* key) { return ConfigManager::LoadMergedConfigJson()[key]; }
};

struct NullScenarioHost : IAppScenarioHost {
    GridLiveContext* EnsurePaneContextLive(const std::string&, const std::string&) override { return nullptr; }
    bool ScenarioRegisterLuaCachedProvider(const std::string&, const std::string&, std::string&) override {
        return false;
    }
    bool ScenarioRegisterLuaCachedProvider(const std::string&, const std::string&, const std::vector<std::string>&,
                                           std::string&) override {
        return false;
    }
    void ScenarioUnregisterLuaCachedProvider(const std::string&) override {}
    void ScenarioInvalidateLuaFieldCache() override {}
    CommandRegistry& Commands() override { return Reg; }
    const CommandRegistry& Commands() const override { return Reg; }
    CommandRegistry Reg;
};

} // namespace

TEST_CASE("two pane.new in one frame both open, in order (#3118)") {
    PaneRig rig;
    REQUIRE(rig.Run("pane.new", {{"view", "a"}}).Ok);
    REQUIRE(rig.Run("pane.new", {{"view", "b"}}).Ok);
    REQUIRE(rig.Run("pane.duplicate").Ok);
    CHECK(rig.NextFrame() == "a");
    CHECK(rig.NextFrame() == "b");
    CHECK(rig.D->paneAddRequest.sourceId == "main"); // the duplicate
    CHECK(rig.NextFrame().empty());
    CHECK(rig.D->paneAddRequest.sourceId.empty());
}

TEST_CASE("pane.reopen followed by pane.new keeps the reopened tab (#3118)") {
    PaneRig rig;
    ClosedPaneDescriptor closed;
    closed.title = "Kept";
    closed.titleOverridden = true;
    closed.backendKey = "Jira";
    closed.viewId = "closed-view";
    rig.D->cfg.Domain = "example.atlassian.net";
    rig.D->cfg.Email = "someone@example.com";
    rig.D->cfg.ApiToken = "token";
    rig.D->closedPaneStack.push_back(closed);
    REQUIRE(rig.Run("pane.reopen").Ok);
    REQUIRE(rig.Run("pane.new", {{"view", "a"}}).Ok);
    CHECK(rig.D->paneAddRequest.targetTitle == "Kept");
    CHECK(rig.NextFrame() == "closed-view");
    CHECK(rig.NextFrame() == "a");
}

TEST_CASE("a full pane queue refuses a request and keeps the closed tab (#3118)") {
    PaneRig rig;
    int accepted = 0;
    while (accepted < 100 && rig.Run("pane.duplicate").Ok) {
        ++accepted;
    }
    CHECK(accepted == 17); // the latch and a queue of 16
    ClosedPaneDescriptor closed;
    closed.backendKey = "Jira";
    rig.D->closedPaneStack.push_back(closed);
    CHECK_FALSE(rig.Run("pane.reopen").Ok);
    CHECK(rig.D->closedPaneStack.size() == 1u);
}

TEST_CASE("a queued pane waits while the link gesture reads which pane its own request made (#3118)") {
    PaneRig rig;
    PaneAddRequest request;
    request.sourceId = "main";
    rig.D->paneAddQueue.push_back(request);
    rig.D->linkGesture.stage = smatchet::linkgesture::Stage::AwaitPane;
    SmatchetGridPaneWindows::PromoteQueuedPaneAdd(*rig.D);
    CHECK(rig.D->paneAddRequest.sourceId.empty());
    rig.D->linkGesture = {};
    SmatchetGridPaneWindows::PromoteQueuedPaneAdd(*rig.D);
    CHECK(rig.D->paneAddRequest.sourceId == "main");
}

TEST_CASE("pane.new reports the view it was asked for without a backend (#3119)") {
    PaneRig rig;
    const CommandResult r = rig.Run("pane.new", {{"view", "a"}});
    REQUIRE(r.Ok);
    CHECK((*r.Data)["targetView"] == "a");
    CHECK_FALSE(r.Data->contains("targetBackend"));
}

TEST_CASE("pane.focus tells the palette that it needs an argument (#2916)") {
    PaneRig rig;
    const smatchet::cmd::Command* focus = rig.App.Reg.FindLocked("pane.focus");
    REQUIRE(focus != nullptr);
    CHECK(focus->NeedsAnyParam);
    CHECK_FALSE(rig.Run("pane.focus").Ok);
}

TEST_CASE("a pane layout saved with scenario panes loads without them (#3113)") {
    smatchet_tests::TestEnvGuard env;
    PersistentPanesFile disk;
    for (const char* id : {"p1", "perf-interactive-grid-0", "perf-side-by-side-grid-2"}) {
        GridPaneDescriptor pane;
        pane.Id = id;
        pane.BackendKey = "Jira";
        disk.Panes.push_back(pane);
    }
    disk.FocusedPaneId = "perf-interactive-grid-0";
    REQUIRE(ConfigManager::SavePanesToDisk(disk));
    const auto d = std::make_unique<UiDrawSession>();
    d->cfg.TrackerType = "Jira";
    d->cfgInitialized = true;
    SmatchetGridPaneWindows::EnsurePanesLoaded(*d);
    REQUIRE(d->gridPanes.size() == 1u);
    CHECK(d->gridPanes[0].id == "p1");
    CHECK(d->focusedPaneId == "p1");
}

TEST_CASE("the grid stress scenario gives the focus back to the user's pane and saves none of its own (#3112, #3113)") {
    smatchet_tests::TestEnvGuard env;
    struct SessionGuard {
        std::vector<GridPane> Panes = std::move(g_ui.gridPanes);
        const std::string Focused = g_ui.focusedPaneId;
        const bool Reassigned = g_ui.gridPaneFocusReassigned;
        const bool Request = g_ui.requestActiveProjectFocus;
        const bool Dirty = g_ui.gridPanesDirty;
        ~SessionGuard() {
            g_ui.gridPanes = std::move(Panes);
            g_ui.focusedPaneId = Focused;
            g_ui.gridPaneFocusReassigned = Reassigned;
            g_ui.requestActiveProjectFocus = Request;
            g_ui.gridPanesDirty = Dirty;
        }
    } guard;
    g_ui.gridPanes.clear();
    g_ui.gridPanes.push_back(MakePane("main"));
    g_ui.gridPanes.push_back(MakePane("pane-2"));
    g_ui.focusedPaneId = "pane-2";
    g_ui.gridPaneFocusReassigned = false;

    NullScenarioHost host;
    const std::unique_ptr<smatchet::cmd::IScenario> scenario = MakeInteractiveGridStressScenario();
    std::string err;
    scenario->OnStart(host, nlohmann::json::object(), err);
    REQUIRE(err.empty());
    REQUIRE(g_ui.gridPanes.size() > 2u);
    g_ui.focusedPaneId = g_ui.gridPanes.back().id; // a frame of the run moved the focus
    const PersistentPanesFile during =
        SmatchetGridPaneWindows::BuildPersistedPanes(g_ui.gridPanes, g_ui.focusedPaneId, false, false);
    CHECK(during.Panes.size() == 2u);

    SUBCASE("cancel") { scenario->OnCancel(host); }
    SUBCASE("finish") { (void)scenario->OnFinish(host); }
    REQUIRE(g_ui.gridPanes.size() == 2u);
    CHECK(g_ui.focusedPaneId == "pane-2");
    CHECK(g_ui.gridPaneFocusReassigned); // replayed as a focus switch: its own tracker and view become active again
    CHECK(g_ui.gridPanes[1].viewId == "v-pane-2");
}

TEST_CASE("quick-create asked for again while open keeps what the form holds (#3097)") {
    smatchet_tests::TestEnvGuard env;
    struct SessionGuard {
        const bool Show = g_ui.showQuickCreateIssue;
        const bool Latch = g_ui.quickCreateOpenLatch;
        const bool Refocus = g_ui.quickCreateRefocus;
        ~SessionGuard() {
            g_ui.showQuickCreateIssue = Show;
            g_ui.quickCreateOpenLatch = Latch;
            g_ui.quickCreateRefocus = Refocus;
        }
    } guard;
    UiPoster poster;
    CommandRegistry reg;
    smatchet::cmd::RegisterAppViewCommands(reg, poster);
    g_ui.showQuickCreateIssue = true;
    g_ui.quickCreateOpenLatch = false;
    g_ui.quickCreateRefocus = false;
    REQUIRE(reg.Dispatch("issue.quick_create.open", nlohmann::json::object(), PaletteCtx()).Ok);
    CHECK_FALSE(g_ui.quickCreateOpenLatch); // the latch would seed the project and the type again
    CHECK(g_ui.quickCreateRefocus);

    REQUIRE(reg.Dispatch("issue.quick_create.open", {{"summary", "new"}}, PaletteCtx()).Ok);
    CHECK(g_ui.quickCreateOpenLatch); // there is something to fill in
}

TEST_CASE("config.set on the UI thread is written by the save worker, not in the frame (#2891)") {
    ConfigRig rig;
    const bool before = rig.Config.ShowPerformanceWindow;
    HeldWorker worker;
    const CommandResult r = rig.Reg.Dispatch(
        "config.set", {{"key", "showPerformance"}, {"value", before ? "false" : "true"}}, PaletteCtx());
    REQUIRE(r.Ok);
    CHECK((*r.Data)["written"] == false);
    CHECK((*r.Data)["queued"] == true);
    CHECK(ConfigRig::OnDisk("show_performance_window") == before);

    worker.Finish();
    rig.Poster.Drain();
    CHECK(ConfigRig::OnDisk("show_performance_window") == !before);
    CHECK(rig.Config.ShowPerformanceWindow == !before);
    CHECK(rig.Applied == std::vector<std::string>{"show_performance_window"});
}

TEST_CASE("app.set_readonly on the UI thread holds writes back at once, before the file is written (#2891)") {
    ConfigRig rig;
    REQUIRE_FALSE(ConfigManager::Load().ReadOnlyMode);
    HeldWorker worker;
    CommandContext ctx = PaletteCtx();
    ctx.ConfirmedDestructive = true;
    REQUIRE(rig.Reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", "true"}}, ctx).Ok);
    CHECK(ConfigManager::Load().ReadOnlyMode);
    worker.Finish();
    rig.Poster.Drain();
    CHECK(rig.Config.ReadOnlyMode);
    CHECK(ConfigRig::OnDisk("read_only_mode") == true);
}

TEST_CASE("config.reload gives the running UI an edit made by hand, and the next save keeps it (#3070)") {
    ConfigRig rig;
    const int edited = rig.Config.MaxUserChanges + 5;
    nlohmann::json file = ConfigManager::LoadMergedConfigJson();
    file["max_user_changes"] = edited;
    REQUIRE(ConfigManager::AtomicWriteTextFile(ConfigManager::GetConfigPath(), file.dump()));

    SUBCASE("worker not running: at once") {
        REQUIRE(rig.Reg.Dispatch("config.reload", nlohmann::json::object(), PaletteCtx()).Ok);
    }
    SUBCASE("worker running: in a later frame") {
        HeldWorker worker;
        const CommandResult r = rig.Reg.Dispatch("config.reload", nlohmann::json::object(), PaletteCtx());
        REQUIRE(r.Ok);
        CHECK((*r.Data)["queued"] == true);
        CHECK(rig.Config.MaxUserChanges != edited);
        worker.Finish();
        rig.Poster.Drain();
    }
    CHECK(rig.Config.MaxUserChanges == edited);
    CHECK(rig.Applied == std::vector<std::string>{"max_user_changes"});
    ConfigManager::Save(rig.Config);
    CHECK(ConfigRig::OnDisk("max_user_changes") == edited);
}

namespace {

void EditFileByHand(const std::function<void(nlohmann::json&)>& edit) {
    nlohmann::json file = ConfigManager::LoadMergedConfigJson();
    edit(file);
    REQUIRE(ConfigManager::AtomicWriteTextFile(ConfigManager::GetConfigPath(), file.dump()));
}

} // namespace

TEST_CASE("config.reload leaves a setting that needs a restart, and a token, as they run (#3070)") {
    ConfigRig rig;
    rig.Config.Domain = "https://old.example.com";
    rig.Config.ApiToken = "old-token";
    ConfigManager::Save(rig.Config);
    REQUIRE(ConfigManager::Load().Domain == "https://old.example.com");
    EditFileByHand([](nlohmann::json& file) {
        file["domain"] = "https://new.example.com";
        file["token"] = "new-token";
        file["token_site"] = "https://new.example.com";
        file["max_user_changes"] = 321;
    });
    REQUIRE(rig.Reg.Dispatch("config.reload", nlohmann::json::object(), PaletteCtx()).Ok);
    // Tracker calls load the config per request: the old site must not get the new token, nor the new site a write
    // meant for the tickets on screen.
    CHECK(ConfigManager::Load().Domain == "https://old.example.com");
    CHECK(ConfigManager::Load().ApiToken == "old-token");
    CHECK(ConfigManager::Load().MaxUserChanges == 321);
    CHECK(rig.Config.Domain == "https://old.example.com");
    CHECK(rig.Config.MaxUserChanges == 321);
    const CommandResult get = rig.Reg.Dispatch("config.get", {{"key", "domain"}}, PaletteCtx());
    REQUIRE(get.Ok);
    CHECK(get.Data->dump().find("new.example.com") != std::string::npos); // what the next start uses
}

TEST_CASE("config.reload turns read-only mode on, never off (#3070)") {
    ConfigRig rig;
    SUBCASE("on") {
        ConfigManager::PublishReadOnlyMode(false); // left over from an earlier choice
        EditFileByHand([](nlohmann::json& file) { file["read_only_mode"] = true; });
        REQUIRE(rig.Reg.Dispatch("config.reload", nlohmann::json::object(), PaletteCtx()).Ok);
    }
    SUBCASE("not off") {
        rig.Config.ReadOnlyMode = true;
        ConfigManager::Save(rig.Config);
        REQUIRE(ConfigManager::Load().ReadOnlyMode);
        EditFileByHand([](nlohmann::json& file) { file["read_only_mode"] = false; });
        REQUIRE(rig.Reg.Dispatch("config.reload", nlohmann::json::object(), PaletteCtx()).Ok);
    }
    CHECK(rig.Config.ReadOnlyMode);
    CHECK(ConfigManager::Load().ReadOnlyMode);
    ConfigManager::InvalidateCache(); // any write does this
    CHECK(ConfigManager::Load().ReadOnlyMode);
}

TEST_CASE("config.reload does not undo a change made in the app meanwhile (#3070)") {
    ConfigRig rig;
    EditFileByHand([](nlohmann::json& file) { file["max_user_changes"] = 321; });
    const auto image = std::make_shared<ConfigManager::ReloadImage>();
    std::vector<std::string> changed;
    SUBCASE("saved since the file was read") {
        REQUIRE(ConfigManager::ReadForReload(*image));
        rig.Config.MaxUserChanges = 99;
        ConfigManager::Save(rig.Config);
        CHECK(ConfigManager::AdoptSavedKeys(*image, {"max_user_changes"}, &rig.Config, changed) ==
              ConfigManager::KeyApply::Superseded);
    }
    SUBCASE("queued since the file was read") {
        HeldWorker worker;
        REQUIRE(ConfigManager::ReadForReload(*image));
        rig.Config.MaxUserChanges = 99;
        smatchet::config_save::EnqueueTrackerConfig(rig.Config);
        CHECK(ConfigManager::AdoptSavedKeys(*image, {"max_user_changes"}, &rig.Config, changed) ==
              ConfigManager::KeyApply::Superseded);
    }
    SUBCASE("not saved yet: the reload waits for it") {
        HeldWorker worker;
        REQUIRE(rig.Reg.Dispatch("config.reload", nlohmann::json::object(), PaletteCtx()).Ok);
        rig.Config.MaxUserChanges = 99;
        rig.UnsavedEdits = true;
        worker.Finish();
        rig.Poster.Drain();
        CHECK(rig.Config.MaxUserChanges == 99);
        ConfigManager::Save(rig.Config);
        rig.UnsavedEdits = false;
        rig.Poster.Drain(); // the image is old now: read again
        rig.Poster.Drain();
        CHECK(ConfigManager::LoadMergedConfigJson()["max_user_changes"] == 99);
    }
    CHECK(changed.empty());
    CHECK(rig.Config.MaxUserChanges == 99);
}

TEST_CASE("config.reload reports a file it cannot read (#3070)") {
    ConfigRig rig;
    rig.Config.MaxUserChanges = 99;
    ConfigManager::Save(rig.Config);
    REQUIRE(ConfigManager::Load().MaxUserChanges == 99); // the running app loads all the time
    REQUIRE(ConfigManager::AtomicWriteTextFile(ConfigManager::GetConfigPath(), "{ not json"));
    CHECK_FALSE(rig.Reg.Dispatch("config.reload", nlohmann::json::object(), PaletteCtx()).Ok);
    CHECK(rig.Config.MaxUserChanges == 99);
    CHECK(ConfigManager::Load().MaxUserChanges == 99);
}

TEST_CASE("a queued config.set does not undo a newer choice of the user (#2891)") {
    ConfigRig rig;
    HeldWorker worker;
    CommandContext ctx = PaletteCtx();
    ctx.ConfirmedDestructive = true;
    REQUIRE(rig.Reg.Dispatch("config.set", {{"key", "readOnlyMode"}, {"value", "false"}}, ctx).Ok);
    rig.Config.ReadOnlyMode = true; // the menu
    ConfigManager::PublishReadOnlyMode(true);
    smatchet::config_save::EnqueueTrackerConfig(rig.Config);
    worker.Finish();
    rig.Poster.Drain();
    CHECK(rig.Config.ReadOnlyMode);
    CHECK(ConfigManager::Load().ReadOnlyMode);
    CHECK(ConfigRig::OnDisk("read_only_mode") == true);
}

TEST_CASE("config.set on the UI thread reads the value as a load does (#2891)") {
    ConfigRig rig;
    HeldWorker worker;
    REQUIRE(
        rig.Reg.Dispatch("config.set", {{"key", "ticketChangeMonitorIntervalSec"}, {"value", "5"}}, PaletteCtx()).Ok);
    CHECK(rig.Config.TicketChangeMonitorIntervalSec == 30); // the smallest allowed
    REQUIRE(rig.Reg.Dispatch("config.set", {{"key", "vcsFeedLayout"}, {"value", "separate"}}, PaletteCtx()).Ok);
    CHECK(rig.Config.VcsFeedLayout == "separate");
    const bool bodies = !rig.Config.LogTrackerHttpBodies;
    CommandContext ctx = PaletteCtx();
    ctx.ConfirmedDestructive = true;
    REQUIRE(
        rig.Reg.Dispatch("config.set", {{"key", "logTrackerHttpBodies"}, {"value", bodies ? "on" : "off"}}, ctx).Ok);
    CHECK(rig.Config.LogTrackerHttpBodies == bodies);
}

TEST_CASE("the write guards follow a read-only mode changed by any control, also after a failed save (#2891)") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(ConfigManager::Load());
    const auto d = std::make_unique<UiDrawSession>();
    d->cfg = ConfigManager::Load();
    d->cfg.ReadOnlyMode = false;
    d->cfgInitialized = true;
    smatchet::ui::PublishReadOnlyChange(*d); // the first frame only looks
    d->cfg.ReadOnlyMode = true;
    smatchet::ui::PublishReadOnlyChange(*d);
    CHECK(ConfigManager::Load().ReadOnlyMode);
    d->cfg.ReadOnlyMode = false;
    smatchet::ui::PublishReadOnlyChange(*d);
    CHECK_FALSE(ConfigManager::Load().ReadOnlyMode);
    {
        smatchet_tests::DataSyncFaultScope fault;
        ConfigManager::Save(d->cfg); // the "off" never lands, so it stays published
    }
    d->cfg.ReadOnlyMode = true; // the Preferences box
    smatchet::ui::PublishReadOnlyChange(*d);
    CHECK(ConfigManager::Load().ReadOnlyMode);
    ConfigManager::Save(d->cfg);
    CHECK(ConfigManager::Load().ReadOnlyMode);
}

TEST_CASE("the first connection ends the first run's read-only mode, not a chosen one (#2952)") {
    smatchet_tests::TestEnvGuard env;
    REQUIRE(ConfigManager::AtomicWriteTextFile(ConfigManager::GetConfigPath(), "{}"));
    ConfigManager::InvalidateCache();
    const auto d = std::make_unique<UiDrawSession>();
    d->cfg = ConfigManager::Load();
    d->cfgInitialized = true;
    REQUIRE(d->cfg.ReadOnlyModeFirstRun);
    smatchet::ui::PublishReadOnlyChange(*d);
    bool chosen = false;
    SUBCASE("nobody chose it") {}
    SUBCASE("a command turned it on, and the live config does not know yet") {
        chosen = true;
        REQUIRE(ConfigManager::SetConfigKey("read_only_mode", true, ConfigManager::KeyEffect::Live));
    }
    smatchet::ui::NoteFirstConnection(*d);
    CHECK(d->cfg.BackendHasBeenReachable);
    CHECK(d->cfg.ReadOnlyMode == chosen);
    CHECK(ConfigManager::Load().ReadOnlyMode == chosen);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().ReadOnlyMode == chosen);
    CHECK(ConfigManager::Load().BackendHasBeenReachable);
}

TEST_CASE("config.set refuses text that no settings file can hold (#2891)") {
    ConfigRig rig;
    const std::string before = rig.Config.GitCommitRepos;
    CHECK_FALSE(rig.Reg.Dispatch("config.set", {{"key", "gitCommitRepos"}, {"value", "\xFF"}}, PaletteCtx()).Ok);
    CHECK(rig.Config.GitCommitRepos == before);
}

TEST_CASE("the frame hook does not repeat a command's read-only mode over a newer command (#2891)") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(ConfigManager::Load());
    const auto d = std::make_unique<UiDrawSession>();
    d->cfg = ConfigManager::Load();
    d->cfg.ReadOnlyMode = true;
    d->cfgInitialized = true;
    smatchet::ui::PublishReadOnlyChange(*d);
    d->cfg.ReadOnlyMode = false; // "off" from a command reaches the live config
    smatchet::ui::SyncSessionWithConfigKey(*d, "read_only_mode");
    REQUIRE(ConfigManager::SetConfigKey("read_only_mode", true, ConfigManager::KeyEffect::Live)); // a newer "on"
    smatchet::ui::PublishReadOnlyChange(*d);
    CHECK(ConfigManager::Load().ReadOnlyMode);
}

TEST_CASE("a queued write of a restart key yields to what Preferences chose meanwhile (#2891)") {
    ConfigRig rig;
    HeldWorker worker;
    REQUIRE(rig.Reg.Dispatch("config.set", {{"key", "mcpPort"}, {"value", "7100"}}, PaletteCtx()).Ok);
    int expected = 7100;
    SUBCASE("nothing chosen") {}
    SUBCASE("chosen in Preferences") {
        expected = 7200;
        rig.Config.McpPort = 7200;
        ConfigManager::ChooseConfigKeys(rig.Config, {"mcp_port"});
        smatchet::config_save::EnqueueTrackerConfig(rig.Config);
    }
    worker.Finish();
    CHECK(ConfigRig::OnDisk("mcp_port") == expected);
    ConfigManager::Save(rig.Config);
    CHECK(ConfigRig::OnDisk("mcp_port") == expected);
}

TEST_CASE("a reload that keeps read-only mode on does not count as choosing it (#2952)") {
    ConfigRig rig;
    ConfigManager::InvalidateCache();
    rig.Config.ReadOnlyMode = true;
    rig.Config.ReadOnlyModeFirstRun = true;
    ConfigManager::Save(rig.Config);
    REQUIRE_FALSE(ConfigManager::ReadOnlyModeChosen());
    EditFileByHand([](nlohmann::json& file) { file["read_only_mode"] = false; });
    REQUIRE(rig.Reg.Dispatch("config.reload", nlohmann::json::object(), PaletteCtx()).Ok);
    CHECK(ConfigManager::Load().ReadOnlyMode);
    CHECK_FALSE(ConfigManager::ReadOnlyModeChosen());
}
