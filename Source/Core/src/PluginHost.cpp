#include "PluginHost.h"
#include "AppController.h"
#include "ConfigManager.h"
#include "Logger.h"

#if defined(SMATCHET_WITH_MCP)
#include "PluginMcpStatusCapability.h"
#endif

#include <algorithm>
#include <cstring>
#include <exception>
#include <string>
#include <utility>

void PluginHost::Register(std::unique_ptr<IPlugin> plugin) {
    if (plugin) {
        plugins_.push_back(std::move(plugin));
    }
}

void PluginHost::OnEarlyInit(AppController& app) {
    for (size_t i = 0; i < plugins_.size(); ++i) {
        try {
            auto& p = plugins_[i];
            p->OnEarlyInit(app);
        } catch (const std::exception& ex) {
            LOG_ERROR("PluginHost::OnEarlyInit plugin[%zu] exception: %s", i, ex.what());
        } catch (...) {
            LOG_ERROR("PluginHost::OnEarlyInit plugin[%zu] unknown exception", i);
        }
    }
}

void PluginHost::OnStart(AppController& app) {
    for (size_t i = 0; i < plugins_.size(); ++i) {
        try {
            auto& p = plugins_[i];
            p->OnStart(app);
        } catch (const std::exception& ex) {
            LOG_ERROR("PluginHost::OnStart plugin[%zu] exception: %s", i, ex.what());
        } catch (...) {
            LOG_ERROR("PluginHost::OnStart plugin[%zu] unknown exception", i);
        }
    }
#if defined(SMATCHET_WITH_MCP)
    on_start_completed_ = true;
#endif
}

void PluginHost::OnDraw(AppController& app) {
    for (size_t i = 0; i < plugins_.size(); ++i) {
        try {
            auto& p = plugins_[i];
            p->OnDraw(app);
        } catch (const std::exception& ex) {
            LOG_ERROR("PluginHost::OnDraw plugin[%zu] exception: %s", i, ex.what());
        } catch (...) {
            LOG_ERROR("PluginHost::OnDraw plugin[%zu] unknown exception", i);
        }
    }
}

void PluginHost::OnStop() {
    for (size_t i = 0; i < plugins_.size(); ++i) {
        try {
            auto& p = plugins_[i];
            p->OnStop();
        } catch (const std::exception& ex) {
            LOG_ERROR("PluginHost::OnStop plugin[%zu] exception: %s", i, ex.what());
        } catch (...) {
            LOG_ERROR("PluginHost::OnStop plugin[%zu] unknown exception", i);
        }
    }
#if defined(SMATCHET_WITH_MCP)
    on_start_completed_ = false;
#endif
}

bool PluginHost::IsDisabled(const std::vector<std::string>& disabled, const char* pluginId) {
    return std::find(disabled.begin(), disabled.end(), pluginId) != disabled.end();
}

std::vector<smatchet::plugins::PreferencesPageEntry> PluginHost::CollectPreferencesPages(const char* categoryId) const {
    std::vector<smatchet::plugins::PreferencesPageEntry> pages;
    if (categoryId == nullptr) {
        return pages;
    }
    // Re-queried each call (a cached capability pointer would dangle if SyncMcpPluginWithConfig
    // removed the plugin). The vector allocates only when a page actually matches.
    for (const std::unique_ptr<IPlugin>& p : plugins_) {
        if (!p || IsDisabled(disabledPages_, p->Id())) {
            continue;
        }
        IPluginPreferencesPage* page = QueryPluginCapability<IPluginPreferencesPage>(*p);
        if (page != nullptr && std::strcmp(page->PreferencesCategoryId(), categoryId) == 0) {
            pages.emplace_back(p.get(), page);
        }
    }
    smatchet::plugins::SortPreferencesPages(pages);
    return pages;
}

void PluginHost::DrawPreferencesPages(IAppThreading& app, UiDrawSession& d, const char* categoryId) {
    if (plugins_.empty()) {
        return;
    }
    const std::vector<smatchet::plugins::PreferencesPageEntry> pages = CollectPreferencesPages(categoryId);
    for (const smatchet::plugins::PreferencesPageEntry& entry : pages) {
        try {
            entry.second->DrawPreferencesPage(app, d);
        } catch (const std::exception& ex) {
            LOG_ERROR("PluginHost: preferences page of plugin '%s' threw (%s); disabled for this session",
                      entry.first->Id(), ex.what());
            disabledPages_.emplace_back(entry.first->Id());
        } catch (...) {
            LOG_ERROR("PluginHost: preferences page of plugin '%s' threw an unknown exception; disabled for this "
                      "session",
                      entry.first->Id());
            disabledPages_.emplace_back(entry.first->Id());
        }
    }
}

bool PluginHost::DrawMainWindowBanners(IAppThreading& app, TrackerConfig& cfg) {
    bool wantsSave = false;
    for (const std::unique_ptr<IPlugin>& p : plugins_) {
        if (!p || IsDisabled(disabledBanners_, p->Id())) {
            continue;
        }
        IPluginMainWindowBanner* banner = QueryPluginCapability<IPluginMainWindowBanner>(*p);
        if (banner == nullptr) {
            continue;
        }
        try {
            wantsSave = banner->DrawMainWindowBanner(app, cfg) || wantsSave;
        } catch (const std::exception& ex) {
            LOG_ERROR("PluginHost: banner of plugin '%s' threw (%s); disabled for this session", p->Id(), ex.what());
            disabledBanners_.emplace_back(p->Id());
        } catch (...) {
            LOG_ERROR("PluginHost: banner of plugin '%s' threw an unknown exception; disabled for this session",
                      p->Id());
            disabledBanners_.emplace_back(p->Id());
        }
    }
    return wantsSave;
}

#if defined(SMATCHET_WITH_MCP)
McpServerStatus PluginHost::GetMcpServerStatus() const {
    // Ask each plugin for its McpStatus capability so the host doesn't need RTTI / a McpPlugin
    // include. Only McpPlugin implements it; other plugins answer nullptr and are skipped.
    for (size_t i = 0; i < plugins_.size(); ++i) {
        if (!plugins_[i]) {
            continue;
        }
        IPluginMcpStatus* cap = QueryPluginCapability<IPluginMcpStatus>(*plugins_[i]);
        McpServerStatus s;
        if (cap != nullptr && cap->TryGetMcpStatusSnapshot(s)) {
            return s;
        }
    }
    return McpServerStatus();
}

void PluginHost::SetMcpPluginFactory(McpPluginFactory factory) { mcpFactory_ = std::move(factory); }

void PluginHost::RememberMcpSpawnToken(IPlugin& mcp) {
    IPluginMcpStatus* cap = QueryPluginCapability<IPluginMcpStatus>(mcp);
    const McpAdoptedSpawnToken adopted = cap != nullptr ? cap->AdoptedSpawnToken() : McpAdoptedSpawnToken();
    if (!adopted.Token.empty()) {
        mcpSpawnToken_ = adopted;
    }
}

void PluginHost::HandOverMcpSpawnToken(IPlugin& mcp) const {
    if (IPluginMcpStatus* cap = QueryPluginCapability<IPluginMcpStatus>(mcp)) {
        cap->InheritSpawnToken(mcpSpawnToken_);
    }
}

bool PluginHost::McpNeedsRestart(IPlugin& mcp, const TrackerConfig& cfg) const {
    if (mcp.NeedsRestart(cfg)) {
        return true;
    }
    if (pinnedMcpPort_ == 0) {
        return false;
    }
    IPluginMcpStatus* cap = QueryPluginCapability<IPluginMcpStatus>(mcp);
    McpServerStatus status;
    return cap != nullptr && cap->TryGetMcpStatusSnapshot(status) && status.ListenEnded;
}

void PluginHost::SyncMcpPluginWithConfig(AppController& app, const TrackerConfig& cfg) {
    if (pinnedMcpPort_ != 0 && (!cfg.McpEnabled || cfg.McpPort != pinnedMcpPort_)) {
        TrackerConfig pinned = cfg;
        pinned.McpEnabled = true;
        pinned.McpPort = pinnedMcpPort_;
        LOG_INFO("PluginHost: spawned instance: MCP stays on, on port %d, whatever the settings say", pinnedMcpPort_);
        SyncMcpPluginWithConfig(app, pinned);
        return;
    }

    const auto mcpIt = std::find_if(plugins_.begin(), plugins_.end(), [](const std::unique_ptr<IPlugin>& p) {
        return p && std::strcmp(p->Id(), "mcp") == 0;
    });
    const size_t mcpIndex = mcpIt != plugins_.end() ? static_cast<size_t>(mcpIt - plugins_.begin()) : plugins_.size();
    bool hasMcp = mcpIndex < plugins_.size();
    if (hasMcp) {
        RememberMcpSpawnToken(*plugins_[mcpIndex]);
    }
    const int port = (cfg.McpPort >= 1 && cfg.McpPort <= 65535) ? cfg.McpPort : SmatchetDefaults::Mcp::kDefaultPort;

    if (cfg.McpEnabled) {
        bool needFresh = !hasMcp;
        if (hasMcp) {
            needFresh = McpNeedsRestart(*plugins_[mcpIndex], cfg);
        }

        if (needFresh && !mcpFactory_) {
            LOG_ERROR("PluginHost: the MCP server cannot start: this program registered no MCP plugin factory");
            app.AppendMcpActivity("MCP: could not start (this build has no MCP plugin).");
            return;
        }

        // Built before the old one is stopped, so a factory that fails leaves the running server alone. The
        // settings are what Preferences shows, not the running value `Load` still gives.
        std::unique_ptr<IPlugin> fresh = needFresh ? mcpFactory_(port, cfg) : nullptr;
        if (needFresh && !fresh) {
            LOG_ERROR("PluginHost: the MCP plugin factory returned nothing (port %d)", port);
            app.AppendMcpActivity("MCP: could not start (the plugin was not created).");
            return;
        }

        if (needFresh && hasMcp) {
            try {
                plugins_[mcpIndex]->OnStop();
            } catch (const std::exception& ex) {
                LOG_ERROR("PluginHost::SyncMcpPluginWithConfig OnStop exception: %s", ex.what());
            } catch (...) {
                LOG_ERROR("PluginHost::SyncMcpPluginWithConfig OnStop unknown exception");
            }
            plugins_.erase(plugins_.begin() + static_cast<std::ptrdiff_t>(mcpIndex));
            hasMcp = false;
            app.AppendMcpActivity("MCP: plugin stopped (restart for config change).");
        }

        if (needFresh) {
            plugins_.push_back(std::move(fresh));
            if (on_start_completed_) {
                auto& p = plugins_.back();
                HandOverMcpSpawnToken(*p);
                try {
                    p->OnStart(app);
                } catch (const std::exception& ex) {
                    LOG_ERROR("PluginHost::SyncMcpPluginWithConfig OnStart exception: %s", ex.what());
                } catch (...) {
                    LOG_ERROR("PluginHost::SyncMcpPluginWithConfig OnStart unknown exception");
                }
            }
            LOG_INFO("PluginHost: MCP server started (port %d)", port);
            app.AppendMcpActivity(std::string("MCP: plugin started (port ") + std::to_string(port) + ").");
        }
        return;
    }

    if (hasMcp) {
        try {
            plugins_[mcpIndex]->OnStop();
        } catch (const std::exception& ex) {
            LOG_ERROR("PluginHost::SyncMcpPluginWithConfig OnStop exception: %s", ex.what());
        } catch (...) {
            LOG_ERROR("PluginHost::SyncMcpPluginWithConfig OnStop unknown exception");
        }
        plugins_.erase(plugins_.begin() + static_cast<std::ptrdiff_t>(mcpIndex));
        LOG_INFO("PluginHost: MCP server stopped");
        app.AppendMcpActivity("MCP: plugin stopped (disabled in config).");
    }
}
#endif
