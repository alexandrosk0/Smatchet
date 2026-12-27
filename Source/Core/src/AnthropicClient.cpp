#include "AnthropicClient.h"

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
#include <exception>
#include <string>

using smatchet::ai::pure::JoinUrl;
using smatchet::ai::pure::ResolveBaseUrlOr;

namespace {

constexpr const char* kDefaultBaseUrl = "https://api.anthropic.com";
constexpr const char* kAnthropicApiVersion = "2023-06-01";
constexpr int kDefaultMaxTokens = 4096;

std::string ResolveBaseUrl(const AiClientConfig& cfg) { return ResolveBaseUrlOr(cfg.BaseUrl, kDefaultBaseUrl); }

nlohmann::json BuildChatBody(const AiChatRequest& req) {
    nlohmann::json body;
    body["model"] = req.Model;
    body["stream"] = true;
    body["max_tokens"] = (req.MaxTokens > 0) ? req.MaxTokens : kDefaultMaxTokens;
    if (req.Temperature >= 0.0f)
        body["temperature"] = req.Temperature;
    if (!req.SystemPrompt.empty())
        body["system"] = req.SystemPrompt;

    // Anthropic Messages API: `messages` is user/assistant only — system text lives at top level.
    // Roles are passed through as-is; AppController is responsible for emitting "user" / "assistant".
    body["messages"] = smatchet::ai::pure::BuildHistoryMessages(req.History);
    return body;
}

// Parse an Anthropic SSE `error` event payload into a human-readable message.
// The data is server-supplied + attacker-influenced, so parse through the
// depth/node-bounded helper (never throws) and redact the extracted text before
// it can reach a log or the UI. Returns a generic fallback when the body is
// absent / unparseable so a mid-stream error is never mistaken for success.
std::string ParseAnthropicStreamErrorMessage(const std::string& data, const std::string& apiKey) {
    const std::string kFallback = "provider stream error";
    if (data.empty())
        return kFallback;
    std::string parseErr;
    nlohmann::json j = smatchet::json_safe::ParseBounded(data, parseErr);
    if (!parseErr.empty() || !j.is_object())
        return kFallback;
    const auto error = j.find("error");
    return error != j.end() ? smatchet::ai::pure::StreamErrorText(*error, apiKey) : kFallback;
}

// Translate one decoded SSE event into at most one AiStreamDelta. Mutates
// sawFinal when the stream terminates so the WriteCallback can short-circuit.
void DispatchAnthropicEvent(const AiSseParser::Event& ev, const std::string& apiKey,
                            const IAiClient::DeltaCallback& onDelta, bool& sawFinal, std::string& pendingFinishReason) {
    // We ignore: message_start, content_block_start, content_block_stop, ping, error.
    // We consume: content_block_delta (token chunk), message_delta (stop_reason), message_stop (terminal).
    if (ev.Name != "content_block_delta" && ev.Name != "message_delta" && ev.Name != "message_stop")
        return;

    if (ev.Data.empty())
        return;

    // The raw SSE payload is server-supplied and attacker-influenced; parse it through
    // the depth/node-bounded helper so a hostile / oversized stream can't crash the
    // process. ParseBounded never throws and signals failure via a non-empty parseErr.
    std::string parseErr;
    nlohmann::json j = smatchet::json_safe::ParseBounded(ev.Data, parseErr);
    if (!parseErr.empty()) {
        // A misconfigured proxy could echo the request Authorization header into a
        // malformed stream, so redact the excerpt (Bearer / api-key shapes) before
        // logging and cap it at 200 chars. parseErr is a stable, input-free message but
        // is run through the same redactor for symmetry. Redaction is the ONLY path
        // provider-error text reaches a log (issue #1286).
        const std::string redactedErr = smatchet::ai::pure::RedactProviderErrorBody(parseErr);
        const std::string redacted = smatchet::ai::pure::RedactProviderErrorBody(ev.Data, apiKey);
        LOG_WARN("AnthropicClient: SSE data not valid JSON (%s): %.*s", redactedErr.c_str(),
                 static_cast<int>(redacted.size() > 200 ? 200 : redacted.size()), redacted.c_str());
        return;
    }
    if (!j.is_object())
        return;

    if (ev.Name == "content_block_delta") {
        if (!j.contains("delta") || !j["delta"].is_object())
            return;
        const auto& delta = j["delta"];
        if (!delta.contains("text") || !delta["text"].is_string())
            return;
        AiStreamDelta d;
        d.TokenChunk = delta["text"].get<std::string>();
        d.IsFinal = false;
        if (!d.TokenChunk.empty())
            onDelta(d);
        return;
    }

    if (ev.Name == "message_delta") {
        // Anthropic sends stop_reason on the `message_delta` event ahead of `message_stop`.
        // Cache it so we can surface it on the terminal delta.
        if (j.contains("delta") && j["delta"].is_object()) {
            const auto& delta = j["delta"];
            if (delta.contains("stop_reason") && delta["stop_reason"].is_string())
                pendingFinishReason = delta["stop_reason"].get<std::string>();
        }
        return;
    }

    // ev.Name == "message_stop"
    AiStreamDelta d;
    d.IsFinal = true;
    d.FinishReason = pendingFinishReason;
    onDelta(d);
    sawFinal = true;
}

} // namespace

// Single-source wire introspection (AiWireIntrospect.h) — see OpenAiClient.cpp.
// SMATCHET_DEVIATION(rule=duplication; reason=per-provider wire-introspection entry points (AiWireIntrospect.h); each must sit in its own TU to reach that TU's anonymous-namespace builders; owner=ai-clients; revisit=never)
namespace smatchet {
namespace ai {
nlohmann::json AnthropicBuildChatBodyJson(const AiChatRequest& req) { return BuildChatBody(req); }
std::string AnthropicResolveChatUrl(const AiClientConfig& cfg) { return JoinUrl(ResolveBaseUrl(cfg), "/v1/messages"); }
} // namespace ai
} // namespace smatchet

std::string AnthropicClient::GetProviderName() const { return "anthropic"; }

std::string AnthropicClient::ProbeReachability(const AiClientConfig& cfg) {
    if (!cfg.EndpointError.empty())
        return cfg.EndpointError;
    // Anthropic has no public unauthenticated probe endpoint. Issue a HEAD against
    // /v1/messages — a 4xx with an Anthropic-shaped error body proves reachability,
    // while transport errors / 5xx are real outages.
    const std::string url = JoinUrl(ResolveBaseUrl(cfg), "/v1/messages");
    cpr::Header headers{
        {"Accept", "application/json"},
        {"anthropic-version", kAnthropicApiVersion},
    };
    if (!cfg.ApiKey.empty())
        headers["x-api-key"] = cfg.ApiKey;

    cpr::Response r = cpr::Head(cpr::Url{url}, headers, cpr::Redirect{smatchet::ai::pure::kAiFollowRedirects, false},
                                cpr::ConnectTimeout{cfg.ConnectTimeoutMs}, cpr::Timeout{cfg.TotalTimeoutMs});
    NetworkUsageTracker::Instance().Record(HttpTrafficKind::Ai, NetworkUsageTracker::kEstimatedGetUploadBytes, r);
    if (r.error.code != cpr::ErrorCode::OK)
        return std::string("transport: ") + r.error.message;
    // 4xx (e.g. 401 missing key, 405 method not allowed) is fine — host is reachable.
    if (r.status_code >= 500)
        return std::string("HTTP ") + std::to_string(r.status_code);
    return std::string();
}

// SMATCHET_DEVIATION(rule=duplication; reason=the IAiClient override signature and request set-up every client starts with; owner=ai-clients; revisit=never)
void AnthropicClient::SendStreaming(const AiClientConfig& cfg, const AiChatRequest& req, const DeltaCallback& onDelta,
                                    const ErrorCallback& onError, const CancelToken& cancel) {
    if (smatchet::ai::http::ReportNothingSent(cfg, ResolveBaseUrl(cfg), onError))
        return;
    const std::string url = JoinUrl(ResolveBaseUrl(cfg), "/v1/messages");
    const std::string body = smatchet::ai::pure::DumpRequestBody(BuildChatBody(req));

    cpr::Header headers{
        {"Accept", "text/event-stream"},
        {"Content-Type", "application/json"},
        {"Cache-Control", "no-cache"},
        {"anthropic-version", kAnthropicApiVersion},
    };
    if (!cfg.ApiKey.empty())
        headers["x-api-key"] = cfg.ApiKey;

    AiSseParser parser;
    smatchet::ai::pure::ResponseBodyPrefix bodyPrefix(cfg.ApiKey);
    bool sawReply = false;
    bool sawFinal = false;
    bool cancelObserved = false;
    bool sawStreamError = false;
    std::string streamErrorMessage;
    std::string pendingFinishReason;

    auto translate = [&](const AiSseParser::Event& ev) {
        if (cancelObserved || sawFinal)
            return;
        // A mid-stream `error` event on an otherwise-200 SSE stream is a real
        // failure. Record it and mark the stream terminated (sawFinal) exactly as a
        // normal terminal event does, leaving the shared post-response tail untouched.
        // The trailing sawStreamError branch then reports it via onError instead of
        // synthesizing a success `eof` that would commit truncated text (DR20).
        if (ev.Name == "error") {
            streamErrorMessage = ParseAnthropicStreamErrorMessage(ev.Data, cfg.ApiKey);
            sawStreamError = true;
            sawFinal = true;
            return;
        }
        sawReply = sawReply || ev.Name.compare(0, 8, "message_") == 0 || ev.Name.compare(0, 14, "content_block_") == 0;
        DispatchAnthropicEvent(ev, cfg.ApiKey, onDelta, sawFinal, pendingFinishReason);
    };

    const cpr::Response r = smatchet::ai::http::PostChat(cfg, url, headers, body, cancel, cancelObserved, bodyPrefix,
                                                         [&](const std::string& chunk) {
                                                             parser.Feed(chunk.data(), chunk.size(), translate);
                                                             return !sawFinal;
                                                         });
    if (!sawFinal)
        parser.Flush(translate);
    if (smatchet::ai::http::ReportRequestFailure("AnthropicClient", r, cancelObserved, bodyPrefix, onError))
        return;

    if (!sawFinal) {
        // Every complete reply ends with message_stop, so this one was cut off or never was a reply.
        const AiStreamError err = smatchet::ai::pure::UnfinishedReplyError(r.status_code, sawReply, bodyPrefix);
        LOG_ERROR("AnthropicClient: %s", err.Message.c_str());
        onError(err);
        return;
    }

    if (sawStreamError) {
        // Mid-stream provider `error` event on a 200 stream: transport/HTTP above
        // saw a clean 200 and the check above was suppressed by the sawFinal flag set
        // at detection, so surface the failure here rather than as success (DR20).
        onError(smatchet::ai::pure::StreamFailure(r.status_code, streamErrorMessage));
    }
}
