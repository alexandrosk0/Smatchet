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

/// Call on the UI thread once per frame. Hands a read-only mode that changed in `d.cfg`, by whatever control, to the
/// write guards at once (ConfigManager::PublishReadOnlyMode): they read the saved settings, and the save comes later.
void PublishReadOnlyChange(UiDrawSession& d);

/// Call on the UI thread when the tracker first answered with working credentials. Records that, ends the read-only
/// mode a first run starts with unless the mode was chosen meanwhile (#2952), and queues the save.
void NoteFirstConnection(UiDrawSession& d);

} // namespace ui
} // namespace smatchet

#endif // SMATCHET_UI_LIVE_CONFIG_KEY_H
