// The places that hand a link or a downloaded attachment to the desktop (#2702, #2703), driven end to end on
// Linux with a stand-in `xdg-open` on PATH: what it receives, that a failed launch is reported, and that the
// frame tick reaps it. SystemOpener.test.cpp and ExternalUrlPolicyPure.test.cpp cover the parts on their own.

#include <doctest/doctest.h>

#include "../support/FakeAttachmentAppUpdateDeps.h"
#include "../support/ScopedTempDir.h"
#include "../support/TestEnvGuard.h"

#include "AppController.h"
#include "AttachmentAppUpdateService.h"
#include "AttachmentDiskCache.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "ExternalUrlPolicyPure.h"
#include "SystemOpener.h"
#include "Ui/ExternalUrlOpen.h"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

namespace opener = smatchet::system_opener;

namespace {

// PATH holds only this directory while the guard lives, so the real xdg-open is never started.
class OnlyThisDirOnPath {
  public:
    explicit OnlyThisDirOnPath(const std::string& dir) {
        const char* const path = std::getenv("PATH");
        had_ = path != nullptr;
        saved_ = had_ ? path : "";
        ::setenv("PATH", dir.c_str(), 1);
    }
    ~OnlyThisDirOnPath() {
        if (had_) {
            ::setenv("PATH", saved_.c_str(), 1);
        } else {
            ::unsetenv("PATH");
        }
    }
    OnlyThisDirOnPath(const OnlyThisDirOnPath&) = delete;
    OnlyThisDirOnPath& operator=(const OnlyThisDirOnPath&) = delete;

  private:
    bool had_ = false;
    std::string saved_;
};

// An `xdg-open` that writes its argument count and first argument to `<dir>/opened`.
void InstallFakeOpener(const std::string& dir) {
    const std::string script = dir + "/xdg-open";
    std::ofstream(script) << "#!/bin/sh\nprintf '%s %s' \"$#\" \"$1\" > '" << dir << "/opened'\n";
    REQUIRE(::chmod(script.c_str(), 0700) == 0);
}

std::string OpenedArgument(const std::string& dir) {
    std::ifstream in(dir + "/opened");
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool TickUntilOpenersReaped(AppController& app) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline) {
        app.TickAllContexts();
        if (opener::OutstandingForTest() == 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

const char* const kAttachmentUrl = "https://acme.atlassian.net/rest/api/3/attachment/content/1";

// A configured Jira site with `kAttachmentUrl` already saved, so opening it needs no network.
void SeedSavedAttachment(AttachmentAppUpdateService& service) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = "acme.atlassian.net";
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
    smatchet::attachments::FetchedAttachment file;
    file.Bytes = "pixels";
    file.Mime = "image/png";
    const std::string ns = smatchet::cache_keys::JiraSiteCacheKey(ConfigManager::Load(), "acme.atlassian.net");
    REQUIRE(service.AttachmentCache()->Store(ns, kAttachmentUrl, "shot.png", file).has_value());
}

} // namespace

TEST_CASE("a link reaches the system opener encoded, as one argument, and the frame tick reaps the opener") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedTempDir bin("smatchet_fake_opener_");
    InstallFakeOpener(bin.Path());
    const OnlyThisDirOnPath path(bin.Path());
    AppController app;

    REQUIRE(ExternalUrlOpen::Open("https://example.com/a\"b;$(c)", "test"));
    REQUIRE(TickUntilOpenersReaped(app));
    CHECK(OpenedArgument(bin.Path()) == "1 https://example.com/a%22b;$(c)");
}

TEST_CASE("a refused link never reaches the system opener") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedTempDir bin("smatchet_fake_opener_");
    InstallFakeOpener(bin.Path());
    const OnlyThisDirOnPath path(bin.Path());

    CHECK_FALSE(ExternalUrlOpen::Open("file:///etc/passwd", "test"));
    CHECK_FALSE(ExternalUrlOpen::Open("https://exa\xE2\x80\x8Bmple.com/", "test"));
    CHECK(opener::OutstandingForTest() == 0);
}

TEST_CASE("a link reports failure when the system has no opener") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedTempDir empty("smatchet_no_opener_");
    const OnlyThisDirOnPath path(empty.Path());

    CHECK_FALSE(ExternalUrlOpen::Open("https://example.com/", "test"));
}

TEST_CASE("the host URL handler receives the encoded link, and only one that still passes the policy") {
    AppController app;
    std::vector<std::string> opened;
    app.SetOpenUrlHandler([&opened](const std::string& url) { opened.push_back(url); });

    app.OpenUrl("https://example.com/<x>");
    REQUIRE(opened.size() == 1);
    CHECK(opened.front() == "https://example.com/%3Cx%3E");

    // Allowed as written, too long once encoded: the host's own check would refuse it without a word.
    std::string grows = "https://example.com/";
    grows.append(smatchet::urlpolicy::kMaxExternalUrlBytes - grows.size(), '"');
    REQUIRE(smatchet::urlpolicy::IsExternalUrlAllowed(grows));
    app.OpenUrl(grows);
    app.OpenUrl("javascript:alert(1)");
    CHECK(opened.size() == 1);
}

TEST_CASE("a saved attachment opens in the system viewer") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService service(deps);
    SeedSavedAttachment(service);
    smatchet_tests::ScopedTempDir bin("smatchet_fake_opener_");
    InstallFakeOpener(bin.Path());
    const OnlyThisDirOnPath path(bin.Path());
    AppController app;

    std::string error;
    REQUIRE(service.OpenAttachmentInSystemViewer(kAttachmentUrl, "shot.png", "image/png", &error, nullptr));
    CHECK(error.empty());
    REQUIRE(TickUntilOpenersReaped(app));
    const std::string opened = OpenedArgument(bin.Path());
    CHECK(opened.compare(0, 3, "1 /") == 0);
    CHECK(opened.find("shot.png") != std::string::npos);
}

TEST_CASE("an attachment whose viewer cannot be started reports the failure") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService service(deps);
    SeedSavedAttachment(service);
    smatchet_tests::ScopedTempDir empty("smatchet_no_opener_");
    const OnlyThisDirOnPath path(empty.Path());

    std::string error;
    bool fellBackToUrl = true;
    CHECK_FALSE(service.OpenAttachmentInSystemViewer(kAttachmentUrl, "shot.png", "image/png", &error, &fellBackToUrl));
    CHECK(error == "The file downloaded but the system viewer failed to launch.");
    CHECK_FALSE(fellBackToUrl); // the download worked, so the URL is not opened as well
    CHECK(deps.OpenUrlCalls.empty());
}
