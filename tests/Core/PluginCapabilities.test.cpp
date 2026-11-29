// PluginCapabilities doctests — the COM-style capability query on IPlugin and the pure page
// ordering helper. docs/plans/whisper-prefs-plugin-surface.md S1.
//
// Header-only: PluginHost.cpp needs AppController and is not linked into this rig, so the
// PluginHost-level behaviour (filtering, throw-disable, banners, MCP status) is covered by the
// bucket-E test tests/ui/plugin_surface_host.test.cpp.

#include "Commands/IAppThreading.h"
#include "Config/ConfigManager.h" // TrackerConfig
#include "IPlugin.h"
#include "PluginCapabilities.h"
#include "PluginCapabilitiesPure.h"

#include <doctest/doctest.h>

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace {

using smatchet::plugins::PreferencesPageEntry;

// A plugin that implements no capability: every query must answer nullptr.
class BarePlugin final : public IPlugin {
  public:
    const char* Id() const override { return "bare"; }
};

// Two capability bases after IPlugin: the capability subobjects sit at non-zero offsets, so a
// `return this;` implementation would hand back the wrong subobject.
class TwoBasePlugin final : public IPlugin, public IPluginPreferencesPage, public IPluginMainWindowBanner {
  public:
    TwoBasePlugin(const char* id, int order) : id_(id), order_(order) {}
    const char* Id() const override { return id_; }
    void* QueryCapability(PluginCapabilityId id) override {
        switch (id) {
        case PluginCapabilityId::PreferencesPage:
            return static_cast<IPluginPreferencesPage*>(this);
        case PluginCapabilityId::MainWindowBanner:
            return static_cast<IPluginMainWindowBanner*>(this);
        default:
            return nullptr;
        }
    }
    const char* PreferencesCategoryId() const override { return "ai_voice"; }
    int PreferencesOrder() const override { return order_; }
    void DrawPreferencesPage(IAppThreading&, UiDrawSession&) override {}
    bool DrawMainWindowBanner(IAppThreading&, TrackerConfig&) override { return bannerResult_; }

    bool bannerResult_ = true;

  private:
    const char* id_;
    int order_;
};

// IPlugin LAST: now IPlugin itself is the base at a non-zero offset.
class CapabilitiesFirstPlugin final : public IPluginMainWindowBanner, public IPluginPreferencesPage, public IPlugin {
  public:
    const char* Id() const override { return "caps-first"; }
    void* QueryCapability(PluginCapabilityId id) override {
        if (id == PluginCapabilityId::MainWindowBanner) {
            return static_cast<IPluginMainWindowBanner*>(this);
        }
        if (id == PluginCapabilityId::PreferencesPage) {
            return static_cast<IPluginPreferencesPage*>(this);
        }
        return nullptr;
    }
    const char* PreferencesCategoryId() const override { return "ai_voice"; }
    int PreferencesOrder() const override { return 7; }
    void DrawPreferencesPage(IAppThreading&, UiDrawSession&) override {}
    bool DrawMainWindowBanner(IAppThreading&, TrackerConfig&) override { return false; }
};

// Never posts or launches: the fakes under test ignore the threading facet.
class NullThreading final : public IAppThreading {
  public:
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { fn(); }
    void LaunchBackgroundTask(std::function<void()> task) override { task(); }
};

} // namespace

TEST_CASE("capability ids are append-only and stable") {
    CHECK(static_cast<unsigned int>(PluginCapabilityId::McpStatus) == 1u);
    CHECK(static_cast<unsigned int>(PluginCapabilityId::PreferencesPage) == 2u);
    CHECK(static_cast<unsigned int>(PluginCapabilityId::MainWindowBanner) == 3u);
    CHECK(IPluginPreferencesPage::CapabilityId() == PluginCapabilityId::PreferencesPage);
    CHECK(IPluginMainWindowBanner::CapabilityId() == PluginCapabilityId::MainWindowBanner);
}

TEST_CASE("a plugin without capabilities answers nullptr for every query") {
    BarePlugin p;
    CHECK(QueryPluginCapability<IPluginPreferencesPage>(p) == nullptr);
    CHECK(QueryPluginCapability<IPluginMainWindowBanner>(p) == nullptr);
    CHECK(p.QueryCapability(PluginCapabilityId::McpStatus) == nullptr);
    CHECK(p.QueryCapability(static_cast<PluginCapabilityId>(0xFFFFu)) == nullptr); // unknown id
}

TEST_CASE("QueryPluginCapability returns the right subobject under multiple inheritance") {
    TwoBasePlugin p("two-base", 100);
    IPlugin& asPlugin = p;

    IPluginPreferencesPage* page = QueryPluginCapability<IPluginPreferencesPage>(asPlugin);
    IPluginMainWindowBanner* banner = QueryPluginCapability<IPluginMainWindowBanner>(asPlugin);
    REQUIRE(page != nullptr);
    REQUIRE(banner != nullptr);

    // Pointer identity against the compiler's own derived-to-base conversion.
    CHECK(page == static_cast<IPluginPreferencesPage*>(&p));
    CHECK(banner == static_cast<IPluginMainWindowBanner*>(&p));
    // The two capability subobjects are distinct bases.
    CHECK(static_cast<void*>(page) != static_cast<void*>(banner));

    // Behaviour through each pointer proves the vtable is the matching base's.
    CHECK(page->PreferencesOrder() == 100);
    CHECK(std::string(page->PreferencesCategoryId()) == "ai_voice");
    NullThreading threading;
    TrackerConfig cfg;
    p.bannerResult_ = true;
    CHECK(banner->DrawMainWindowBanner(threading, cfg));
    p.bannerResult_ = false;
    CHECK_FALSE(banner->DrawMainWindowBanner(threading, cfg));
}

TEST_CASE("the right subobject comes back when IPlugin is not the first base") {
    CapabilitiesFirstPlugin p;
    IPlugin& asPlugin = p;
    // IPlugin sits at a non-zero offset here, so a void* taken from the IPlugin pointer would be
    // wrong for either capability.
    IPluginMainWindowBanner* banner = QueryPluginCapability<IPluginMainWindowBanner>(asPlugin);
    IPluginPreferencesPage* page = QueryPluginCapability<IPluginPreferencesPage>(asPlugin);
    REQUIRE(banner != nullptr);
    REQUIRE(page != nullptr);
    CHECK(banner == static_cast<IPluginMainWindowBanner*>(&p));
    CHECK(page == static_cast<IPluginPreferencesPage*>(&p));
    CHECK(static_cast<void*>(&asPlugin) != static_cast<void*>(page));
    CHECK(page->PreferencesOrder() == 7);
    NullThreading threading;
    TrackerConfig cfg;
    CHECK_FALSE(banner->DrawMainWindowBanner(threading, cfg));
}

TEST_CASE("SortPreferencesPages orders by PreferencesOrder, then by plugin Id") {
    TwoBasePlugin late("zeta", 200);
    TwoBasePlugin earlyB("beta", 100);
    TwoBasePlugin earlyA("alpha", 100);
    TwoBasePlugin core("core", 0);

    std::vector<PreferencesPageEntry> pages;
    pages.emplace_back(&late, static_cast<IPluginPreferencesPage*>(&late));
    pages.emplace_back(&earlyB, static_cast<IPluginPreferencesPage*>(&earlyB));
    pages.emplace_back(&core, static_cast<IPluginPreferencesPage*>(&core));
    pages.emplace_back(&earlyA, static_cast<IPluginPreferencesPage*>(&earlyA));

    smatchet::plugins::SortPreferencesPages(pages);

    REQUIRE(pages.size() == 4u);
    CHECK(std::string(pages[0].first->Id()) == "core");
    CHECK(std::string(pages[1].first->Id()) == "alpha"); // tie at 100 breaks on Id
    CHECK(std::string(pages[2].first->Id()) == "beta");
    CHECK(std::string(pages[3].first->Id()) == "zeta");
}

TEST_CASE("SortPreferencesPages handles empty and single-entry lists") {
    std::vector<PreferencesPageEntry> none;
    smatchet::plugins::SortPreferencesPages(none);
    CHECK(none.empty());

    TwoBasePlugin only("only", 100);
    std::vector<PreferencesPageEntry> one;
    one.emplace_back(&only, static_cast<IPluginPreferencesPage*>(&only));
    smatchet::plugins::SortPreferencesPages(one);
    REQUIRE(one.size() == 1u);
    CHECK(std::string(one[0].first->Id()) == "only");
}
