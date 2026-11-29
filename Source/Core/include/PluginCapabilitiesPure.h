#pragma once

// Pure (header-only, ImGui-free) helpers over the plugin capability contract, so a doctest can
// drive them with fake plugins without linking PluginHost.cpp (which needs AppController).

#include "IPlugin.h"
#include "PluginCapabilities.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace smatchet {
namespace plugins {

using PreferencesPageEntry = std::pair<const IPlugin*, IPluginPreferencesPage*>;

/// Stable sort by IPluginPreferencesPage::PreferencesOrder ascending, then strcmp on
/// IPlugin::Id(). Every entry must hold two non-null pointers.
inline void SortPreferencesPages(std::vector<PreferencesPageEntry>& pages) {
    std::stable_sort(pages.begin(), pages.end(), [](const PreferencesPageEntry& a, const PreferencesPageEntry& b) {
        const int oa = a.second->PreferencesOrder();
        const int ob = b.second->PreferencesOrder();
        if (oa != ob) {
            return oa < ob;
        }
        return std::strcmp(a.first->Id(), b.first->Id()) < 0;
    });
}

} // namespace plugins
} // namespace smatchet
