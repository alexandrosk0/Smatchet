// The grid priority-icon resolve orchestration (LaunchIconResolve, its in-flight claim, the DR28 failure backoff and
// the priority negative memo in SmatchetFieldIconRender.cpp), driven headless through the real grid entry point
// `TryGetInlineFieldIconTexture` on a real AppController. The fetch, the tracker domain, the clock and the task
// launcher are replaced through the module's test seams, so no ImGui frame, network or worker thread is involved:
// the bucket-E twin (tests/ui/priority_icon_bad_bytes.test.cpp) runs the same path inside the live app.
//
// Every case serves bytes that do not decode, so no texture is ever uploaded (no GPU needed) and every resolve
// ends as a failure. The priority value carries an iconUrl and no name, so the iconUrl is the only candidate.

#include <doctest/doctest.h>

#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "Logger.h"
#include "SmatchetFieldIconDiskCache.h"
#include "SmatchetFieldIconRender.h"
#include "TrackerFieldSchema.h"

#include <atomic>
#include <fstream>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

#include <ghc/filesystem.hpp>

namespace {

constexpr long long kBackoffMs = 5LL * 60LL * 1000LL; // kIconFetchNegativeBackoff
constexpr int kManyFrames = 50;

std::atomic<long long> g_fakeNowMs(1000000000LL);
std::atomic<int> g_launches(0);

long long FakeNowMs() { return g_fakeNowMs.load(); }

void DropUnrunLauncher(std::function<void()> task) {
    g_launches.fetch_add(1);
    (void)task; // destroyed unrun when this returns, as LaunchBackgroundTask does once shutdown has begun
}

void ThrowingLauncher(std::function<void()> task) {
    (void)task;
    g_launches.fetch_add(1);
    throw std::runtime_error("no thread available");
}

void InlineLauncher(std::function<void()> task) {
    g_launches.fetch_add(1);
    task();
}

// Installs every seam for one case and restores production on every exit path.
class SeamGuard {
  public:
    SeamGuard(SmatchetFieldIconRender::IconTaskLauncherFn launcher, const std::string& domain,
              std::shared_ptr<std::atomic<int>> fetches)
        : fetches_(std::move(fetches)) {
        g_launches.store(0);
        g_fakeNowMs.store(1000000000LL);
        SmatchetFieldIconRender::SetIconClockForTest(&FakeNowMs);
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(launcher);
        SmatchetFieldIconRender::SetPriorityIconDomainForTest(domain);
        const std::shared_ptr<std::atomic<int>> counter = fetches_;
        SmatchetFieldIconRender::SetIconFetchFnForTest(
            [counter](const std::string&) -> Result<SmatchetFieldIconDiskCache::IconBytes> {
                counter->fetch_add(1);
                const std::string body = "these bytes are not an image";
                return Result<SmatchetFieldIconDiskCache::IconBytes>::Ok(
                    SmatchetFieldIconDiskCache::IconBytes(body.begin(), body.end()));
            });
    }
    ~SeamGuard() {
        SmatchetFieldIconRender::SetIconFetchFnForTest(SmatchetFieldIconDiskCache::FetchFn());
        SmatchetFieldIconRender::SetPriorityIconDomainForTest(std::string());
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(nullptr);
        SmatchetFieldIconRender::SetIconClockForTest(nullptr);
    }
    SeamGuard(const SeamGuard&) = delete;
    SeamGuard& operator=(const SeamGuard&) = delete;

  private:
    std::shared_ptr<std::atomic<int>> fetches_;
};

// One grid-cell lookup of the priority value whose only candidate is `iconPath` on the test domain.
bool DrawOnce(const AppController& app, const std::string& iconPath) {
    TrackerField field;
    field.Id = "priority";
    const std::string raw = std::string("{\"iconUrl\":\"") + iconPath + "\"}";
    SmatchetLoadedIconTexture icon;
    std::string error;
    return SmatchetFieldIconRender::TryGetInlineFieldIconTexture(app, field, raw, icon, error);
}

void DrawFrames(const AppController& app, const std::string& iconPath, int frames) {
    for (int i = 0; i < frames; ++i) {
        CHECK_FALSE(DrawOnce(app, iconPath)); // bad bytes never produce a texture
    }
}

// A runtime asset directory of its own; the environment guard only sets the user data directory.
class AssetDirectoryScope {
  public:
    explicit AssetDirectoryScope(const std::string& directory) { ConfigManager::SetRuntimeAssetDirectory(directory); }
    ~AssetDirectoryScope() { ConfigManager::SetRuntimeAssetDirectory(std::string()); }
    AssetDirectoryScope(const AssetDirectoryScope&) = delete;
    AssetDirectoryScope& operator=(const AssetDirectoryScope&) = delete;
};

// True when a log entry after the first `before` ones contains `text`.
bool LoggedSince(std::size_t before, const std::string& text) {
    const std::vector<LogEntry> entries = Logger::Instance().GetEntriesSnapshot();
    for (std::size_t i = before; i < entries.size(); ++i) {
        if (entries[i].message.find(text) != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("Field icon: a resolve task dropped unrun releases its in-flight key") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const auto fetches = std::make_shared<std::atomic<int>>(0);
    const SeamGuard seams(&DropUnrunLauncher, "https://icon-drop.example.invalid", fetches);
    const std::string iconPath = "/images/icons/priorities/drop-unrun-probe.png";

    CHECK_FALSE(DrawOnce(app, iconPath));
    CHECK(g_launches.load() == 1);
    // The dropped task recorded no failure, so the next frame must launch again. A leaked in-flight key would
    // report "still loading" for the rest of the session and never launch.
    CHECK_FALSE(DrawOnce(app, iconPath));
    CHECK(g_launches.load() == 2);
    CHECK(fetches->load() == 0);
}

TEST_CASE("Field icon: a throwing launch backs off, then retries once after the window") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const auto fetches = std::make_shared<std::atomic<int>>(0);
    const SeamGuard seams(&ThrowingLauncher, "https://icon-throw.example.invalid", fetches);
    const std::string iconPath = "/images/icons/priorities/throwing-launch-probe.png";

    DrawFrames(app, iconPath, kManyFrames);
    CHECK(g_launches.load() == 1); // the failed launch is backed off, not retried every frame

    g_fakeNowMs.fetch_add(kBackoffMs + 1);
    DrawFrames(app, iconPath, kManyFrames);
    // A relaunch after the window shows both that the backoff expires and that the throw released the key.
    CHECK(g_launches.load() == 2);
    CHECK(fetches->load() == 0);
}

TEST_CASE("Field icon: a failed fetch is retried exactly once after the five-minute backoff") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const auto fetches = std::make_shared<std::atomic<int>>(0);
    const SeamGuard seams(&InlineLauncher, "https://icon-clock.example.invalid", fetches);
    const std::string iconPath = "/images/icons/priorities/negative-memo-clock-probe.png";

    DrawFrames(app, iconPath, kManyFrames);
    REQUIRE(fetches->load() == 1); // one fetch, then the failure backoff and the negative memo hold

    g_fakeNowMs.fetch_add(kBackoffMs - 1);
    DrawFrames(app, iconPath, kManyFrames);
    CHECK(fetches->load() == 1); // still inside the window

    g_fakeNowMs.fetch_add(2);
    DrawFrames(app, iconPath, kManyFrames);
    CHECK(fetches->load() == 2); // past the window: exactly one more fetch, then backed off again
    CHECK(g_launches.load() == 2);
}

TEST_CASE("Field icon: an icon a script names is loaded from the tracker's site or the asset folder") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const auto fetches = std::make_shared<std::atomic<int>>(0);
    const SeamGuard seams(&InlineLauncher, "https://icon-site.example.invalid", fetches);

    SUBCASE("a URL on the tracker's site is fetched") {
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(
            app, "https://icon-site.example.invalid/icons/script-named.png", 16.0f, 16.0f)); // the bytes are no image
        CHECK(g_launches.load() == 1);
        CHECK(fetches->load() == 1);
    }
    SUBCASE("a file under the asset folder is read") {
        const std::string base = ConfigManager::GetRuntimeAssetDirectory();
        REQUIRE_FALSE(base.empty());
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, base + "no-such-script-icon.png", 16.0f, 16.0f));
        CHECK(g_launches.load() == 1); // accepted: a worker looked for it
        CHECK(fetches->load() == 0);
    }
    SUBCASE("a site that was just saved applies once a worker has read it") {
        const char* const url = "https://icon-saved.example.invalid/icons/a.png";
        const char* const other = "https://icon-saved.example.invalid/icons/b.png";
        SmatchetFieldIconRender::SetPriorityIconDomainForTest(std::string()); // read the saved configuration
        const auto drawBoth = [&](const char* priorityUrl) {
            CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, url, 16.0f, 16.0f));
            CHECK_FALSE(DrawOnce(app, priorityUrl));
        };
        drawBoth(url);
        drawBoth(url); // no site: the refusal is remembered
        const int launchesWithoutSite = g_launches.load();
        drawBoth(url);
        CHECK(g_launches.load() == launchesWithoutSite);
        CHECK(fetches->load() == 0);

        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "Jira";
        cfg.Domain = "https://icon-saved.example.invalid";
        ConfigManager::Save(cfg);
        // The read has not run: nothing is fetched, and nothing is remembered as refused. Every frame tries again.
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(&DropUnrunLauncher);
        drawBoth(other);
        drawBoth(other);
        CHECK(g_launches.load() == launchesWithoutSite + 4);
        CHECK(fetches->load() == 0);
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(&InlineLauncher);
        drawBoth(other); // reads the site
        drawBoth(other);
        CHECK(fetches->load() == 2);

        // Another site is saved. The one before it is not asked again, even while the new one has not been read.
        cfg.Domain = "https://icon-saved-later.example.invalid";
        ConfigManager::Save(cfg);
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(&DropUnrunLauncher);
        const char* const former = "https://icon-saved.example.invalid/icons/c.png";
        const int launchesBefore = g_launches.load();
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, former, 16.0f, 16.0f));
        CHECK(g_launches.load() == launchesBefore + 1); // the read of the site, no request
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(&InlineLauncher);
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, former, 16.0f, 16.0f));
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, former, 16.0f, 16.0f));
        CHECK(fetches->load() == 2);
    }
    SUBCASE("a link in the asset folder that leads out of it is not read") {
        const std::string link = ConfigManager::GetRuntimeAssetDirectory() + "script-named-link.png";
        REQUIRE(::symlink("/etc/hostname", link.c_str()) == 0);
        const std::size_t before = Logger::Instance().GetEntriesSnapshot().size();
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, link, 16.0f, 16.0f));
        ::unlink(link.c_str());
        CHECK(LoggedSince(before, "outside the scripts and asset folders"));
    }
    SUBCASE("a file in the asset folder, and one in a Scripts folder that is a link, is opened") {
        namespace fs = ghc::filesystem;
        const fs::path root = fs::path(ConfigManager::GetUserDataDirectory());
        const fs::path target = root / "linked-scripts"; // outside the asset folder
        fs::create_directories(target);
        fs::create_directories(root / "assets");
        const AssetDirectoryScope assets((root / "assets").string());
        const std::string base = ConfigManager::GetRuntimeAssetDirectory();
        const fs::path scripts = fs::path(base) / "Scripts";
        REQUIRE_FALSE(fs::exists(scripts));
        fs::create_directory_symlink(target, scripts);
        for (const std::string& file : {base + "opened-icon.png", base + "Scripts/opened-icon.png"}) {
            CAPTURE(file);
            std::ofstream(file, std::ios::binary) << "these bytes are not an image";
            const std::size_t before = Logger::Instance().GetEntriesSnapshot().size();
            CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, file, 16.0f, 16.0f));
            // The decoder complained, so the bytes were read.
            CHECK(LoggedSince(before, "could not resolve 'file:" + file));
            CHECK_FALSE(LoggedSince(before, "outside the scripts and asset folders"));
            fs::remove(file);
        }
        fs::remove(scripts);
        fs::remove_all(target);
    }
    SUBCASE("a read of the site that could not start is tried again after seconds, not on every frame") {
        const char* const url = "https://icon-retry.example.invalid/icons/a.png";
        TrackerConfig cfg = ConfigManager::Load();
        cfg.Domain = "https://icon-retry.example.invalid";
        ConfigManager::Save(cfg);
        SmatchetFieldIconRender::SetPriorityIconDomainForTest(std::string());
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(&ThrowingLauncher);
        for (int frame = 0; frame < kManyFrames; ++frame) {
            CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, url, 16.0f, 16.0f));
        }
        CHECK(g_launches.load() == 1);
        g_fakeNowMs.fetch_add(10LL * 1000LL);
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(&InlineLauncher);
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, url, 16.0f, 16.0f)); // reads the site
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, url, 16.0f, 16.0f));
        CHECK(fetches->load() == 1);
    }
    SUBCASE("a file outside both folders is not") {
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, "/etc/script-named-icon.png", 16.0f, 16.0f));
        CHECK(g_launches.load() == 0);
    }
    SUBCASE("a URL on any other origin is not, on any frame") {
        for (const char* url :
             {"https://elsewhere.example.invalid/icons/a.png", "http://icon-site.example.invalid/icons/a.png",
              "https://icon-site.example.invalid:8443/icons/a.png",
              "https://icon-site.example.invalid@elsewhere.example.invalid/a.png",
              "HTTPS://elsewhere.example.invalid/a.png", "  https://elsewhere.example.invalid/a.png"}) {
            CAPTURE(url);
            for (int frame = 0; frame < kManyFrames; ++frame) {
                CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, url, 16.0f, 16.0f));
            }
        }
        CHECK(g_launches.load() == 0);
        CHECK(fetches->load() == 0);
    }
}
