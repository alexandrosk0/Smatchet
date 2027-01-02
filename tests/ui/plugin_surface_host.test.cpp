// plugin_surface_host.test.cpp — bucket-E coverage for PluginHost's capability surfaces:
// preferences pages, main-window banners and the MCP status query.
// docs/plans/whisper-prefs-plugin-surface.md S1.
//
// PluginHost.cpp needs AppController, so the doctest rig cannot link it; this rig runs inside the
// real app, which does. The tests need no widgets: they drive the host's methods with fake plugins
// from the test function and assert on what the fakes saw. The pure half (subobject cast, page
// ordering) is covered by tests/Core/PluginCapabilities.test.cpp.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/IAppThreading.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "Config/ConfigManager.h"
#include "IPlugin.h"
#include "PluginHost.h"
#include "SmatchetUiSession.h"

#include "../support/ScopedLimits.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <nlohmann/json.hpp> // UiDrawSession's vector<json> members need the complete type

#if defined(SMATCHET_WITH_MCP)
#include "PluginMcpStatusCapability.h"
#endif

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

// The fakes ignore the threading facet; running tasks inline keeps it harmless if one is used.
class InlineThreading final : public IAppThreading {
  public:
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { fn(); }
    void LaunchBackgroundTask(std::function<void()> task) override { task(); }
};

struct Counters {
    int pageDraws = 0;
    int bannerDraws = 0;
};

// Implements both draw capabilities; knobs select the category, order and failure mode.
class FakeSurfacePlugin final : public IPlugin, public IPluginPreferencesPage, public IPluginMainWindowBanner {
  public:
    FakeSurfacePlugin(const char* id, const char* category, int order, Counters* counters)
        : id_(id), category_(category), order_(order), counters_(counters) {}

    const char* Id() const override { return id_; }
    void* QueryCapability(PluginCapabilityId id) override {
        if (id == PluginCapabilityId::PreferencesPage && !withoutPage) {
            return static_cast<IPluginPreferencesPage*>(this);
        }
        if (id == PluginCapabilityId::MainWindowBanner && !withoutBanner) {
            return static_cast<IPluginMainWindowBanner*>(this);
        }
        return nullptr;
    }
    const char* PreferencesCategoryId() const override { return category_; }
    int PreferencesOrder() const override { return order_; }
    void DrawPreferencesPage(IAppThreading&, UiDrawSession&) override {
        ++counters_->pageDraws;
        if (throwOnPage) {
            throw std::runtime_error("fake page failure");
        }
    }
    bool DrawMainWindowBanner(IAppThreading&, TrackerConfig&) override {
        ++counters_->bannerDraws;
        if (throwOnBanner) {
            throw std::runtime_error("fake banner failure");
        }
        return bannerWantsSave;
    }

    bool withoutPage = false;
    bool withoutBanner = false;
    bool throwOnPage = false;
    bool throwOnBanner = false;
    bool bannerWantsSave = false;

  private:
    const char* id_;
    const char* category_;
    int order_;
    Counters* counters_;
};

#if defined(SMATCHET_WITH_MCP)
// Serves only the McpStatus capability.
class FakeMcpStatusPlugin final : public IPlugin, public IPluginMcpStatus {
  public:
    const char* Id() const override { return "fake-mcp-status"; }
    void* QueryCapability(PluginCapabilityId id) override {
        return id == PluginCapabilityId::McpStatus ? static_cast<void*>(static_cast<IPluginMcpStatus*>(this)) : nullptr;
    }
    bool TryGetMcpStatusSnapshot(McpServerStatus& out) const override {
        out = McpServerStatus();
        out.PluginRegistered = true;
        out.ListenPort = 4242;
        return true;
    }
};
#endif

struct HostState {
    UiDrawSession session;
    TrackerConfig cfg;
    InlineThreading threading;
};

HostState g_host;

std::vector<std::string> IdsOf(const std::vector<smatchet::plugins::PreferencesPageEntry>& pages) {
    std::vector<std::string> ids;
    for (const smatchet::plugins::PreferencesPageEntry& e : pages) {
        ids.emplace_back(e.first->Id());
    }
    return ids;
}

void RegisterPreferencesPagesVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PluginSurface", "PreferencesPages_FilterOrderAndDisableOnThrow");
    t->TestFunc = [](ImGuiTestContext*) {
        Counters counters;
        PluginHost host;
        // No plugins: a no-op, never a crash.
        host.DrawPreferencesPages(g_host.threading, g_host.session, "ai_voice");
        IM_CHECK_EQ(counters.pageDraws, 0);

        auto late = std::make_unique<FakeSurfacePlugin>("late", "ai_voice", 200, &counters);
        auto early = std::make_unique<FakeSurfacePlugin>("early", "ai_voice", 100, &counters);
        auto otherCategory = std::make_unique<FakeSurfacePlugin>("other", "editing", 100, &counters);
        auto noPage = std::make_unique<FakeSurfacePlugin>("no-page", "ai_voice", 100, &counters);
        noPage->withoutPage = true;
        FakeSurfacePlugin* earlyPtr = early.get();
        host.Register(std::move(late));
        host.Register(std::move(early));
        host.Register(std::move(otherCategory));
        host.Register(std::move(noPage));

        // Only matching-category pages that serve the capability, ordered by (order, Id).
        const std::vector<std::string> ids = IdsOf(host.CollectPreferencesPages("ai_voice"));
        IM_CHECK_EQ(static_cast<int>(ids.size()), 2);
        IM_CHECK_STR_EQ(ids[0].c_str(), "early");
        IM_CHECK_STR_EQ(ids[1].c_str(), "late");
        IM_CHECK_EQ(static_cast<int>(host.CollectPreferencesPages("editing").size()), 1);
        IM_CHECK_EQ(static_cast<int>(host.CollectPreferencesPages("no-such-category").size()), 0);
        IM_CHECK_EQ(static_cast<int>(host.CollectPreferencesPages(nullptr).size()), 0);

        host.DrawPreferencesPages(g_host.threading, g_host.session, "ai_voice");
        IM_CHECK_EQ(counters.pageDraws, 2);

        // A throwing page is logged and disabled for the session; its sibling keeps drawing.
        earlyPtr->throwOnPage = true;
        counters.pageDraws = 0;
        host.DrawPreferencesPages(g_host.threading, g_host.session, "ai_voice");
        IM_CHECK_EQ(counters.pageDraws, 2); // both ran once; "early" threw
        counters.pageDraws = 0;
        host.DrawPreferencesPages(g_host.threading, g_host.session, "ai_voice");
        IM_CHECK_EQ(counters.pageDraws, 1); // "early" is now skipped
        const std::vector<std::string> after = IdsOf(host.CollectPreferencesPages("ai_voice"));
        IM_CHECK_EQ(static_cast<int>(after.size()), 1);
        IM_CHECK_STR_EQ(after[0].c_str(), "late");
    };
}

void RegisterBannersVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PluginSurface", "MainWindowBanners_SaveFlagAndDisableOnThrow");
    t->TestFunc = [](ImGuiTestContext*) {
        Counters counters;
        PluginHost host;
        IM_CHECK(!host.DrawMainWindowBanners(g_host.threading, g_host.cfg)); // no plugins

        auto quiet = std::make_unique<FakeSurfacePlugin>("quiet", "ai_voice", 100, &counters);
        auto saver = std::make_unique<FakeSurfacePlugin>("saver", "ai_voice", 100, &counters);
        auto broken = std::make_unique<FakeSurfacePlugin>("broken", "ai_voice", 100, &counters);
        auto noBanner = std::make_unique<FakeSurfacePlugin>("no-banner", "ai_voice", 100, &counters);
        saver->bannerWantsSave = true;
        broken->throwOnBanner = true;
        noBanner->withoutBanner = true;
        host.Register(std::move(quiet));
        host.Register(std::move(broken));
        host.Register(std::move(saver));
        host.Register(std::move(noBanner));

        // Any banner asking for a save wins; a throwing banner does not stop the ones after it.
        IM_CHECK(host.DrawMainWindowBanners(g_host.threading, g_host.cfg));
        IM_CHECK_EQ(counters.bannerDraws, 3);
        // The broken banner is disabled for the session; the others keep drawing.
        counters.bannerDraws = 0;
        IM_CHECK(host.DrawMainWindowBanners(g_host.threading, g_host.cfg));
        IM_CHECK_EQ(counters.bannerDraws, 2);
    };
}

#if defined(SMATCHET_WITH_MCP)
void RegisterMcpStatusVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PluginSurface", "McpStatus_ServedThroughCapability");
    t->TestFunc = [](ImGuiTestContext*) {
        Counters counters;
        PluginHost host;
        IM_CHECK(!host.GetMcpServerStatus().PluginRegistered); // no plugin: default snapshot
        host.Register(std::make_unique<FakeSurfacePlugin>("not-mcp", "ai_voice", 100, &counters));
        IM_CHECK(!host.GetMcpServerStatus().PluginRegistered); // no capability: skipped
        host.Register(std::make_unique<FakeMcpStatusPlugin>());
        const McpServerStatus status = host.GetMcpServerStatus();
        IM_CHECK(status.PluginRegistered);
        IM_CHECK_EQ(status.ListenPort, 4242);
    };
}
#endif

#if defined(SMATCHET_WITH_MCP)
// Stands in for the MCP server: same plugin id, asks for a restart when told to, counts its stops.
class FakeMcpPlugin final : public IPlugin {
  public:
    explicit FakeMcpPlugin(int* stops) : stops_(stops) {}
    const char* Id() const override { return "mcp"; }
    void BeginStop() override { ++*stops_; } // OnStop follows on another thread
    bool NeedsRestart(const TrackerConfig&) const override { return true; }

  private:
    int* stops_;
};

// Preferences turns the server on, restarts it and turns it off through the factory the program registered. With no
// factory, or one that returns nothing, a running server is left alone.
void RegisterMcpFactoryVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PluginSurface", "McpFactory_StartsRestartsAndStops");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const auto lastActivity = [app]() {
            const std::vector<std::string> log = app->CopyMcpActivityLog();
            return log.empty() ? std::string() : log.back();
        };
        int stops = 0;
        std::vector<int> ports;
        PluginHost host;
        TrackerConfig cfg;
        cfg.McpEnabled = true;
        cfg.McpPort = 4321;

        host.SyncMcpPluginWithConfig(*app, cfg); // no factory: said, nothing started
        IM_CHECK(lastActivity().find("no MCP plugin") != std::string::npos);
        cfg.McpEnabled = false;
        host.SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(stops, 0);

        cfg.McpEnabled = true;
        host.SetMcpPluginFactory([&](int port, const TrackerConfig& live) {
            IM_CHECK_NO_RET(live.McpEnabled);
            ports.push_back(port);
            return std::unique_ptr<IPlugin>(std::make_unique<FakeMcpPlugin>(&stops));
        });
        host.SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(ports.size(), 1u);
        IM_CHECK_EQ(ports.back(), 4321);
        IM_CHECK_EQ(stops, 0);

        cfg.McpPort = 5432;
        host.SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(ports.size(), 2u);
        IM_CHECK_EQ(ports.back(), 5432);
        IM_CHECK_EQ(stops, 1);

        host.SetMcpPluginFactory([](int, const TrackerConfig&) { return std::unique_ptr<IPlugin>(); });
        host.SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK(lastActivity().find("not created") != std::string::npos);
        host.SetMcpPluginFactory(nullptr);
        host.SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(stops, 1); // still running

        cfg.McpEnabled = false;
        host.SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(stops, 2);
        IM_CHECK_EQ(ports.size(), 2u);
    };
}
#endif

#if defined(SMATCHET_WITH_MCP)
// What the MCP window and debug.mcp_status read from the app. Other tests log to the same app, so the first variant
// pushes their lines out and the second compares with what was there before.
bool StartsWithTimeOfDay(const std::string& line) {
    const std::string shape = "dd:dd:dd ";
    for (std::size_t i = 0; i < shape.size(); ++i) {
        const char c = i < line.size() ? line[i] : '\0';
        if (shape[i] == 'd' ? (c < '0' || c > '9') : c != shape[i]) {
            return false;
        }
    }
    return true;
}

void RegisterMcpActivityVariants(ImGuiTestEngine* engine) {
    IM_REGISTER_TEST(engine, "PluginSurface", "McpActivity_KeepsTheNewestLines")->TestFunc = [](ImGuiTestContext*) {
        AppController* const app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        smatchet_tests::ScopedLimits limits([](smatchet::limits::LimitsConfig& l) { l.McpActivityLogMax = 12; });
        for (int i = 0; i < 14; ++i) {
            app->AppendMcpActivity("line " + std::to_string(i));
        }
        std::vector<std::string> log = app->CopyMcpActivityLog();
        IM_CHECK_EQ(log.size(), 12u);
        IM_CHECK(StartsWithTimeOfDay(log.front()));
        IM_CHECK_STR_EQ(log.front().substr(9).c_str(), "line 2");
        IM_CHECK_STR_EQ(log.back().substr(9).c_str(), "line 13");

        limits.Update([](smatchet::limits::LimitsConfig& l) { l.McpActivityLogMax = 10; });
        IM_CHECK_EQ(app->CopyMcpActivityLog().size(), 12u); // a lower limit takes effect with the next line
        app->AppendMcpActivity("line 14");
        log = app->CopyMcpActivityLog();
        IM_CHECK_EQ(log.size(), 10u);
        IM_CHECK_STR_EQ(log.front().substr(9).c_str(), "line 5");
    };
    IM_REGISTER_TEST(engine, "PluginSurface", "McpActivity_CountsClientRequests")->TestFunc = [](ImGuiTestContext*) {
        AppController* const app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const std::vector<std::string> lines = app->CopyMcpActivityLog();
        const std::uint64_t requests = app->GetMcpHttpTrafficEpoch();
        const auto before = std::chrono::steady_clock::now();
        app->NotifyMcpClientHttpActivity();
        std::thread([app]() { app->NotifyMcpClientHttpActivity(); }).join();
        const auto after = std::chrono::steady_clock::now();

        IM_CHECK(app->GetMcpHttpTrafficEpoch() == requests + 2);
        std::chrono::steady_clock::time_point last;
        IM_CHECK(app->TryGetMcpLastClientHttpActivity(&last));
        IM_CHECK(last >= before && last <= after);
        IM_CHECK(!app->TryGetMcpLastClientHttpActivity(nullptr));
        IM_CHECK(app->CopyMcpActivityLog() == lines); // a request alone writes no line
    };
}
#endif

} // namespace

extern "C" void SmatchetRegisterPluginSurfaceHostTests(ImGuiTestEngine* engine) {
    RegisterPreferencesPagesVariant(engine);
    RegisterBannersVariant(engine);
#if defined(SMATCHET_WITH_MCP)
    RegisterMcpStatusVariant(engine);
    RegisterMcpFactoryVariant(engine);
    RegisterMcpActivityVariants(engine);
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS
