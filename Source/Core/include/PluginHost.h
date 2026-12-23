#pragma once

#include "IPlugin.h"
#include "PluginCapabilities.h"
#include "PluginCapabilitiesPure.h"
#include <memory>
#include <string>
#include <vector>

class AppController;
class IAppThreading;
struct TrackerConfig;
struct UiDrawSession;
#if defined(SMATCHET_WITH_MCP)
#include "McpServerStatus.h"
#endif

class PluginHost {
  public:
    void Register(std::unique_ptr<IPlugin> plugin);

    void OnEarlyInit(AppController& app);
    void OnStart(AppController& app);
    void OnDraw(AppController& app);
    void OnStop();

    /// UI thread. Draws every registered IPluginPreferencesPage whose category matches, in
    /// (PreferencesOrder, Id) order. Capabilities are re-queried on every call and never cached.
    /// Catches and LOG_ERRORs a throwing page and disables that page (by plugin Id) for the
    /// session. A page that throws inside a PrefsSection or Begin/End leaves that ImGui stack
    /// unbalanced: shipping builds recover (ImGui error recovery), assert-enabled builds assert.
    /// No-op with zero plugins.
    void DrawPreferencesPages(IAppThreading& app, UiDrawSession& d, const char* categoryId);

    /// UI thread. Draws every IPluginMainWindowBanner in registration order; returns true when
    /// any banner asked for a save. A throwing banner is logged once and disabled for the session
    /// (same ImGui-stack caveat as DrawPreferencesPages).
    bool DrawMainWindowBanners(IAppThreading& app, TrackerConfig& cfg);

    /// The pages DrawPreferencesPages would draw for `categoryId`, already sorted: capabilities
    /// re-queried now, plugins whose page was disabled by a throw skipped. Pointers are borrowed
    /// and valid only until the plugin list or a plugin changes (never cache them). Public so a
    /// doctest can assert filtering and order without a UiDrawSession.
    std::vector<smatchet::plugins::PreferencesPageEntry> CollectPreferencesPages(const char* categoryId) const;

#if defined(SMATCHET_WITH_MCP)
    /** Add/remove MCP plugin when config changes (UI thread; after first OnStart). */
    void SyncMcpPluginWithConfig(AppController& app, const TrackerConfig& cfg);
    /// For an instance launched with `--ephemeral`: its MCP server stays on, on `port`, whatever the settings say.
    /// The process that spawned it knows only that port, and the saved settings describe the user's own instance.
    void PinMcpEndpoint(int port) { pinnedMcpPort_ = port; }
    McpServerStatus GetMcpServerStatus() const;
#endif

  private:
    static bool IsDisabled(const std::vector<std::string>& disabled, const char* pluginId);

    std::vector<std::unique_ptr<IPlugin>> plugins_;
    std::vector<std::string> disabledPages_;   ///< plugin Ids whose preferences page threw
    std::vector<std::string> disabledBanners_; ///< plugin Ids whose banner threw
#if defined(SMATCHET_WITH_MCP)
    int pinnedMcpPort_ = 0;     ///< PinMcpEndpoint; 0 = the settings decide
    std::string mcpSpawnToken_; ///< token an MCP plugin adopted, for the one that replaces it
    bool on_start_completed_ = false;
#endif
};
