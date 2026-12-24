// AiAssistantStreamHandoff — TSan pass over the AiAssistant streaming worker→UI hand-off (slice
// 2c of docs/plans/active/tsan-imgui-linked-target.md; the playbook's "AI streaming cancel/submit
// race" candidate). Slices 2a/2b decoupled AiAssistantController from AppController and g_ui, so it
// now links headless: depends only on MainThreadDispatcher + IAiAssistantUiState (a fake here) and
// a stub IAiClient (via AiClientFactory::SetTestOverride + the FakeAiClientFactory stub that omits
// the real cpr clients).
//
// What ThreadSanitizer instruments: the controller's WORKER thread runs RunRequest → SendStreaming
// (the stub fires onDelta/onError on the worker), each callback PostToMainThread()-s a lambda; the
// test "UI" thread spins Drain() and runs those lambdas, which mutate the fake UI-state. The
// hand-off is race-free ONLY if the dispatcher serialises the posts onto the draining thread and
// the fake UI-state is touched on that thread alone — exactly the production marshalling contract.
// It also exercises the controller's internal cross-thread state (pending_/mutex_, state_ atomic,
// currentCancel_ swap) across Submit + the destructor's shutdown-join.
//
// The turn need not reach the happy stream path to be meaningful: a headless config that errors
// early still drives the worker → MakeOnError → PostToMainThread, so the same hand-off surface is
// instrumented either way. Assertions are intentionally weak (no crash, consistent post-drain
// state) — TSan-cleanliness is the real assertion.

#include "AiAssistantController.h"

#if defined(SMATCHET_WITH_AI)

#include "../support/DrainDispatcher.h"
#include "../support/FakeAiAssistantUiState.h"
#include "../support/StubAiClient.h"

#include "AiClientFactory.h"
#include "AiTypes.h"
#include "ConfigManager.h"
#include "IAiClient.h"
#include "MainThreadDispatcher.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

// Installed via AiClientFactory::SetTestOverride — every MakeAiClient() call returns a fresh stub
// that streams a few deltas on the worker thread (no cpr, no network).
std::unique_ptr<IAiClient> MakeStub(AiProvider /*provider*/) {
    smatchet_tests::StubAiClientScript script;
    script.ProviderName = "stub";
    script.DeltaSequence = {"hel", "lo ", "wor", "ld"};
    script.PerDeltaSleepMs = 1;
    return std::make_unique<smatchet_tests::StubAiClient>(script);
}

constexpr std::size_t kManyChunks = 64;

// Stub for the coalescing test: many tiny chunks emitted back-to-back (no per-delta
// sleep) so they land well inside one 80 ms flush window on the worker side.
std::unique_ptr<IAiClient> MakeManyChunkStub(AiProvider /*provider*/) {
    smatchet_tests::StubAiClientScript script;
    script.ProviderName = "stub";
    script.DeltaSequence.assign(kManyChunks, "x");
    script.PerDeltaSleepMs = 0;
    return std::make_unique<smatchet_tests::StubAiClient>(script);
}

} // namespace

TEST_CASE("AiAssistantController: streaming worker→dispatcher→UI-state hand-off is race-free") {
    AiClientFactory::SetTestOverride(&MakeStub);

    MainThreadDispatcher dispatcher;
    smatchet_tests::FakeAiAssistantUiState ui;
    ui.hydrated = false; // skip the SQLite persist enqueue path (no LocalCacheManager wired)
    ui.turnGen = 1;      // match Submit's turnGen so posted callbacks are not dropped as stale

    {
        AiAssistantController controller(dispatcher, ui);

        // The "UI" thread: spin Drain() so the worker's PostToMainThread() lambdas run (and mutate
        // `ui`) concurrently with the worker producing them. `ui` is touched ONLY here + after the
        // join below — never from the worker directly — mirroring the g_ui UI-thread-only contract.
        std::atomic<bool> stopDrain(false);
        std::atomic<bool> handoffDone(false);
        std::thread drainer([&]() {
            while (!stopDrain.load(std::memory_order_acquire)) {
                dispatcher.Drain();
                // The final delta's drained lambda commits exactly one assistant message
                // (AiAssistantController.cpp MakeOnDelta, isFinal branch). Reading ui.history
                // HERE is race-free: this drainer is the only thread that touches `ui`, and
                // only inside the Drain() above. Publishing the completion via an atomic lets
                // the UI-thread wait below key off the real hand-off instead of a fixed sleep.
                if (!ui.history.empty()) {
                    handoffDone.store(true, std::memory_order_release);
                }
                std::this_thread::yield();
            }
        });

        // The override was installed BEFORE construction, so the ctor's MakeAiClient() returns the
        // stub and Submit() accepts the turn. If the factory seam ever broke, client_ would be null,
        // Submit() would short-circuit to false (AiAssistantController.cpp:178), and the worker→UI
        // hand-off would never run — so assert acceptance to keep this from silently no-op'ing.
        const bool submitted = controller.Submit(1, "hello", std::vector<AiContextBlock>());
        CHECK(submitted);

        // Deterministic hand-off wait, replacing a fixed 80 ms sleep that flaked under TSan's
        // thread-scheduling slowdown: block until the drainer signals the assistant message landed
        // (i.e. the worker→dispatcher→UI post-back actually ran). The wall-clock deadline is a
        // SAFETY bound, not a timing budget — the stub streams in ~5 ms, so a healthy run signals
        // almost immediately; a regression that breaks the post-back falls through and fails the
        // CHECKs below instead of hanging CI.
        const auto handoffDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!handoffDone.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < handoffDeadline) {
            std::this_thread::yield();
        }

        stopDrain.store(true, std::memory_order_release);
        drainer.join();
    } // controller dtor: flips its cancel atom + joins the worker (bounded) — no race, no deadlock

    // Drain AFTER teardown: the dtor's worker-join can post the turn's final lambdas, so draining
    // here (single-threaded, worker joined) flushes them deterministically — else QueueLen() flakes.
    smatchet_tests::DrainAll(dispatcher);
    AiClientFactory::SetTestOverride(nullptr);

    // Proves the worker→dispatcher→UI hand-off actually ran (not the no-client short-circuit): the
    // stub's final delta pushes exactly one assistant message. TSan-cleanliness is the core assertion.
    CHECK(ui.history.size() == 1u);
    CHECK(ui.history.size() == ui.historyRowIds.size()); // the two parallel vectors stay in lock-step
    CHECK(dispatcher.QueueLen() == 0u);
}

TEST_CASE("AiAssistantController: worker-side coalescing posts far fewer dispatcher tasks than chunks") {
    AiClientFactory::SetTestOverride(&MakeManyChunkStub);

    MainThreadDispatcher dispatcher;
    smatchet_tests::FakeAiAssistantUiState ui;
    ui.hydrated = false;
    ui.turnGen = 3;

    std::size_t drainedTasks = 0;
    {
        AiAssistantController controller(dispatcher, ui);
        const bool submitted = controller.Submit(3, "many chunks", std::vector<AiContextBlock>());
        CHECK(submitted);

        // Drain on this thread only and count every task that ran. The final delta's
        // task commits the assistant message, and it is the last post the stream can
        // produce — once history is non-empty the drained-task total equals the total
        // posts the worker made for the whole stream.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (ui.history.empty() && std::chrono::steady_clock::now() < deadline) {
            dispatcher.Drain();
            drainedTasks += dispatcher.LastDrainTaskCount();
            std::this_thread::yield();
        }
    }

    smatchet_tests::DrainAll(dispatcher);
    AiClientFactory::SetTestOverride(nullptr);

    // Coalescing must not reorder or drop content: exactly one committed message
    // carrying every streamed byte.
    REQUIRE(ui.history.size() == 1u);
    CHECK(ui.history[0].Content == std::string(kManyChunks, 'x'));
    // Pre-coalescing behaviour posted one task per chunk (kManyChunks + final = 65).
    // A tight no-sleep stream coalesces into 1-2 flush windows; the loose bound
    // absorbs scheduler pauses (each >80 ms stall adds one post) without letting a
    // per-chunk-post regression pass.
    CHECK(drainedTasks >= 1u);
    CHECK(drainedTasks <= 8u);
}

TEST_CASE("AiAssistantController: Submit then Cancel racing the worker is race-free") {
    AiClientFactory::SetTestOverride(&MakeStub);

    MainThreadDispatcher dispatcher;
    smatchet_tests::FakeAiAssistantUiState ui;
    ui.turnGen = 7;

    {
        AiAssistantController controller(dispatcher, ui);

        std::atomic<bool> stopDrain(false);
        std::thread drainer([&]() {
            while (!stopDrain.load(std::memory_order_acquire)) {
                dispatcher.Drain();
                std::this_thread::yield();
            }
        });

        const bool submitted = controller.Submit(7, "race", std::vector<AiContextBlock>());
        CHECK(submitted); // turn accepted → the worker runs → the Submit/Cancel race below is real
        // Cancel from this thread while the worker streams — exercises currentCancel_ (shared_ptr
        // swap on Submit vs store on Cancel vs load on the worker) + the state_ transitions.
        controller.Cancel();

        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        stopDrain.store(true, std::memory_order_release);
        drainer.join();
    }

    // Drain AFTER teardown (see the hand-off test) so worker-join postings flush deterministically.
    smatchet_tests::DrainAll(dispatcher);
    AiClientFactory::SetTestOverride(nullptr);
    // Cancel timing is non-deterministic (it may land before or after deltas), so assert acceptance
    // + post-drain consistency rather than a specific stream result; TSan-cleanliness is the point.
    CHECK(ui.history.size() == ui.historyRowIds.size());
    CHECK(dispatcher.QueueLen() == 0u);
}

// ---- How a turn ends in the conversation. One thread: the test drains while the worker streams.

namespace {

// What the next client does on the worker: some text, then a final or an error.
struct TurnScript {
    std::string text;
    std::string finishReason; // of the final delta
    bool fail = false;        // report an error instead
};
TurnScript g_script;

class TurnScriptClient final : public IAiClient {
  public:
    std::string GetProviderName() const override { return "script"; }
    std::string ProbeReachability(const AiClientConfig&) override { return std::string(); }
    void SendStreaming(const AiClientConfig&, const AiChatRequest&, const DeltaCallback& onDelta,
                       const ErrorCallback& onError, const CancelToken&) override {
        AiStreamDelta d;
        d.TokenChunk = g_script.text;
        onDelta(d); // well inside the flush window, so it is still held when the turn ends
        if (g_script.fail) {
            AiStreamError err;
            err.Message = "connection reset";
            onError(err);
            return;
        }
        AiStreamDelta last;
        last.IsFinal = true;
        last.FinishReason = g_script.finishReason;
        onDelta(last);
    }
};

std::unique_ptr<IAiClient> MakeTurnScript(AiProvider /*provider*/) { return std::make_unique<TurnScriptClient>(); }

int g_clientsLeft = 0;
std::unique_ptr<IAiClient> MakeLimited(AiProvider provider) {
    return g_clientsLeft-- > 0 ? MakeTurnScript(provider) : nullptr;
}

// Runs one turn to its end; `ui` holds the state the panel would show.
void RunTurn(smatchet_tests::FakeAiAssistantUiState& ui, AiClientFactory::TestOverrideFn factory) {
    AiClientFactory::SetTestOverride(factory);
    MainThreadDispatcher dispatcher;
    ui.hydrated = false;
    ui.turnGen = 5;
    ui.inFlight = true;
    {
        AiAssistantController controller(dispatcher, ui);
        CHECK(controller.Submit(5, "q", std::vector<AiContextBlock>()));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (ui.inFlight && std::chrono::steady_clock::now() < deadline) {
            dispatcher.Drain();
            std::this_thread::yield();
        }
    }
    smatchet_tests::DrainAll(dispatcher);
    AiClientFactory::SetTestOverride(nullptr);
    CHECK_FALSE(ui.inFlight);
    CHECK(ui.streamBuf.empty());
    CHECK(ui.history.size() == ui.historyRowIds.size());
}

} // namespace

TEST_CASE("AiAssistantController: a failed turn keeps the text that arrived and shows the error (#3134)") {
    g_script = TurnScript{"half an ans", "", true};
    smatchet_tests::FakeAiAssistantUiState ui;
    RunTurn(ui, &MakeTurnScript);
    REQUIRE(ui.history.size() == 1u);
    CHECK(ui.history[0].Content == "half an ans\n[interrupted]");
    CHECK(ui.lastError == "API Error: connection reset");
}

TEST_CASE("AiAssistantController: a reply that was cut off says so (#3133)") {
    smatchet_tests::FakeAiAssistantUiState ui;
    SUBCASE("complete") {
        g_script = TurnScript{"done", "stop", false};
        RunTurn(ui, &MakeTurnScript);
        REQUIRE(ui.history.size() == 1u);
        CHECK(ui.history[0].Content == "done");
        CHECK(ui.lastError.empty());
    }
    SUBCASE("length limit") {
        g_script = TurnScript{"the first par", "length", false};
        RunTurn(ui, &MakeTurnScript);
        REQUIRE(ui.history.size() == 1u);
        CHECK(ui.history[0].Content == "the first par\n[cut off: the length limit was reached]");
    }
    SUBCASE("no text at all: a notice, and no empty message") {
        g_script = TurnScript{"", "length", false};
        RunTurn(ui, &MakeTurnScript);
        CHECK(ui.history.empty());
        CHECK(ui.lastError.find("no reply text") != std::string::npos);
        CHECK(ui.lastError.find("length limit") != std::string::npos);
    }
}

TEST_CASE("AiAssistantController: text another turn left behind is not mixed into this reply (#3135)") {
    g_script = TurnScript{"mine", "stop", false};
    smatchet_tests::FakeAiAssistantUiState ui;
    ui.streamBuf = "theirs";
    ui.streamOwner = 4;
    RunTurn(ui, &MakeTurnScript);
    REQUIRE(ui.history.size() == 2u);
    CHECK(ui.history[0].Content == "theirs\n[interrupted]");
    CHECK(ui.history[1].Content == "mine");
}

TEST_CASE("AiAssistantController: a turn whose provider cannot be built ends with an error") {
    g_script = TurnScript{"unused", "stop", false};
    // The config on disk may name another provider than the constructor's: whichever way, no second client.
    smatchet_tests::FakeAiAssistantUiState ui;
    AiClientFactory::SetTestOverride(&MakeLimited);
    g_clientsLeft = 1;
    MainThreadDispatcher dispatcher;
    ui.hydrated = false;
    ui.turnGen = 1;
    ui.inFlight = true;
    {
        AiAssistantController controller(dispatcher, ui);
        const TrackerConfig saved = ConfigManager::Load();
        TrackerConfig other = saved;
        other.AiProviderKind = saved.AiProviderKind == 1 ? 0 : 1;
        ConfigManager::Save(other);
        CHECK(controller.Submit(1, "q", std::vector<AiContextBlock>()));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (ui.inFlight && std::chrono::steady_clock::now() < deadline) {
            dispatcher.Drain();
            std::this_thread::yield();
        }
        ConfigManager::Save(saved);
    }
    smatchet_tests::DrainAll(dispatcher);
    AiClientFactory::SetTestOverride(nullptr);
    CHECK_FALSE(ui.inFlight);
    CHECK(ui.history.empty());
    CHECK(ui.lastError.find("not available") != std::string::npos);
}

#endif // SMATCHET_WITH_AI
