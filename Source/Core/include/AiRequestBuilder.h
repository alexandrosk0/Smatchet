// AiRequestBuilder.h — single production seam for provider -> AiClientConfig
// resolution: per-provider API-key selection through the header sanitizer plus the
// endpoint sanitize-with-consent gate. Consumed by the live AiAssistantController
// turn path AND the debug ai.* CLI commands (ai.dump-request / ai.probe /
// ai.send-once), so the debug dump shows the production wire config instead of
// drifting behind a clone (AGENTIC_INFRA_AUDIT.md finding B4 / proposal P4).

#ifndef SMATCHET_AI_REQUEST_BUILDER_H
#define SMATCHET_AI_REQUEST_BUILDER_H

#include "AiEndpointSanitize.h"
#include "AiTypes.h"

#include <string>

struct TrackerConfig;

namespace smatchet {
namespace ai {

/// Strip CR/LF/NUL from a header-bound value (API keys). libcurl usually rejects
/// them already; defense-in-depth so a user-typed `cfg.Ai*ApiKey` never carries
/// header-smuggling control characters into an outbound request.
std::string SanitizeHeaderValue(const std::string& value);

/// The address to use when none is configured, or empty for OpenAI and Anthropic, whose clients have their own. The
/// OpenAI-compatible local provider and DeepSeek share OpenAI's client, so without an address of their own their
/// prompts would go to OpenAI.
std::string DefaultBaseUrlFor(AiProvider provider);

/// Checks `raw` against `policy` and stores it in `out.BaseUrl`. A refused address leaves BaseUrl empty and says why
/// in `out.EndpointError`, which keeps every client from sending (GitHub Issue #3082). `caller` names the log line.
void SetEndpoint(AiClientConfig& out, const std::string& raw, const pure::EndpointPolicy& policy, const char* caller);

/// The model a chat turn, the connection test and the ai.* commands send: `modelOverride` when set, else the one
/// configured for `provider`. Both local providers use AiModelOllama, the setting their Model field edits: the OpenAI
/// setting defaults to a cloud model no local server has.
std::string ResolveChatModel(const TrackerConfig& cfg, AiProvider provider,
                             const std::string& modelOverride = std::string());

/// Resolve the production `AiClientConfig` for `provider` from `cfg`: per-provider
/// key selection through `SanitizeHeaderValue`, the base-URL fallback chains, and
/// the `EndpointPolicyForProvider` sanitize-with-consent gate through SetEndpoint.
/// Applies the 10-minute streaming TotalTimeoutMs; probe-style callers override the
/// timeouts afterwards.
AiClientConfig BuildClientConfig(const TrackerConfig& cfg, AiProvider provider);

} // namespace ai
} // namespace smatchet

#endif // SMATCHET_AI_REQUEST_BUILDER_H
