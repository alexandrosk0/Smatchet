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
#include "UiThreadAffinity.h"
#include "SmatchetToast.h"
#include "Ui/ExternalUrlOpen.h"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <utility>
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

// A configured Jira site with `kAttachmentUrl` already saved under `fileName`, so opening it needs no network.
void SeedSavedAttachment(AttachmentAppUpdateService& service, const std::string& fileName = "shot.png") {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = "acme.atlassian.net";
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
    smatchet::attachments::FetchedAttachment file;
    file.Bytes = "pixels";
    file.Mime = "image/png";
    const std::string ns = smatchet::cache_keys::JiraSiteCacheKey(ConfigManager::Load(), "acme.atlassian.net");
    REQUIRE(service.AttachmentCache()->Store(ns, kAttachmentUrl, fileName, file).has_value());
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

namespace {

// Installs a launcher for one test and restores the platform's own after it.
struct ScopedSystemLauncher {
    explicit ScopedSystemLauncher(ExternalUrlOpen::SystemLauncher launcher) {
        ExternalUrlOpen::SetSystemLauncher(std::move(launcher));
    }
    ~ScopedSystemLauncher() { ExternalUrlOpen::SetSystemLauncher(ExternalUrlOpen::SystemLauncher()); }
    ScopedSystemLauncher(const ScopedSystemLauncher&) = delete;
    ScopedSystemLauncher& operator=(const ScopedSystemLauncher&) = delete;
};

} // namespace

TEST_CASE("a host's launcher gets the checked, encoded link in place of the desktop opener") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedTempDir bin("smatchet_fake_opener_");
    InstallFakeOpener(bin.Path());
    const OnlyThisDirOnPath path(bin.Path());
    std::vector<std::string> got;
    {
        const ScopedSystemLauncher launcher([&got](const std::string& url) {
            got.push_back(url);
            return true;
        });
        CHECK(ExternalUrlOpen::Open("https://example.com/a\"b", "test"));
        CHECK(ExternalUrlOpen::Open("mailto:someone@example.com", "test"));
        // The policy runs first: a refused link never reaches the host.
        CHECK_FALSE(ExternalUrlOpen::Open("file:///etc/passwd", "test"));
        CHECK_FALSE(ExternalUrlOpen::Open("intent://example.com#Intent;scheme=https;end", "test"));
        CHECK_FALSE(ExternalUrlOpen::Open("content://com.example/secret", "test"));
        CHECK_FALSE(ExternalUrlOpen::Open("javascript:alert(1)", "test"));
    }
    REQUIRE(got.size() == 2);
    CHECK(got[0] == "https://example.com/a%22b");
    CHECK(got[1] == "mailto:someone@example.com");
    CHECK(opener::OutstandingForTest() == 0); // the desktop opener was not started beside it
    CHECK(OpenedArgument(bin.Path()).empty());

    // Cleared again, the platform's own opener is back.
    AppController app;
    REQUIRE(ExternalUrlOpen::Open("https://example.com/", "test"));
    REQUIRE(TickUntilOpenersReaped(app));
    CHECK(OpenedArgument(bin.Path()) == "1 https://example.com/");
}

TEST_CASE("a host launcher that cannot open the link is reported like a failed launch") {
    smatchet_tests::TestEnvGuard env;
    UiThreadAffinity::SetUiThread(); // toasts belong to the UI thread; this thread stands for it
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    toasts.DismissAllLive();
    toasts.ClearHistory();
    {
        const ScopedSystemLauncher refuses([](const std::string&) { return false; });
        CHECK_FALSE(ExternalUrlOpen::Open("https://example.com/", "test"));
    }
    {
        const ScopedSystemLauncher throws([](const std::string&) -> bool { throw std::runtime_error("no activity"); });
        CHECK_FALSE(ExternalUrlOpen::Open("https://example.com/", "test"));
    }
    CHECK(toasts.History().size() == 2); // each said the link was not opened
    toasts.DismissAllLive();
    toasts.ClearHistory();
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

TEST_CASE("an item without a web address says so instead of doing nothing (#2956)") {
    UiThreadAffinity::SetUiThread(); // toasts belong to the UI thread; this thread stands for it
    AppController app;
    int opened = 0;
    app.SetOpenUrlHandler([&opened](const std::string&) { ++opened; });
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    toasts.DismissAllLive();
    toasts.ClearHistory();

    app.OpenUrl("");
    CHECK(opened == 0);
    REQUIRE(toasts.History().size() == 1);
    CHECK_FALSE(toasts.History().back().Message.empty());
    toasts.DismissAllLive();
    toasts.ClearHistory();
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

TEST_CASE("an attachment that could run is shown in its folder, never handed to the opener" *
          doctest::test_suite("[high-risk]")) {
    // The file name and bytes are another person's. `xdg-open` on a `.desktop` launcher or a script can
    // run it, so the opener must receive the folder and nothing else.
    // (A name with no extension is not in this list: the cache saves it with the extension of its
    // content type, so what reaches the opener is judged by that saved name.)
    const char* const names[] = {"run.desktop", "invoice.pdf.sh", "setup.exe", "macro.docm", "archive.jar"};
    for (const char* name : names) {
        CAPTURE(name);
        smatchet_tests::TestEnvGuard env;
        smatchet_tests::FakeAttachmentAppUpdateDeps deps;
        AttachmentAppUpdateService service(deps);
        SeedSavedAttachment(service, name);
        smatchet_tests::ScopedTempDir bin("smatchet_fake_opener_");
        InstallFakeOpener(bin.Path());
        const OnlyThisDirOnPath path(bin.Path());
        AppController app;

        std::string error;
        bool fellBackToUrl = true;
        std::string revealMessage;
        REQUIRE(service.OpenAttachmentInSystemViewer(kAttachmentUrl, name, "application/octet-stream", &error,
                                                     &fellBackToUrl, &revealMessage));
        CHECK(revealMessage ==
              AttachmentRevealMessage(smatchet::attachments::AttachmentOpenVerdict::RevealInFolder, name));
        CHECK(revealMessage.find(name) != std::string::npos);
        CHECK_FALSE(fellBackToUrl);
        CHECK(error.empty());
        REQUIRE(TickUntilOpenersReaped(app));
        const std::string opened = OpenedArgument(bin.Path());
        REQUIRE(opened.compare(0, 3, "1 /") == 0);
        const std::string target = opened.substr(2);
        CHECK(target.find(name) == std::string::npos); // the file itself was not passed
        struct stat info;
        REQUIRE(::stat(target.c_str(), &info) == 0);
        CHECK(S_ISDIR(info.st_mode));
        CHECK(deps.OpenUrlCalls.empty());
    }
}

TEST_CASE("a display-only attachment reports that it opened, not that it was revealed") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService service(deps);
    SeedSavedAttachment(service);
    smatchet_tests::ScopedTempDir bin("smatchet_fake_opener_");
    InstallFakeOpener(bin.Path());
    const OnlyThisDirOnPath path(bin.Path());
    AppController app;

    std::string revealMessage = "stale";
    REQUIRE(service.OpenAttachmentInSystemViewer(kAttachmentUrl, "shot.png", "image/png", nullptr, nullptr,
                                                 &revealMessage));
    CHECK(revealMessage.empty());
    REQUIRE(TickUntilOpenersReaped(app));
    CHECK(OpenedArgument(bin.Path()).find("shot.png") != std::string::npos);
}

TEST_CASE("OpenAttachment tells a file that opened from one that was only shown in its folder") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::FakeAttachmentAppUpdateDeps deps;
    int viewed = 0;
    deps.HostImpl.AttachmentViewer = [&viewed](const std::string&, const std::string&, const std::string&) {
        ++viewed;
    };
    AttachmentAppUpdateService service(deps);
    smatchet_tests::ScopedTempDir bin("smatchet_fake_opener_");
    AppController app;

    SeedSavedAttachment(service, "shot.png");
    CHECK(service.OpenAttachment(kAttachmentUrl, "shot.png", "image/png") == AttachmentOpenOutcome::OpenedInViewer);
    CHECK(viewed == 1);
    SeedSavedAttachment(service, "setup.exe");
    {
        const OnlyThisDirOnPath path(bin.Path()); // no opener in it yet
        CHECK(service.OpenAttachment(kAttachmentUrl, "setup.exe", "application/octet-stream") ==
              AttachmentOpenOutcome::NotOpened);
    }
    InstallFakeOpener(bin.Path());
    const OnlyThisDirOnPath path(bin.Path());
    CHECK(service.OpenAttachment(kAttachmentUrl, "setup.exe", "application/octet-stream") ==
          AttachmentOpenOutcome::ShownInFolder);
    CHECK(viewed == 1);
    REQUIRE(TickUntilOpenersReaped(app));
}

TEST_CASE("a copy that could not be marked as a download is explained differently from a type that is never opened") {
    using smatchet::attachments::AttachmentOpenVerdict;
    const std::string unmarked = AttachmentRevealMessage(AttachmentOpenVerdict::RevealUnmarked, "spec.docx");
    CHECK(unmarked.find("\"spec.docx\" could not be marked as a download") == 0);
    CHECK(unmarked != AttachmentRevealMessage(AttachmentOpenVerdict::RevealInFolder, "spec.docx"));
}
