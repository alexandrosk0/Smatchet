#ifndef SMATCHET_TRACKER_HTTP_PURE_H
#define SMATCHET_TRACKER_HTTP_PURE_H

#include "SmatchetResult.h"
#include "TrackerError.h"

#include <string>

// Pure, cpr-free TLS-trust seam for the tracker HTTP layer (WS2 of
// docs/plans/mobile-mvp-completion.md, Issue #1068). The Android host shell
// resolves the CA-bundle path via JNI at boot and feeds it into Core before the first
// HTTPS request, without pulling cpr into the host TU. This header carries the path
// holder plus resolution logic with std::string only; the cpr-side attachment (the
// CURLOPT_CAINFO option) lives in TrackerHttpUtils.cpp.
// Trust model: this seam only ever adds an explicit CAINFO cafile; it never disables
// peer or host verification, and there is no knob to turn verification off. An empty
// path means no explicit CAINFO, so libcurl keeps its compile-time or system-store
// default (the desktop path, unchanged).
// Test surface: tests/Core/TrackerHttpSslPure.test.cpp.
/**
 * Redact a tracker HTTP response/error body before it is written to a log line or an
 * audit row (security synthesis #12). Tracker 4xx/5xx bodies have been observed
 * reflecting the request — a 401/403 can echo the `Authorization` header verbatim, and
 * Jira personal-access / GitHub PAT tokens surface in error payloads. Delegates the
 * token-shape stripping to the cpr-free `smatchet::ai::pure::RedactProviderErrorBody`
 * (same Bearer / api_key / Authorization / sk-/ghp_ heuristics) then caps the length —
 * never invent a new redactor. Lives in this cpr-free TU (not TrackerHttpUtils.cpp) so
 * cpr-free targets (TSan rig, ConnectivityMonitorService) can link it.
 */
std::string RedactHttpBodyForLog(const std::string& body);

/**
 * Percent-encodes everything outside RFC 3986's unreserved set (A-Z a-z 0-9 - _ . ~), with upper-case hex.
 * Inline and cpr-free so pure URL builders (JiraIssueMappingPure, linked into the TSan and fuzz rigs without
 * cpr) can encode query values; still visible to HTTP code through TrackerHttpUtils.h.
 */
inline std::string UrlEncode(const std::string& value) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size());
    for (const char ch : value) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0x0F];
        }
    }
    return out;
}

namespace TrackerHttpPure {

// Resolved SSL trust decision. When attach is false, leave libcurl's default CAINFO
// untouched; when attach is true, set CURLOPT_CAINFO to caInfoPath.
struct SslConfig {
    std::string caInfoPath;
    bool attach = false;
};

// Decide whether to attach an explicit CAINFO for a given CA-bundle path. An empty path
// yields no attachment (libcurl default, desktop); a non-empty path yields an explicit
// cafile attachment (Android). Pure: no globals, no cpr. Verification is never disabled.
SslConfig ResolveSslConfig(const std::string& caBundlePath);

// Process-global CA-bundle path holder. The host sets it ONCE at boot (before any tracker
// HTTP request); the verb helpers read it per request. Set-once-before-use is the
// contract — deliberately unsynchronized (mirrors the prior process-global CURL_CA_BUNDLE
// env approach). Empty (default) on desktop.
void SetCaBundlePath(const std::string& path);
const std::string& GetCaBundlePath();

// Is `host` a loopback/localhost literal? Case-folds and strips an optional `:port` and
// bracketed IPv6. Accepts any `127.x.x.x`, `localhost`, `::1`, `[::1]`. Pure: no DNS,
// literal-only (mirrors the MCP DNS-rebinding loopback policy).
bool IsLoopbackHost(const std::string& host);

// Cleartext-credential hardening (audit LOW: NormalizeBaseUrl accepts `http://`). A tracker
// base URL configured as cleartext `http://`, or without a scheme (libcurl then assumes `http://`),
// sends the credentials in the clear. Decision: such a base whose host is NON-loopback must be
// upgraded to `https://` (returns true). A loopback one (local dev / a loopback dev config), any
// `https://` and an empty base are left untouched (returns false). Pure: no I/O.
bool ShouldUpgradeCleartextBase(const std::string& rawBase);

// The base a credentialed request is sent to: `rawBase` with a cleartext `http://` scheme replaced
// by `https://`, or `https://` put in front of a base without a scheme, when ShouldUpgradeCleartextBase says so,
// otherwise `rawBase` unchanged. Every tracker client (Jira, GitHub, Linear, Plane) passes its configured base through
// this, so no token or password travels unencrypted to a host that is not this machine. Pure: no I/O.
std::string UpgradeCleartextBase(const std::string& rawBase);

// Parse an HTTP `Retry-After` header value in its delta-seconds form ("120") into
// seconds. Returns -1 for anything else — the HTTP-date form, negatives, garbage, or
// digit runs too long to be a real throttle window (the trackers we talk to — GitHub
// secondary rate limits, Jira 429s — all emit delta-seconds). Pure: no clock, no cpr.
long ParseRetryAfterSeconds(const std::string& value);

// Retry delay for `attempt` (1-based): exponential backoff `baseMs * 2^(attempt-1)`
// capped at `expCapMs`, raised to the server-requested `Retry-After` when one was
// parsed (`retryAfterSec` >= 0) — itself capped at `honorCapMs` so a hostile or
// misconfigured server can never pin a worker thread for minutes. `retryAfterSec` < 0
// means "no header" and yields the plain backoff. Pure math; the caller polls its
// cancel token while sleeping, so a longer honored delay stays shutdown-safe.
long ComputeTrackerRetryDelayMs(int attempt, long baseMs, long expCapMs, long retryAfterSec, long honorCapMs);

// ProbeIssueExists verdict from the status of a GET on the issue: 200 = it exists, 404 = it was deleted.
// Anything else is inconclusive and returned as an error, which the reconcile treats non-destructively (it keeps the
// cache row): another 2xx is Unknown, since TrackerErrorFromHttpStatus would read it as Ok, and every other status
// keeps its classified kind. Shared by every client.
Result<bool, TrackerError> ClassifyIssueExistsProbe(long statusCode);

// GitHub's issue probe. GitHub answers 410 Gone both for an issue deleted from a readable repository and for every
// issue of a repository whose Issues are disabled, so a 410 reads as "deleted" only when the body says the issue was
// deleted; any other 410 is an inconclusive InvalidRequest (it must not purge the repository's cached issues).
// Every other status goes through ClassifyIssueExistsProbe.
Result<bool, TrackerError> ClassifyGitHubIssueExistsProbe(long statusCode, const std::string& body);

} // namespace TrackerHttpPure

// Transport classification travels as the structured TrackerError kind assigned at each backend's
// own error site; callers use IsRetryable() rather than re-deriving transport-ness from flattened
// error text. There is deliberately no text-based transport classifier here.

#endif
