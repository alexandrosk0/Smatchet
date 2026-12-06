// local_cache_notice.test.cpp - bucket-E for the startup notice about the local cache (a session-only run, a rebuilt
// file): the cache's status carries the notice, SmatchetUI::drawPerFrameTicksAndHandlers turns it into one toast once
// the open is over, and the toast names the file. The status is set through AppController::SetLocalCacheStatusForTest
// and the one-shot banner latch is re-armed, the way a fresh launch has them; both are put back afterwards. The notice
// wording is covered in tests/Core/LocalCacheStatusPure.test.cpp and the open itself in
// tests/Core/AppControllerStartupCacheOpen.posix.test.cpp.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Persistence/LocalCacheStatusPure.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <string>

extern UiDrawSession g_ui;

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

} // namespace

extern "C" void SmatchetRegisterLocalCacheNoticeTests(ImGuiTestEngine* engine) {
    RegisterSessionOnlyNotice(engine);
    RegisterRebuiltNotice(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
