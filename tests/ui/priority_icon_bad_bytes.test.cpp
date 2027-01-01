// priority_icon_bad_bytes.test.cpp — bucket-E check of the grid priority-icon path when the bytes are bad
// (cache-hardening plan, FI-5).
//
// What the live app must do, end to end, when a tracker serves an icon that does not decode:
//   * a corrupt cache file left by an older build is deleted by the worker, not decoded again every launch;
//   * the cell falls back (no texture, the caller draws the text) on every frame, never a blank crash;
//   * the icon fetch runs once for the URL, not once per frame (in-flight claim + failure backoff);
//   * once the five-minute backoff has passed, the icon is fetched exactly once more, then backs off again;
//   * bytes that do not decode are never written to the cache.
//
// The disk half (bounded read, cache-only-what-decodes, removal) is covered by doctests in
// tests/Core/SmatchetFieldIconDiskCache.test.cpp; this test drives the orchestration around it
// (LaunchIconResolve, the claim, the memo) through the real grid entry point
// `TryGetInlineFieldIconTexture`, with the production fetch and the tracker domain replaced through
// `SetIconFetchFnForTest` / `SetPriorityIconDomainForTest`, so it needs no configured profile and no network.
// The backoff window is crossed on a fake clock installed through `SetIconClockForTest`, not by waiting.
// A headless twin without ImGui runs in SmatchetCommandsTests (tests/Core/SmatchetFieldIconResolve.posix.test.cpp).
//
// Global state: the icon path is unique per run, so a second run in the same process never meets this run's
// backoff or memo entry. While the fake clock is set, every icon backoff in the process reads it, so the live grid's
// own failed icons may retry early or late; it is restored with the other seams. While the domain override is set (a
// few seconds) the live grid's own priority icons resolve against the test domain too: absolute icon urls on the real
// host are rejected, and a cell may settle on its bundled icon or back off for the usual five minutes. That result
// stays until the texture is evicted, which only affects this test process. The test restores both seams on every exit
// path.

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

#include <atomic>
#include <chrono>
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
constexpr long long kBackoffMs = 5LL * 60LL * 1000LL; // kIconFetchNegativeBackoff

// The fake clock behind SetIconClockForTest. Read from the resolve worker too, hence atomic.
std::atomic<long long> g_fakeNowMs(0);
long long FakeNowMs() { return g_fakeNowMs.load(); }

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
        SmatchetFieldIconRender::SetIconClockForTest(nullptr);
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
        // Start the fake clock at the real one, so entries other icons recorded before it was set keep their age.
        g_fakeNowMs.store(static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count()));
        SmatchetFieldIconRender::SetIconClockForTest(&FakeNowMs);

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

        // Past the five-minute window: the backoff and the negative memo expire, and the URL is fetched once more.
        g_fakeNowMs.fetch_add(kBackoffMs + 1);
        for (int frame = 0; frame < kFramesBound && log->Calls(url) < 2; ++frame) {
            everDrawn = drawOnce() || everDrawn;
            ctx->Yield();
        }
        IM_CHECK_NO_RET(log->Calls(url) == 2);
        // That failure starts a new window: many more frames, still exactly two fetches.
        for (int frame = 0; frame < 120; ++frame) {
            everDrawn = drawOnce() || everDrawn;
            ctx->Yield();
        }
        IM_CHECK_NO_RET(!everDrawn);
        IM_CHECK_NO_RET(log->Calls(url) == 2);
    };
}

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
// The two grid entry points load an icon that a script's map names from the tracker's site only.
void RegisterScriptedMapFollowsSiteRule(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "FieldIcon", "ScriptedMap_LoadsFromTheTrackersSiteOnly");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        static int s_run = 0;
        const std::string run = std::to_string(++s_run);
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK_NO_RET(app != nullptr);
        if (app == nullptr) {
            return;
        }
        const std::string site = "https://icon-map-site.example.invalid";
        const std::string inlineOwn = site + "/inline-" + run + ".png";
        const std::string cellOwn = site + "/cell-" + run + ".png";
        const std::string inlineOther = "https://icon-map-other.example.invalid/inline-" + run + ".png";
        const std::string cellOther = "https://icon-map-other.example.invalid/cell-" + run + ".png";
        const std::shared_ptr<FetchLog> log = std::make_shared<FetchLog>();
        Cleanup cleanup;
        SmatchetFieldIconRender::SetIconFetchFnForTest(
            [log](const std::string& requested) -> Result<SmatchetFieldIconDiskCache::IconBytes> {
                log->Record(requested);
                return Result<SmatchetFieldIconDiskCache::IconBytes>::Err("not served");
            });
        SmatchetFieldIconRender::SetPriorityIconDomainForTest(site);

        std::string error;
        std::string summary;
        IM_CHECK_NO_RET(app->ExecuteLuaConsoleSnippet(
            "register_field_icon_map('icon_map_probe', { inline_own = '" + inlineOwn + "', cell_own = '" + cellOwn +
                "', inline_other = '" + inlineOther + "', cell_other = '" + cellOther + "' })",
            error, summary));
        IM_CHECK_STR_EQ_NO_RET(error.c_str(), "");

        TrackerField field;
        field.Id = "icon_map_probe";
        for (int frame = 0; frame < kFramesBound && (log->Calls(inlineOwn) == 0 || log->Calls(cellOwn) == 0); ++frame) {
            for (const char* value : {"inline_other", "inline_own"}) {
                SmatchetLoadedIconTexture icon;
                std::string iconError;
                IM_CHECK_NO_RET(
                    !SmatchetFieldIconRender::TryGetInlineFieldIconTexture(*app, field, value, icon, iconError));
            }
            for (const char* value : {"cell_other", "cell_own"}) {
                IM_CHECK_NO_RET(!SmatchetFieldIconRender::TryDrawFieldValueIcon(*app, field.Id, &field, value, 100.0f,
                                                                                false, false));
            }
            ctx->Yield();
        }
        IM_CHECK_NO_RET(log->Calls(inlineOwn) == 1);
        IM_CHECK_NO_RET(log->Calls(cellOwn) == 1);
        IM_CHECK_NO_RET(log->Calls(inlineOther) == 0);
        IM_CHECK_NO_RET(log->Calls(cellOther) == 0);
        app->ExecuteLuaConsoleSnippet("unregister_field_icon_map('icon_map_probe')", error, summary);
    };
}
#endif

} // namespace

extern "C" void SmatchetRegisterPriorityIconBadBytesTests(ImGuiTestEngine* engine) {
    RegisterBadBytesFallBackAndFetchOnce(engine);
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    RegisterScriptedMapFollowsSiteRule(engine);
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS
