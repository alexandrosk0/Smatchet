// For the programs in tests/live, which build on POSIX only: forgets the app's own SMATCHET_* variables.

#ifndef SMATCHET_TESTS_SUPPORT_FORGET_APP_SETTINGS_H
#define SMATCHET_TESTS_SUPPORT_FORGET_APP_SETTINGS_H

#include <cstdlib>
#include <string>
#include <vector>

#include <unistd.h> // environ

namespace smatchet_tests {

/// Call it before the first ConfigManager::Load(), in every client too: there SMATCHET_TRACKER_BASE_URL,
/// SMATCHET_TRACKER_TOKEN and the like win over the saved settings, so a test key could go to another server, or a
/// check could write to a real account. The SMATCHET_*_LIVE_* variables, which the live programs read, stay.
inline void ForgetAppSettings() {
    std::vector<std::string> names;
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
        const std::string text = *entry;
        const std::string name = text.substr(0, text.find('='));
        if (name.compare(0, 9, "SMATCHET_") == 0 && name.find("_LIVE_") == std::string::npos) {
            names.push_back(name);
        }
    }
    for (const std::string& name : names) {
        ::unsetenv(name.c_str());
    }
}

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_SUPPORT_FORGET_APP_SETTINGS_H
