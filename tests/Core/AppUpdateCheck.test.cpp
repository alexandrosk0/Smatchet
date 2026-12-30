// The in-app updater's update check and the guards in front of its download (release gate R8, audit
// finding 6): what AttachmentAppUpdateService does with the release list and with a download address.
//
// No test here reaches GitHub. The cases that make the service's own request send it to a proxy nobody
// listens on, so they pin the failure path: the check fails as an answer of its own and the application keeps
// working. The same file runs in SmatchetTests (Windows, where coverage is measured) and in
// SmatchetCommandsTests (the binary that runs on Linux).

#include "../support/FakeAttachmentAppUpdateDeps.h"
#include "../support/ScopedEnvVar.h"
#include "../support/TestEnvGuard.h"

#include "AttachmentAppUpdateService.h"
#include "ConfigManager.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>

using smatchet_tests::FakeAttachmentAppUpdateDeps;

namespace {

bool StartsWith(const std::string& text, const std::string& prefix) {
    return text.compare(0, prefix.size(), prefix) == 0;
}

// The repository the updater asks: the saved setting, which is what the product reads.
std::string ConfiguredReleaseRepo() { return ConfigManager::Load().UpdateGithubRepo; }

} // namespace

TEST_CASE("update check: an unreachable GitHub is reported as a failed check and nothing is thrown") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedEnvVars vars;
    smatchet_tests::RouteAllRequestsToDeadProxy(vars);
    FakeAttachmentAppUpdateDeps deps;
    const AttachmentAppUpdateService svc(deps);

    for (int attempt = 0; attempt < 2; ++attempt) {
        CAPTURE(attempt);
        const auto started = std::chrono::steady_clock::now();
        AppUpdateInfo info;
        REQUIRE_NOTHROW(info = svc.CheckForAppUpdate(attempt == 1));
        const auto took = std::chrono::steady_clock::now() - started;
        // The failure is an answer of its own: not "you are up to date", and no update offered.
        CHECK_FALSE(info.Ok);
        CHECK_FALSE(info.UpdateAvailable);
        CHECK(StartsWith(info.Error, "Update check failed: "));
        // The transport failed. Every message for an answer that did arrive names GitHub, so this
        // case cannot pass by reaching the real service and being turned away.
        CAPTURE(info.Error);
        CHECK(info.Error.find("GitHub") == std::string::npos);
        CHECK(info.CurrentVersion == svc.GetAppVersion());
        CHECK(info.LatestVersion.empty());
        CHECK(info.InstallerAsset.DownloadUrl.empty());
        // Bounded by the request's own limits (5 s to connect, 15 s in all): the caller's worker
        // comes back.
        CHECK(took < std::chrono::seconds(20));
    }
    CHECK(deps.RequestAppQuitCalls == 0);
}

TEST_CASE("update check: the release repository is an owner/name pair") {
    FakeAttachmentAppUpdateDeps deps;
    const AttachmentAppUpdateService svc(deps);
    const std::string repo = svc.GetGitHubReleaseRepo();
    const std::size_t slash = repo.find('/');
    REQUIRE(slash != std::string::npos);
    CHECK(slash > 0);
    CHECK(slash + 1 < repo.size());
    CHECK(repo.find('/', slash + 1) == std::string::npos);
}

TEST_CASE("installer download: an address that is not a release file of the repository is refused before any request") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedEnvVars vars;
    smatchet_tests::RouteAllRequestsToDeadProxy(vars); // a request, if one were made, would fail differently
    FakeAttachmentAppUpdateDeps deps;
    const AttachmentAppUpdateService svc(deps);
    const std::string repo = ConfiguredReleaseRepo();
    REQUIRE_FALSE(repo.empty());
    const auto cancel = std::make_shared<std::atomic<bool>>(false);

    SUBCASE("no address") {
        const VoidResult r = svc.DownloadAndLaunchInstallerUpdate("", "x-windows-setup.exe", cancel);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "Missing installer download URL.");
    }
    SUBCASE("another host, another repository, plain http, a port, a path that climbs") {
        const std::string addresses[] = {
            "https://example.com/" + repo + "/releases/download/v9.9.9/x-windows-setup.exe",
            "https://github.com/someone/else/releases/download/v9.9.9/x-windows-setup.exe",
            "http://github.com/" + repo + "/releases/download/v9.9.9/x-windows-setup.exe",
            "https://github.com:8443/" + repo + "/releases/download/v9.9.9/x-windows-setup.exe",
            "https://github.com/" + repo + "/releases/download/v9.9.9/../x-windows-setup.exe",
            "https://github.com/" + repo + "/archive/x-windows-setup.exe",
            "http://127.0.0.1:1/" + repo + "/releases/download/v9.9.9/x-windows-setup.exe",
        };
        for (const std::string& address : addresses) {
            CAPTURE(address);
            const VoidResult r = svc.DownloadAndLaunchInstallerUpdate(address, "x-windows-setup.exe", cancel);
            REQUIRE_FALSE(r.has_value());
            CHECK(StartsWith(r.error(), "Update was not applied: the download address is not a release file of "));
        }
    }
    // Nothing was started, so the application is not asked to make room for an installer.
    CHECK(deps.RequestAppQuitCalls == 0);
}

#if !defined(_WIN32)
TEST_CASE("installer download: outside Windows a release file is not fetched at all") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedEnvVars vars;
    smatchet_tests::RouteAllRequestsToDeadProxy(vars);
    FakeAttachmentAppUpdateDeps deps;
    const AttachmentAppUpdateService svc(deps);
    const std::string address =
        "https://github.com/" + ConfiguredReleaseRepo() + "/releases/download/v9.9.9/x-windows-setup.exe";
    const VoidResult r = svc.DownloadAndLaunchInstallerUpdate(address, "x-windows-setup.exe",
                                                              std::make_shared<std::atomic<bool>>(false));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error() == "Installer updates are currently supported only on Windows.");
    CHECK(deps.RequestAppQuitCalls == 0);
}
#endif
