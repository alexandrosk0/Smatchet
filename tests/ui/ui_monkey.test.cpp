// ui_monkey.test.cpp — Layer 2 of the nightly "code monkey"
// (docs/plans/nightly-monkey-tester.md): a random-INPUT UI monkey.
//
// It boots the REAL app (via UiTestScenario, same as funcsize_main_ui_smoke.test.cpp)
// and fires a long SEEDED stream of random keyboard/mouse INPUT events at the live ImGui
// UI — the classic "monkey at a keyboard" model (cf. Android's Monkey). It asserts
// NOTHING with IM_CHECK: the only failure mode is a real crash / in-frame IM_ASSERT that
// the ImGui Test Engine traps. The value is exactly the stochastic input the scripted UI
// tests never generate.
//
// SAFETY / OPT-IN: registration is gated behind the env var SMATCHET_UI_MONKEY=1, so this
// test is INERT under the normal `ui_test.run --all` (the required Bucket-E lane never
// sets it) and cannot destabilize existing CI. It is exercised only by an advisory step
// that sets the var and runs `ui_test.run --name="UiMonkey"` (the CATEGORY, substring-
// matched — the engine filter is never a glob; Issue #1666). Determinism: the seed
// (env SMATCHET_UI_MONKEY_SEED, else a fixed default) is logged up front via
// ctx->LogInfo("ui-monkey seed=..."), so a crash in the captured spawn log replays.
//
// Deliberately uses ONLY test-engine primitives already exercised across tests/ui/
// (KeyPress/KeyChars/MouseMoveToPos/MouseClick/Yield/SetRef/LogInfo) — no GatherItems —
// so it compiles against the pinned imgui_test_engine without relying on unverified API.
// It avoids modifier keys (no Ctrl/Alt/Super) so it can't trip a global quit/destructive
// shortcut, and presses Escape periodically so it never wedges inside a modal.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName — the proven real-window probe
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <random>
#include <string>
#include <vector>

extern "C" void SmatchetUiTestCountBugReportSubmits(bool on); // Ui/SmatchetBugReportUi.cpp, UI-test builds only
extern "C" int SmatchetUiTestHoldQuitRequests(bool on);       // AppController_HostIntegration.cpp, UI-test builds only

namespace {

// Time budgets the walk stays inside (#2216). The engine aborts any test that runs past
// ImGuiTestEngineIO::ConfigWatchdogKillTest — 60 s by default — with IM_CHECK(false), and the
// nightly reads that failure as a crash: under llvmpipe on the Windows runner the walk took longer
// than that, so every night filed a "crash" with the default seed and no crash behind it. The monkey
// therefore raises the kill threshold for the engine runs it is registered in (only when
// SMATCHET_UI_MONKEY=1, i.e. the monkey nightly) and ends its walk cleanly well before it. A walk cut
// short logs how far it got; the inputs it sent are a prefix of the seeded sequence, so a finding
// still replays. The other deadline is the CLI parent's wait for the spawned run: the workflow passes
// --timeout so it outlasts the walk (with --frames alone it is frames/60 + 30 s, about 163 s).
constexpr float kWatchdogKillTestSeconds = 300.0f; // above the walk budget, below the workflow's --timeout
constexpr double kWalkBudgetSeconds = 240.0;

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

// std::getenv is deprecated under MSVC (C4996); the ui-test target builds warnings-as-errors
// on MSVC, so suppress locally (mirrors UiTestScenario.cpp's getenv dance).
std::string EnvOr(const char* name, const std::string& def) {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
    const char* v = std::getenv(name);
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    return (v != nullptr && *v != '\0') ? std::string(v) : def;
}

// Holds the app's quit requests for the length of the walk and lets them through again on every
// way out of it. The CLI that started this instance ends it with `app.quit` after the result is
// written, so a hold that outlived the test would leave the instance running. A quit the parent
// sends during the walk (its --timeout ran out) is dropped too: --timeout must outlast the walk.
class AppQuitHold {
  public:
    AppQuitHold() { SmatchetUiTestHoldQuitRequests(true); }
    ~AppQuitHold() { Release(); }
    // Ends the hold and returns how many quit requests it held. Safe to call twice: the
    // second call finds no hold and returns 0.
    int Release() { return SmatchetUiTestHoldQuitRequests(false); }
    AppQuitHold(const AppQuitHold&) = delete;
    AppQuitHold& operator=(const AppQuitHold&) = delete;
};

// Keeps the walk away from the desktop: a "pick a file" request is answered with "nothing picked", as a user who
// presses Cancel does, a link is not opened, and both are counted. On Windows both are system calls on the UI thread,
// and the file dialog stays until a person closes it: a walk without anybody at the screen would stand still for good
// (a possible cause of #3508). The app cannot hand its own handlers back, so these stay.
int s_cancelledFilePickers = 0;
int s_unopenedLinks = 0;

void HoldDesktopRequests(AppController& app) {
    s_cancelledFilePickers = 0;
    s_unopenedLinks = 0;
    app.SetOpenFilePathsHandler([](bool, const std::string&, std::function<void(std::vector<std::string>)> onComplete) {
        ++s_cancelledFilePickers;
        if (onComplete) {
            onComplete({});
        }
    });
    app.SetOpenUrlHandler([](const std::string&) { ++s_unopenedLinks; });
}

bool MonkeyEnabled() { return EnvOr("SMATCHET_UI_MONKEY", "") == "1"; }

std::uint32_t MonkeySeed() {
    const std::string s = EnvOr("SMATCHET_UI_MONKEY_SEED", "");
    if (!s.empty()) {
        return static_cast<std::uint32_t>(std::strtoul(s.c_str(), nullptr, 10));
    }
    return 0x5eedu; // fixed default so the walk is reproducible frame-for-frame
}

int MonkeySteps() {
    const std::string s = EnvOr("SMATCHET_UI_MONKEY_STEPS", "");
    if (!s.empty()) {
        const long n = std::strtol(s.c_str(), nullptr, 10);
        if (n > 0 && n < 1000000) {
            return static_cast<int>(n);
        }
    }
    return 1500;
}

// Modifier-free keys only — a random modifier chord could hit a global quit/destructive
// shortcut. These are pure navigation / editing keys, safe to spray at any focused widget.
ImGuiKey RandomNavKey(std::mt19937& rng) {
    static const ImGuiKey kKeys[] = {
        ImGuiKey_Tab,   ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_UpArrow, ImGuiKey_DownArrow,
        ImGuiKey_Enter, ImGuiKey_Space,     ImGuiKey_Backspace,  ImGuiKey_Delete,  ImGuiKey_Home,
        ImGuiKey_End,   ImGuiKey_PageUp,    ImGuiKey_PageDown,   ImGuiKey_Escape,
    };
    const std::size_t n = sizeof(kKeys) / sizeof(kKeys[0]);
    return kKeys[rng() % n];
}

char RandomPrintable(std::mt19937& rng) {
    static const char kChars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_/.";
    const std::size_t n = sizeof(kChars) - 1;
    return kChars[rng() % n];
}

void RegisterRandomWalk(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "UiMonkey", "RandomWalk");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        const std::uint32_t seed = MonkeySeed();
        const int steps = MonkeySteps();
        ctx->LogInfo("ui-monkey seed=%u steps=%d — random-input walk (no assertions; crash-only failure)",
                     static_cast<unsigned>(seed), steps);

        // Wait for the app to settle (main menu bar draws every frame) before spraying input.
        const bool barLive = YieldUntil(ctx, [&] { return WindowIsLive("##MainMenuBar"); });
        if (!barLive) {
            ctx->LogWarning("SKIP: the main UI never settled");
            return;
        }

        // The walk can open "Report a Bug" and submit it, and by default that goes to the project's real relay.
        // Left on after the walk: nothing later in this process may send one either.
        SmatchetUiTestCountBugReportSubmits(true);

        HoldDesktopRequests(*app);

        // Random input can reach an action that quits the app; that is the likely cause of seed
        // 1098884878 under MSVC ASan, where the instance exited 0 mid-walk and the run had no
        // result. A quit is not a crash and tells nothing about the rest of the walk, so it is
        // held and counted, and the walk goes on.
        AppQuitHold quitHold;

        std::mt19937 rng(seed);
        const auto walkStart = std::chrono::steady_clock::now();
        int step = 0;
        for (; step < steps; ++step) {
            // Once the engine has aborted the test (the app is shutting down, or the watchdog
            // fired) every context call returns at once: without this the loop would run to its
            // end in one frame and report steps it never sent.
            if (ctx->IsError()) {
                ctx->LogWarning("ui-monkey: the engine stopped the test at step %d of %d; no completion", step, steps);
                return;
            }
            const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - walkStart).count();
            if (elapsed >= kWalkBudgetSeconds) {
                ctx->LogInfo("ui-monkey: stopping after %d of %d steps (%.0f s) — walk time budget reached", step,
                             steps, elapsed);
                break;
            }
            const unsigned action = rng() % 10u;
            if (action < 4u) {
                ctx->KeyPress(RandomNavKey(rng));
            } else if (action < 6u) {
                const char s[2] = {RandomPrintable(rng), '\0'};
                ctx->KeyChars(s);
            } else if (action < 9u) {
                const ImVec2 disp = ImGui::GetIO().DisplaySize;
                if (disp.x > 1.0f && disp.y > 1.0f) {
                    const float x = static_cast<float>(rng() % static_cast<unsigned>(disp.x));
                    const float y = static_cast<float>(rng() % static_cast<unsigned>(disp.y));
                    ctx->MouseMoveToPos(ImVec2(x, y));
                    if ((rng() & 1u) != 0u) {
                        ctx->MouseClick(ImGuiMouseButton_Left);
                    }
                }
            } else {
                ctx->Yield(); // an idle frame
            }

            // Periodically escape so a random click that opened a modal/menu can't wedge the
            // walk (and so we exercise the open→dismiss paths repeatedly).
            if (step % 37 == 0) {
                ctx->KeyPress(ImGuiKey_Escape);
            }
            ctx->Yield();
        }

        // Leave the UI in a clean-ish state for any subsequent test.
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield();
        if (ctx->IsError()) {
            ctx->LogWarning("ui-monkey: the engine stopped the test at step %d of %d; no completion", step, steps);
            return;
        }
        const int heldQuits = quitHold.Release(); // the walk is over; nothing after this sends input
        if (heldQuits > 0) {
            ctx->LogInfo("ui-monkey: %d app-quit request(s) were held during the walk", heldQuits);
        }
        ctx->LogInfo("ui-monkey: %d file dialog(s) cancelled, %d link(s) not opened", s_cancelledFilePickers,
                     s_unopenedLinks);
        ctx->LogInfo("ui-monkey: completed %d steps without a crash", step);
    };
}

} // namespace

extern "C" void SmatchetRegisterUiMonkeyTests(ImGuiTestEngine* engine) {
    // Opt-in only: inert unless SMATCHET_UI_MONKEY=1 so the required `ui_test.run --all`
    // lane never runs the random walker. An advisory step sets the var and runs it via
    // `--name="UiMonkey"` (category substring — the engine filter is never a glob).
    if (!MonkeyEnabled()) {
        return;
    }
    // The longer kill threshold applies to every test of this engine run, which in the nightly is the
    // monkey alone (filter "UiMonkey"); the walk still ends itself before it. A frame that never finishes
    // was never the watchdog's to catch (it runs between frames): the parent's --timeout and the
    // workflow's `timeout` are the hang backstops.
    ImGuiTestEngine_GetIO(engine).ConfigWatchdogKillTest = kWatchdogKillTestSeconds;
    RegisterRandomWalk(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
