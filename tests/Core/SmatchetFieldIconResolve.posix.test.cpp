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
#include "SmatchetFieldIconDiskCache.h"
#include "SmatchetFieldIconRender.h"
#include "TrackerFieldSchema.h"

#include <atomic>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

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
    SUBCASE("a file outside both folders is not") {
        CHECK_FALSE(SmatchetFieldIconRender::DrawImagePathOrUrl(app, "/etc/script-named-icon.png", 16.0f, 16.0f));
        CHECK(g_launches.load() == 0);
    }
}
