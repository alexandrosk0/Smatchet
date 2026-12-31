#pragma once

// Capability contract between core and plugins (ImGui-free, GLFW-free, no feature gates).
//
// A plugin advertises optional surfaces through IPlugin::QueryCapability instead of one
// virtual per surface, so IPlugin's vtable stays identical across feature-flag states and
// a new surface adds a capability, not a vtable slot on every plugin.

class IAppThreading;
struct UiDrawSession;
struct TrackerConfig;
class IPlugin;

/// Stable numeric ids. Append-only; never renumber (future DLL ABI).
enum class PluginCapabilityId : unsigned int {
    McpStatus = 1,
    PreferencesPage = 2,
    MainWindowBanner = 3,
};

/// Preferences right-pane contribution. UI thread only.
class IPluginPreferencesPage {
  public:
    static PluginCapabilityId CapabilityId() { return PluginCapabilityId::PreferencesPage; }
    /// SmatchetPrefsSchema category id this page draws into (e.g. "ai_voice"). Must name a
    /// category the core preferences window already draws; a page that names any other id never
    /// matches a category the host draws, so it is never shown.
    virtual const char* PreferencesCategoryId() const = 0;
    /// Ascending sort key within the category. Core-owned sections draw first (implicit
    /// order 0..99); plugins use >= 100. Ties break on IPlugin::Id().
    virtual int PreferencesOrder() const = 0;
    /// Draws the page body: one or more PrefsSection(d, "<schema section id>", ...) blocks.
    /// Must not block (Pillar 2: background work via app.LaunchBackgroundTask +
    /// PostToMainThread) and must not throw.
    virtual void DrawPreferencesPage(IAppThreading& app, UiDrawSession& d) = 0;

  protected:
    virtual ~IPluginPreferencesPage() = default; // never deleted through the capability
};

/// Pre-dock-space banner slot under the menu bar / toolbar. UI thread only.
class IPluginMainWindowBanner {
  public:
    static PluginCapabilityId CapabilityId() { return PluginCapabilityId::MainWindowBanner; }
    /// Draws the banner when the plugin wants it (the plugin owns the visibility test, e.g.
    /// !cfg.WhisperSetupCompleted). Returns true when cfg changed and must be persisted; the host
    /// does that through the debounced async save (MarkPrefsDirty), never a synchronous
    /// ConfigManager::Save on the render path.
    virtual bool DrawMainWindowBanner(IAppThreading& app, TrackerConfig& cfg) = 0;

  protected:
    virtual ~IPluginMainWindowBanner() = default;
};

/// Typed query. nullptr when the plugin lacks the capability. Defined in IPlugin.h.
template <typename Cap> Cap* QueryPluginCapability(IPlugin& p);
