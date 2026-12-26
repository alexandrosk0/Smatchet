#include "AiAssistantController.h"

#if defined(SMATCHET_WITH_AI)

#include "AgentsMdLoader.h"
#include "AiChatTimestamp.h"
#include "AiClientFactory.h"
#include "AiContextBuilder.h"
#include "AiRequestBuilder.h"
#include "BackendAuditTrail.h"
#include "ConfigManager.h"
#include "IAiAssistantUiState.h"
#include "Logger.h"
#include "MainThreadDispatcher.h"
#include "SmatchetChatPersistWorker.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

// The streaming worker→UI hand-off reaches the chat UI state through IAiAssistantUiState
// (uiState_), NOT the global g_ui directly: production binds the process-lifetime
// GetGlobalAiAssistantUiState() adapter (so a dispatcher task draining after this controller
// is destroyed stays safe), while the ThreadSanitizer test binds a fake — keeping this TU
// free of the ImGui-bound UiDrawSession. See docs/plans/active/tsan-imgui-linked-target.md.

namespace {

AiProvider ProviderFromConfig(const TrackerConfig& cfg) {
    // Clamp identically to ConfigManager::Load — defence in depth in case
    // an out-of-range value sneaks through (e.g. cfg constructed in tests).
    switch (cfg.AiProviderKind) {
    case 0:
        return AiProvider::OpenAi;
    case 1:
        return AiProvider::Anthropic;
    case 2:
        return AiProvider::OllamaOpenAiCompat;
    case 3:
        return AiProvider::OllamaNative;
    case 4:
        return AiProvider::DeepSeek;
    default:
        return AiProvider::OpenAi;
    }
}

// Moves the streamed text into the conversation as the assistant's reply, followed by `ending` (a marker or a
// notice, may be empty), and queues it for storage. `destination` is where the turn went (AiMessage::SentTo). Does
// nothing when no text arrived. UI thread.
void CommitStreamedReply(IAiAssistantUiState& ui, const std::string& ending, const std::string& destination) {
    std::string& buf = ui.AssistantStreamBuf();
    if (buf.empty()) {
        return;
    }
    AiMessage reply;
    reply.Role = "assistant";
    reply.Content.swap(buf);
    reply.Content.append(ending);
    reply.CreatedAtUnixMs = smatchet::ai::NowUnixMs();
    reply.SentTo = destination;
    // Row-id slot grows in lock-step so the persist worker's callback can backfill the SQLite id. Gated on
    // hydrated: a reply that ends while the stored rows are being read is added to them by that load.
    const std::size_t newIdx = ui.AssistantHistory().size();
    if (ui.AssistantHistoryHydrated()) {
        smatchet::ai::chat_persist::EnqueueAppendAndTrim(reply, newIdx, ui.AssistantHistoryMaxRows());
    }
    ui.AssistantHistory().push_back(std::move(reply));
    ui.AssistantHistoryRowIds().push_back(-1);
}

// A question whose turn ended without any reply text is not sent again with the next prompt: the user may have been
// told that nothing was sent, the provider may refuse it each time, and a retry would send it twice. UI thread.
void ForgetUnansweredQuestion(IAiAssistantUiState& ui, const std::string& destination) {
    std::vector<AiMessage>& history = ui.AssistantHistory();
    // A cancel can come right after the reply was stored: then the reply is the last row, and its question stays.
    if (!history.empty() && history.back().Role == "user" && history.back().SentTo == destination) {
        history.back().SentTo.clear();
    }
}

// Adds a chunk of turn `turnGen` to the stream buffer. Text another turn left there is that turn's reply, cut
// off when this one took over: it is kept as its own message, never mixed with this reply. UI thread.
void AppendStreamText(IAiAssistantUiState& ui, std::uint64_t turnGen, const std::string& chunk) {
    if (ui.AssistantStreamOwner() != turnGen) {
        CommitStreamedReply(ui, kAiInterruptedMarker, std::string()); // whose it was is not known here
        ui.AssistantStreamOwner() = turnGen;
    }
    if (chunk.empty()) {
        return;
    }
    // Hard cap on assistantStreamBuf — defense-in-depth against a runaway provider that keeps streaming past
    // any reasonable response size. 4 MiB mirrors the SSE/NDJSON parser caps.
    constexpr std::size_t kMaxStreamBufBytes = 4u * 1024u * 1024u;
    std::string& buf = ui.AssistantStreamBuf();
    if (buf.size() >= kMaxStreamBufBytes) {
        return;
    }
    const std::size_t room = kMaxStreamBufBytes - buf.size();
    if (chunk.size() <= room) {
        buf.append(chunk);
    } else {
        buf.append(chunk, 0, room);
        buf.append("\n[truncated — response exceeded 4 MiB cap]");
    }
}

// SanitizeHeaderValue + BuildClientConfig (with the endpoint sanitize-with-consent
// gate) moved to the shared AiRequestBuilder seam so the debug ai.* commands build
// the exact production wire config (AGENTIC_INFRA_AUDIT.md B4 / P4).

} // namespace

AiAssistantController::AiAssistantController(MainThreadDispatcher& dispatcher, IAiAssistantUiState& uiState)
    : dispatcher_(dispatcher), uiState_(uiState) {
    const TrackerConfig cfg = ConfigManager::Load();
    const AiProvider provider = ProviderFromConfig(cfg);
    // Worker thread is not yet spawned, so the lock here is only for
    // memory-ordering hygiene; no contention is possible.
    std::lock_guard<std::mutex> lk(providerStateMutex_);
    cachedProvider_ = provider;
    client_ = AiClientFactory::MakeAiClient(provider);
    if (client_) {
        clientConfig_ = smatchet::ai::BuildClientConfig(cfg, provider);
    } else {
        // Phase D providers return null today. The controller stays alive so the
        // panel can render an error strip; Submit() will short-circuit until the
        // user picks a supported provider in Preferences.
    }
    worker_ = std::thread(&AiAssistantController::WorkerLoop, this);
}

AiAssistantController::~AiAssistantController() {
    {
        std::lock_guard<std::mutex> lk(queueMutex_);
        shuttingDown_ = true;
        if (currentCancel_) {
            currentCancel_->store(true, std::memory_order_release);
        }
        // Also flip every still-queued turn's own token — CPP_CODE_AUDIT.md #4:
        // without this, a turn that hasn't been popped by WorkerLoop yet would
        // stream to completion after currentCancel_ moves on to it (a shutdown
        // hang, not just a Cancel no-op).
        for (Request& queued : pending_) {
            if (queued.Cancel) {
                queued.Cancel->store(true, std::memory_order_release);
            }
        }
    }
    queueCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool AiAssistantController::Submit(uint64_t turnGen, std::string prompt, std::vector<AiContextBlock> context,
                                   std::string modelOverride, std::string effortOverride, bool continueConversation) {
    // Snapshot cached state under lock — the worker thread may rewrite both pointer
    // and enum concurrently when a new turn lands after the user switched provider
    // in Preferences. Reading `client_` raw or `cachedProvider_` raw here is UB.
    AiProvider snapshotProvider = AiProvider::OpenAi;
    bool haveClient = false;
    {
        std::lock_guard<std::mutex> lk(providerStateMutex_);
        haveClient = static_cast<bool>(client_);
        snapshotProvider = cachedProvider_;
    }
    const std::string snapshotProviderName = AiClientFactory::ProviderToString(snapshotProvider);
    if (!haveClient) {
        LOG_WARN("AiAssistantController::Submit dropped — no active client for provider '%s'.",
                 snapshotProviderName.c_str());
        // Returning false signals the UI's `dispatchSend` to NOT flip
        // `assistantInFlight = true`. Without this ack the Send button stuck
        // disabled for the lifetime of the app once Submit dropped a call.
        // The UI sets `assistantLastError` to a user-facing message on the
        // same tick so a visible error strip recovers the panel.
        return false;
    }
    LOG_INFO("AiAssistantController::Submit turnGen=%llu provider='%s' modelOverride='%s' effortOverride='%s' "
             "promptLen=%zu contextBlocks=%zu",
             static_cast<unsigned long long>(turnGen), snapshotProviderName.c_str(),
             modelOverride.empty() ? "<cfg>" : modelOverride.c_str(),
             effortOverride.empty() ? "<cfg>" : effortOverride.c_str(), prompt.size(), context.size());
    Request req;
    req.Config = std::make_shared<const TrackerConfig>(uiState_.AssistantConfig());
    req.Prompt = std::move(prompt);
    req.Context = std::move(context);
    req.TurnGen = turnGen;
    req.ModelOverride = std::move(modelOverride);
    req.EffortOverride = std::move(effortOverride);
    // Each queued turn owns its own cancel token from the moment it's created —
    // CPP_CODE_AUDIT.md #4: the token must NOT be shared/rebound via currentCancel_
    // here, or a later Submit() would silently steal the in-flight field out from
    // under an earlier turn that's still streaming.
    req.Cancel = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lk(queueMutex_);
        if (shuttingDown_) {
            LOG_WARN("AiAssistantController::Submit dropped — controller is shutting down (turnGen=%llu).",
                     static_cast<unsigned long long>(turnGen));
            return false;
        }
        uiState_.AssistantLastError().clear();
        uiState_.AssistantLastTurnComplete() = false;
        if (continueConversation) {
            ContinueConversation(req);
        }
        pending_.push_back(std::move(req));
    }
    queueCv_.notify_one();
    return true;
}

void AiAssistantController::ContinueConversation(Request& req) {
    const TrackerConfig& cfg = *req.Config;
    const AiProvider provider = ProviderFromConfig(cfg);
    const AiClientConfig client = smatchet::ai::BuildClientConfig(cfg, provider);
    // With the address: the same model name on another server is another recipient. Not logged, it can hold a password.
    // A refused address is no destination, so its question is never resent to the next one.
    std::string destination;
    if (client.EndpointError.empty()) {
        destination = AiClientFactory::ProviderToString(provider) + "|" +
                      smatchet::ai::ResolveChatModel(cfg, provider, req.ModelOverride) + "|" + client.BaseUrl;
        if (destination != destination_ && !uiState_.AssistantHistory().empty()) {
            uiState_.AssistantLastError() = smatchet::ai::pure::kEarlierTurnsNotSentNotice;
        }
    }
    destination_ = std::move(destination);
    req.Destination = destination_;
    req.PriorTurns = smatchet::ai::pure::BuildPriorTurns(uiState_.AssistantHistory(), destination_);
}

void AiAssistantController::Cancel() {
    std::lock_guard<std::mutex> lk(queueMutex_);
    if (currentCancel_) {
        currentCancel_->store(true, std::memory_order_release);
    }
    // Also flip every still-queued turn's own token, not just the in-flight one —
    // otherwise a Cancel() that lands while a turn is queued but not yet popped
    // by WorkerLoop would be silently dropped for that turn (CPP_CODE_AUDIT.md #4).
    for (Request& queued : pending_) {
        if (queued.Cancel) {
            queued.Cancel->store(true, std::memory_order_release);
        }
    }
}

void AiAssistantController::WorkerLoop() {
    while (true) {
        Request req;
        AiCancelToken cancel;
        {
            std::unique_lock<std::mutex> lk(queueMutex_);
            queueCv_.wait(lk, [this] { return shuttingDown_ || !pending_.empty(); });
            if (shuttingDown_ && pending_.empty()) {
                return;
            }
            req = std::move(pending_.front());
            pending_.pop_front();
            cancel = req.Cancel;
            // Publish this turn's token as THE in-flight token, under the same lock
            // Cancel()/the destructor take — so a Cancel() that arrives right after
            // this pop always reaches the turn that's actually about to run, never a
            // stale or not-yet-existing token (CPP_CODE_AUDIT.md #4).
            currentCancel_ = cancel;
        }
        // Pre-cancel check — Cancel might have fired between Submit and WorkerLoop pickup.
        if (cancel && cancel->load(std::memory_order_acquire)) {
            // Report it like any cancelled turn: the UI is still waiting for this one.
            AiStreamError err;
            err.WasCancelled = true;
            MakeOnError(std::make_shared<TurnStream>(req.TurnGen, req.Destination))(err);
            continue;
        }
        state_.store(State::InFlight, std::memory_order_release);
        RunRequest(req, cancel);
    }
}

void AiAssistantController::RunRequest(const Request& req, const AiCancelToken& cancel) {
    // Thin sequence over the worker-thread phases. First refresh the provider,
    // then build the chat payload with model, effort, system prompt and history,
    // then stream the request and dispatch deltas back to the UI thread.
    //
    // All phases read the one settings snapshot Submit took on the UI thread.
    const TrackerConfig& cfg = *req.Config;
    if (cfg.FromUnreadableFile) {
        // These are the defaults, which name OpenAI: not a recipient the user chose.
        AiStreamError err;
        err.Message = "nothing was sent, the settings file could not be read; restart Smatchet and try again";
        MakeOnError(std::make_shared<TurnStream>(req.TurnGen, req.Destination))(err);
        return;
    }
    if (!RefreshProviderForTurn(cfg)) {
        // The UI is waiting for this turn: without a report the Send button would stay disabled.
        AiStreamError err;
        err.Message = "the selected AI provider is not available; check the Assistant page in Preferences";
        MakeOnError(std::make_shared<TurnStream>(req.TurnGen, req.Destination))(err);
        return;
    }

    AiChatRequest chatReq;
    ResolveModelAndEffort(cfg, req, chatReq);
    BuildChatPayload(cfg, req, chatReq);

    // Trust the cancel atom captured in WorkerLoop under the queueMutex_. The
    // earlier "re-acquire under lock; fallback to fresh atom if currentCancel_
    // was reset" path could silently swallow a Cancel that arrived after the
    // worker popped its turn but before this re-acquire — Submit() guarantees a
    // non-null currentCancel_ exists by the time WorkerLoop reads it, so the
    // fallback was dead code that masked a real race.
    AiCancelToken liveCancel = cancel;
    if (!liveCancel) {
        liveCancel = std::make_shared<std::atomic<bool>>(false);
    }
    StreamAndDispatch(chatReq, liveCancel, req);
}

bool AiAssistantController::RefreshProviderForTurn(const TrackerConfig& cfg) {
    // Worker-thread provider refresh. The user may have switched provider (and/or
    // its API key / base URL / model id) in Preferences between turns. Rebuild
    // `client_` only when the provider enum changed (avoids per-turn churn for
    // the common URL/key/model edit), but always rebuild `clientConfig_` so a
    // fresh key or URL takes effect on the very next turn. Reads the single
    // per-turn snapshot taken in RunRequest.
    const AiProvider refreshProvider = ProviderFromConfig(cfg);
    std::lock_guard<std::mutex> lk(providerStateMutex_);
    if (refreshProvider != cachedProvider_ || !client_) {
        std::unique_ptr<IAiClient> rebuilt = AiClientFactory::MakeAiClient(refreshProvider);
        if (rebuilt) {
            LOG_INFO("AiAssistantController: provider switched '%s' -> '%s'",
                     AiClientFactory::ProviderToString(cachedProvider_).c_str(),
                     AiClientFactory::ProviderToString(refreshProvider).c_str());
            client_ = std::move(rebuilt);
            cachedProvider_ = refreshProvider;
        } else {
            // Fail CLOSED: a null rebuild means the new provider could not be
            // constructed (missing key/url/model). Dropping the stale client_ and
            // returning false aborts the turn with a clear error rather than
            // silently routing it through the previous provider (#825).
            LOG_ERROR("AiAssistantController: MakeAiClient returned null for provider %d — "
                      "turn aborted, clearing client (fail closed).",
                      static_cast<int>(refreshProvider));
            client_.reset();
            cachedProvider_ = refreshProvider;
        }
    }
    clientConfig_ = smatchet::ai::BuildClientConfig(cfg, cachedProvider_);
    return static_cast<bool>(client_);
}

void AiAssistantController::ResolveModelAndEffort(const TrackerConfig& cfg, const Request& req,
                                                  AiChatRequest& chatReq) {
    // Model + reasoning effort for this turn come from the single per-turn config
    // snapshot taken in RunRequest. Per-turn overrides (chat-window Model + Effort
    // Combos) win when non-empty; otherwise the snapshot Preferences value applies.
    const AiProvider provider = ProviderFromConfig(cfg);
    chatReq.Model = smatchet::ai::ResolveChatModel(cfg, provider, req.ModelOverride);
    chatReq.ReasoningEffort = req.EffortOverride.empty() ? cfg.AiReasoningEffort : req.EffortOverride;
    // Use the canonical provider enum string for both the log and the F2 signature.
    // The client-side `GetProviderName()` returns the BACKING client identity
    // (`OpenAiClient` serves OpenAi, OllamaOpenAiCompat, and DeepSeek — all three
    // print as "openai") which would mask provider transitions for the auto-clear.
    const std::string providerLabel = AiClientFactory::ProviderToString(provider);
    LOG_INFO("AiAssistantController::RunRequest turnGen=%llu provider='%s' model='%s' effort='%s' "
             "systemPromptCap=64KB",
             static_cast<unsigned long long>(req.TurnGen), providerLabel.c_str(), chatReq.Model.c_str(),
             chatReq.ReasoningEffort.c_str());
}

std::vector<AiContextBlock> AiAssistantController::ResolveDeferredContext(const Request& req) {
    // Fetch the audit-trail block on the worker thread when requested. The UI-side
    // BuildSendContext deliberately skips audit (the SQLite + filesystem read is too
    // heavy for the UI frame) and instead emits an `AuditTrail`-kind block with the
    // body `"__SMATCHET_DEFERRED__"` (literal sentinel). We rewrite it here using the
    // canonical pure helper. Disabled audit-trail blocks have empty bodies and are
    // skipped by the composer, so this is a no-op when the user disabled the toggle.
    std::vector<AiContextBlock> resolvedContext;
    resolvedContext.reserve(req.Context.size());
    for (const auto& block : req.Context) {
        if (block.Kind == AiContextBlockKind::AuditTrail && block.Body == "__SMATCHET_DEFERRED__") {
            std::string body;
            try {
                std::vector<nlohmann::json> events =
                    BackendAuditTrail::ReadRecentEvents(AiContextBuilder::AuditCap()).value_or({});
                std::vector<std::string> lines;
                lines.reserve(events.size());
                for (const auto& ev : events) {
                    lines.push_back(ev.dump());
                }
                body = AiContextBuilder::BuildAuditTrailBody(lines);
            } catch (const std::exception& ex) {
                LOG_WARN("AiAssistantController: audit-trail fetch failed: %s", ex.what());
            }
            AiContextBlock resolved = block;
            resolved.Body = std::move(body);
            resolvedContext.push_back(std::move(resolved));
        } else {
            resolvedContext.push_back(block);
        }
    }
    return resolvedContext;
}

void AiAssistantController::BuildChatPayload(const TrackerConfig& cfg, const Request& req, AiChatRequest& chatReq) {
    // System-prompt assembly: agents.md prefix + "## Current Smatchet context" header
    // (when any block has content) + each enabled block wrapped in
    // `<smatchet_context block="...">...</smatchet_context>` tags. File I/O for
    // agents.md happens here on the worker thread to honour pillar 2 (no synchronous
    // I/O reaches the UI thread). Layers are capped at 64 KB each by AgentsMdLoader,
    // so the total system-prompt overhead is bounded.
    std::string agentsMd;
    {
        // agents.md cache: avoid re-reading the (up to 64 KB × 2 layers) blob on
        // every turn. Re-reads happen when a file was edited, created or deleted
        // (LayerStamp: two cheap stats per turn), when the configured paths change
        // or when the cache is invalidated (`InvalidateAgentsMdCache` from the
        // Preferences UI). Reads the single per-turn snapshot threaded from
        // RunRequest. The stamp is taken before the read, so an edit in between
        // makes the next turn read again.
        const std::string stamp = AgentsMdLoader::LayerStamp(cfg.AgentsMdGlobalPath, cfg.ProjectAgentsMdPath,
                                                             cfg.AgentsMdAutoDiscoverProject);
        std::lock_guard<std::mutex> lk(agentsMdMutex_);
        const bool cacheUsable = smatchet::ai::pure::AgentsMdCacheStillValid(
            agentsMdCacheValid_.load(std::memory_order_acquire), agentsMdCachedGlobalPath_, agentsMdCachedProjectPath_,
            agentsMdCachedAutoDiscover_, cfg.AgentsMdGlobalPath, cfg.ProjectAgentsMdPath,
            cfg.AgentsMdAutoDiscoverProject, agentsMdCachedStamp_, stamp);
        if (cacheUsable) {
            agentsMd = agentsMdCachedBody_;
        } else {
            agentsMd = AgentsMdLoader::LoadLayered(cfg.AgentsMdGlobalPath, cfg.ProjectAgentsMdPath,
                                                   cfg.AgentsMdAutoDiscoverProject);
            agentsMdCachedBody_ = agentsMd;
            agentsMdCachedGlobalPath_ = cfg.AgentsMdGlobalPath;
            agentsMdCachedProjectPath_ = cfg.ProjectAgentsMdPath;
            agentsMdCachedAutoDiscover_ = cfg.AgentsMdAutoDiscoverProject;
            agentsMdCachedStamp_ = stamp;
            agentsMdCacheValid_.store(true, std::memory_order_release);
        }
    }

    const std::vector<AiContextBlock> resolvedContext = ResolveDeferredContext(req);
    chatReq.SystemPrompt = smatchet::ai::pure::ComposeSystemPrompt(agentsMd, resolvedContext);

    chatReq.History = req.PriorTurns;
    smatchet::ai::pure::AppendPrompt(chatReq.History, req.Prompt);
}

IAiClient::DeltaCallback AiAssistantController::MakeOnDelta(const std::shared_ptr<TurnStream>& stream) {
    // Capture turnGen by value so stale dispatcher tasks (after a newer Submit
    // or Cancel) can be dropped on the UI side via assistantTurnGen comparison.
    MainThreadDispatcher* dispatcher = &dispatcher_;
    IAiAssistantUiState* ui = &uiState_;

    // Worker-side coalescing: fast providers stream 30-50 chunks/s and each post
    // costs a dispatcher round-trip + a UI redraw. Buffer chunks locally and post
    // one task per flush window (>4 KB accumulated, ~80 ms elapsed, or the final
    // delta).
    return [dispatcher, ui, stream](const AiStreamDelta& delta) {
        stream->Pending.append(delta.TokenChunk);
        const bool isFinal = delta.IsFinal;
        constexpr std::size_t kFlushBytes = 4u * 1024u;
        constexpr std::chrono::milliseconds kFlushWindow(80);
        const auto now = std::chrono::steady_clock::now();
        if (!isFinal && stream->Pending.size() <= kFlushBytes && now - stream->LastPostAt < kFlushWindow) {
            return;
        }
        stream->LastPostAt = now;
        std::string chunk;
        chunk.swap(stream->Pending);
        const uint64_t turnGen = stream->TurnGen;
        const std::string finishReason = delta.FinishReason;
        const std::string destination = stream->Destination;
        auto applyDelta = [ui, turnGen, chunk, isFinal, finishReason, destination]() {
            if (ui->AssistantTurnGen() != turnGen) {
                return; // stale callback — Cancel or newer Submit raced us
            }
            AppendStreamText(*ui, turnGen, chunk);
            if (!isFinal) {
                return;
            }
            const std::string notice = smatchet::ai::pure::ReplyCutOffNotice(finishReason);
            ui->AssistantLastTurnComplete() = notice.empty() && !ui->AssistantStreamBuf().empty();
            if (ui->AssistantStreamBuf().empty()) {
                ForgetUnansweredQuestion(*ui, destination);
                // Nothing to store: say why instead of leaving an empty reply in the conversation.
                ui->AssistantLastError() =
                    "The AI provider sent no reply text" + (notice.empty() ? std::string(".") : " (" + notice + ").");
            } else {
                CommitStreamedReply(*ui, notice.empty() ? notice : "\n[" + notice + "]", destination);
            }
            ui->SetAssistantInFlight(false);
        };
        // Only the final delta releases the send button, so an overflow must never drop it.
        if (isFinal) {
            dispatcher->PostCompletionToMainThread(std::move(applyDelta));
        } else {
            dispatcher->PostToMainThread(std::move(applyDelta));
        }
    };
}

IAiClient::ErrorCallback AiAssistantController::MakeOnError(const std::shared_ptr<TurnStream>& stream) {
    MainThreadDispatcher* dispatcher = &dispatcher_;
    IAiAssistantUiState* ui = &uiState_;

    return [this, dispatcher, ui, stream](const AiStreamError& err) {
        const uint64_t turnGen = stream->TurnGen;
        const int httpStatus = err.HttpStatus;
        const std::string message = err.Message;
        const bool wasCancelled = err.WasCancelled;
        if (wasCancelled) {
            state_.store(State::Cancelled, std::memory_order_release);
            LOG_INFO("AiAssistantController: turn %llu cancelled.", static_cast<unsigned long long>(turnGen));
        } else {
            state_.store(State::Errored, std::memory_order_release);
            LOG_ERROR("AiAssistantController: turn %llu errored httpStatus=%d message='%s'",
                      static_cast<unsigned long long>(turnGen), httpStatus, message.c_str());
        }
        // Text that arrived but was still held for the next flush belongs to the kept part.
        std::string chunk;
        chunk.swap(stream->Pending);
        const std::string destination = stream->Destination;
        const bool continued = stream->Continued;
        dispatcher->PostCompletionToMainThread([ui, turnGen, httpStatus, message, wasCancelled, chunk, destination,
                                                continued]() {
            if (ui->AssistantTurnGen() != turnGen) {
                return;
            }
            AppendStreamText(*ui, turnGen, chunk);
            if (ui->AssistantStreamBuf().empty()) {
                ForgetUnansweredQuestion(*ui, destination);
            }
            // The text the user was reading stays in the conversation and is stored, whether they
            // stopped it (Scenario 3 contract) or the connection did.
            CommitStreamedReply(*ui, wasCancelled ? kAiCancelledMarker : kAiInterruptedMarker, destination);
            ui->SetAssistantInFlight(false);
            if (wasCancelled) {
                ui->AssistantLastError().clear();
            } else {
                // Below 400 there is no HTTP error to name: a local failure (0) or a reply that broke off (200).
                ui->AssistantLastError() =
                    "API Error: " + (httpStatus >= 400 ? std::to_string(httpStatus) + " " : std::string()) + message;
                if (continued && (httpStatus == 400 || httpStatus == 413)) {
                    // The provider gives no common code for this, and every later question would fail the same way.
                    ui->AssistantLastError() += " (if the conversation is too long for this model, clear it)";
                }
            }
        });
    };
}

void AiAssistantController::RunStreaming(const AiChatRequest& chatReq, const AiCancelToken& cancel,
                                         const IAiClient::DeltaCallback& onDelta,
                                         const IAiClient::ErrorCallback& onError) {
    try {
        client_->SendStreaming(clientConfig_, chatReq, onDelta, onError, cancel);
    } catch (const std::exception& ex) {
        LOG_ERROR("AiAssistantController: SendStreaming threw: %s", ex.what());
        AiStreamError err;
        err.HttpStatus = 0;
        err.Message = std::string("client exception: ") + ex.what();
        err.WasCancelled = false;
        onError(err);
    } catch (...) {
        LOG_ERROR("AiAssistantController: SendStreaming threw unknown exception");
        AiStreamError err;
        err.HttpStatus = 0;
        err.Message = "client unknown exception";
        err.WasCancelled = false;
        onError(err);
    }
}

void AiAssistantController::StreamAndDispatch(const AiChatRequest& chatReq, const AiCancelToken& cancel,
                                              const Request& req) {
    // Both callbacks run on this thread, one after the other, and share the text not posted yet.
    const auto stream = std::make_shared<TurnStream>(req.TurnGen, req.Destination);
    stream->Continued = !req.PriorTurns.empty();
    const IAiClient::DeltaCallback onDelta = MakeOnDelta(stream);
    const IAiClient::ErrorCallback onError = MakeOnError(stream);

    RunStreaming(chatReq, cancel, onDelta, onError);

    // Worker keeps running for the next request; UI thread transitions State::Idle
    // when it observes a stable assistantInFlight=false.
    if (state_.load(std::memory_order_acquire) == State::InFlight) {
        state_.store(State::Idle, std::memory_order_release);
    }
}

void AiAssistantController::AddAiContext(const AiContextBlock& block) {
    std::lock_guard<std::mutex> lk(luaContextMutex_);
    luaContext_.push_back(block);
}

void AiAssistantController::ClearAiContext() {
    std::lock_guard<std::mutex> lk(luaContextMutex_);
    luaContext_.clear();
}

std::vector<AiContextBlock> AiAssistantController::GetAiContext() const {
    std::lock_guard<std::mutex> lk(luaContextMutex_);
    return luaContext_;
}

void AiAssistantController::InvalidateAgentsMdCache() { agentsMdCacheValid_.store(false, std::memory_order_release); }

#endif // SMATCHET_WITH_AI
