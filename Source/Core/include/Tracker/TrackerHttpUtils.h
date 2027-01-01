#pragma once

#include "ConfigManager.h"
#include "TunableLimits.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h"
#include "SmatchetResult.h"
#include "TrackerError.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

// TrackerConnectTimeoutMs() / TrackerOverallTimeoutMs() / TrackerProbe*TimeoutMs() live in
// TrackerHttpClient.h (included above) beside the retry accessors.

// UrlEncode lives in TrackerHttpPure.h (cpr-free, inline) so pure URL builders can use it.
std::string NormalizeBaseUrl(const std::string& domain);
// RedactHttpBodyForLog moved to TrackerHttpPure.h (cpr-free) so cpr-free targets
// (TSan rig, ConnectivityMonitorService) can link it — still visible via the include above.
bool EnsureTrackerAuthConfig(const TrackerConfig& cfg, std::string& outError);
cpr::Header BuildTrackerHeaders(const TrackerConfig& cfg, bool includeJsonContentType = false);
std::string BuildTrackerBasicAuthHeader(const TrackerConfig& cfg);
/**
 * Redirect policy for every tracker request (security H4 / E2): redirect-following DISABLED
 * so a cross-host 30x can never forward the caller-set raw Basic/Bearer `Authorization`
 * header to an attacker/MITM host (curl's UNRESTRICTED_AUTH default only governs USERPWD,
 * not raw headers). Use this for any direct cpr verb that carries tracker auth and is not
 * already routed through the Tracker*Logged helpers (e.g. multipart attachment upload).
 */
cpr::Redirect MakeTrackerRedirectPolicy();
/**
 * TLS trust options for every tracker request (WS2 / Issue #1068): reads the process-global
 * CA-bundle path (set by the host at boot via TrackerHttpPure::SetCaBundlePath — empty on
 * desktop) and turns it into cpr SSL options. Empty path -> default-constructed SslOptions
 * (peer/host verification stays ON; libcurl uses its system store — desktop behaviour). Non-empty
 * -> an explicit CURLOPT_CAINFO cafile (the Android private-dir cacert.pem). Never disables
 * verification. Use this alongside MakeTrackerRedirectPolicy for any direct cpr verb not routed
 * through the Tracker*Logged helpers (e.g. multipart attachment upload) so those calls get the
 * same trust anchor as the rest of the tracker traffic.
 */
cpr::SslOptions MakeTrackerSslOptions();
// `cancelled` (optional): polled by the retry wrapper before each attempt and during each backoff, and by the
// transfer itself (about once a second while the server is silent), so a worker that is told to stop does not wait
// for the request's timeout. It runs on the calling thread and must be cheap. A cancelled request returns no
// 200: status 0, or the last refusal when the cancel came during a backoff.
cpr::Response TrackerGetLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                               const std::function<bool()>& cancelled = nullptr);
cpr::Response TrackerGetLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                               const cpr::Parameters& params, const std::function<bool()>& cancelled = nullptr);
cpr::Response TrackerGetLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                               long connectTimeoutMs, long overallTimeoutMs);
/// One GET whose 200 body the caller needs as JSON. Every failure exit is classified and its Detail names
/// `what`: a status other than 200 is "<what> failed: HTTP <status>" (ClassifyRejectedTrackerResponse, so a
/// 2xx-other is never Ok and an unreachable host is Transport), a body that does not parse within the
/// bounded-JSON limits is "<what> parse error: <reason>" (Parse). Logs only the request itself: the caller logs the
/// error at the level the failure deserves (a failed optional enrichment is a warning, a failed read is an error).
Result<nlohmann::json, TrackerError> TrackerGetJson(const char* clientName, const std::string& url,
                                                    const cpr::Header& headers, const std::string& what,
                                                    const cpr::Parameters& params = cpr::Parameters(),
                                                    const std::function<bool()>& cancelled = nullptr);
/// TrackerGetJson that also logs a failure as an error, as "<clientName>: <detail> <logContext>". For a read whose
/// failure the caller returns as it is. `logContext` ("account=...") is the caller's to truncate or redact.
Result<nlohmann::json, TrackerError> TrackerGetJsonOrLogError(const char* clientName, const std::string& url,
                                                              const cpr::Header& headers, const std::string& what,
                                                              const std::string& logContext,
                                                              const cpr::Parameters& params = cpr::Parameters(),
                                                              const std::function<bool()>& cancelled = nullptr);
// PUT/PATCH/POST mutation helpers: `cancelled` (optional) is forwarded to the retry wrapper exactly
// like the GET overloads above, so an in-flight tracker mutation aborts promptly when an automation
// worker is asked to shut down (#1529 cancel plumbing extended to the mutation path). When null,
// behaves exactly as before (no cancellation polling inside the retry loop).
cpr::Response TrackerPostLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                const std::string& body, const std::function<bool()>& cancelled = nullptr);
/// A POST that only reads (a GraphQL query): a reply cut off inside its body comes back as a lost connection (status 0,
/// no text), never as a 200 with half a document. With `cancelled` it is retried and can be stopped on the way like a
/// GET; without, like any POST, only when it never left this machine, so that closing the app does not wait for more
/// attempts. A mutation may use it only when it sets a state, so that a second send changes nothing.
cpr::Response TrackerPostQueryLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                     const std::string& body, const std::function<bool()>& cancelled = nullptr);
/// The same as a quick check: one attempt within its own time limits, like the GET overload that takes them.
cpr::Response TrackerPostQueryLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                     const std::string& body, long connectTimeoutMs, long overallTimeoutMs);
cpr::Response TrackerPutLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                               const std::string& body, const std::function<bool()>& cancelled = nullptr);
cpr::Response TrackerPatchLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                 const std::string& body, const std::function<bool()>& cancelled = nullptr);
cpr::Response TrackerDeleteLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                  const std::function<bool()>& cancelled = nullptr);
/// TrackerDeleteLogged for an endpoint that wants a body (GitHub's Contents API: the file's sha). Empty: none is sent.
cpr::Response TrackerDeleteWithBodyLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                          const std::string& body, const std::function<bool()>& cancelled = nullptr);
void LogTrackerHttpResult(const char* clientName, const char* method, const std::string& url,
                          const cpr::Response& response);

/// The outcome of TrackerDownloadLogged. `Http.Response.text` stays empty: the body is in `Body`.
struct TrackerDownloadResult {
    TrackerHttpResult Http; ///< classified like every tracker call (an unreachable host is Transport)
    std::string Body;
    bool SizeExceeded = false; ///< the transfer was aborted at the cap; `Body` is empty
};

/// One GET for a file download (an attachment). A single attempt, so a large body is never fetched
/// twice. Redirects are followed (a tracker serves attachment bytes from its media host), but only the
/// original scheme, host and port receive the `Authorization` header, and a redirect from https to http
/// is not followed: it comes back as its 3xx status. The caller checks the host it landed on
/// (`Http.Response.url`) before using the body. The body is capped at `maxBytes`
/// (the transfer aborts past it). The tracker TLS options, the traffic count and the request log apply
/// as for every other tracker request.
TrackerDownloadResult TrackerDownloadLogged(const char* clientName, const std::string& url, const cpr::Header& headers,
                                            std::size_t maxBytes, long overallTimeoutMs);

/// The outcome of TrackerPostMultipartFileLogged.
struct TrackerMultipartUpload {
    cpr::Response Response;
    /// The file could not be read before the send (or is over the cap at the open): nothing left this machine.
    bool NotSent = false;
    std::string LocalError; ///< why, when NotSent
    /// More than `maxFileBytes` (plus multipart overhead) was streamed: the file grew after its size check, and
    /// the transfer was aborted (the body may still have reached the tracker).
    bool OverCap = false;
};

/// One multipart POST that uploads the file at `absolutePath` as the part `partName`, named by the file's
/// sanitized base name (never the full local path). A single attempt: an attachment POST is not idempotent.
/// The tracker redirect policy and TLS options apply, the traffic is counted and the request is logged.
/// When `cancel` is set the transfer aborts through cpr's progress callback, so shutdown does not wait out
/// `overallTimeoutMs`; the reply then has status 0, and `uploaded_bytes` tells whether any byte had been sent.
/// The bytes streamed are capped at `maxFileBytes` too, so a file that grows after the caller checked its size
/// is never sent past the cap. A path libcurl cannot open by name (non-ASCII on Windows, where the bundled curl
/// opens files with the ANSI code page) is read into memory first, bounded by the same cap. Worker thread only.
TrackerMultipartUpload TrackerPostMultipartFileLogged(const char* clientName, const std::string& url,
                                                      const cpr::Header& headers, const std::string& partName,
                                                      const std::string& absolutePath, std::uint64_t maxFileBytes,
                                                      std::int32_t overallTimeoutMs,
                                                      const std::shared_ptr<std::atomic<bool>>& cancel);

/// Classify an upload that did not get a 2xx so that a file which may have reached the tracker is never called
/// "not applied" (plan input-ux-w3-attachments-drop-paste, contract 2): a local read failure is InvalidRequest
/// with RequestNotSent; an over-cap abort is Transport; with no final status a cancel is Cancelled only when no
/// byte was sent and anything that may have reached the tracker is Transport; anything else is
/// ClassifyRejectedTrackerResponse with `detail`.
TrackerError ClassifyMultipartUploadFailure(const TrackerMultipartUpload& upload, bool cancelRequested,
                                            const std::string& detail);

// Transport classification travels as the structured TrackerError kind; there is deliberately no
// text-based transport classifier declared here.
