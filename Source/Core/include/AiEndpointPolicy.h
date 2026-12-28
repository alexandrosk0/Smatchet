// AiEndpointPolicy.h — maps a TrackerConfig plus an AiProvider to the
// per-provider endpoint-validation policy consumed by
// smatchet::ai::pure::SanitizeAiEndpointUrl. The policy carries the host pin
// plus the insecure-http consent flag.
// Single source of truth so every endpoint-validation site enforces the SAME
// policy: the live request in AiAssistantController, the Preferences
// Test-connection probe, and the Preferences inline validation. Otherwise a
// host that Test-connection accepts could be rejected by the real request, or
// vice versa. This helper is NOT pure — it depends on ConfigManager and AiTypes
// — so it lives outside the cpr-free AiEndpointSanitize TU.

#ifndef SMATCHET_AI_ENDPOINT_POLICY_H
#define SMATCHET_AI_ENDPOINT_POLICY_H

#include "AiEndpointSanitize.h"
#include "AiTypes.h"

struct TrackerConfig;

namespace smatchet {
namespace ai {

// Cloud providers OpenAi, Anthropic and DeepSeek are pinned to their canonical host
// over https, and the local providers (Ollama native + OpenAI-compatible) to this
// machine, unless the user granted the custom-endpoint consent via
// cfg.AiAllowCustomEndpoint*.
pure::EndpointPolicy EndpointPolicyForProvider(const TrackerConfig& cfg, AiProvider provider);

// The base URL a provider uses when none is set. A set one that is refused is not replaced: nothing is sent.
// Empty for OpenAi and Anthropic, whose clients have their own default. DeepSeek and
// the OpenAI-compatible local server share the OpenAI client, so for them an empty URL
// would send their key and prompt to OpenAI.
std::string DefaultBaseUrlFor(AiProvider provider);

} // namespace ai
} // namespace smatchet

#endif // SMATCHET_AI_ENDPOINT_POLICY_H
