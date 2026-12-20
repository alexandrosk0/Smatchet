#ifndef SMATCHET_UI_LIVE_CONFIG_KEY_H
#define SMATCHET_UI_LIVE_CONFIG_KEY_H

#include <string>

struct UiDrawSession;

namespace smatchet {
namespace ui {

/// Call on the UI thread right after a command changed the setting `jsonKey` (its smatchet_config.json name) in
/// `d.cfg`. Some settings have a second live copy: the window-open flags, the logger, and the Preferences fields of
/// the activity section. The UI copies the first and the last back into `d.cfg` while it draws, so a copy left at the
/// old value would undo the command. Every other key needs nothing here.
void SyncSessionWithConfigKey(UiDrawSession& d, const std::string& jsonKey);

} // namespace ui
} // namespace smatchet

#endif // SMATCHET_UI_LIVE_CONFIG_KEY_H
