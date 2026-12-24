#include "OpenAiClient.h"

#include "AiEndpointSanitize.h"
#include "AiChatHttp.h"
#include "AiErrorRedact.h"
#include "AiSseParser.h"
#include "AiWireIntrospect.h"
#include "AiWirePure.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "NetworkUsageTracker.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <string>

using smatchet::ai::pure::JoinUrl;
using smatchet::ai::pure::ResolveBaseUrlOr;

namespace {

constexpr const char* kDefaultBaseUrl = "https://api.openai.com";
constexpr int kDefaultMaxTokens = 4096;
// The cap of a reasoning model also covers its hidden reasoning, so it needs more room to reach the answer.
constexpr int kDefaultReasoningMaxTokens = 16384;

std::string ResolveBaseUrl(const AiClientConfig& cfg) {
    std::string base = ResolveBaseUrlOr(cfg.BaseUrl, kDefaultBaseUrl);
    // Strip a trailing "/v1" (ResolveBaseUrlOr already dropped any trailing '/',
    // so "/v1/" and "/v1//" land here too) so callers can interchangeably pass
    // "http://localhost:1234" or "http://localhost:1234/v1" — the natural
    // copy-paste from LM Studio / Ollama-OpenAI-compat / OpenAI docs all
    // include the /v1 suffix, which would otherwise produce /v1/v1/... paths.
    if (base.size() >= 3 && base.compare(base.size() - 3, 3, "/v1") == 0)
        base.resize(base.size() - 3);
    return base;
}

nlohmann::json BuildChatBody(const AiClientConfig& cfg, const AiChatRequest& req) {
    nlohmann::json body;
    body["model"] = req.Model;
    body["stream"] = true;
    if (req.Temperature >= 0.0f)
        body["temperature"] = req.Temperature;
    // This client also serves compatible servers and gateways. On OpenAI's own
    // API `max_tokens` is deprecated and rejected by the reasoning models, in
    // favour of `max_completion_tokens`; compatible servers know the older name.
    const bool isOpenAi = smatchet::ai::pure::ExtractUrlHost(ResolveBaseUrl(cfg)) == "api.openai.com";
    const bool isReasoning = smatchet::ai::pure::IsOpenAiReasoningModel(req.Model);
    // Always cap the length so a reasoning model doesn't burn its entire budget
    // on hidden reasoning and never reach `content`.
    const int defaultMaxTokens = isReasoning ? kDefaultReasoningMaxTokens : kDefaultMaxTokens;
    body[(isOpenAi || isReasoning) ? "max_completion_tokens" : "max_tokens"] =
        (req.MaxTokens > 0) ? req.MaxTokens : defaultMaxTokens;
    const bool effortChosen = !req.ReasoningEffort.empty() && req.ReasoningEffort != "auto";
    if (effortChosen && smatchet::ai::pure::AcceptsReasoningEffort(isOpenAi, req.Model))
        body["reasoning_effort"] = req.ReasoningEffort;

    body["messages"] = smatchet::ai::pure::BuildChatMessages(req.SystemPrompt, req.History);
    return body;
}

// What the events decoded so far say about the reply.
struct OpenAiStreamState {
    bool sawReply = false; // at least one chat event
    bool sawFinal = false; // the reply, or the stream, is over
    std::string error;     // redacted text of an error event; empty = none
};

void DispatchOpenAiDataLine(const std::string& data, const std::string& apiKey, const IAiClient::DeltaCallback& onDelta,
                            OpenAiStreamState& state) {
    if (data == "[DONE]") {
        AiStreamDelta d;
        d.IsFinal = true;
        d.FinishReason = "stop";
        onDelta(d);
        state.sawFinal = true;
        return;
    }
    // The raw SSE payload is server-supplied and attacker-influenced; parse it through
    // the depth/node-bounded helper so a hostile / oversized stream can't crash the
    // process. ParseBounded never throws and signals failure via a non-empty parseErr.
    std::string parseErr;
    nlohmann::json j = smatchet::json_safe::ParseBounded(data, parseErr);
    if (!parseErr.empty()) {
        // A misconfigured proxy could echo the request Authorization header into a
        // malformed stream, so redact the excerpt (Bearer / api-key shapes) before
        // logging and cap it at 200 chars. parseErr is a stable, input-free message but
        // is run through the same redactor for symmetry. Redaction is the ONLY path
        // provider-error text reaches a log (issue #1286).
        const std::string redactedErr = smatchet::ai::pure::RedactProviderErrorBody(parseErr);
        const std::string redacted = smatchet::ai::pure::RedactProviderErrorBody(data, apiKey);
        LOG_WARN("OpenAiClient: SSE data not valid JSON (%s): %.*s", redactedErr.c_str(),
                 static_cast<int>(redacted.size() > 200 ? 200 : redacted.size()), redacted.c_str());
        return;
    }
    if (!j.is_object())
        return;
    // An error sent after the 200 headers. Some servers put `"error": null` in every event.
    const auto error = j.find("error");
    if (error != j.end() && (error->is_object() || error->is_string())) {
        state.error = smatchet::ai::pure::StreamErrorText(*error, apiKey);
        state.sawFinal = true;
        return;
    }
    const auto choices = j.find("choices");
    if (choices == j.end() || !choices->is_array())
        return;
    state.sawReply = true;
    if (choices->empty())
        return;
    const auto& ch0 = (*choices)[0];
    AiStreamDelta d;
    if (ch0.contains("delta") && ch0["delta"].is_object()) {
        const auto& delta = ch0["delta"];
        if (delta.contains("content") && delta["content"].is_string())
            d.TokenChunk = delta["content"].get<std::string>();
    }
    if (ch0.contains("finish_reason") && ch0["finish_reason"].is_string()) {
        d.FinishReason = ch0["finish_reason"].get<std::string>();
        d.IsFinal = !d.FinishReason.empty();
        if (d.IsFinal)
            state.sawFinal = true;
    }
    if (!d.TokenChunk.empty() || d.IsFinal)
        onDelta(d);
}

} // namespace

// Single-source wire introspection (AiWireIntrospect.h) — delegate to the same
// anonymous-namespace builders the live Chat/Stream path uses, so ai.dump-request
// reflects the exact wire body/URL with no drift.
namespace smatchet {
namespace ai {
nlohmann::json OpenAiBuildChatBodyJson(const AiClientConfig& cfg, const AiChatRequest& req) {
    return BuildChatBody(cfg, req);
}
// SMATCHET_DEVIATION(rule=duplication; reason=per-provider wire-introspection entry points (AiWireIntrospect.h); each must sit in its own TU to reach that TU's anonymous-namespace builders; owner=ai-clients; revisit=never)
std::string OpenAiResolveChatUrl(const AiClientConfig& cfg) {
    return JoinUrl(ResolveBaseUrl(cfg), "/v1/chat/completions");
}
} // namespace ai
} // namespace smatchet

std::string OpenAiClient::GetProviderName() const { return "openai"; }

std::string OpenAiClient::ProbeReachability(const AiClientConfig& cfg) {
    if (!cfg.EndpointError.empty())
        return cfg.EndpointError;
    const std::string url = JoinUrl(ResolveBaseUrl(cfg), "/v1/models");
    cpr::Header headers{{"Accept", "application/json"}};
    if (!cfg.ApiKey.empty())
        headers["Authorization"] = std::string("Bearer ") + cfg.ApiKey;

    cpr::Response r = cpr::Get(cpr::Url{url}, headers, cpr::Redirect{smatchet::ai::pure::kAiFollowRedirects, false},
                               cpr::ConnectTimeout{cfg.ConnectTimeoutMs}, cpr::Timeout{cfg.TotalTimeoutMs});
    NetworkUsageTracker::Instance().Record(HttpTrafficKind::Ai, NetworkUsageTracker::kEstimatedGetUploadBytes, r);
    if (r.error.code != cpr::ErrorCode::OK)
        return std::string("transport: ") + r.error.message;
    if (r.status_code < 200 || r.status_code >= 300) {
        // Error-path visibility: parallels the LOG_ERROR in SendStreaming(). When the
        // probe fails the bare "HTTP 401" return string told us nothing about *which*
        // key the provider rejected — and Test connection's only feedback is "Failed:
        // HTTP 401". Logging the redacted server body here closes that gap (the body
        // typically carries a key-shape hint like "your api key: ****XYZ is invalid").
        const std::string redactedBody = smatchet::ai::pure::RedactProviderErrorBody(r.text, cfg.ApiKey);
        LOG_ERROR("OpenAiClient::ProbeReachability: HTTP %ld at %s - body: %s", static_cast<long>(r.status_code),
                  url.c_str(), redactedBody.c_str());
        return std::string("HTTP ") + std::to_string(r.status_code);
    }
    return std::string();
}

// SMATCHET_DEVIATION(rule=duplication; reason=the IAiClient override signature and request set-up every client starts with; owner=ai-clients; revisit=never)
void OpenAiClient::SendStreaming(const AiClientConfig& cfg, const AiChatRequest& req, const DeltaCallback& onDelta,
                                 const ErrorCallback& onError, const CancelToken& cancel) {
    if (smatchet::ai::http::ReportRefusedEndpoint(cfg, onError))
        return;
    const std::string url = JoinUrl(ResolveBaseUrl(cfg), "/v1/chat/completions");
    const std::string body = smatchet::ai::pure::DumpRequestBody(BuildChatBody(cfg, req));

    cpr::Header headers{
        {"Accept", "text/event-stream"},
        {"Content-Type", "application/json"},
        {"Cache-Control", "no-cache"},
    };
    if (!cfg.ApiKey.empty())
        headers["Authorization"] = std::string("Bearer ") + cfg.ApiKey;

    AiSseParser parser;
    OpenAiStreamState state;
    smatchet::ai::pure::ResponseBodyPrefix bodyPrefix(cfg.ApiKey);
    bool cancelObserved = false;

    auto translate = [&](const AiSseParser::Event& ev) {
        if (cancelObserved || state.sawFinal)
            return;
        DispatchOpenAiDataLine(ev.Data, cfg.ApiKey, onDelta, state);
    };

    // SMATCHET_DEVIATION(rule=duplication; reason=the call of the shared PostChat helper with the same SSE parser as AnthropicClient; owner=ai-clients; revisit=never)
    const cpr::Response r = smatchet::ai::http::PostChat(cfg, url, headers, body, cancel, cancelObserved, bodyPrefix,
                                                         [&](const std::string& chunk) {
                                                             parser.Feed(chunk.data(), chunk.size(), translate);
                                                             return !state.sawFinal;
                                                         });
    if (!state.sawFinal)
        parser.Flush(translate);
    if (smatchet::ai::http::ReportRequestFailure("OpenAiClient", r, cancelObserved, bodyPrefix, onError))
        return;

    if (!state.error.empty()) {
        // The server failed after its 200 headers: the text so far is not an answer.
        LOG_ERROR("OpenAiClient: error during the reply: %s", state.error.c_str());
        onError(smatchet::ai::pure::StreamFailure(r.status_code, state.error));
        return;
    }

    if (!state.sawFinal && !state.sawReply) {
        const AiStreamError err = smatchet::ai::pure::UnfinishedReplyError(r.status_code, false, bodyPrefix);
        LOG_ERROR("OpenAiClient: %s", err.Message.c_str());
        onError(err);
        return;
    }

    if (!state.sawFinal) {
        // Some compatible servers just close the stream after the last token, so this is
        // not an error; "eof" lets the caller say that the reply may be incomplete.
        AiStreamDelta d;
        d.IsFinal = true;
        d.FinishReason = "eof";
        onDelta(d);
    }
}
