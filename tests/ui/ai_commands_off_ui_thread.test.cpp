// ai_commands_off_ui_thread.test.cpp — bucket-E tests of ai.probe and ai.send-once as the command palette runs them
// (#3092): the dispatch returns at once, the provider is asked on a worker, and the outcome is a toast. Nothing is sent
// while the settings file cannot be read, because the defaults used then can name a host the user did not choose.
//
// They live here because the unit-test binaries are built without SMATCHET_WITH_AI. A stub client stands in for the
// provider, so nothing leaves the machine.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_AI)

#include "AiClientFactory.h"
#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IAppThreading.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "ConfigManager.h"
#include "IAiClient.h"
#include "ThrowawayProfile.h"
#include "Ui/SmatchetToast.h"

#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>

namespace {

namespace fs = ghc::filesystem;
using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandResult;

std::atomic<bool> g_stubRelease{false};
std::atomic<int> g_stubCalls{0};
std::atomic<int> g_stubCallsOnUiThread{0};
std::thread::id g_uiThread; // written in GuiFunc before the dispatch that starts the worker

// Returns once the test lets the provider answer, or `cancel` is set (then true).
bool EnterStub(const AiCancelToken& cancel) {
    if (std::this_thread::get_id() == g_uiThread) {
        g_stubCallsOnUiThread.fetch_add(1);
        g_stubRelease.store(true); // a regression fails the test instead of hanging the frame loop
    }
    g_stubCalls.fetch_add(1);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!g_stubRelease.load() && std::chrono::steady_clock::now() < deadline) {
        if (cancel && cancel->load()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

// A provider that answers with an error once the test lets it.
class HeldAiClient : public IAiClient {
  public:
    std::string GetProviderName() const override { return "stub"; }
    std::string ProbeReachability(const AiClientConfig& /*cfg*/) override {
        (void)EnterStub(nullptr);
        return "stub refused";
    }
    void SendStreaming(const AiClientConfig& /*cfg*/, const AiChatRequest& /*req*/, const DeltaCallback& /*onDelta*/,
                       const ErrorCallback& onError, const CancelToken& cancel) override {
        AiStreamError err;
        err.WasCancelled = EnterStub(cancel);
        err.HttpStatus = err.WasCancelled ? 0 : 500;
        err.Message = err.WasCancelled ? "stub cancelled" : "stub refused";
        onError(err);
    }
};

std::unique_ptr<IAiClient> MakeHeldClient(AiProvider /*provider*/) { return std::make_unique<HeldAiClient>(); }

struct StubScope {
    StubScope() {
        g_stubRelease.store(false);
        g_stubCalls.store(0);
        g_stubCallsOnUiThread.store(0);
        AiClientFactory::SetTestOverride(&MakeHeldClient);
        SmatchetToastManager::Instance().ClearHistory();
    }
    ~StubScope() {
        g_stubRelease.store(true);
        AiClientFactory::SetTestOverride(nullptr);
    }
    StubScope(const StubScope&) = delete;
    StubScope& operator=(const StubScope&) = delete;
};

// The settings file grown over the 64 MiB read cap, which every platform reports as unreadable; put back on exit.
struct UnreadableSettings {
    UnreadableSettings() : Path(ConfigManager::GetConfigPath()), Size(fs::file_size(Path)) {
        fs::resize_file(Path, 64u * 1024u * 1024u + 1u);
        ConfigManager::InvalidateCache();
    }
    ~UnreadableSettings() {
        std::error_code ec;
        fs::resize_file(Path, Size, ec);
        ConfigManager::InvalidateCache();
    }
    UnreadableSettings(const UnreadableSettings&) = delete;
    UnreadableSettings& operator=(const UnreadableSettings&) = delete;
    std::string Path;
    std::uintmax_t Size;
};

// Dispatched from GuiFunc, which runs on the UI thread; TestFunc has a thread of its own.
struct PendingRun {
    AppController* App = nullptr;
    const char* Name = nullptr; // dispatched by the next frame, then null
    CommandResult Result;
};
PendingRun g_run;

void DispatchPending(ImGuiTestContext* /*ctx*/) {
    if (g_run.App == nullptr || g_run.Name == nullptr) {
        return;
    }
    g_uiThread = std::this_thread::get_id();
    CommandContext ctx;
    ctx.ScenarioHost = g_run.App;
    ctx.Threading = g_run.App;
    ctx.Source = smatchet::cmd::CommandSource::Palette;
    nlohmann::json args = nlohmann::json::object();
    args["provider"] = "ollama-native";
    if (std::string(g_run.Name) == "ai.send-once") {
        args["prompt"] = "hi";
    }
    const char* const name = g_run.Name;
    g_run.Name = nullptr;
    g_run.Result = g_run.App->Commands().Dispatch(name, args, ctx);
}

bool RunFromUi(ImGuiTestContext* ctx, const char* name) {
    g_run.Result = CommandResult();
    g_run.Name = name;
    ctx->Yield(2);
    return g_run.Name == nullptr;
}

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done() && std::chrono::steady_clock::now() < deadline) {
        ctx->Yield();
    }
    return done();
}

const ToastHistoryEntry* FindToast(const char* text) {
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        if (entry.Message.find(text) != std::string::npos) {
            return &entry;
        }
    }
    return nullptr;
}

void CheckLeavesUiThread(ImGuiTestContext* ctx, const char* name) {
    const StubScope stub;
    IM_CHECK_NO_RET(RunFromUi(ctx, name));
    // The dispatch is back while the provider still holds its answer.
    const bool started = g_run.Result.Ok && g_run.Result.Data && g_run.Result.Data->value("started", false);
    IM_CHECK_NO_RET(started);
    IM_CHECK_EQ_NO_RET(g_stubCallsOnUiThread.load(), 0);
    if (!started) {
        return; // nothing runs on a worker, so the waits below would only run out
    }
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_stubCalls.load() == 1; }));
    IM_CHECK_NO_RET(FindToast("stub refused") == nullptr);
    g_stubRelease.store(true);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return FindToast("stub refused") != nullptr; }));
    const ToastHistoryEntry* const toast = FindToast("stub refused");
    IM_CHECK_NO_RET(toast != nullptr && toast->Type == ToastType::Error);
}

void CheckSendsNothingUnread(ImGuiTestContext* ctx, const char* name) {
    const StubScope stub;
    g_stubRelease.store(true);
    const UnreadableSettings unreadable;
    IM_CHECK_NO_RET(RunFromUi(ctx, name));
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return FindToast("settings file could not be read") != nullptr; }));
    IM_CHECK_EQ_NO_RET(g_stubCalls.load(), 0);
}

// The app as a worker sees it: running, or shutting down.
class WorkerView final : public IAppThreading {
  public:
    explicit WorkerView(bool quitting) : quitting_(quitting) {}
    bool IsOnUiThread() const override { return false; }
    void PostToMainThread(std::function<void()> /*fn*/) override {}
    void LaunchBackgroundTask(std::function<void()> /*task*/) override {}
    bool AcceptsPosts() const override { return !quitting_; }

  private:
    const bool quitting_;
};

// ai.send-once run on this thread, as a worker does; returns the error it answers with.
std::string SendOnceError(AppController& app, WorkerView& view, int timeoutMs) {
    CommandContext cmdCtx;
    cmdCtx.ScenarioHost = &app;
    cmdCtx.Threading = &view;
    nlohmann::json args = nlohmann::json::object();
    args["provider"] = "ollama-native";
    args["prompt"] = "hi";
    args["timeout-ms"] = timeoutMs;
    const CommandResult r = app.Commands().Dispatch("ai.send-once", args, cmdCtx);
    return r.Data ? r.Data->value("error", std::string()) : std::string("no data");
}

// A quit waits for the workers, so a provider that does not answer must not hold it for the whole timeout.
void RegisterQuitCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "AiCommands_QuitEndsTheRequest");
    t->TestFunc = [](ImGuiTestContext* /*ctx*/) {
        AppController* const app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const StubScope stub;
        WorkerView quitting(true);
        const std::string error = SendOnceError(*app, quitting, 30000);
        IM_CHECK_EQ_NO_RET(g_stubCalls.load(), 1);
        IM_CHECK_STR_EQ_NO_RET(error.c_str(), "stub cancelled");
    };
}

// The longest timeout the command takes must not wrap into one that has already passed.
void RegisterLongestTimeoutCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "AiCommands_LongestTimeoutDoesNotCancel");
    t->TestFunc = [](ImGuiTestContext* /*ctx*/) {
        AppController* const app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const StubScope stub;
        std::thread provider([] { // answers after the watchdog has looked a few times (every 100 ms)
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            g_stubRelease.store(true);
        });
        WorkerView running(false);
        const std::string error = SendOnceError(*app, running, std::numeric_limits<int>::max());
        provider.join();
        IM_CHECK_EQ_NO_RET(g_stubCalls.load(), 1);
        IM_CHECK_STR_EQ_NO_RET(error.c_str(), "stub refused");
    };
}

void RegisterCase(ImGuiTestEngine* engine, const char* testName, void (*check)(ImGuiTestContext*, const char*)) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", testName);
    t->UserData = reinterpret_cast<void*>(check);
    t->GuiFunc = DispatchPending;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* const app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        IM_CHECK(BucketE::InThrowawayProfile()); // the unreadable case writes to the settings file
        g_run.App = app;
        const auto run = reinterpret_cast<void (*)(ImGuiTestContext*, const char*)>(ctx->Test->UserData);
        run(ctx, "ai.probe");
        run(ctx, "ai.send-once");
        g_run.App = nullptr;
        ctx->Yield();
    };
}

} // namespace

extern "C" void SmatchetRegisterAiCommandsOffUiThreadTests(ImGuiTestEngine* engine) {
    RegisterCase(engine, "AiCommands_AskTheProviderOnAWorker", CheckLeavesUiThread);
    RegisterCase(engine, "AiCommands_SendNothingWhileSettingsAreUnreadable", CheckSendsNothingUnread);
    RegisterQuitCase(engine);
    RegisterLongestTimeoutCase(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_AI
