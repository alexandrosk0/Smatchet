#pragma once

// CappedHttpRequest — sends one HTTP request whose answer is kept in memory only up to a limit, so a hostile or
// misconfigured server cannot exhaust memory. For answers read whole, such as JSON; a streamed download uses
// CappedBodyAccumulator directly.

#include "CappedBodyAccumulator.h"

#include <cpr/cpr.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

/// The most an API answer may hold: far above the JSON the application asks for (json_safe refuses to parse more
/// than 4 MiB at almost every call site).
constexpr std::size_t kMaxHttpAnswerBytes = 64u * 1024u * 1024u;

/// Starts the error message of an answer that crossed the limit.
constexpr const char* kAnswerOverLimitMessage = "The server's answer is larger than ";

/// True when SendWithAnswerLimit dropped the body because it crossed the limit. cpr reports that abort with the same
/// code as a cancelled transfer, so the message tells them apart; it never comes from the server.
inline bool AnswerExceededLimit(const cpr::Response& response) {
    return response.error.code == cpr::ErrorCode::REQUEST_CANCELLED &&
           response.error.message.compare(0, std::strlen(kAnswerOverLimitMessage), kAnswerOverLimitMessage) == 0;
}

/// `send` makes the request with the write callback it is given and returns the response. The body is counted as it
/// arrives, after decompression. When it would cross `maxBytes` the transfer is aborted and the response keeps its
/// status, has no text and carries an error that says why: a caller that parses the text fails to, and a write the
/// server accepted is not mistaken for one that was refused.
template <typename Send>
cpr::Response SendWithAnswerLimit(const Send& send, std::size_t maxBytes = kMaxHttpAnswerBytes) {
    CappedBodyAccumulator body(maxBytes, 16u * 1024u);
    cpr::Response response =
        send(cpr::WriteCallback{[&body](const std::string& data, intptr_t) { return body.Append(data); }});
    if (body.Exceeded()) {
        response.text.clear();
        response.error.message = kAnswerOverLimitMessage + std::to_string(maxBytes) + " bytes.";
    } else {
        response.text = body.TakeBody();
    }
    return response;
}
