// CommandPaletteFuzzyScenario — Phase 7 bucket-C verification. Opens the
// command palette with a fixed filter substring (default "scenario.") and
// snaps the popup's pixel state via debug.window.screenshot. The diff against
// tests/golden/command-palette-fuzzy.png catches regressions in palette
// placement, font metrics, popup chrome, and fuzzy-match highlighting.
// The scenario uses the UiDrawSession::requestCommandPaletteOpen flag pair
// so it never has to reach into SmatchetUI's private commandPalette_ member.
// The factory (`MakeCommandPaletteFuzzyScenario`) is `extern`-declared by
// SmatchetScenarioRegistry.cpp — there is deliberately no header.
// Drives the command
// palette open + pre-filtered through the UiDrawSession::requestCommandPalette*
// flag pair (consumed in SmatchetUI::Draw on the next frame). After a small
// warm-up window the scenario triggers `debug.window.screenshot` so the post-
// swap handler writes a PNG the bash driver can diff against
// tests/golden/command-palette-fuzzy.png.

#include "Commands/Scenarios/IScenario.h"

#include <nlohmann/json.hpp> // fan-in Phase 2: AppController.h closed the transitive json door (json_fwd); this TU uses nlohmann::json directly.
#include "Commands/Scenarios/ScenarioCaptureQuiesce.h"
#include "Commands/Scenarios/ScenarioCaptureSizing.h"
#include "Commands/Scenarios/ScenarioScreenshotPath.h"
#include "Config/TrackerConfigSaveRepair.h"
#include "Logger.h"
#include "SmatchetUiSession.h"

#include <string>

// Same singleton extern shim as DockGapSentinelScenario.cpp + BuiltinCommands_
// Debug.cpp — the SmatchetUiSession.h-side extern is gated on
// SMATCHET_WITH_LUA_AUTOMATION while g_ui itself is defined unconditionally
// in SmatchetUI.cpp.
extern UiDrawSession g_ui;

namespace smatchet {
namespace cmd {

namespace {

class CommandPaletteFuzzyScenario : public IScenario {
  public:
    std::string Name() const override { return "command-palette-fuzzy"; }

    void OnStart(IAppScenarioHost& /*app*/, const nlohmann::json& args, std::string& outErr) override {
        // Shared prologue: warmup/captureSize parse + screenshotPath require/confine
        // (#1566 class). warmupMin=2 — the palette open request lands on frame 0 and
        // the modal renders the next frame, so at least two frames must pass before
        // the screenshot is meaningful. Must precede the latch flip below so a
        // rejected path leaves no session state mutated.
        if (!ConfigureScreenshotScenario("command-palette-fuzzy", args, 8, 2, warmupFrames_, captureSize_,
                                         screenshotPath_, outErr))
            return;
        filter_ = StringArg(args, "filter", std::string("scenario."));
        // Latch flip must follow the error-return guard above — otherwise
        // an OnStart that errors out leaves BackendHasBeenReachable=true
        // for the session (OnCancel/OnFinish may never run).
        // Headless-spawn ephemeral exes never trip `BackendHasBeenReachable`
        // (no live tracker). SmatchetUI::Draw gates `commandPalette_.Draw`
        // behind that latch, so the palette never renders + our open request
        // is never consumed. Force the latch on for the scenario; restore in
        // OnCancel/OnFinish so the user-config state is untouched. The field
        // is persisted, so the repair hook keeps the forced value out of any
        // config save issued before the restore runs.
        savedBackendReachable_ = g_ui.cfg.BackendHasBeenReachable;
        const bool saved = savedBackendReachable_;
        configRepairToken_ = config_repair::RegisterTrackerConfigRepair(
            [saved](TrackerConfig& cfg) { cfg.BackendHasBeenReachable = saved; });
        g_ui.cfg.BackendHasBeenReachable = true;
        // Stage the open + filter request now; SmatchetUI::Draw will consume
        // it on its next frame (which is also the scenario's first OnFrame).
        g_ui.requestCommandPaletteOpen = true;
        g_ui.requestCommandPaletteFilter = filter_;
    }

    void OnFrame(IAppScenarioHost& /*app*/, int /*frameIndex*/) override {
        // The palette itself stays open until either the user dismisses it or we
        // tear down at scenario end — no per-frame re-arm needed there. What DOES
        // need a per-frame reset is the ambient chrome: drop the wall-clock-driven
        // startup sync toasts so the capture is phase-independent (see
        // ScenarioCaptureQuiesce.h).
        QuiesceCaptureFrame();
        // Re-arm keyboard focus on the palette's filter input every warm-up frame.
        // The palette auto-focuses only when its window APPEARS; the first-run
        // Preferences surface opens a couple of frames later under the isolated
        // empty user-data dir and takes focus, so whether the capture landed on the
        // focused state (blue border, selected text, caret) or the plain unfocused
        // box came down to frame ordering — an L_inf 235 flip between runs. Re-arming
        // pins the focused state, which is also what a user sees after Ctrl+Shift+P.
        g_ui.requestCommandPaletteFocus = true;
    }

    bool IsDone(int frameIndex) const override { return frameIndex >= warmupFrames_; }

    void OnCancel(IAppScenarioHost& /*app*/) override {
        // Clear any pending request that hadn't been consumed yet so a
        // cancelled scenario doesn't pop the palette mid-stream for the user.
        g_ui.requestCommandPaletteOpen = false;
        g_ui.requestCommandPaletteFilter.clear();
        RestorePinnedState(savedBackendReachable_, configRepairToken_);
    }

    nlohmann::json OnFinish(IAppScenarioHost& /*app*/) override {
        // Same capture-trigger pattern as DockGapSentinelScenario — the post-
        // swap handler in Source/Standalone/main.cpp will write the PNG
        // after the next SwapBuffers.
        g_ui.requestScreenshotPath = screenshotPath_;
        g_ui.requestScreenshot = true;
        // The captured frame is drawn after this returns, so the pins must outlive it.
        // By value: the runner destroys this scenario as soon as OnFinish returns.
        const bool saved = savedBackendReachable_;
        const int token = configRepairToken_;
        QueuePostCaptureRestore([saved, token] { RestorePinnedState(saved, token); });

        nlohmann::json out;
        out["scenario"] = Name();
        out["warmupFrames"] = warmupFrames_;
        out["windowWidth"] = captureSize_.Width;
        out["windowHeight"] = captureSize_.Height;
        out["filter"] = filter_;
        out["screenshotPath"] = screenshotPath_;
        out["captureRequested"] = true;
        return out;
    }

  private:
    // Undo the backend-reachable latch forced in OnStart (no-op for an already reachable
    // session) and the shared update-check suppression.
    static void RestorePinnedState(bool backendReachable, int configRepairToken) {
        g_ui.cfg.BackendHasBeenReachable = backendReachable;
        config_repair::UnregisterTrackerConfigRepair(configRepairToken);
        RestoreCaptureQuiesce();
    }

    int warmupFrames_ = 8;
    ScenarioCaptureSize captureSize_;
    std::string filter_;
    std::string screenshotPath_;
    bool savedBackendReachable_ = false;
    int configRepairToken_ = 0;
};

} // namespace

} // namespace cmd
} // namespace smatchet

std::unique_ptr<smatchet::cmd::IScenario> MakeCommandPaletteFuzzyScenario() {
    return std::make_unique<smatchet::cmd::CommandPaletteFuzzyScenario>();
}
