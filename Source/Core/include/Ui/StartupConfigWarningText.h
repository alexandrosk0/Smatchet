#pragma once

#include "ConfigManager.h"
#include "SmatchetLocalization.h"

#include <string>

namespace smatchet {
namespace ui {

/// The startup toast text for a settings file that exists but is not in use; empty when there is nothing to warn about.
/// The two cases need opposite advice: a damaged file is replaced by the next save, an unreadable one is never saved
/// over in this session (#2646).
inline std::string StartupConfigWarningText(const ConfigManager::StartupConfigWarning& warning) {
    if (warning.FileName.empty()) {
        return std::string();
    }
    return warning.Unreadable
               ? SmatchetLocalization::Format(
                     "config.unreadable",
                     "Your settings file (%s) could not be opened, so defaults are in use. To protect it, "
                     "changes to settings are not saved in this session. Make sure no other program holds the "
                     "file and that you have access to it, then restart Smatchet.",
                     warning.FileName.c_str())
               : SmatchetLocalization::Format(
                     "config.parse_failed",
                     "Your settings file (%s) could not be read, so defaults are in use. Fix the file, or open "
                     "Preferences and Save to rewrite it.",
                     warning.FileName.c_str());
}

/// The toast text for smatchet_views.json or smatchet_panes.json when it exists but is not in use (#2898).
inline std::string LayoutFileWarningText(const ConfigManager::StartupConfigWarning& warning) {
    return warning.Unreadable
               ? SmatchetLocalization::Format(
                     "layout.unreadable",
                     "The file with your saved views or panes (%s) could not be opened, so defaults are in use. To "
                     "protect it, changes to it are not saved in this session. Make sure no other program holds the "
                     "file and that you have access to it, then restart Smatchet.",
                     warning.FileName.c_str())
               : SmatchetLocalization::Format(
                     "layout.damaged",
                     "The file with your saved views or panes (%s) is damaged, so defaults are in use. Before it is "
                     "replaced, a copy is kept next to it with \"corrupt\" in its name.",
                     warning.FileName.c_str());
}

} // namespace ui
} // namespace smatchet
