// AiErrorRedact.h — sanitise AI-provider HTTP error bodies before they reach
// user-visible error surfaces (AiStreamError::Message, log lines).
// Provider 401/403 bodies have been observed echoing the Authorization header
// verbatim, the request body, and org / project identifiers. Defense-in-depth
// against that class of leak.
// Lives in a sibling TU (AiErrorRedact.cpp) — no cpr / cpp-httplib / SQLite
// includes — so the doctest rig can link it without dragging the HTTP layer.
// Instance of the pure-helper TU split (author-plan-doc skill § Pre-seal probes,
// docs/plans/active/_plan-template.md § Files to modify).

#ifndef SMATCHET_AI_ERROR_REDACT_H
#define SMATCHET_AI_ERROR_REDACT_H

#include <cstddef>
#include <string>

namespace smatchet {
namespace ai {
namespace pure {

// Maximum chars of provider error body surfaced to the user via AiStreamError
// after sanitisation. Provider 4xx bodies routinely echo the request body or
// org / project identifiers; the user only needs the human-readable message.
constexpr std::size_t kMaxProviderErrorBodyChars = 240;

// Bytes of a body the redactor looks at. A longer body is first cut at its last
// separator before this length, so the work is bounded and no half of a secret
// is left at the cut.
constexpr std::size_t kMaxRedactInputBytes = 4096;

// Redirect policy for every AI-provider cpr request that carries a provider key
// (OpenAI/Whisper Bearer, Anthropic x-api-key): never follow redirects, so a
// cross-host 30x can't forward the key (a caller-set RAW header that curl's
// CURLOPT_UNRESTRICTED_AUTH=0 default does NOT strip) to an attacker/MITM host
// — security synthesis #11. Mirrors tracker MakeTrackerRedirectPolicy(); the AI
// REST/SSE verbs respond directly with 2xx/4xx and never depend on a 30x. A pure
// bool (no cpr type) so the cpr-free doctest rig can pin it; each client builds
// cpr::Redirect{kAiFollowRedirects, false}.
constexpr bool kAiFollowRedirects = false;

// Strip secrets / identifiers from a provider error body before it is surfaced
// to UI OR written to a log line. Also the redactor for parse-error text
// (e.what()), which nlohmann embeds the offending input window into — issue #1286.
// Heuristics covered:
//   * Bearer <token> / Basic <b64>  -> scheme preserved, credential [REDACTED]
//   * "api_key" / "apiKey" / "Authorization" / "x-api-key" / ... JSON field values
//   * raw "x-api-key: <key>" / "api-key: <key>" header lines (any prefix)
//   * sk-... / sk_... / org-... / proj_... / asst_... / gh*_ id prefixes
//     (matched case-insensitively, so an upper-cased reflection still redacts)
// Length-capped to kMaxProviderErrorBodyChars after sanitisation (a "…" suffix
// indicates truncation).
//
// `secret`, when given, is the key that was sent: every copy of it is removed as
// well, whatever its shape and wherever the server quotes it.
std::string RedactProviderErrorBody(const std::string& body, const std::string& secret = std::string());

} // namespace pure
} // namespace ai
} // namespace smatchet

#endif // SMATCHET_AI_ERROR_REDACT_H
