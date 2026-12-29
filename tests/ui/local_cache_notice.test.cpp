// local_cache_notice.test.cpp - bucket-E for the startup notice about the local cache (a session-only run, a rebuilt
// file): the cache's status carries the notice, SmatchetUI::drawPerFrameTicksAndHandlers turns it into one toast once
// the open is over, and the toast names the file. The status is set through AppController::SetLocalCacheStatusForTest
// and the one-shot banner latch is re-armed, the way a fresh launch has them; both are put back afterwards. The same
// handler's "Opening the local database..." cue is pinned to be timed from each open (#2607). The notice
// wording is covered in tests/Core/LocalCacheStatusPure.test.cpp and the open itself in
// tests/Core/AppControllerStartupCacheOpen.posix.test.cpp. Also here: the Preferences row that offers the unsent
// changes of an older version.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Persistence/LocalCacheManager.h"
#include "Persistence/LocalCacheStatusPure.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "prefs_test_fixture.h" // OpenPreferences, ArmPreferencesFrame

#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, ImHashStr
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <chrono>
#include <cstddef>
#include <cstring>
#include <exception>
#include <future>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

namespace {

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 120) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

/// The newest toast whose message contains `needle`, or nullptr.
const ToastHistoryEntry* FindToastContaining(const std::string& needle) {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    for (std::size_t i = history.size(); i > 0; --i) {
        if (history[i - 1].Message.find(needle) != std::string::npos) {
            return &history[i - 1];
        }
    }
    return nullptr;
}

/// The startup open runs on a worker and the harness does not wait for it: capturing the status while it is still
/// Opening would let the real publish land between the capture and the restore, and the restore would then write
/// Opening back for the rest of the process. False (and a log line) when it has not ended in time.
bool WaitForCacheOpen(ImGuiTestContext* ctx, const AppController& app) {
    if (YieldUntil(ctx, [&] { return !app.IsLocalCacheOpening(); }, 900)) {
        return true;
    }
    ctx->LogInfo("SKIP: the startup cache open has not finished");
    return false;
}

/// Yields (a few ms per frame) until the take-over that was just started has published its result, for up to 20 s.
bool YieldUntilIdle(ImGuiTestContext* ctx, const AppController& app) {
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (app.IsTakingOverOlderQueues() && std::chrono::steady_clock::now() < deadline) {
        ctx->Yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ctx->Yield(2);
    return !app.IsTakingOverOlderQueues();
}

/// Publishes `status` with its notice armed, re-arms the one-shot banner latch and waits for the toast naming
/// `needle`; the previous status and latch come back before returning. True when the toast appeared.
bool RaiseNoticeAndWaitForToast(ImGuiTestContext* ctx, AppController& app,
                                const smatchet::persistence::LocalCacheStatus& status, const std::string& needle,
                                ToastType& typeOut) {
    const smatchet::persistence::LocalCacheStatus before = app.GetLocalCacheStatus();
    const bool consumedBefore = g_ui.offlineLegacyStartupBannerConsumed;
    const std::string bannerTextBefore = g_ui.offlineLegacyStartupBannerText; // the startup block rewrites it
    app.SetLocalCacheStatusForTest(status, true);
    g_ui.offlineLegacyStartupBannerConsumed = false;
    const bool seen = YieldUntil(ctx, [&] { return FindToastContaining(needle) != nullptr; });
    if (seen) {
        typeOut = FindToastContaining(needle)->Type;
    }
    app.SetLocalCacheStatusForTest(before, false);
    g_ui.offlineLegacyStartupBannerConsumed = consumedBefore;
    g_ui.offlineLegacyStartupBannerText = bannerTextBefore;
    SmatchetToastManager::Instance().DismissAllLive();
    ctx->Yield();
    return seen;
}

void RegisterSessionOnlyNotice(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LocalCacheNotice", "SessionOnlyStartupRaisesAWarningToastNamingTheFile");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        if (!WaitForCacheOpen(ctx, *app)) {
            return;
        }
        smatchet::persistence::LocalCacheStatus status;
        status.State = smatchet::persistence::LocalCacheState::SessionOnly;
        status.Path = "ui-test-session-only-cache.sqlite";
        status.LastError = "unable to open database file";
        ToastType type = ToastType::Info;
        const bool seen = RaiseNoticeAndWaitForToast(ctx, *app, status, status.Path, type);
        IM_CHECK_NO_RET(seen);
        if (seen) {
            IM_CHECK_NO_RET(type == ToastType::Warning);
        }
    };
}

void RegisterRebuiltNotice(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LocalCacheNotice", "RebuiltFileRaisesAWarningToastNamingTheDamagedCopy");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        if (!WaitForCacheOpen(ctx, *app)) {
            return;
        }
        smatchet::persistence::LocalCacheStatus status;
        status.State = smatchet::persistence::LocalCacheState::Ready;
        status.LastRecovery.Rebuilt = true;
        status.LastRecovery.FromThisLaunch = true;
        status.LastRecovery.SalvageAttempted = true;
        status.LastRecovery.SalvagedRows = 2;
        status.LastRecovery.QuarantinedPath = "ui-test-damaged-cache.sqlite.corrupt-1";
        ToastType type = ToastType::Info;
        const bool seen = RaiseNoticeAndWaitForToast(ctx, *app, status, status.LastRecovery.QuarantinedPath, type);
        IM_CHECK_NO_RET(seen);
        if (seen) {
            IM_CHECK_NO_RET(type == ToastType::Warning);
        }
    };
}

std::size_t CountOpeningCueToasts() {
    const std::string cue = SmatchetLocalization::T("cache.opening_cue", "Opening the local database...");
    std::size_t count = 0;
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        if (entry.Message == cue) {
            ++count;
        }
    }
    return count;
}

/// Yields (a few ms per frame) until the opening cue has been raised `count` times, for up to `budget`.
bool YieldUntilOpeningCueCount(ImGuiTestContext* ctx, std::size_t count, std::chrono::milliseconds budget) {
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + budget;
    while (CountOpeningCueToasts() < count && std::chrono::steady_clock::now() < deadline) {
        ctx->Yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return CountOpeningCueToasts() >= count;
}

// #2607: the "Opening the local database..." cue is timed per open. Before, its start time and its shown latch were
// never reset, so a Preferences Retry was timed from the startup open: shown at once after a fast startup, never
// after a startup that had shown it. Each open here is a status set to Opening and back, as the open publishes it.
void RegisterOpeningCuePerOpen(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LocalCacheNotice", "OpeningCueIsTimedFromEachOpen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        if (!WaitForCacheOpen(ctx, *app)) {
            return;
        }
        const smatchet::persistence::LocalCacheStatus before = app->GetLocalCacheStatus();
        smatchet::persistence::LocalCacheStatus opening = before;
        opening.State = smatchet::persistence::LocalCacheState::Opening;
        ctx->Yield(2); // a frame with the open over, as after the startup open

        for (int open = 0; open < 2; ++open) {
            SmatchetToastManager::Instance().ClearHistory(); // counts from here: the bounded history drops old entries
            const std::size_t cuesBefore = CountOpeningCueToasts();
            const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            app->SetLocalCacheStatusForTest(opening, false);
            ctx->Yield(2);
            if (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(200)) {
                IM_CHECK_NO_RET(CountOpeningCueToasts() == cuesBefore); // a fresh open is not slow yet
            }
            IM_CHECK_NO_RET(YieldUntilOpeningCueCount(ctx, cuesBefore + 1, std::chrono::milliseconds(5000)));
            ctx->Yield(10); // the open is still running: a re-pushed cue would show up over these frames
            IM_CHECK_NO_RET(CountOpeningCueToasts() == cuesBefore + 1); // once per open
            app->SetLocalCacheStatusForTest(before, false);
            ctx->Yield(2);
        }
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield();
    };
}

/// The "Take over unsent changes" button in Preferences > General, by the id chain its draw code uses.
ImGuiID TakeOverButtonId() {
    ImGuiContext* g = ImGui::GetCurrentContext();
    for (int i = 0; i < g->Windows.Size; ++i) {
        const ImGuiWindow* win = g->Windows[i];
        if (std::strstr(win->Name, "PrefsBody") != nullptr) {
            const char* const label = SmatchetLocalization::T("prefs.local_db.take_over", "Take over unsent changes");
            return ImHashStr(label, 0, ImHashStr("general.local_database", 0, win->ID));
        }
    }
    return 0;
}

bool TakeOverButtonIsOff(ImGuiTestContext* ctx) {
    const ImGuiTestItemInfo info = ctx->ItemInfo(ImGuiTestRef(TakeOverButtonId()), ImGuiTestOpFlags_NoError);
    return info.ID != 0 && (info.ItemFlags & ImGuiItemFlags_Disabled) != 0;
}

/// An empty cache file of an older version, removed with everything beside it.
struct OlderCacheFile {
    std::string Path;
    OlderCacheFile()
        : Path((ghc::filesystem::temp_directory_path() /
                ("smatchet-ui-older-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                 ".sqlite"))
                   .u8string()) {
        const LocalCacheManager cache(Path);
    }
    ~OlderCacheFile() {
        for (const char* const suffix :
             {"", "-wal", "-shm", "-journal", ".queue-owed", ".queue-owed.lock", ".queue-copied", ".borrowed"}) {
            std::error_code ec;
            ghc::filesystem::remove(ghc::filesystem::u8path(Path + suffix), ec);
        }
    }
    OlderCacheFile(const OlderCacheFile&) = delete;
    OlderCacheFile& operator=(const OlderCacheFile&) = delete;
};

/// Keeps a cache file to itself on a thread of its own, as an older version that is using it, until it is destroyed.
struct FileInUse {
    bool Held = false;
    explicit FileInUse(const std::string& path) {
        std::promise<bool> locked;
        std::future<bool> isLocked = locked.get_future();
        std::shared_future<void> released = release_.get_future().share();
        holder_ = std::thread(
            [path, released](std::promise<bool> result) {
                bool answered = false;
                try {
                    /* PILLAR2_WORKER_ONLY */ SQLite::Database db(path, SQLite::OPEN_READWRITE); // est-latency: 5ms
                    db.exec("PRAGMA locking_mode=EXCLUSIVE");
                    db.exec("BEGIN EXCLUSIVE");
                    result.set_value(true);
                    answered = true;
                    released.wait();
                } catch (const std::exception&) {
                    if (!answered) {
                        result.set_value(false);
                    }
                }
            },
            std::move(locked));
        Held = isLocked.get();
    }
    ~FileInUse() {
        release_.set_value();
        holder_.join();
    }
    FileInUse(const FileInUse&) = delete;
    FileInUse& operator=(const FileInUse&) = delete;

  private:
    std::promise<void> release_;
    std::thread holder_;
};

// The row that offers changes an older version queued: it is drawn, its button is off while a take-over runs, and it
// goes away once nothing is left. The file is empty, so nothing gets into this app's own offline queue.
void RegisterOlderQueueRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LocalCacheNotice", "OlderChangesRowTakesOverAndGoesAway");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) {
        if (g_ui.showPreferences) {
            prefs_test::ArmPreferencesFrame();
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        if (!WaitForCacheOpen(ctx, *app)) {
            return;
        }
        const OlderCacheFile older;
        const smatchet::persistence::LocalCacheStatus before = app->GetLocalCacheStatus();
        const std::string searchBefore = g_ui.prefsSearch;
        const PreferencesCategory categoryBefore = g_ui.preferencesCategory;
        ctx->PopupCloseAll();
        const bool opened = prefs_test::OpenPreferences(ctx);
        g_ui.prefsSearch.clear();
        g_ui.preferencesCategory = PreferencesCategory::General;
        ctx->Yield(4);
        IM_CHECK_NO_RET(opened);
        IM_CHECK_NO_RET(!ctx->ItemExists(ImGuiTestRef(TakeOverButtonId()))); // nothing to offer yet

        smatchet::persistence::LocalCacheStatus status = before;
        status.State = smatchet::persistence::LocalCacheState::Ready;
        smatchet::persistence::OlderQueue queue;
        queue.Path = older.Path;
        queue.Rows = 2;
        status.OlderQueues.push_back(queue);
        app->SetLocalCacheStatusForTest(status, false);
        const bool shown = YieldUntil(ctx, [&] { return ctx->ItemExists(ImGuiTestRef(TakeOverButtonId())); });
        IM_CHECK_NO_RET(shown);
        if (opened && shown) {
            IM_CHECK_NO_RET(!TakeOverButtonIsOff(ctx));
            {
                const FileInUse busy(older.Path);
                IM_CHECK_NO_RET(busy.Held);
                ctx->ItemClick(ImGuiTestRef(TakeOverButtonId()));
                IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return TakeOverButtonIsOff(ctx); }));
                IM_CHECK_NO_RET(YieldUntilIdle(ctx, *app));
            }
            IM_CHECK_NO_RET(!TakeOverButtonIsOff(ctx)); // still offered, and it can be clicked again
            ctx->ItemClick(ImGuiTestRef(TakeOverButtonId()));
            IM_CHECK_NO_RET(YieldUntilIdle(ctx, *app));
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !ctx->ItemExists(ImGuiTestRef(TakeOverButtonId())); }));
        }
        app->SetLocalCacheStatusForTest(before, false);
        g_ui.prefsSearch = searchBefore;
        g_ui.preferencesCategory = categoryBefore;
        g_ui.showPreferences = false;
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);
    };
}

} // namespace

extern "C" void SmatchetRegisterLocalCacheNoticeTests(ImGuiTestEngine* engine) {
    RegisterSessionOnlyNotice(engine);
    RegisterRebuiltNotice(engine);
    RegisterOpeningCuePerOpen(engine);
    RegisterOlderQueueRow(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
