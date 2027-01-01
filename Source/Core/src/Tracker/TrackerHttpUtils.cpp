#include "TrackerHttpUtils.h"

#include "AiErrorRedact.h"
#include "AttachmentCachePure.h"
#include "CappedBodyAccumulator.h"
#include "CappedHttpRequest.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "NetworkUsageTracker.h"
#include "StringUtil.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h"
#include "UrlAuthorityPure.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <fstream>
#include <ghc/filesystem.hpp>
#include <iterator>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

constexpr std::size_t kMaxTrackerHttpBodyLogBytes = 65536;
constexpr const char* kTrackerUserAgent = "Smatchet/1.0 Jira-Client";

// Redact URL query for logging: keeps scheme://host/path, drops ?query and #fragment.
std::string RedactUrlForLog(const std::string& url) {
    const size_t q = url.find_first_of("?#");
    if (q == std::string::npos) {
        return url;
    }
    return url.substr(0, q) + "?[redacted]";
}

void LogTrackerHttpResult(const char* clientName, const char* method, const std::string& url,
                          const cpr::Response& response) {
    const int status = static_cast<int>(response.status_code);
    if (status >= 400) {
        LOG_DEBUG("%s: %s %s -> HTTP %d (%zu bytes)", clientName, method, RedactUrlForLog(url).c_str(), status,
                  response.text.size());
    } else if (Logger::Instance().ShouldLog(LogLevel::Trace)) {
        LOG_TRACE("%s: %s %s -> HTTP %d (%zu bytes)", clientName, method, RedactUrlForLog(url).c_str(), status,
                  response.text.size());
    }
    if (!Logger::Instance().GetLogTrackerHttpBodies()) {
        return;
    }
    if (!Logger::Instance().ShouldLog(LogLevel::Trace)) {
        return;
    }
    // Redact reflected tokens before logging the body (security synthesis #12): a
    // tracker 401/403 body can echo the Authorization header / a PAT verbatim.
    std::string body = RedactHttpBodyForLog(response.text);
    std::string suffix;
    if (body.size() > kMaxTrackerHttpBodyLogBytes) {
        body.resize(kMaxTrackerHttpBodyLogBytes);
        suffix = "\n[truncated…]";
    }
    Logger::Instance().Log(LogLevel::Trace, std::string(clientName) + ": " + method + " response body (" +
                                                RedactUrlForLog(url) + "):\n" + body + suffix);
}

// Base64 for the Authorization header comes from StringUtil.h's Base64Encode — sending it
// exactly like PowerShell/curl. This TU used to carry its own byte-identical encoder.

std::string NormalizeBaseUrl(const std::string& domain) {
    std::string base = domain;
    if (base.compare(0, 7, "http://") != 0 && base.compare(0, 8, "https://") != 0) {
        base = "https://" + base;
    }
    // Cleartext-credential hardening (security audit LOW). The tracker Basic-auth header is
    // attached to every request; a cleartext `http://` base to a NON-loopback host would put
    // those credentials on the wire in the clear. Upgrade such a base to `https://` and warn.
    // Loopback `http://` (local dev / a loopback dev tracker) is left as-is.
    if (TrackerHttpPure::ShouldUpgradeCleartextBase(base)) {
        base = "https://" + base.substr(7);
        LOG_WARN("NormalizeBaseUrl: upgraded cleartext http:// tracker base to https:// (credentials must "
                 "not travel in the clear to a non-loopback host); fix the configured domain to https://.");
    }
    while (!base.empty() && base.back() == '/') {
        base.pop_back();
    }
    return base;
}
bool EnsureTrackerAuthConfig(const TrackerConfig& cfg, std::string& outError) {
    if (cfg.ApiToken.empty() || cfg.Domain.empty()) {
        outError = "Missing tracker domain or API token.";
        LOG_WARN("TrackerHttpUtils: %s (domain_set=%d token_set=%d)", outError.c_str(), cfg.Domain.empty() ? 0 : 1,
                 cfg.ApiToken.empty() ? 0 : 1);
        return false;
    }
    return true;
}

cpr::Header BuildTrackerHeaders(const TrackerConfig& cfg, bool includeJsonContentType) {
    cpr::Header headers{{"Accept", "application/json"},
                        {"Authorization", BuildTrackerBasicAuthHeader(cfg)},
                        {"User-Agent", kTrackerUserAgent}};
    if (includeJsonContentType) {
        headers["Content-Type"] = "application/json";
    }
    return headers;
}

std::string BuildTrackerBasicAuthHeader(const TrackerConfig& cfg) {
    return "Basic " + Base64Encode(cfg.Email + ":" + cfg.ApiToken);
}

// TLS trust seam (WS2 / Issue #1068). Reads the process-global CA-bundle path (set by the
// host at boot via TrackerHttpPure::SetCaBundlePath — empty on desktop) and turns it into
// cpr SSL options applied to every tracker verb. Empty path -> default-constructed
// SslOptions: peer/host verification stays ON (cpr defaults) and CURLOPT_CAINFO is left
// untouched, so libcurl uses its compile-time / system-store default (desktop behaviour
// unchanged). Non-empty -> an explicit CURLOPT_CAINFO cafile (the Android private-dir
// cacert.pem). This seam never disables verification.
cpr::SslOptions MakeTrackerSslOptions() {
    const TrackerHttpPure::SslConfig ssl = TrackerHttpPure::ResolveSslConfig(TrackerHttpPure::GetCaBundlePath());
    if (!ssl.attach) {
        return cpr::SslOptions{};
    }
    return cpr::Ssl(cpr::ssl::CaInfo{std::string(ssl.caInfoPath)});
}

// Redirect policy for every tracker verb (security: H4 / E2). The tracker `Authorization`
// header is a caller-set raw header, NOT libcurl `CURLOPT_USERPWD`. The bundled curl compares only
// the host name before it forwards such a header, so a 30x to plain http or to another port of the
// tracker host would forward the API token.
// cpr (1.9.2) exposes no same-host-only redirect knob, so we disable redirect-following
// entirely: the Jira/Plane/GitHub REST verbs we issue (search / mutation / transitions /
// users / meta / projects / activities) respond directly with 2xx/4xx and never depend on a
// 30x. This mirrors the MCP attachment proxy's `cpr::Redirect(false, false)`
// (Source/Plugins/Mcp/McpPlugin.cpp). A 30x now surfaces as a non-2xx status the callers
// already handle, rather than a silent credential-forwarding follow.
cpr::Redirect MakeTrackerRedirectPolicy() { return cpr::Redirect(/*follow=*/false, /*cont_send_cred=*/false); }

// A reply cut off inside its body is no answer to a read: callers test the status only, so give them the status of a
// lost connection, never a 200 with half a document. An answer over the size limit keeps its status and has no text.
static void DropCutOffReply(cpr::Response& response) {
    if (response.error.code != cpr::ErrorCode::OK && response.status_code < 400 && !AnswerExceededLimit(response)) {
        response.status_code = 0;
        response.text.clear();
    }
}

// Lets `cancelled` end the transfer while it runs; the reply is then cut off, or has no status at all. `cancelled` must
// outlive the request. Only for a request that reads: whether an aborted write landed is unknown.
static void AbortWhenCancelled(cpr::Session& session, const std::function<bool()>& cancelled) {
    if (cancelled) {
        session.SetProgressCallback(
            cpr::ProgressCallback([&cancelled](cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t,
                                               std::intptr_t) { return !cancelled(); }));
    }
}

// One GET attempt: cpr::Get + NetworkUsageTracker::Record + LogTrackerHttpResult. Shared by all
// three TrackerGetLogged overloads so the retry-wrapping (or, for the probe overload, deliberate
// single-shot) lives in one place. Redirects are disabled via MakeTrackerRedirectPolicy (security
// H4/E2). Timeouts arrive as std::int32_t — the long->int32 cast happens at each call site (cpr's
// ConnectTimeout/Timeout take int32; a braced-init {long} narrows and is ill-formed under clang on
// LP64). `params` is optional (nullptr = no query parameters).
static cpr::Response ExecuteTrackerGet(const char* clientName, const std::string& url, const cpr::Header& headers,
                                       const cpr::Parameters* params, std::int32_t connectMs, std::int32_t overallMs,
                                       const std::function<bool()>& cancelled) {
    cpr::Session session;
    session.SetUrl(cpr::Url{url});
    session.SetHeader(headers);
    if (params != nullptr) {
        session.SetParameters(*params);
    }
    session.SetRedirect(MakeTrackerRedirectPolicy());
    session.SetConnectTimeout(cpr::ConnectTimeout{connectMs});
    session.SetTimeout(cpr::Timeout{overallMs});
    session.SetSslOptions(MakeTrackerSslOptions());
    AbortWhenCancelled(session, cancelled);
    cpr::Response response = SendWithAnswerLimit([&session](const cpr::WriteCallback& writeCb) {
        session.SetWriteCallback(writeCb);
        return session.Get();
    });
    NetworkUsageTracker::Instance().Record(HttpTrafficKind::Tracker, NetworkUsageTracker::kEstimatedGetUploadBytes,
                                           response);
    LogTrackerHttpResult(clientName, "GET", url, response);
    DropCutOffReply(response);
    return response;
}

cpr::Response TrackerGetLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                               const std::function<bool()>& cancelled) {
    // Idempotent GET — retry on Transport / 429 / 5xx (wrapper's default IsRetryable predicate).
    // `cancelled` is forwarded so an aborting sync worker is honoured during the retry/backoff
    // window, not only between page GETs (default nullptr = no in-loop cancellation polling).
    const auto connectMs = static_cast<std::int32_t>(TrackerConnectTimeoutMs());
    const auto overallMs = static_cast<std::int32_t>(TrackerOverallTimeoutMs());
    TrackerHttpResult result = TrackerHttpRequestWithRetry(
        [&]() {
            return ClassifyTrackerResponse(
                ExecuteTrackerGet(clientName, url, headers, nullptr, connectMs, overallMs, cancelled));
        },
        TrackerHttpDefaultMaxAttempts(), cancelled);
    return std::move(result.Response);
}

cpr::Response TrackerGetLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                               const cpr::Parameters& params, const std::function<bool()>& cancelled) {
    // Idempotent GET (paged) — same retry policy as the no-params overload. `cancelled` is forwarded
    // so a paged search aborting mid-fetch is honoured during the retry/backoff window too.
    const auto connectMs = static_cast<std::int32_t>(TrackerConnectTimeoutMs());
    const auto overallMs = static_cast<std::int32_t>(TrackerOverallTimeoutMs());
    TrackerHttpResult result = TrackerHttpRequestWithRetry(
        [&]() {
            return ClassifyTrackerResponse(
                ExecuteTrackerGet(clientName, url, headers, &params, connectMs, overallMs, cancelled));
        },
        TrackerHttpDefaultMaxAttempts(), cancelled);
    return std::move(result.Response);
}

cpr::Response TrackerGetLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                               long connectTimeoutMs, long overallTimeoutMs) {
    // Single attempt — NO retry. This custom-timeout overload backs periodic reachability probes
    // (default 2s/5s budget, TrackerProbe*TimeoutMs()). Retrying would multiply the probe's worst-case
    // latency and defeat its fast-fail contract, so it stays single-shot by design. ExecuteTrackerGet
    // already applies MakeTrackerRedirectPolicy() + MakeTrackerSslOptions() (the host-pin / TLS
    // hardening develop added inline), so routing through it keeps that security hardening centralized.
    return ExecuteTrackerGet(clientName, url, headers, nullptr, static_cast<std::int32_t>(connectTimeoutMs),
                             static_cast<std::int32_t>(overallTimeoutMs), nullptr);
}

Result<nlohmann::json, TrackerError> TrackerGetJson(const char* clientName, const std::string& url,
                                                    const cpr::Header& headers, const std::string& what,
                                                    const cpr::Parameters& params,
                                                    const std::function<bool()>& cancelled) {
    using JsonResult = Result<nlohmann::json, TrackerError>;
    const cpr::Response response = TrackerGetLogged(clientName, url, headers, params, cancelled);
    if (response.status_code != 200) {
        return JsonResult::Err(ClassifyRejectedTrackerResponse(response, DescribeRejectedResponse(what, response)));
    }
    std::string parseError;
    nlohmann::json body = smatchet::json_safe::ParseBounded(response.text, parseError);
    if (!parseError.empty()) {
        return JsonResult::Err(TrackerErrorParse(what + " parse error: " + parseError));
    }
    return JsonResult::Ok(std::move(body));
}

Result<nlohmann::json, TrackerError> TrackerGetJsonOrLogError(const char* clientName, const std::string& url,
                                                              const cpr::Header& headers, const std::string& what,
                                                              const std::string& logContext,
                                                              const cpr::Parameters& params,
                                                              const std::function<bool()>& cancelled) {
    Result<nlohmann::json, TrackerError> fetched = TrackerGetJson(clientName, url, headers, what, params, cancelled);
    if (!fetched && !(cancelled && cancelled())) {
        LOG_ERROR("%s: %s %s", clientName, fetched.error().Detail.c_str(), logContext.c_str());
    }
    return fetched;
}

// One POST attempt, with the policies every tracker verb shares. `cancelled` ends a query while it
// runs; a write passes none.
static cpr::Response ExecuteTrackerPost(const char* clientName, const std::string& url, const cpr::Header& headers,
                                        const std::string& body, const std::function<bool()>& cancelled,
                                        std::int32_t connectMs, std::int32_t overallMs) {
    cpr::Session session;
    session.SetUrl(cpr::Url{url});
    session.SetHeader(headers);
    session.SetBody(cpr::Body{body});
    session.SetRedirect(MakeTrackerRedirectPolicy());
    session.SetConnectTimeout(cpr::ConnectTimeout{connectMs});
    session.SetTimeout(cpr::Timeout{overallMs});
    session.SetSslOptions(MakeTrackerSslOptions());
    AbortWhenCancelled(session, cancelled);
    cpr::Response response = SendWithAnswerLimit([&session](const cpr::WriteCallback& writeCb) {
        session.SetWriteCallback(writeCb);
        return session.Post();
    });
    NetworkUsageTracker::Instance().Record(HttpTrafficKind::Tracker, static_cast<std::uint64_t>(body.size()), response);
    LogTrackerHttpResult(clientName, "POST", url, response);
    return response;
}

cpr::Response TrackerPostQueryLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                     const std::string& body, const std::function<bool()>& cancelled) {
    const auto connectMs = static_cast<std::int32_t>(TrackerConnectTimeoutMs());
    const auto overallMs = static_cast<std::int32_t>(TrackerOverallTimeoutMs());
    TrackerHttpResult result = TrackerHttpRequestWithRetry(
        [&]() {
            cpr::Response response =
                ExecuteTrackerPost(clientName, url, headers, body, cancelled, connectMs, overallMs);
            DropCutOffReply(response);
            return ClassifyTrackerResponse(response);
        },
        TrackerHttpDefaultMaxAttempts(), cancelled,
        [&](const TrackerError& e) {
            return cancelled ? e.IsRetryable() : TrackerShouldRetryPost(e.Kind, e.RequestNotSent);
        });
    return std::move(result.Response);
}

cpr::Response TrackerPostQueryLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                     const std::string& body, long connectTimeoutMs, long overallTimeoutMs) {
    cpr::Response response =
        ExecuteTrackerPost(clientName, url, headers, body, nullptr, static_cast<std::int32_t>(connectTimeoutMs),
                           static_cast<std::int32_t>(overallTimeoutMs));
    DropCutOffReply(response);
    return response;
}

cpr::Response TrackerPostLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                const std::string& body, const std::function<bool()>& cancelled) {
    // POST is non-idempotent: a request the tracker applied must never be sent twice (a duplicate
    // issue / comment). A 429 / 5xx is returned to the caller untouched, and a transport failure is
    // retried only when the request provably never left this machine (DNS / proxy / connect failure,
    // TrackerError::RequestNotSent) — never after a timeout or a lost response (finding DR16).
    const auto connectMs = static_cast<std::int32_t>(TrackerConnectTimeoutMs());
    const auto overallMs = static_cast<std::int32_t>(TrackerOverallTimeoutMs());
    TrackerHttpResult result = TrackerHttpRequestWithRetry(
        [&]() {
            return ClassifyTrackerResponse(
                ExecuteTrackerPost(clientName, url, headers, body, nullptr, connectMs, overallMs));
        },
        TrackerHttpDefaultMaxAttempts(), cancelled,
        [](const TrackerError& e) { return TrackerShouldRetryPost(e.Kind, e.RequestNotSent); });
    return std::move(result.Response);
}

cpr::Response TrackerPutLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                               const std::string& body, const std::function<bool()>& cancelled) {
    // PUT is idempotent — safe to retry on Transport / 429 / 5xx.
    const auto connectMs = static_cast<std::int32_t>(TrackerConnectTimeoutMs());
    const auto overallMs = static_cast<std::int32_t>(TrackerOverallTimeoutMs());
    TrackerHttpResult result = TrackerHttpRequestWithRetry(
        [&]() {
            cpr::Redirect redirect = MakeTrackerRedirectPolicy();
            const cpr::Response response = SendWithAnswerLimit([&](const cpr::WriteCallback& writeCb) {
                return cpr::Put(cpr::Url{url}, headers, cpr::Body{body}, redirect, cpr::ConnectTimeout{connectMs},
                                cpr::Timeout{overallMs}, MakeTrackerSslOptions(), writeCb);
            });
            NetworkUsageTracker::Instance().Record(HttpTrafficKind::Tracker, static_cast<std::uint64_t>(body.size()),
                                                   response);
            LogTrackerHttpResult(clientName, "PUT", url, response);
            return ClassifyTrackerResponse(response);
        },
        TrackerHttpDefaultMaxAttempts(), cancelled, TrackerShouldRetryIdempotentWrite);
    return std::move(result.Response);
}

// IsTrackerTransportErrorText (formerly here, then TrackerHttpPure.cpp) was deleted in N12
// slice 3 — transport-ness travels as the structured TrackerError kind.

cpr::Response TrackerDeleteLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                  const std::function<bool()>& cancelled) {
    return TrackerDeleteWithBodyLogged(clientName, url, headers, std::string(), cancelled);
}

cpr::Response TrackerDeleteWithBodyLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                          const std::string& body, const std::function<bool()>& cancelled) {
    // DELETE on tracker resources is idempotent (deleting an already-deleted element
    // re-reports the same terminal state) — safe to retry like PUT/PATCH.
    const auto connectMs = static_cast<std::int32_t>(TrackerConnectTimeoutMs());
    const auto overallMs = static_cast<std::int32_t>(TrackerOverallTimeoutMs());
    TrackerHttpResult result = TrackerHttpRequestWithRetry(
        [&]() {
            cpr::Redirect redirect = MakeTrackerRedirectPolicy();
            const cpr::Response response = SendWithAnswerLimit([&](const cpr::WriteCallback& writeCb) {
                if (!body.empty()) {
                    return cpr::Delete(cpr::Url{url}, headers, cpr::Body{body}, redirect,
                                       cpr::ConnectTimeout{connectMs}, cpr::Timeout{overallMs}, MakeTrackerSslOptions(),
                                       writeCb);
                }
                return cpr::Delete(cpr::Url{url}, headers, redirect, cpr::ConnectTimeout{connectMs},
                                   cpr::Timeout{overallMs}, MakeTrackerSslOptions(), writeCb);
            });
            NetworkUsageTracker::Instance().Record(HttpTrafficKind::Tracker,
                                                   NetworkUsageTracker::kEstimatedGetUploadBytes, response);
            LogTrackerHttpResult(clientName, "DELETE", url, response);
            return ClassifyTrackerResponse(response);
        },
        TrackerHttpDefaultMaxAttempts(), cancelled, TrackerShouldRetryIdempotentWrite);
    return std::move(result.Response);
}

cpr::Response TrackerPatchLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                 const std::string& body, const std::function<bool()>& cancelled) {
    // PATCH on tracker fields is idempotent (set-to-value, not delta) — safe to retry like PUT.
    const auto connectMs = static_cast<std::int32_t>(TrackerConnectTimeoutMs());
    const auto overallMs = static_cast<std::int32_t>(TrackerOverallTimeoutMs());
    TrackerHttpResult result = TrackerHttpRequestWithRetry(
        [&]() {
            cpr::Redirect redirect = MakeTrackerRedirectPolicy();
            const cpr::Response response = SendWithAnswerLimit([&](const cpr::WriteCallback& writeCb) {
                return cpr::Patch(cpr::Url{url}, headers, cpr::Body{body}, redirect, cpr::ConnectTimeout{connectMs},
                                  cpr::Timeout{overallMs}, MakeTrackerSslOptions(), writeCb);
            });
            NetworkUsageTracker::Instance().Record(HttpTrafficKind::Tracker, static_cast<std::uint64_t>(body.size()),
                                                   response);
            LogTrackerHttpResult(clientName, "PATCH", url, response);
            return ClassifyTrackerResponse(response);
        },
        TrackerHttpDefaultMaxAttempts(), cancelled, TrackerShouldRetryIdempotentWrite);
    return std::move(result.Response);
}

namespace {

constexpr int kMaxDownloadRedirects = 10;

/// Forgets every cookie `session` holds. Cookies ignore the port, so curl would hand the tracker's session cookie to
/// another service on the same host. False when curl did not do it.
bool ClearCookies(cpr::Session& session) {
    const std::shared_ptr<cpr::CurlHolder> curl = session.GetCurlHolder();
    return curl && curl_easy_setopt(curl->handle, CURLOPT_COOKIELIST, "ALL") == CURLE_OK;
}

/// Where the finished request of `session` redirects to, resolved to an absolute URL by curl; empty when it does not.
std::string RedirectTarget(cpr::Session& session) {
    char* target = nullptr; // owned by the curl handle
    const std::shared_ptr<cpr::CurlHolder> curl = session.GetCurlHolder();
    if (!curl || curl_easy_getinfo(curl->handle, CURLINFO_REDIRECT_URL, &target) != CURLE_OK || target == nullptr) {
        return std::string();
    }
    std::string resolved(target);
    // curl leaves a raw space in an absolute Location as it is, but refuses to request one.
    const std::size_t schemeEnd = resolved.find("://");
    std::size_t space = schemeEnd == std::string::npos ? schemeEnd : resolved.find_first_of("/?#", schemeEnd + 3);
    while (space != std::string::npos && (space = resolved.find(' ', space)) != std::string::npos) {
        resolved.replace(space, 1, "%20");
    }
    return resolved;
}

} // namespace

TrackerDownloadResult TrackerDownloadLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                            std::size_t maxBytes, long overallTimeoutMs) {
    using smatchet::url_authority::RedirectStep;
    const auto connectMs = static_cast<std::int32_t>(TrackerConnectTimeoutMs());
    const auto start = std::chrono::steady_clock::now();
    const std::chrono::milliseconds overall(overallTimeoutMs);
    std::string currentUrl = url;
    cpr::Header currentHeaders = headers;
    // One session for the chain, so a cookie set by a redirect reaches the next step on that origin and the connection
    // is reused.
    cpr::Session session;
    // curl never follows by itself: it compares only the host name before it forwards the Authorization header, so a
    // redirect to plain http or to another port of that host would receive the credentials.
    for (int redirects = 0;; ++redirects) {
        CappedBodyAccumulator body(maxBytes);
        session.SetUrl(cpr::Url{currentUrl});
        session.SetHeader(currentHeaders);
        session.SetRedirect(MakeTrackerRedirectPolicy());
        session.SetWriteCallback(
            cpr::WriteCallback{[&body](const std::string& data, intptr_t) { return body.Append(data); }});
        session.SetConnectTimeout(cpr::ConnectTimeout{connectMs});
        // One time budget for the whole chain. A timeout of 0 means "none" to curl, so a spent budget becomes 1 ms.
        std::chrono::milliseconds timeout = overall;
        if (redirects > 0 && overall.count() > 0) {
            const auto spent =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
            timeout = (std::max)(overall - spent, std::chrono::milliseconds(1));
        }
        session.SetTimeout(cpr::Timeout{timeout});
        session.SetSslOptions(MakeTrackerSslOptions());
        const cpr::Response response = session.Get();
        NetworkUsageTracker::Instance().Record(HttpTrafficKind::Tracker, NetworkUsageTracker::kEstimatedGetUploadBytes,
                                               response, static_cast<std::uint64_t>(body.Body().size()));
        LogTrackerHttpResult(clientName, "GET", currentUrl, response);

        const std::string target = RedirectTarget(session);
        if (!target.empty() && !body.Exceeded() && redirects < kMaxDownloadRedirects) {
            // The header as received is judged too: curl hands over a target it has already tidied.
            const RedirectStep step = smatchet::url_authority::AnyLocationHeaderIsAmbiguous(response.raw_header)
                                          ? RedirectStep::Refuse
                                          : smatchet::url_authority::DecideRedirect(currentUrl, target);
            const bool mayFollow = step == RedirectStep::KeepCredentials ||
                                   (step == RedirectStep::DropCredentials && ClearCookies(session));
            if (mayFollow) {
                if (step == RedirectStep::DropCredentials) {
                    currentHeaders.erase("Authorization"); // for the rest of the chain, even if it comes back
                }
                currentUrl = target;
                continue;
            }
            // The origin only: it is empty when the target carries a user name, which does not belong in the log.
            const std::string origin = smatchet::url_authority::OriginOf(target);
            LOG_WARN("%s: refused a download redirect to %s", clientName,
                     origin.empty() ? "an unsupported address" : origin.c_str());
        }

        TrackerDownloadResult out;
        out.Http = ClassifyTrackerResponse(response);
        out.SizeExceeded = body.Exceeded();
        if (!out.SizeExceeded) {
            out.Body = body.TakeBody();
        }
        return out;
    }
}

namespace {

/// Room for the multipart boundary and part headers around the file bytes.
constexpr std::uint64_t kMultipartOverheadBytes = 64u * 1024u;

bool PathNeedsByteBuffer(const std::string& absolutePath) {
#if defined(_WIN32)
    for (const char c : absolutePath) {
        if (static_cast<unsigned char>(c) >= 0x80) {
            return true;
        }
    }
#else
    (void)absolutePath;
#endif
    return false;
}

/// Reads the file into `out`, at most `maxBytes`; false with `outError` when it cannot be read or is larger.
bool ReadFileBounded(const std::string& absolutePath, std::uint64_t maxBytes, std::vector<unsigned char>& out,
                     std::string& outError) {
    ghc::filesystem::ifstream in(ghc::filesystem::u8path(absolutePath), std::ios::binary | std::ios::ate);
    if (!in) {
        outError = "The file could not be read.";
        return false;
    }
    const std::streamoff size = static_cast<std::streamoff>(in.tellg());
    if (size < 0) {
        outError = "The file could not be read.";
        return false;
    }
    if (static_cast<std::uint64_t>(size) > maxBytes ||
        static_cast<std::uint64_t>(size) >= static_cast<std::uint64_t>(LONG_MAX)) {
        outError = "The file is larger than the upload limit.";
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    in.seekg(0, std::ios::beg);
    if (size > 0) {
        in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
        if (static_cast<std::streamoff>(in.gcount()) != size) {
            outError = "The file could not be read.";
            return false;
        }
    }
    return true;
}

} // namespace

/* PILLAR2_WORKER_ONLY */ // est-latency: one upload; up to attachment_upload_timeout_ms (default 300 s)
TrackerMultipartUpload TrackerPostMultipartFileLogged(const char* clientName, const std::string& url,
                                                      const cpr::Header& headers, const std::string& partName,
                                                      const std::string& absolutePath, std::uint64_t maxFileBytes,
                                                      std::int32_t overallTimeoutMs,
                                                      const std::shared_ptr<std::atomic<bool>>& cancel) {
    TrackerMultipartUpload out;
    if (cancel && cancel->load()) {
        out.Response.status_code = 0;
        out.Response.error = cpr::Error(CURLE_ABORTED_BY_CALLBACK, std::string("Cancelled before the upload."));
        return out;
    }
    const std::string uploadName =
        smatchet::attachments::SanitizeFileName(ghc::filesystem::u8path(absolutePath).filename().u8string());
    const auto connectMs = static_cast<std::int32_t>(TrackerConnectTimeoutMs());
    std::vector<unsigned char> bytes;
    const bool buffered = PathNeedsByteBuffer(absolutePath);
    if (buffered && !ReadFileBounded(absolutePath, maxFileBytes, bytes, out.LocalError)) {
        out.NotSent = true;
        return out;
    }
    const std::uint64_t streamCap = maxFileBytes + kMultipartOverheadBytes;
    const std::shared_ptr<std::atomic<bool>> overCap = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<std::atomic<bool>> cancelTok = cancel;
    cpr::ProgressCallback progress{[cancelTok, overCap, streamCap](cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t,
                                                                   cpr::cpr_off_t uploadNow, intptr_t) {
        if (uploadNow > 0 && static_cast<std::uint64_t>(uploadNow) > streamCap) {
            overCap->store(true);
            return false;
        }
        return !(cancelTok && cancelTok->load());
    }};
    std::uint64_t approxBytes = static_cast<std::uint64_t>(bytes.size());
    if (!buffered) {
        std::error_code ec;
        const auto size = ghc::filesystem::file_size(ghc::filesystem::u8path(absolutePath), ec);
        approxBytes = ec ? 0 : static_cast<std::uint64_t>(size);
    }
    // cpr::Buffer takes the address of *begin, so an empty file is passed as an empty range over a live byte.
    // That byte must be NUL: libcurl reads a zero-length buffer part up to its first NUL.
    static const unsigned char kNoBytes[1] = {0};
    const unsigned char* first = bytes.empty() ? kNoBytes : bytes.data();
    cpr::Multipart multipart =
        buffered
            ? cpr::Multipart{cpr::Part(partName, cpr::Buffer(first, first + bytes.size(), std::string(uploadName)))}
            : cpr::Multipart{cpr::Part(partName, uploadName, cpr::File{absolutePath})};
    out.Response = SendWithAnswerLimit([&](const cpr::WriteCallback& writeCb) {
        return cpr::Post(cpr::Url{url}, headers, multipart, MakeTrackerRedirectPolicy(), cpr::ConnectTimeout{connectMs},
                         cpr::Timeout{overallTimeoutMs}, MakeTrackerSslOptions(), progress, writeCb);
    });
    out.OverCap = overCap->load();
    NetworkUsageTracker::Instance().Record(HttpTrafficKind::Tracker, approxBytes, out.Response);
    LogTrackerHttpResult(clientName, "POST", url, out.Response);
    return out;
}

TrackerError ClassifyMultipartUploadFailure(const TrackerMultipartUpload& upload, bool cancelRequested,
                                            const std::string& detail) {
    if (upload.NotSent) {
        TrackerError e = TrackerErrorInvalidRequest(upload.LocalError.empty() ? detail : upload.LocalError);
        e.RequestNotSent = true;
        return e;
    }
    // The body may have been delivered before the progress callback could abort, so a grown file is not final.
    if (upload.OverCap) {
        return TrackerErrorTransport("The file grew past the upload limit while it was being sent.");
    }
    const cpr::Response& response = upload.Response;
    // No final status: libcurl leaves 100 in status_code when a body over 1 MiB fails after 100-continue.
    if (response.status_code < 200) {
        if (cancelRequested && response.uploaded_bytes <= 0) {
            return TrackerErrorCancelled("Upload cancelled before it started.");
        }
        if (response.uploaded_bytes > 0 || response.status_code > 0) {
            return TrackerErrorTransport("Upload interrupted; the file may have reached the tracker.");
        }
    }
    return ClassifyRejectedTrackerResponse(response, detail);
}
