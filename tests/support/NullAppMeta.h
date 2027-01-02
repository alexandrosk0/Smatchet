#ifndef SMATCHET_TESTS_SUPPORT_NULL_APP_META_H
#define SMATCHET_TESTS_SUPPORT_NULL_APP_META_H

#include "Interfaces/IAppMeta.h"

#include <string>

namespace smatchet_tests {

/// An app with a version and nothing else.
class NullAppMeta : public IAppMeta {
  public:
    std::string GetAppVersion() const override { return "1.2.3-test"; }
    std::string GetGitHubReleaseRepo() const override { return std::string(); }
    void RequestAppQuit() const override {}
    AppUpdateInfo CheckForAppUpdate(bool) const override { return AppUpdateInfo(); }
    void OpenUrl(const std::string&) const override {}
};

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_SUPPORT_NULL_APP_META_H
