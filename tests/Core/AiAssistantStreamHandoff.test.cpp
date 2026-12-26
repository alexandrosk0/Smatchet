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

// Streams one chunk, then the final delta.
std::unique_ptr<IAiClient> MakeOneChunkStub(AiProvider /*provider*/) {
    smatchet_tests::StubAiClientScript script;
    script.ProviderName = "stub";
    script.DeltaSequence = {"hi"};
    script.PerDeltaSleepMs = 0;
    return std::make_unique<smatchet_tests::StubAiClient>(script);
}

// Reports a server error before any chunk.
std::unique_ptr<IAiClient> MakeFailingStub(AiProvider /*provider*/) {
    smatchet_tests::StubAiClientScript script;
    script.ProviderName = "stub";
    script.DeltaSequence = {"never sent"};
    script.ErrorAtIndex = 0;
    script.PerDeltaSleepMs = 0;
    return std::make_unique<smatchet_tests::StubAiClient>(script);
}

// Runs one turn to its end without draining, then overflows the droppable queue before the first
// drain, as a stalled UI thread would. `endState` is the state the worker stores once the turn is over.
void RunTurnThenOverflowQueue(AiAssistantController::State endState, smatchet_tests::FakeAiAssistantUiState& ui) {
    MainThreadDispatcher dispatcher;
    ui.hydrated = false;
    ui.turnGen = 1;
    ui.inFlight = true; // the send button sets it when Submit accepts the turn
    {
        AiAssistantController controller(dispatcher, ui);
        REQUIRE(controller.Submit(1, "hello", std::vector<AiContextBlock>()));

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while ((dispatcher.QueueLen() == 0u || controller.CurrentState() != endState) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        REQUIRE(dispatcher.QueueLen() > 0u);
        REQUIRE(controller.CurrentState() == endState);

        // One past the cap, so something is dropped even when the turn posted no droppable task.
        for (std::size_t i = 0; i <= MainThreadDispatcher::kMaxQueueSize; ++i) {
            dispatcher.PostToMainThread([]() {});
        }
        REQUIRE(dispatcher.DroppedTaskCount() > 0u);
    }
    smatchet_tests::DrainAll(dispatcher);
}

} // namespace

TEST_CASE("AiAssistantController: a finished turn releases the send button after a queue overflow") {
    AiClientFactory::SetTestOverride(&MakeOneChunkStub);
    smatchet_tests::FakeAiAssistantUiState ui;
    RunTurnThenOverflowQueue(AiAssistantController::State::Idle, ui);
    AiClientFactory::SetTestOverride(nullptr);

    CHECK_FALSE(ui.inFlight);
    CHECK(ui.history.size() == 1u);
}

TEST_CASE("AiAssistantController: a failed turn releases the send button after a queue overflow") {
    AiClientFactory::SetTestOverride(&MakeFailingStub);
    smatchet_tests::FakeAiAssistantUiState ui;
    RunTurnThenOverflowQueue(AiAssistantController::State::Errored, ui);
    AiClientFactory::SetTestOverride(nullptr);

    CHECK_FALSE(ui.inFlight);
    CHECK(ui.lastError.find("scripted error") != std::string::npos);
}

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

// ---- How a turn ends in the conversation, as it is today. "Pinned bug" marks what an open Issue calls wrong.
// One thread: the test drains while the worker streams.

namespace {

// The client factory for one test, also when a REQUIRE ends it early.
struct ClientOverride {
    explicit ClientOverride(AiClientFactory::TestOverrideFn factory) { AiClientFactory::SetTestOverride(factory); }
    ~ClientOverride() { AiClientFactory::SetTestOverride(nullptr); }
    ClientOverride(const ClientOverride&) = delete;
    ClientOverride& operator=(const ClientOverride&) = delete;
};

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

// Runs one turn to its end; `ui` holds the state the panel would show.
void RunTurn(smatchet_tests::FakeAiAssistantUiState& ui, AiClientFactory::TestOverrideFn factory) {
    const ClientOverride clients(factory);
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
    CHECK_FALSE(ui.inFlight);
    CHECK(ui.streamBuf.empty());
    CHECK(ui.history.size() == ui.historyRowIds.size());
}

} // namespace

TEST_CASE("AiAssistantController: a failed turn drops the text that arrived and shows the error (#3134)") {
    g_script = TurnScript{"half an ans", "", true};
    smatchet_tests::FakeAiAssistantUiState ui;
    RunTurn(ui, &MakeTurnScript);
    CHECK(ui.history.empty()); // pinned bug
    CHECK(ui.lastError.find("connection reset") != std::string::npos);
}

TEST_CASE("AiAssistantController: a reply that was cut off looks complete (#3133)") {
    smatchet_tests::FakeAiAssistantUiState ui;
    SUBCASE("complete") {
        g_script = TurnScript{"done", "stop", false};
        RunTurn(ui, &MakeTurnScript);
        REQUIRE(ui.history.size() == 1u);
        CHECK(ui.history[0].Content == "done");
    }
    SUBCASE("length limit") {
        g_script = TurnScript{"the first par", "length", false};
        RunTurn(ui, &MakeTurnScript);
        REQUIRE(ui.history.size() == 1u);
        CHECK(ui.history[0].Content == "the first par"); // pinned bug: no word about the limit
    }
    SUBCASE("no text at all") {
        g_script = TurnScript{"", "length", false};
        RunTurn(ui, &MakeTurnScript);
        REQUIRE(ui.history.size() == 1u);
        CHECK(ui.history[0].Content.empty()); // pinned bug: an empty message
    }
    CHECK(ui.lastError.empty());
}

TEST_CASE("AiAssistantController: text another turn left behind is mixed into this reply (#3135)") {
    g_script = TurnScript{"mine", "stop", false};
    smatchet_tests::FakeAiAssistantUiState ui;
    ui.streamBuf = "theirs ";
    RunTurn(ui, &MakeTurnScript);
    REQUIRE(ui.history.size() == 1u);
    CHECK(ui.history[0].Content == "theirs mine"); // pinned bug
}

// ---- What a turn sends, and what a model change does to the conversation.

namespace {

std::string Flat(const std::vector<AiMessage>& turns) {
    std::string out;
    for (const AiMessage& m : turns) {
        out += m.Role.substr(0, 1) + ":" + m.Content + "|";
    }
    return out;
}

// Records what the worker sent; read by the test after the turn has ended.
std::vector<AiMessage> g_sentTurns;
std::atomic<bool> g_blockingStarted(false);

class RecordingClient final : public IAiClient {
  public:
    std::string GetProviderName() const override { return "recording"; }
    std::string ProbeReachability(const AiClientConfig&) override { return std::string(); }
    void SendStreaming(const AiClientConfig&, const AiChatRequest& req, const DeltaCallback& onDelta,
                       const ErrorCallback&, const CancelToken&) override {
        g_sentTurns = req.History;
        AiStreamDelta last;
        last.TokenChunk = "answer";
        last.IsFinal = true;
        last.FinishReason = "stop";
        onDelta(last);
    }
};

// Answers nothing until it is cancelled.
class BlockingClient final : public IAiClient {
  public:
    std::string GetProviderName() const override { return "blocking"; }
    std::string ProbeReachability(const AiClientConfig&) override { return std::string(); }
    void SendStreaming(const AiClientConfig&, const AiChatRequest&, const DeltaCallback&, const ErrorCallback& onError,
                       const CancelToken& cancel) override {
        g_blockingStarted.store(true);
        while (!cancel->load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        AiStreamError err;
        err.WasCancelled = true;
        onError(err);
    }
};

template <typename Client> std::unique_ptr<IAiClient> Make(AiProvider /*provider*/) {
    return std::make_unique<Client>();
}

// As the panel does: submit, then add the question; returns when the reply is in.
void Ask(AiAssistantController& controller, MainThreadDispatcher& dispatcher,
         smatchet_tests::FakeAiAssistantUiState& ui, const std::string& prompt, const std::string& model) {
    REQUIRE(controller.Submit(++ui.turnGen, prompt, std::vector<AiContextBlock>(), model, std::string()));
    ui.inFlight = true;
    AiMessage question;
    question.Role = "user";
    question.Content = prompt;
    ui.history.push_back(question);
    ui.historyRowIds.push_back(-1);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (ui.inFlight && std::chrono::steady_clock::now() < deadline) {
        dispatcher.Drain();
        std::this_thread::yield();
    }
    REQUIRE_FALSE(ui.inFlight);
}

} // namespace

TEST_CASE("AiAssistantController: only the last message is sent (#3088)") {
    const ClientOverride clients(&Make<RecordingClient>);
    MainThreadDispatcher dispatcher;
    smatchet_tests::FakeAiAssistantUiState ui;
    {
        AiAssistantController controller(dispatcher, ui);
        Ask(controller, dispatcher, ui, "list the risks", "m1");
        Ask(controller, dispatcher, ui, "expand on the second", "m1");
        CHECK(Flat(ui.history) == "u:list the risks|a:answer|u:expand on the second|a:answer|");
        CHECK(Flat(g_sentTurns) == "u:expand on the second|"); // pinned bug
        CHECK(ui.lastError.empty());
    }
}

TEST_CASE("AiAssistantController: a model change clears the chat, the new question included (#3126)") {
    const ClientOverride clients(&Make<RecordingClient>);
    MainThreadDispatcher dispatcher;
    smatchet_tests::FakeAiAssistantUiState ui;
    {
        AiAssistantController controller(dispatcher, ui);
        Ask(controller, dispatcher, ui, "first", "m1");
        Ask(controller, dispatcher, ui, "second", "m2");
        CHECK(Flat(ui.history) == "a:answer|"); // pinned bug
        CHECK(ui.history.size() == ui.historyRowIds.size());
        CHECK(ui.lastError == "[model changed - chat cleared]");
        CHECK(Flat(g_sentTurns) == "u:second|");
    }
}

TEST_CASE("AiAssistantController: cancelling a turn that waits behind another leaves the panel busy (#3125)") {
    const ClientOverride clients(&Make<BlockingClient>);
    g_blockingStarted.store(false);
    MainThreadDispatcher dispatcher;
    smatchet_tests::FakeAiAssistantUiState ui;
    {
        AiAssistantController controller(dispatcher, ui);
        REQUIRE(controller.Submit(++ui.turnGen, "script", std::vector<AiContextBlock>()));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!g_blockingStarted.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        REQUIRE(g_blockingStarted.load());
        REQUIRE(controller.Submit(++ui.turnGen, "panel", std::vector<AiContextBlock>()));
        ui.inFlight = true;
        controller.Cancel();
    } // joins the worker: both turns are over
    smatchet_tests::DrainAll(dispatcher);
    CHECK(ui.inFlight); // pinned bug
}

#endif // SMATCHET_WITH_AI
