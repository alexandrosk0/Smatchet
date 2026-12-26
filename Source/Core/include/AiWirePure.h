// AiWirePure.h — the provider-neutral wire plumbing every AI client shares:
// endpoint URL assembly, the chat `messages` array build, the request-body dump
// and what a failed or cut-off reply is reported as. Header-only and
// cpr / httplib / SQLite-free, so the doctest rig tests it without the HTTP
// layer. Provider policy (default base URLs, OpenAI's `/v1` trim, where the
// system prompt goes) stays in each client.

#ifndef SMATCHET_AI_WIRE_PURE_H
#define SMATCHET_AI_WIRE_PURE_H

#include "AiErrorRedact.h"
#include "AiTypes.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace ai {
namespace pure {
namespace detail {

// Length of `s` once its trailing run of '/' is dropped.
inline std::size_t LengthWithoutTrailingSlashes(const std::string& s) {
    std::size_t n = s.size();
    while (n > 0 && s[n - 1] == '/')
        --n;
    return n;
}

// Appends one {role, content} entry per History turn. Only Role and Content
// reach the wire; AiMessage's local-only members (timestamp, pin) never do.
inline void AppendHistoryMessages(nlohmann::json& messages, const std::vector<AiMessage>& history) {
    for (const auto& h : history) {
        nlohmann::json m;
        m["role"] = h.Role;
        m["content"] = h.Content;
        messages.push_back(std::move(m));
    }
}

} // namespace detail

// Joins a base URL and an endpoint path with exactly one '/' between them:
// every trailing '/' of `base` and every leading '/' of `path` is dropped, then
// one '/' is inserted. An empty `path` (or nullptr) yields the trimmed base plus
// a single '/'; an empty (or all-'/') base yields "/" + path.
inline std::string JoinUrl(const std::string& base, const char* path) {
    const std::size_t baseLen = detail::LengthWithoutTrailingSlashes(base);
    const char* tail = (path != nullptr) ? path : "";
    while (*tail == '/')
        ++tail;
    const std::size_t tailLen = std::strlen(tail);

    std::string url;
    url.reserve(baseLen + 1 + tailLen);
    url.append(base, 0, baseLen);
    url.push_back('/');
    url.append(tail, tailLen);
    return url;
}

// The user-configured base URL when set, else the provider's default, with
// every trailing '/' dropped so a provider's suffix rule (OpenAI's "/v1" trim)
// sees the bare base. A set but malformed base (say "///") is kept, never
// swapped for the default: that would send the prompt to a host the user did
// not choose.
inline std::string ResolveBaseUrlOr(const std::string& configured, const char* defaultBase) {
    std::string base = !configured.empty() ? configured : std::string((defaultBase != nullptr) ? defaultBase : "");
    base.resize(detail::LengthWithoutTrailingSlashes(base));
    return base;
}

// The `messages` array holding only the History turns (Anthropic: the system
// prompt is a top-level body field there, never a message).
inline nlohmann::json BuildHistoryMessages(const std::vector<AiMessage>& history) {
    nlohmann::json messages = nlohmann::json::array();
    detail::AppendHistoryMessages(messages, history);
    return messages;
}

// The OpenAI-chat `messages` array (OpenAI-compatible endpoints and Ollama's
// /api/chat): a leading {role: "system"} entry when `systemPrompt` is
// non-empty, then the History turns.
inline nlohmann::json BuildChatMessages(const std::string& systemPrompt, const std::vector<AiMessage>& history) {
    nlohmann::json messages = nlohmann::json::array();
    if (!systemPrompt.empty()) {
        nlohmann::json sys;
        sys["role"] = "system";
        sys["content"] = systemPrompt;
        messages.push_back(std::move(sys));
    }
    detail::AppendHistoryMessages(messages, history);
    return messages;
}

// The request body as text. Invalid UTF-8 (from a ticket, a file or a paste) is
// replaced by U+FFFD: dump()'s default throws on it, and the turn would fail.
inline std::string DumpRequestBody(const nlohmann::json& body) {
    return body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// True for the ids of OpenAI's reasoning models: the o-series ("o3", "o4-mini")
// and gpt-5 and later, except their "-chat" variants. Only these accept
// `reasoning_effort` on OpenAI's own API.
inline bool IsOpenAiReasoningModel(const std::string& modelId) {
    const auto digitAt = [&modelId](std::size_t i) {
        return i < modelId.size() && modelId[i] >= '0' && modelId[i] <= '9';
    };
    if (!modelId.empty() && modelId[0] == 'o')
        return digitAt(1);
    if (modelId.compare(0, 4, "gpt-") != 0 || !digitAt(4) || modelId.find("-chat") != std::string::npos ||
        modelId.compare(0, 6, "gpt-35") == 0) // Azure's spelling of gpt-3.5
        return false;
    return modelId[4] >= '5' || digitAt(5);
}

// Whether to pass the user's reasoning effort on. OpenAI answers HTTP 400 when a
// model without reasoning gets one, also through a gateway ("gpt-4o-mini").
// Compatible servers name their own models freely ("qwen3", "gpt-oss-20b"), so
// there any other id gets the effort as chosen.
inline bool AcceptsReasoningEffort(bool isOpenAiHost, const std::string& modelId) {
    if (IsOpenAiReasoningModel(modelId))
        return true;
    const bool isPlainGpt =
        modelId.compare(0, 4, "gpt-") == 0 && modelId.size() > 4 && modelId[4] >= '0' && modelId[4] <= '9';
    return !isOpenAiHost && !isPlainGpt;
}

// The first bytes of a response body, for the error message. With a write
// callback set, cpr leaves Response::text empty, so each client keeps its own.
class ResponseBodyPrefix {
  public:
    // `apiKey` is the key sent with the request; it outlives this object.
    explicit ResponseBodyPrefix(const std::string& apiKey) : apiKey_(apiKey) {}

    void Add(const std::string& chunk) { text_.append(chunk, 0, kMaxBytes - text_.size()); }

    // Redacted and capped, ready for the log and the user.
    std::string Redacted() const { return RedactProviderErrorBody(text_, apiKey_); }

  private:
    // One more than the redactor reads, so that it knows that the body was cut.
    static constexpr std::size_t kMaxBytes = kMaxRedactInputBytes + 1;
    const std::string& apiKey_;
    std::string text_;
};

// The redacted text of a stream's `error` member: an object with `message` or
// `type` (OpenAI, Anthropic) or a plain string (Ollama and some gateways).
inline std::string StreamErrorText(const nlohmann::json& error, const std::string& apiKey) {
    std::string text;
    if (error.is_string()) {
        text = error.get<std::string>();
    } else if (error.is_object()) {
        for (const char* key : {"message", "type"}) {
            const auto it = error.find(key);
            if (text.empty() && it != error.end() && it->is_string())
                text = it->get<std::string>();
        }
    }
    return text.empty() ? std::string("provider stream error") : RedactProviderErrorBody(text, apiKey);
}

inline AiStreamError StreamFailure(long httpStatus, std::string message) {
    AiStreamError err;
    err.HttpStatus = static_cast<int>(httpStatus);
    err.Message = std::move(message);
    return err;
}

inline AiStreamError CancelledByUser() {
    AiStreamError err = StreamFailure(0, "Cancelled by user");
    err.WasCancelled = true;
    return err;
}

// "HTTP 400: <what the server said>".
inline std::string HttpFailureText(long httpStatus, const std::string& redactedBody) {
    std::string text = "HTTP " + std::to_string(httpStatus);
    if (!redactedBody.empty())
        text.append(": ").append(redactedBody);
    return text;
}

// The error for a 2xx response that ended without the provider's end-of-reply
// event. `sawReply` tells a reply cut off part-way from a body that never was
// one (a login page, a JSON error from a gateway).
inline AiStreamError UnfinishedReplyError(long httpStatus, bool sawReply, const ResponseBodyPrefix& body) {
    if (sawReply)
        return StreamFailure(httpStatus, "the reply ended before it was complete");
    std::string text = "the server's answer is not a chat reply";
    const std::string excerpt = body.Redacted();
    if (!excerpt.empty())
        text.append(": ").append(excerpt);
    return StreamFailure(httpStatus, std::move(text));
}

} // namespace pure
} // namespace ai
} // namespace smatchet

#endif // SMATCHET_AI_WIRE_PURE_H
