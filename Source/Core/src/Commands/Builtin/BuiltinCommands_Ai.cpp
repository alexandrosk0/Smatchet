// ai.* - debug commands for AI assistant configuration and HTTP shape.
// Five operations:
//   ai.list-models       - list public model catalog for a provider (no network).
//   ai.dump-request      - build the would-be request (URL + headers + body),
//                          headers redacted; no network.
//   ai.probe             - run IAiClient::ProbeReachability (network).
//   ai.send-once         - synchronous single-shot SendStreaming, returns
//                          collected deltas + final + HTTP status (network).
//   ai.validate-prefs    - run AiPrefsValidator against ConfigManager::Load()
//                          (no network).
// API keys NEVER appear as CLI arguments. All commands read keys from
// ConfigManager::Load(). ai.dump-request redacts x-api-key / Authorization
// header values before emitting them.
// Build-time gate: every command short-circuits with a friendly failure when
// SMATCHET_WITH_AI is off (the IAiClient layer is absent in that build).

#include "BuiltinCommands_Internal.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"

// fan-in Phase 5: this TU never touches the AppController (its registrar takes an unused
// AppController& satisfied by the fwd-decl in BuiltinCommands_Internal.h), so AppController.h
// is dropped — one includer off the fan-in count with no facet needed.
#include <nlohmann/json.hpp> // this TU constructs nlohmann::json directly.
#include "Commands/IAppThreading.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "StringUtil.h"
#include "Ui/ToastHistoryPure.h" // ToastType

#if defined(SMATCHET_WITH_AI)
#include "AiClientFactory.h"
#include "AiModelCatalog.h"
#include "AiPrefsValidator.h"
#include "AiRequestBuilder.h"
#include "AiTypes.h"
#include "AiWireIntrospect.h"
#include "ConfigManager.h"
#include "IAiClient.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace smatchet {
namespace cmd {

using builtin_detail::MakeCommand;

#if defined(SMATCHET_WITH_AI)

using builtin_detail::BlockingCommand;
using builtin_detail::PInt;
using builtin_detail::PString;
using builtin_detail::ReadOutcomeToast;
using builtin_detail::RunOffUiThread;

namespace {

// The defaults used then can name another host than the user chose.
constexpr const char* kSettingsUnreadable = "nothing was sent, the settings file could not be read";

bool ResolveProvider(const std::string& key, AiProvider& out) { return AiClientFactory::ProviderFromString(key, out); }

std::string RedactedKey(const std::string& key) {
    if (key.empty()) {
        return std::string("<empty>");
    }
    std::string out = "<redacted ";
    out += std::to_string(key.size());
    out += " chars>";
    return out;
}

// Build the single-turn AiChatRequest an ai.dump-request invocation represents,
// so the wire body/URL come from the SAME builders the live client uses
// (AiWireIntrospect.h) instead of a drift-prone debug mirror.
AiChatRequest MakeDumpRequest(const std::string& model, const std::string& systemPrompt, const std::string& prompt) {
    AiChatRequest req;
    req.Model = model;
    req.SystemPrompt = systemPrompt;
    req.Temperature = -1.0f; // unset sentinel — omitted from the wire (server default)
    req.MaxTokens = 0;       // unset sentinel — client applies its own default cap
    AiMessage userTurn;
    userTurn.Role = "user";
    userTurn.Content = prompt;
    req.History.push_back(std::move(userTurn));
    return req;
}

void RegisterListModelsCommand(CommandRegistry& reg) {
    // --- ai.list-models -----------------------------------------------------
    {
        Command c = MakeCommand(
            "ai.list-models", "List the hardcoded public model catalog for an AI provider (no network).",
            [](const nlohmann::json& args, const CommandContext&) {
                const std::string providerStr = args.value("provider", std::string("openai"));
                AiProvider p;
                if (!ResolveProvider(providerStr, p)) {
                    return CommandResult::Failure(ErrorCode::ValidationError, "unknown provider '" + providerStr + "'");
                }
                const std::vector<smatchet::ai::ModelOption> models = smatchet::ai::KnownModels(p);
                nlohmann::json arr = nlohmann::json::array();
                for (std::size_t i = 0; i < models.size(); ++i) {
                    nlohmann::json m;
                    m["id"] = models[i].Id;
                    m["display_name"] = models[i].DisplayName;
                    arr.push_back(std::move(m));
                }
                nlohmann::json out;
                out["provider"] = providerStr;
                out["models"] = std::move(arr);
                out["count"] = static_cast<int>(models.size());
                return CommandResult::Success(std::move(out));
            });
        ParamSpec providerParam = PString("provider", "openai|anthropic|ollama-openai|ollama-native|deepseek");
        providerParam.Default = std::make_shared<nlohmann::json>("openai");
        providerParam.Enum = {"openai", "anthropic", "ollama-openai", "ollama-native", "deepseek"};
        c.Params = {std::move(providerParam)};
        c.Idempotent = true;
        c.DeveloperOnly = true;
        reg.Register(std::move(c));
    }
}

void RegisterDumpRequestCommand(CommandRegistry& reg) {
    // --- ai.dump-request ----------------------------------------------------
    {
        Command c = MakeCommand(
            "ai.dump-request",
            "Construct the would-be HTTP request (URL + headers + body) for a provider. Headers are redacted; no "
            "network call. Reads keys from ConfigManager::Load().",
            [](const nlohmann::json& args, const CommandContext&) {
                const std::string providerStr = args.value("provider", std::string("openai"));
                AiProvider provider;
                if (!ResolveProvider(providerStr, provider)) {
                    return CommandResult::Failure(ErrorCode::ValidationError, "unknown provider '" + providerStr + "'");
                }
                const std::string prompt = args.value("prompt", std::string());
                if (prompt.empty()) {
                    return CommandResult::Failure(ErrorCode::ValidationError, "prompt is required");
                }
                const std::string systemPrompt = args.value("system", std::string());

                const TrackerConfig cfg = ConfigManager::Load();
                const AiClientConfig clientCfg = smatchet::ai::BuildClientConfig(cfg, provider);
                if (!clientCfg.EndpointError.empty()) {
                    return CommandResult::Failure(ErrorCode::ValidationError, clientCfg.EndpointError);
                }
                const std::string model = args.value("model", smatchet::ai::ResolveChatModel(cfg, provider));

                const AiChatRequest req = MakeDumpRequest(model, systemPrompt, prompt);
                nlohmann::json body;
                nlohmann::json headers;
                std::string url;

                switch (provider) {
                case AiProvider::Anthropic:
                    body = smatchet::ai::AnthropicBuildChatBodyJson(req);
                    url = smatchet::ai::AnthropicResolveChatUrl(clientCfg);
                    headers["accept"] = "text/event-stream";
                    headers["content-type"] = "application/json";
                    headers["cache-control"] = "no-cache";
                    headers["anthropic-version"] = "2023-06-01";
                    headers["x-api-key"] = RedactedKey(clientCfg.ApiKey);
                    break;
                case AiProvider::OllamaNative:
                    body = smatchet::ai::OllamaNativeBuildChatBodyJson(req);
                    url = smatchet::ai::OllamaNativeResolveChatUrl(clientCfg);
                    headers["accept"] = "application/x-ndjson";
                    headers["content-type"] = "application/json";
                    break;
                case AiProvider::OpenAi:
                case AiProvider::OllamaOpenAiCompat:
                default:
                    body = smatchet::ai::OpenAiBuildChatBodyJson(clientCfg, req);
                    url = smatchet::ai::OpenAiResolveChatUrl(clientCfg);
                    headers["accept"] = "text/event-stream";
                    headers["content-type"] = "application/json";
                    headers["cache-control"] = "no-cache";
                    headers["authorization"] = std::string("Bearer ") + RedactedKey(clientCfg.ApiKey);
                    break;
                }

                nlohmann::json out;
                out["provider"] = providerStr;
                out["method"] = "POST";
                out["url"] = std::move(url);
                out["headers"] = std::move(headers);
                out["body"] = std::move(body);
                out["model"] = model;
                return CommandResult::Success(std::move(out));
            });
        ParamSpec providerParam = PString("provider", "openai|anthropic|ollama-openai|ollama-native|deepseek", true);
        providerParam.Enum = {"openai", "anthropic", "ollama-openai", "ollama-native", "deepseek"};
        c.Params = {
            std::move(providerParam),
            PString("prompt", "User prompt text.", true),
            PString("system", "Optional system prompt."),
            PString("model", "Optional model override; defaults to the provider's persisted ConfigManager value."),
        };
        c.Idempotent = true;
        c.DeveloperOnly = true;
        reg.Register(std::move(c));
    }
}

CommandResult RunProbe(const nlohmann::json& args) {
    const std::string providerStr = args.value("provider", std::string("openai"));
    AiProvider provider;
    if (!ResolveProvider(providerStr, provider)) {
        return CommandResult::Failure(ErrorCode::ValidationError, "unknown provider '" + providerStr + "'");
    }
    std::unique_ptr<IAiClient> client = AiClientFactory::MakeAiClient(provider);
    if (!client) {
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      std::string("no client implementation for provider '") + providerStr + "'");
    }
    const TrackerConfig cfg = ConfigManager::Load();
    if (cfg.FromUnreadableFile) {
        return CommandResult::Failure(ErrorCode::HandlerError, kSettingsUnreadable);
    }
    AiClientConfig clientCfg = smatchet::ai::BuildClientConfig(cfg, provider);
    // Tight probe timeouts: don't hold the CLI on a half-open host.
    clientCfg.ConnectTimeoutMs = 5000;
    clientCfg.TotalTimeoutMs = 10000;
    const std::string err = client->ProbeReachability(clientCfg);
    nlohmann::json out;
    out["provider"] = providerStr;
    out["ok"] = err.empty();
    out["error"] = err;
    return CommandResult::Success(std::move(out));
}

// Both network commands: a provider may take the whole timeout to answer, so neither runs on the UI thread (#3092).
CommandResult RunAiRequest(const CommandContext& ctx, const char* name, std::function<CommandResult()> work) {
    BlockingCommand command;
    command.Name = name;
    command.Title = SmatchetLocalization::T("cmdpalette.ai_title", "AI provider");
    command.Work = std::move(work);
    command.Describe = [title = command.Title](const nlohmann::json& data) {
        constexpr std::size_t kReplyShown = 300;
        const std::string reply = data.value("final_content", std::string());
        return ReadOutcomeToast(title, data,
                                reply.empty()
                                    ? SmatchetLocalization::Format("cmdpalette.ai_reachable", "%s answered.",
                                                                   data.value("provider", std::string()).c_str())
                                    : TruncateUtf8WithEllipsis(reply, kReplyShown));
    };
    return RunOffUiThread(ctx, std::move(command));
}

void RegisterProbeCommand(CommandRegistry& reg) {
    // --- ai.probe -----------------------------------------------------------
    {
        Command c = MakeCommand(
            "ai.probe",
            "Probe the chosen AI provider's reachability (IAiClient::ProbeReachability). Network call. Reads "
            "keys from ConfigManager::Load(); returns empty error on success.",
            [](const nlohmann::json& args, const CommandContext& ctx) {
                return RunAiRequest(ctx, "ai.probe", [args]() { return RunProbe(args); });
            });
        ParamSpec providerParam = PString("provider", "openai|anthropic|ollama-openai|ollama-native|deepseek", true);
        providerParam.Enum = {"openai", "anthropic", "ollama-openai", "ollama-native", "deepseek"};
        c.Params = {std::move(providerParam)};
        c.AsyncSafe = false;
        c.Idempotent = true;
        // A real request with the user's saved AI key: a diagnostic for the person at the keyboard,
        // not a way for an MCP client or a script to spend that key.
        c.LocalUserOnly = true;
        c.DeveloperOnly = true;
        reg.Register(std::move(c));
    }
}

// Collected outcome of a single-shot streaming call, accumulated across the
// onDelta / onError callbacks plus any thrown exception.
struct SendOnceResult {
    std::string finalContent;
    int deltasCount = 0;
    bool sawFinal = false;
    int httpStatus = 0;
    std::string errorMessage;
    std::string responseBodyExcerpt;
    bool errored = false;
};

// Run the synchronous SendStreaming call with a best-effort timeout watchdog,
// collecting deltas + errors into `res`. `host` (may be null) is the app: the
// call is cancelled once it shuts down, so a quit does not wait for the reply.
void RunSendOnceStream(IAiClient& client, const AiClientConfig& clientCfg, const AiChatRequest& chatReq,
                       const IMainThreadPoster* host, SendOnceResult& res) {
    std::mutex collectMu;

    auto onDelta = [&](const AiStreamDelta& d) {
        std::lock_guard<std::mutex> lk(collectMu);
        if (!d.TokenChunk.empty()) {
            res.finalContent.append(d.TokenChunk);
        }
        ++res.deltasCount;
        if (d.IsFinal) {
            res.sawFinal = true;
        }
    };
    auto onError = [&](const AiStreamError& e) {
        std::lock_guard<std::mutex> lk(collectMu);
        res.errored = true;
        res.httpStatus = e.HttpStatus;
        res.errorMessage = e.Message;
        // Surface the redacted body excerpt the client built into
        // err.Message so the CLI consumer sees the same shape the
        // Logger captured.
        res.responseBodyExcerpt = e.Message;
    };

    AiCancelToken cancel = std::make_shared<std::atomic<bool>>(false);

    // Best-effort timeout watchdog: a side thread flips the cancel
    // atom after `timeoutMs`. cpr's Timeout already enforces the
    // HTTP envelope; this is belt-and-braces for the rare case the
    // stream stalls inside libcurl's read loop after the headers
    // arrive.
    std::atomic<bool> done{false};
    std::thread watchdog;
    if (clientCfg.TotalTimeoutMs > 0) {
        watchdog =
            std::thread([&done, cancel, host, limitMs = static_cast<long long>(clientCfg.TotalTimeoutMs) + 1000]() {
                const auto start = std::chrono::steady_clock::now();
                while (!done.load(std::memory_order_acquire)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    const auto elapsed =
                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
                    if (elapsed.count() > limitMs || (host != nullptr && !host->AcceptsPosts())) {
                        cancel->store(true, std::memory_order_release);
                        return;
                    }
                }
            });
    }

    try {
        client.SendStreaming(clientCfg, chatReq, onDelta, onError, cancel);
    } catch (const std::exception& e) {
        res.errored = true;
        res.errorMessage = std::string("exception: ") + e.what();
    } catch (...) {
        res.errored = true;
        res.errorMessage = "unknown exception";
    }

    done.store(true, std::memory_order_release);
    if (watchdog.joinable()) {
        watchdog.join();
    }
}

CommandResult RunSendOnce(const nlohmann::json& args, const IMainThreadPoster* host) {
    const std::string providerStr = args.value("provider", std::string("openai"));
    AiProvider provider;
    if (!ResolveProvider(providerStr, provider)) {
        return CommandResult::Failure(ErrorCode::ValidationError, "unknown provider '" + providerStr + "'");
    }
    const std::string prompt = args.value("prompt", std::string());
    if (prompt.empty()) {
        return CommandResult::Failure(ErrorCode::ValidationError, "prompt is required");
    }
    const std::string systemPrompt = args.value("system", std::string());
    const int timeoutMs = static_cast<int>(args.value("timeout-ms", 30000));

    std::unique_ptr<IAiClient> client = AiClientFactory::MakeAiClient(provider);
    if (!client) {
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      std::string("no client implementation for provider '") + providerStr + "'");
    }

    const TrackerConfig cfg = ConfigManager::Load();
    if (cfg.FromUnreadableFile) {
        return CommandResult::Failure(ErrorCode::HandlerError, kSettingsUnreadable);
    }
    AiClientConfig clientCfg = smatchet::ai::BuildClientConfig(cfg, provider);
    clientCfg.ConnectTimeoutMs = 5000;
    clientCfg.TotalTimeoutMs = (timeoutMs > 0) ? timeoutMs : 30000;

    AiChatRequest chatReq;
    chatReq.Model = args.value("model", smatchet::ai::ResolveChatModel(cfg, provider));
    chatReq.SystemPrompt = systemPrompt;
    AiMessage userMsg;
    userMsg.Role = "user";
    userMsg.Content = prompt;
    chatReq.History.push_back(std::move(userMsg));

    SendOnceResult res;
    RunSendOnceStream(*client, clientCfg, chatReq, host, res);

    nlohmann::json out;
    out["provider"] = providerStr;
    out["ok"] = !res.errored;
    out["http_status"] = res.httpStatus;
    out["final_content"] = res.finalContent;
    out["deltas_count"] = res.deltasCount;
    out["saw_final"] = res.sawFinal;
    out["error_message"] = res.errorMessage;
    if (res.errored) {
        out["error"] = res.errorMessage; // the name the other commands use
    }
    // Cap response body excerpt to 1 KiB - the client already
    // redacted, but extra defence-in-depth against log spam if a
    // future provider returns a giant HTML stack trace.
    if (res.responseBodyExcerpt.size() > 1024) {
        res.responseBodyExcerpt.resize(1024);
        res.responseBodyExcerpt += "...";
    }
    out["response_body_excerpt"] = res.responseBodyExcerpt;
    return CommandResult::Success(std::move(out));
}

void RegisterSendOnceCommand(CommandRegistry& reg) {
    // --- ai.send-once -------------------------------------------------------
    {
        Command c = MakeCommand(
            "ai.send-once",
            "Send a single chat turn through the chosen AI provider synchronously. Collects streamed deltas + the "
            "final message. Network call. Reads keys from ConfigManager::Load(); returns HTTP status + body excerpt "
            "for failures so 400/401/429/5xx are diagnosable without spelunking the runtime log.",
            [](const nlohmann::json& args, const CommandContext& ctx) {
                return RunAiRequest(ctx, "ai.send-once",
                                    [args, host = ctx.Threading]() { return RunSendOnce(args, host); });
            });
        ParamSpec providerParam = PString("provider", "openai|anthropic|ollama-openai|ollama-native|deepseek", true);
        providerParam.Enum = {"openai", "anthropic", "ollama-openai", "ollama-native", "deepseek"};
        ParamSpec timeoutParam = PInt("timeout-ms", "Total HTTP envelope timeout (ms). Default 30000.", 30000);
        c.Params = {
            std::move(providerParam),
            PString("prompt", "User prompt text.", true),
            PString("system", "Optional system prompt."),
            PString("model", "Optional model override; defaults to provider's persisted ConfigManager value."),
            std::move(timeoutParam),
        };
        c.AsyncSafe = false;
        c.Idempotent = false;
        // Sends caller-chosen text to the AI provider with the user's saved key, outside the chat
        // window and its rate limit: a diagnostic for the person at the keyboard only.
        c.LocalUserOnly = true;
        c.DeveloperOnly = true;
        reg.Register(std::move(c));
    }
}

void RegisterValidatePrefsCommand(CommandRegistry& reg) {
    // --- ai.validate-prefs --------------------------------------------------
    {
        Command c = MakeCommand(
            "ai.validate-prefs",
            "Run AiPrefsValidator against ConfigManager::Load(). Returns errors[] (block save) + warnings[] (inform). "
            "No network.",
            [](const nlohmann::json&, const CommandContext&) {
                const TrackerConfig cfg = ConfigManager::Load();
                const smatchet::ai::PrefsValidation v = smatchet::ai::ValidateAiPrefs(cfg);
                nlohmann::json errs = v.Errors;
                nlohmann::json warns = v.Warnings;
                nlohmann::json out;
                out["ok"] = v.IsOk();
                out["errors"] = std::move(errs);
                out["warnings"] = std::move(warns);
                // Single source of truth (AiTypes.h) — do not re-implement the
                // kind->enum switch here; that duplication is what let DR19 drift.
                const AiProvider effective = AiProviderFromKind(cfg.AiProviderKind);
                out["active_provider"] = AiClientFactory::ProviderToString(effective);
                return CommandResult::Success(std::move(out));
            });
        c.Idempotent = true;
        c.DeveloperOnly = true;
        reg.Register(std::move(c));
    }
}

} // namespace

void RegisterAiCommands(CommandRegistry& reg, AppController& /*app*/) {
    RegisterListModelsCommand(reg);
    RegisterDumpRequestCommand(reg);
    RegisterProbeCommand(reg);
    RegisterSendOnceCommand(reg);
    RegisterValidatePrefsCommand(reg);
}

#endif // SMATCHET_WITH_AI

} // namespace cmd
} // namespace smatchet
