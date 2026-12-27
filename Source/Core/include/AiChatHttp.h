// AiChatHttp.h — the HTTP half of a streamed chat request, the same for every AI client: the POST with its
// cancel poll, and the report of a request that failed. How a provider's events are decoded, and what an
// incomplete reply means, stays in each client. Needs cpr, so only the client TUs include it; the cpr-free
// parts are in AiWirePure.h.

#ifndef SMATCHET_AI_CHAT_HTTP_H
#define SMATCHET_AI_CHAT_HTTP_H

#include "AiEndpointSanitize.h"
#include "AiErrorRedact.h"
#include "AiWirePure.h"
#include "IAiClient.h"
#include "Logger.h"
#include "NetworkUsageTracker.h"

#include <cpr/cpr.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace smatchet {
namespace ai {
namespace http {

/// Reports why nothing may be sent, to any host, and returns true; returns false when the prompt may go to `baseUrl`.
/// That is a configured address that was refused, or a cloud provider without a key. The provider would answer 401,
/// but would have the prompt by then: a damaged settings file loses the key and falls back to OpenAI's address.
inline bool ReportNothingSent(const AiClientConfig& cfg, const std::string& baseUrl,
                              const IAiClient::ErrorCallback& onError) {
    if (!cfg.EndpointError.empty()) {
        onError(pure::StreamFailure(0, cfg.EndpointError));
        return true;
    }
    const std::string host = pure::ExtractUrlHost(baseUrl);
    const bool hasKey = cfg.ApiKey.find_first_not_of(" \t") != std::string::npos;
    if (!hasKey && (host == "api.openai.com" || host == "api.anthropic.com" || host == "api.deepseek.com")) {
        onError(pure::StreamFailure(0, "nothing was sent, no API key is set for " + host));
        return true;
    }
    return false;
}

/// Posts `body` and hands every received chunk to `feed` until that returns false (the reply is complete).
/// `cancelObserved` is set when `cancel` ended the request. Never follows redirects: they could carry the key.
inline cpr::Response PostChat(const AiClientConfig& cfg, const std::string& url, const cpr::Header& headers,
                              const std::string& body, const IAiClient::CancelToken& cancel, bool& cancelObserved,
                              pure::ResponseBodyPrefix& bodyPrefix,
                              const std::function<bool(const std::string&)>& feed) {
    const auto cancelled = [&cancel, &cancelObserved]() {
        cancelObserved = cancelObserved || (cancel && cancel->load(std::memory_order_acquire));
        return cancelObserved;
    };
    const cpr::WriteCallback onChunk{[&](const std::string& chunk, intptr_t) -> bool {
                                         if (cancelled()) {
                                             return false;
                                         }
                                         bodyPrefix.Add(chunk);
                                         const bool more = feed(chunk);
                                         return !cancelled() && more;
                                     },
                                     0};
    // libcurl calls this about once a second even when no byte moves, for example while a local server loads its
    // model, so a cancel does not wait for the first chunk of the reply.
    const cpr::ProgressCallback onProgress{[&cancelled](cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t,
                                                        intptr_t) { return !cancelled(); }};
    cpr::Response r = cpr::Post(cpr::Url{url}, headers, cpr::Body{body}, onChunk, onProgress,
                                cpr::Redirect{pure::kAiFollowRedirects, false},
                                cpr::ConnectTimeout{cfg.ConnectTimeoutMs}, cpr::Timeout{cfg.TotalTimeoutMs});
    NetworkUsageTracker::Instance().Record(HttpTrafficKind::Ai, static_cast<std::uint64_t>(body.size()), r);
    return r;
}

inline std::string TransportFailureText(const std::string& cprMessage) { return "transport: " + cprMessage; }

/// Reports a cancelled request, a transport failure or an HTTP error status to `onError` and returns true; returns
/// false for a request that got its 2xx answer. The log line carries the redacted body, so that a user can see why
/// a provider refused without a secret in the log.
inline bool ReportRequestFailure(const char* client, const cpr::Response& r, bool cancelObserved,
                                 const pure::ResponseBodyPrefix& bodyPrefix, const IAiClient::ErrorCallback& onError,
                                 std::string (*transportText)(const std::string&) = &TransportFailureText,
                                 std::string (*httpText)(long, const std::string&) = &pure::HttpFailureText) {
    if (cancelObserved) {
        onError(pure::CancelledByUser());
        return true;
    }
    // REQUEST_CANCELLED without a cancel is `feed` ending the transfer at the end of the reply.
    if (r.error.code != cpr::ErrorCode::OK && r.error.code != cpr::ErrorCode::REQUEST_CANCELLED) {
        LOG_ERROR("%s: transport error - cpr code %d, message: %s", client, static_cast<int>(r.error.code),
                  r.error.message.c_str());
        onError(pure::StreamFailure(r.status_code, transportText(r.error.message)));
        return true;
    }
    if (r.status_code < 200 || r.status_code >= 300) {
        const std::string redactedBody = bodyPrefix.Redacted();
        LOG_ERROR("%s: HTTP %ld - body: %s", client, static_cast<long>(r.status_code), redactedBody.c_str());
        onError(pure::StreamFailure(r.status_code, httpText(r.status_code, redactedBody)));
        return true;
    }
    return false;
}

} // namespace http
} // namespace ai
} // namespace smatchet

#endif // SMATCHET_AI_CHAT_HTTP_H
