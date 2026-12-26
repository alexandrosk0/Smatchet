#include "TrackerHttpClient.h"

#include "Logger.h"
#include "CappedHttpRequest.h"
#include "StringUtil.h"
#include "TrackerHttpPure.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace {

// Server-requested retry delay from the response's `Retry-After` header, in seconds.
// -1 when the header is absent or unparseable (cpr::Header compares case-insensitively).
long RetryAfterSecondsFrom(const cpr::Response& response) {
    const cpr::Header::const_iterator it = response.header.find("Retry-After");
    if (it == response.header.end()) {
        return -1;
    }
    return TrackerHttpPure::ParseRetryAfterSeconds(it->second);
}

// True when the answer says that the request allowance is used up (GitHub's hourly limit). That answer has no
// `Retry-After`; it names the count that is left.
bool HasNoRequestsLeft(const cpr::Response& response) {
    const cpr::Header::const_iterator it = response.header.find("X-RateLimit-Remaining");
    return it != response.header.end() && TrimCopyAsciiWhitespace(it->second) == "0";
}

// A 403 carrying `Retry-After` is a throttle wearing an auth status code — GitHub's secondary rate
// limits and abuse detection respond exactly this way — and so is one that says the hourly allowance is
// used up (`x-ratelimit-remaining: 0`). It is rate-limited (retryable, and refused without acting), not a
// hard auth failure. Any other 403 stays an auth failure.
bool IsThrottled403(const cpr::Response& response) {
    return response.status_code == 403 && (RetryAfterSecondsFrom(response) >= 0 || HasNoRequestsLeft(response));
}

// True when the tracker answered with a success or redirect status, but the transfer then failed (the connection
// dropped or the time limit passed inside the body): what arrived is not the whole answer. A refusal (4xx / 5xx) keeps
// its status, which says more than the lost rest of its body. An answer over the size limit is complete on the
// tracker's side and would be as large the next time, so it is not one either.
bool IsCutOffResponse(const cpr::Response& response) {
    return response.error.code != cpr::ErrorCode::OK && response.status_code > 0 && response.status_code < 400 &&
           !AnswerExceededLimit(response);
}

// True only when the request provably never left this machine: no response, and cpr failed while
// resolving the host / proxy or establishing the connection. A timeout, a send / receive error or an
// empty response can follow a request the tracker already applied, so they never count.
bool ResponseProvesRequestNotSent(const cpr::Response& response) {
    return response.status_code <= 0 && (response.error.code == cpr::ErrorCode::HOST_RESOLUTION_FAILURE ||
                                         response.error.code == cpr::ErrorCode::PROXY_RESOLUTION_FAILURE ||
                                         response.error.code == cpr::ErrorCode::CONNECTION_FAILURE);
}

} // namespace

TrackerHttpResult ClassifyTrackerResponse(const cpr::Response& response) {
    TrackerHttpResult out;
    out.Response = response;

    // A transfer that failed after an interim answer (100 Continue, while a large body was going out) got no final
    // answer at all.
    if (response.error.code != cpr::ErrorCode::OK && response.status_code < 200) {
        out.Response.status_code = 0;
    }
    const int status = static_cast<int>(out.Response.status_code);

    // libcurl reports the status line it read together with the error that ended the transfer. The kept status is how
    // a write tells that the tracker did answer (TrackerShouldRetryIdempotentWrite).
    if (IsCutOffResponse(out.Response)) {
        out.Error = TrackerErrorTransport(response.error.message.empty() ? "The connection was lost during the reply."
                                                                         : response.error.message,
                                          status);
        return out;
    }

    // Build the detail string preferring the upstream body, then cpr's error message, then a
    // generic "HTTP <code>" so callers always have something to log / show.
    std::string detail = response.text;
    if (detail.empty() && !response.error.message.empty()) {
        detail = response.error.message;
    }
    if (detail.empty()) {
        if (status > 0) {
            detail = "HTTP " + std::to_string(status);
        } else {
            detail = "Unknown network error";
        }
    }

    if (IsThrottled403(response)) {
        out.Error = TrackerErrorRateLimited(std::move(detail), status);
        return out;
    }

    out.Error = TrackerErrorFromHttpStatus(status, std::move(detail));
    out.Error.RequestNotSent = ResponseProvesRequestNotSent(response);
    return out;
}

TrackerError ClassifyRejectedTrackerResponse(const cpr::Response& response, const std::string& detail) {
    TrackerError error = IsThrottled403(response) ? TrackerErrorRateLimited(detail, 403)
                                                  : ClassifyRejectedHttpStatus(response.status_code, detail);
    error.RequestNotSent = ResponseProvesRequestNotSent(response);
    return error;
}

std::string DescribeRejectedResponse(const std::string& what, const cpr::Response& response) {
    return DescribeRejectedHttpStatus(what, response.status_code, response.error.message);
}

TrackerReachabilityProbeResult ClassifyReachabilityProbe(const cpr::Response& response) {
    const TrackerHttpResult classified = ClassifyTrackerResponse(response);
    TrackerReachabilityProbeResult out;
    switch (classified.Error.Kind) {
    case TrackerErrorKind::None:
        out.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
        out.Diagnostic = "HTTP 200";
        break;
    case TrackerErrorKind::Auth:
        out.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
        out.Diagnostic = "HTTP " + std::to_string(classified.Status()) + " (Auth Error)";
        break;
    case TrackerErrorKind::ServerError:
        out.Kind = TrackerReachabilityProbeKind::ServiceUnavailable;
        out.Diagnostic = "HTTP " + std::to_string(classified.Status()) + " (Server Error)";
        break;
    case TrackerErrorKind::NotFound:
    case TrackerErrorKind::InvalidRequest:
    case TrackerErrorKind::RateLimited:
        // Reachable, but the response indicates a config / payload issue rather than a transport
        // failure — surface the auth-or-config banner so a stale base URL or a rate-limited probe
        // doesn't flip the connectivity banner to "offline".
        out.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
        out.Diagnostic = "HTTP " + std::to_string(classified.Status());
        break;
    case TrackerErrorKind::Transport:
        out.Kind = TrackerReachabilityProbeKind::TransportDown;
        out.Diagnostic = response.error.message.empty() ? classified.Error.Detail : response.error.message;
        break;
    default:
        // Any other answer, such as a redirect to a new address or a sign-in page (never followed), comes from a
        // reachable host: the configured address is what needs attention.
        out.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
        out.Diagnostic = "HTTP " + std::to_string(classified.Status()) + " (Unexpected answer; check the address)";
        break;
    }
    return out;
}

TrackerHttpResult TrackerHttpRequestWithRetry(const std::function<TrackerHttpResult()>& requestFn, int maxAttempts,
                                              const std::function<bool()>& cancelled,
                                              const std::function<bool(const TrackerError&)>& shouldRetry) {
    if (!requestFn) {
        TrackerHttpResult err;
        err.Error = TrackerErrorUnknown("TrackerHttpRequestWithRetry called with empty requestFn");
        return err;
    }
    if (maxAttempts < 1) {
        maxAttempts = 1;
    }

    TrackerHttpResult result;
    for (int attempt = 1; attempt <= maxAttempts; ++attempt) {
        if (cancelled && cancelled()) {
            result.Error = TrackerErrorCancelled("Cancelled before attempt " + std::to_string(attempt));
            return result;
        }

        result = requestFn();
        const bool retryable = shouldRetry ? shouldRetry(result.Error) : result.Error.IsRetryable();
        if (result.IsOk() || !retryable || attempt == maxAttempts) {
            return result;
        }

        // Exponential backoff (default 250, 500, 1000, … capped at 4000 ms), raised to the
        // server-requested `Retry-After` when the response carried one — itself capped
        // (TrackerHttpMaxRetryAfterHonorMs()) so a hostile value can't pin the worker; the
        // sleep below polls the cancel token throughout, so a longer honored delay stays
        // shutdown-safe.
        const long delayMs = TrackerHttpPure::ComputeTrackerRetryDelayMs(
            attempt, TrackerHttpBaseRetryDelayMs(), TrackerHttpMaxRetryDelayMs(),
            RetryAfterSecondsFrom(result.Response), TrackerHttpMaxRetryAfterHonorMs());

        LOG_DEBUG("TrackerHttpClient: %s on attempt %d/%d (status %d); retrying after %ld ms",
                  ToString(result.Error.Kind), attempt, maxAttempts, result.Status(), delayMs);

        // Poll cancelled at small intervals so shutdown / supersede can break a long backoff.
        constexpr long kPollIntervalMs = 50;
        long waited = 0;
        while (waited < delayMs) {
            if (cancelled && cancelled()) {
                result.Error =
                    TrackerErrorCancelled("Cancelled during backoff before attempt " + std::to_string(attempt + 1));
                return result;
            }
            const long step = (std::min)(kPollIntervalMs, delayMs - waited);
            std::this_thread::sleep_for(std::chrono::milliseconds(step));
            waited += step;
        }
    }

    return result;
}
