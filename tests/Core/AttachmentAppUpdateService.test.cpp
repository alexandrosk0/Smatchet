// AttachmentAppUpdateService bucket-A tests — exercise the attachment-open dispatch + app-version
// helpers extracted from AppController (god-object decomposition Phase 4) through the
// IAttachmentAppUpdateDeps interface bundle. Tests drive the service against a
// FakeAttachmentAppUpdateDeps fixture (header-only: a plain HostCallbacks struct tests populate +
// recorded OpenUrl / RequestAppQuit side effects) so no AppController, ImGui, cpr, HTTP, or SQLite
// surface is touched.
//
// Scope note: the network paths (CheckForAppUpdate, DownloadAndLaunchInstallerUpdate, and the
// download step inside OpenAttachment / OpenAttachmentInSystemViewer / DownloadAttachmentForPreview)
// make live cpr calls and are not run here; the update check and the download guards have their own
// file, AppUpdateCheck.test.cpp. These tests cover
// the deterministic, pre-download decision logic that is reachable without a network: the collection-handler dispatch,
// the no-handler URL fallback, and the preview-handler early-rejection branches. The compile-time
// version helpers are covered too (non-empty contract).
//
// Per-case isolation: every TEST_CASE constructs its own FakeAttachmentAppUpdateDeps + fresh
// AttachmentAppUpdateService. No statics, no shared world state, no order dependencies.

#include "../support/FakeAttachmentAppUpdateDeps.h"
#include "../support/ScopedTempDir.h"
#include "../support/TestEnvGuard.h"

#include "AttachmentAppUpdateService.h"
#include "ConfigManager.h"
#include "Types/AttachmentTypes.h"

#include <doctest/doctest.h>
#if defined(_WIN32)
#include <windows.h>
#endif

#include <atomic>
#include <memory>
#include <string>
#include <vector>

using smatchet_tests::FakeAttachmentAppUpdateDeps;

// ---------------------------------------------------------------------------
// ShowAttachmentCollection — host collection handler dispatch.
// ---------------------------------------------------------------------------
TEST_CASE("ShowAttachmentCollection dispatches to the host collection handler when present") {
    FakeAttachmentAppUpdateDeps deps;
    std::vector<AttachmentDescriptor> captured;
    deps.HostImpl.AttachmentCollection = [&captured](const std::vector<AttachmentDescriptor>& a) { captured = a; };
    AttachmentAppUpdateService svc(deps);

    std::vector<AttachmentDescriptor> attachments;
    AttachmentDescriptor d;
    d.Filename = "a.png";
    d.Url = "https://example.com/a.png";
    d.MimeType = "image/png";
    attachments.push_back(d);

    svc.ShowAttachmentCollection(attachments);

    CHECK(captured.size() == 1);
    CHECK(captured.front().Filename == "a.png");
    // The collection handler consumed it; no URL-open fallback fired.
    CHECK(deps.OpenUrlCalls.empty());
}

TEST_CASE("ShowAttachmentCollection on empty input is a no-op") {
    FakeAttachmentAppUpdateDeps deps;
    bool handlerCalled = false;
    deps.HostImpl.AttachmentCollection = [&handlerCalled](const std::vector<AttachmentDescriptor>&) {
        handlerCalled = true;
    };
    AttachmentAppUpdateService svc(deps);

    svc.ShowAttachmentCollection({});

    CHECK_FALSE(handlerCalled);
    CHECK(deps.OpenUrlCalls.empty());
}

TEST_CASE("ShowAttachmentCollection with no collection handler falls back to opening the first URL") {
    // No collection handler AND no viewer/preview handler → OpenAttachment opens the URL directly.
    FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService svc(deps);

    std::vector<AttachmentDescriptor> attachments;
    AttachmentDescriptor d;
    d.Url = "https://example.com/first.bin";
    attachments.push_back(d);

    svc.ShowAttachmentCollection(attachments);

    REQUIRE(deps.OpenUrlCalls.size() == 1);
    CHECK(deps.OpenUrlCalls.front() == "https://example.com/first.bin");
}

// ---------------------------------------------------------------------------
// OpenAttachment — handler selection / fallback (pre-download branches only).
// ---------------------------------------------------------------------------
TEST_CASE("OpenAttachment with no viewer/preview handler opens the URL directly") {
    FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService svc(deps);

    CHECK(svc.OpenAttachment("https://example.com/file.pdf", "file.pdf", "application/pdf") ==
          AttachmentOpenOutcome::OpenedInBrowser);

    REQUIRE(deps.OpenUrlCalls.size() == 1);
    CHECK(deps.OpenUrlCalls.front() == "https://example.com/file.pdf");
    deps.OpenUrlStarts = false;
    CHECK(svc.OpenAttachment("https://example.com/file.pdf", "file.pdf", "application/pdf") ==
          AttachmentOpenOutcome::NotOpened);
}

TEST_CASE("OpenAttachment with an empty URL is a no-op") {
    FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService svc(deps);

    CHECK(svc.OpenAttachment("", "x", "image/png") == AttachmentOpenOutcome::NotOpened);

    CHECK(deps.OpenUrlCalls.empty());
}

// ---------------------------------------------------------------------------
// DownloadAttachmentForPreview — early-rejection branches (no network reached).
// ---------------------------------------------------------------------------
TEST_CASE("DownloadAttachmentForPreview rejects when no preview handler is set") {
    FakeAttachmentAppUpdateDeps deps; // HostImpl.AttachmentPreview left unset
    AttachmentAppUpdateService svc(deps);

    std::string err;
    const bool ok = svc.DownloadAttachmentForPreview("https://example.com/a.png", "a.png", "image/png", &err);

    CHECK_FALSE(ok);
    CHECK(err == "Preview handler is unavailable.");
    CHECK(deps.OpenUrlCalls.empty());
}

TEST_CASE("DownloadAttachmentForPreview rejects an unsupported mime type before any download") {
    FakeAttachmentAppUpdateDeps deps;
    deps.HostImpl.AttachmentPreview = [](const std::string&, const std::string&, const std::string&,
                                         const std::string&) { return true; };
    AttachmentAppUpdateService svc(deps);

    std::string err;
    const bool ok = svc.DownloadAttachmentForPreview("https://example.com/a.pdf", "a.pdf", "application/pdf", &err);

    CHECK_FALSE(ok);
    CHECK(err == "Attachment is not a supported image type.");
}

// The update-check and attachment-download byte caps are the shared CappedBodyAccumulator, pinned in
// CappedBodyAccumulator.test.cpp.

// ---------------------------------------------------------------------------
// Version helpers — compile-time constants, non-empty contract.
// ---------------------------------------------------------------------------
TEST_CASE("GetAppVersion and GetGitHubReleaseRepo return non-empty compile-time defaults") {
    FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService svc(deps);

    CHECK_FALSE(svc.GetAppVersion().empty());
    CHECK_FALSE(svc.GetGitHubReleaseRepo().empty());
    // The release repo default carries the owner/name shape.
    CHECK(svc.GetGitHubReleaseRepo().find('/') != std::string::npos);
}

// ---------------------------------------------------------------------------
// AttachmentCache — bound to the current user data directory, rebuilt when it moves.
// ---------------------------------------------------------------------------
TEST_CASE("AttachmentCache is bound to the user data directory and rebinds when it moves") {
    smatchet_tests::TestEnvGuard env;
    FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService svc(deps);

    const std::string firstDir = ConfigManager::GetUserDataDirectory();
    const auto first = svc.AttachmentCache();
    REQUIRE(first != nullptr);
    CHECK(first->UserDataDir() == firstDir);
    CHECK(svc.AttachmentCache() == first); // unchanged directory: the same cache

    // A storage-mode switch moves the user data folder; the next call must not keep serving the old one.
    smatchet_tests::ScopedTempDir moved("smatchet_attachment_rebind_");
    ConfigManager::SetUserDataDirectory(moved.Path() + "/");
    const auto second = svc.AttachmentCache();
    REQUIRE(second != nullptr);
    CHECK(second != first);
    CHECK(second->UserDataDir() == ConfigManager::GetUserDataDirectory());
    CHECK(second->UserDataDir() != firstDir);
    CHECK(first->UserDataDir() == firstDir); // the old handle stays valid for its holder
    ConfigManager::SetUserDataDirectory(firstDir);
}

TEST_CASE("PurgeLocalAttachmentCache removes every downloaded copy of the current cache") {
    smatchet_tests::TestEnvGuard env;
    FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService svc(deps);
    CHECK(svc.PurgeLocalAttachmentCache() == 0); // nothing downloaded yet

    smatchet::attachments::FetchedAttachment bytes;
    bytes.Bytes = "pixels";
    bytes.Mime = "image/png";
    const auto cache = svc.AttachmentCache();
    REQUIRE(cache->Store("Jira@a.atlassian.net#aaaaaaaaaaaa", "https://a.atlassian.net/1", "one", bytes).has_value());
    REQUIRE(cache->Store("", "https://a.atlassian.net/2", "two", bytes).has_value());
    CHECK(svc.PurgeLocalAttachmentCache() == 2);
    smatchet::attachments::LocalAttachment hit;
    CHECK_FALSE(cache->Lookup("Jira@a.atlassian.net#aaaaaaaaaaaa", "https://a.atlassian.net/1", hit));
}

// ---------------------------------------------------------------------------
// The host allowlist in front of the authenticated download.
// ---------------------------------------------------------------------------
namespace {

const char* const kHostRefused = "Attachment host is not allowlisted.";
// What a URL that passed the host check reports here: no API token is configured, so nothing is ever sent.
const char* const kHostAccepted = "Missing Jira credentials/domain.";

// The error `url` ends with on both ways to a download: the in-app preview and the system viewer.
void CheckAttachmentHost(const std::string& url, const std::string& expected) {
    CAPTURE(url);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = "acme.atlassian.net";
    cfg.ApiToken.clear();
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
    REQUIRE(ConfigManager::Load().ApiToken.empty());

    FakeAttachmentAppUpdateDeps deps;
    deps.HostImpl.AttachmentPreview = [](const std::string&, const std::string&, const std::string&,
                                         const std::string&) { return true; };
    AttachmentAppUpdateService svc(deps);
    std::string previewError;
    CHECK_FALSE(svc.DownloadAttachmentForPreview(url, "a.png", "image/png", &previewError));
    CHECK(previewError == expected);
    std::string viewerError;
    CHECK_FALSE(svc.OpenAttachmentInSystemViewer(url, "a.png", "image/png", &viewerError, nullptr));
    CHECK(viewerError == expected);
}

} // namespace

TEST_CASE("an attachment is downloaded only from the configured Jira site or Atlassian's media host") {
    smatchet_tests::TestEnvGuard env;
    CheckAttachmentHost("https://acme.atlassian.net/rest/api/3/attachment/content/1", kHostAccepted);
    CheckAttachmentHost("https://ACME.atlassian.net:443/a.png?x=a@b", kHostAccepted);
    CheckAttachmentHost("https://media.acme.atlassian.net/a.png", kHostAccepted);
    CheckAttachmentHost("https://api.media.atlassian.com/file/1/binary", kHostAccepted);

    CheckAttachmentHost("https://evil.example/a.png", kHostRefused);
    CheckAttachmentHost("https://acme.atlassian.net.evil.example/a.png", kHostRefused);
    CheckAttachmentHost("https://evilacme.atlassian.net/a.png", kHostRefused);
    CheckAttachmentHost("https://evil.example/@acme.atlassian.net/a.png", kHostRefused);
}

TEST_CASE("an attachment URL whose host is ambiguous is refused before anything is sent" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;
    // Everything up to the last '@' is a user name and password, not the host the request goes to.
    CheckAttachmentHost("https://acme.atlassian.net:x@evil.example/a.png", kHostRefused);
    CheckAttachmentHost("https://acme.atlassian.net:443@evil.example:8443/a.png", kHostRefused);
    CheckAttachmentHost("https://api.media.atlassian.com:x@evil.example", kHostRefused);
    CheckAttachmentHost("https://acme.atlassian.net:x@evil.example?y=1", kHostRefused);
    CheckAttachmentHost("https://a:b@acme.atlassian.net:x@evil.example/", kHostRefused);
    CheckAttachmentHost("https://user:pass@acme.atlassian.net/a.png", kHostRefused); // the right host, still refused
    // URL parsers disagree on where these hosts end. curl stops at a NUL and skips a third slash.
    std::string nul = "https://evil.example";
    nul.push_back('\0');
    CheckAttachmentHost(nul + ".acme.atlassian.net/a.png", kHostRefused);
    CheckAttachmentHost("https:///evil.example/a.png", kHostRefused);
    CheckAttachmentHost("https://[acme.atlassian.net].evil.example/a.png", kHostRefused);
    CheckAttachmentHost("https://acme.atlassian.net:.evil.example/a.png", kHostRefused);
    CheckAttachmentHost("https://evil.example\\.acme.atlassian.net/a.png", kHostRefused);
    CheckAttachmentHost("https://evil.example%2F.acme.atlassian.net/a.png", kHostRefused);
    CheckAttachmentHost("https://evil.example\t.acme.atlassian.net/a.png", kHostRefused);
    CheckAttachmentHost("https://evil.example .acme.atlassian.net/a.png", kHostRefused);
}

// ---- DownloadAndLaunchInstallerUpdate: cancelled before anything is fetched -----------------------
// The same check runs during the download and again right before the installer starts.

TEST_CASE("the installer is not fetched or started once the app is closing or the download was cancelled") {
    FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService svc(deps);
    const auto cancel = std::make_shared<std::atomic<bool>>(false);
    SUBCASE("the app is closing") { deps.ShuttingDownImpl = true; }
    SUBCASE("the user cancelled") { cancel->store(true); }
    const VoidResult r = svc.DownloadAndLaunchInstallerUpdate("https://updates.invalid/x-windows-setup.exe",
                                                              "x-windows-setup.exe", cancel);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error() == "Download cancelled.");
    CHECK(deps.RequestAppQuitCalls == 0);
}

TEST_CASE("a failed download says it was opened in the browser only when the browser was started (#2897)") {
    smatchet_tests::TestEnvGuard env;
    FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService svc(deps);
    const std::string url = "https://elsewhere.example/a.png"; // refused before any request is made
    std::string error;
    bool fellBackToUrl = false;
    CHECK_FALSE(svc.OpenAttachmentInSystemViewer(url, "a.png", "image/png", &error, &fellBackToUrl));
    CHECK(fellBackToUrl);
    CHECK(deps.OpenUrlCalls.size() == 1);

    deps.OpenUrlStarts = false;
    CHECK_FALSE(svc.OpenAttachmentInSystemViewer(url, "a.png", "image/png", &error, &fellBackToUrl));
    CHECK_FALSE(fellBackToUrl);
    CHECK(deps.OpenUrlCalls.size() == 2);
    CHECK(error.find("browser") != std::string::npos);
}

#if defined(_WIN32)
TEST_CASE("the installer can be written to a temporary folder outside the system code page (#2973)") {
    smatchet_tests::TestEnvGuard env;
    const wchar_t* const names[] = {L"TMP", L"TEMP"};
    std::wstring old[2];
    for (int i = 0; i < 2; ++i) {
        std::vector<wchar_t> value(32767);
        old[i].assign(value.data(), GetEnvironmentVariableW(names[i], value.data(), 32767));
    }
    wchar_t base[MAX_PATH + 1] = {};
    REQUIRE(GetTempPathW(MAX_PATH + 1, base) > 0);
    // Devanagari: no ANSI code page of Windows has it.
    const std::wstring dir = std::wstring(base) + L"smatchet_\x0915_" + std::to_wstring(GetCurrentProcessId());
    REQUIRE(CreateDirectoryW(dir.c_str(), nullptr) != FALSE);
    for (const wchar_t* name : names) {
        SetEnvironmentVariableW(name, dir.c_str());
    }

    FakeAttachmentAppUpdateDeps deps;
    AttachmentAppUpdateService svc(deps);
    // The app closes after the check that comes before anything else. The next check follows the creation of the
    // file: a second one proves it was created, and no request is sent.
    deps.ShutsDownAfterChecks = 1;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.UpdateGithubRepo = "owner/repo";
    ConfigManager::Save(cfg);
    const VoidResult result = svc.DownloadAndLaunchInstallerUpdate(
        "https://github.com/owner/repo/releases/download/v1/x-windows-setup.exe", "x-windows-setup.exe", nullptr);

    for (int i = 0; i < 2; ++i) {
        SetEnvironmentVariableW(names[i], old[i].empty() ? nullptr : old[i].c_str());
    }
    const bool leftEmpty = RemoveDirectoryW(dir.c_str()) != FALSE; // the partial file was deleted
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == "Download cancelled.");
    CHECK(deps.ShutdownChecks == 2);
    CHECK(leftEmpty);
    CHECK(deps.RequestAppQuitCalls == 0);
}
#endif
