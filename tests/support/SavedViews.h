#ifndef SMATCHET_TESTS_SUPPORT_SAVED_VIEWS_H
#define SMATCHET_TESTS_SUPPORT_SAVED_VIEWS_H

#include "ConfigManager.h"

namespace smatchet_tests {

/// Makes `views` the content of the views file. False when it was not written.
inline bool StoreViewsFile(const PersistentViewsFile& views) {
    return ConfigManager::UpdatePersistentViews([&views](PersistentViewsFile& stored) {
               stored = views;
               return true;
           }) == ConfigManager::ViewsUpdate::Stored;
}

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_SUPPORT_SAVED_VIEWS_H
