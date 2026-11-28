// priority_icon_bad_bytes.test.cpp — bucket-E check of the grid priority-icon path when the bytes are bad
// (cache-hardening plan, FI-5).
//
// What the live app must do, end to end, when a tracker serves an icon that does not decode:
//   * a corrupt cache file left by an older build is deleted by the worker, not decoded again every launch;
//   * the cell falls back (no texture, the caller draws the text) on every frame, never a blank crash;
//   * the icon fetch runs once for the URL, not once per frame (in-flight claim + failure backoff);
//   * bytes that do not decode are never written to the cache.
//
// The disk half (bounded read, cache-only-what-decodes, removal) is covered by doctests in
// tests/Core/SmatchetFieldIconDiskCache.test.cpp; this test drives the orchestration around it
// (LaunchIconResolve, the claim, the memo) through the real grid entry point
// `TryGetInlineFieldIconTexture`, with the production fetch and the tracker domain replaced through
// `SetIconFetchFnForTest` / `SetPriorityIconDomainForTest`, so it needs no configured profile and no network.
//
// Not covered here: the negative memo expiring after five minutes. The window is a steady-clock constant
// (kIconFetchNegativeBackoff) with no injectable clock; its decision function, `ShouldAttemptIconResolve`, is
// unit-tested against explicit timestamps instead.
//
// Global state: the icon path is unique per run, so a second run in the same process never meets this run's
// backoff or memo entry. While the domain override is set (a few seconds) the live grid's own priority icons
// resolve against the test domain too: absolute icon urls on the real host are rejected, and a cell may settle on
// its bundled icon or back off for the usual five minutes. That result stays until the texture is evicted, which
// only affects this test process. The test restores both seams on every exit path.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Ui/SmatchetFieldIconDiskCache.h"
#include "Ui/SmatchetFieldIconRender.h"
#include "Ui/SmatchetFieldIconRender_detail.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstddef>
#include <fstream>
#include <ghc/filesystem.hpp>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace {

namespace fs = ghc::filesystem;

constexpr int kFramesBound = 240;

// Thread-safe fetch recorder. Workers copy the fetch function, so the recorder is shared-owned by the
// function and outlives the test body.
struct FetchLog {
    std::mutex Mutex;
    std::map<std::string, int> CallsByUrl;

    void Record(const std::string& url) {
        std::lock_guard<std::mutex> lock(Mutex);
        ++CallsByUrl[url];
    }
    int Calls(const std::string& url) {
        std::lock_guard<std::mutex> lock(Mutex);
        const std::map<std::string, int>::const_iterator it = CallsByUrl.find(url);
        return it == CallsByUrl.end() ? 0 : it->second;
    }
};

// Restores both production seams and removes the planted file on every exit path.
struct Cleanup {
    std::string PlantedFile;
    ~Cleanup() {
        SmatchetFieldIconRender::SetIconFetchFnForTest(SmatchetFieldIconDiskCache::FetchFn());
        SmatchetFieldIconRender::SetPriorityIconDomainForTest(std::string());
        if (!PlantedFile.empty()) {
            std::error_code ec;
            fs::remove(PlantedFile, ec);
        }
    }
};

void RegisterBadBytesFallBackAndFetchOnce(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "FieldIcon", "PriorityIcon_BadBytesFallBackAndFetchOnce");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        static int s_run = 0; // unique icon path per run in this process (the backoff and memo are global)
        ++s_run;

        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK_NO_RET(app != nullptr);
        if (app == nullptr) {
            return;
        }

        const std::string domain = "https://fi5-bad-bytes.example.invalid";
        const std::string iconPath = "/images/icons/priorities/fi5-bad-bytes-probe-" + std::to_string(s_run) + ".png";
        const std::string url = SmatchetFieldIconRender::detail::JoinDomainAndPath(domain, iconPath);

        std::string cacheDir;
        std::string error;
        const bool haveDir =
            SmatchetFieldIconDiskCache::EnsureCacheDir(ConfigManager::GetUserDataDirectory(), cacheDir, error);
        IM_CHECK_NO_RET(haveDir);
        if (!haveDir) {
            return;
        }
        Cleanup cleanup;
        const std::string planted = cacheDir + SmatchetFieldIconRender::detail::UrlToCacheFileName(url);
        cleanup.PlantedFile = planted;
        {
            std::ofstream out(planted, std::ios::binary | std::ios::trunc);
            out << "this is not an image";
        }
        IM_CHECK_NO_RET(fs::exists(planted));

        const std::shared_ptr<FetchLog> log = std::make_shared<FetchLog>();
        SmatchetFieldIconRender::SetIconFetchFnForTest(
            [log](const std::string& requested) -> Result<SmatchetFieldIconDiskCache::IconBytes> {
                log->Record(requested);
                const std::string body = "still not an image";
                return Result<SmatchetFieldIconDiskCache::IconBytes>::Ok(
                    SmatchetFieldIconDiskCache::IconBytes(body.begin(), body.end()));
            });
        SmatchetFieldIconRender::SetPriorityIconDomainForTest(domain);

        TrackerField field;
        field.Id = "priority";
        // An unknown label maps to no bundled slug, so the relative iconUrl is the only candidate.
        const std::string raw = std::string("{\"name\":\"FiBadBytesProbe\",\"iconUrl\":\"") + iconPath + "\"}";
        const auto drawOnce = [&]() {
            SmatchetLoadedIconTexture icon;
            std::string iconError;
            return SmatchetFieldIconRender::TryGetInlineFieldIconTexture(*app, field, raw, icon, iconError);
        };

        // The first frames launch the worker; every frame falls back (false) while it runs and after.
        bool everDrawn = false;
        for (int frame = 0; frame < kFramesBound && log->Calls(url) == 0; ++frame) {
            everDrawn = drawOnce() || everDrawn;
            ctx->Yield();
        }
        IM_CHECK_NO_RET(log->Calls(url) >= 1); // the corrupt cache file did not satisfy the request
        IM_CHECK_NO_RET(!everDrawn);           // bad bytes never produce a texture

        // Many more frames: the in-flight claim, the backoff and the memo must hold the fetch count at one.
        for (int frame = 0; frame < 120; ++frame) {
            everDrawn = drawOnce() || everDrawn;
            ctx->Yield();
        }
        IM_CHECK_NO_RET(!everDrawn);
        IM_CHECK_NO_RET(log->Calls(url) == 1);

        // The corrupt file was removed before the fetch, and the bytes that failed to decode were not cached.
        IM_CHECK_NO_RET(!fs::exists(planted));
    };
}

} // namespace

extern "C" void SmatchetRegisterPriorityIconBadBytesTests(ImGuiTestEngine* engine) {
    RegisterBadBytesFallBackAndFetchOnce(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
