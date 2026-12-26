#pragma once

#if defined(SMATCHET_WITH_AI)

#include "AiEndpointPolicy.h"
#include "AiEndpointSanitize.h"
#include "AiRequestBuilder.h"
#include "AiTypes.h"
#include "ConfigManager.h"

#include <string>

/**
 * Pure pre-network half of the Test-connection probe (AiPrefsTestConnection.cpp is the shell
 * that runs the actual reachability + 1-token chat handshake on a background task). Everything
 * that decides WHAT the probe sends lives here: which credential slot / base URL / model each
 * provider reads, the local-provider default-URL fallback, and the client-config assembly with
 * its header-smuggling key strip + endpoint-sanitiser gate. Credential routing bugs of the
 * CPP_CODE_AUDIT.md #2 class (wrong slot picked per provider) are pinned by tests here.
 *
 * Owner: AiPrefsTestConnection (preferences Test-connection probe) — pure helpers live here.
 * Test surface: tests/Core/AiPrefsTestConnectionPure.test.cpp.
 */
namespace AiPrefsTestConnectionPure {

/// Provider-aware ApiKey / BaseUrl / ModelId pick — mirrors `BuildClientConfig`
/// + `ResolveChatModel` in `AiRequestBuilder.cpp`.
struct ProbeTarget {
    std::string ApiKey;
    std::string BaseUrl;
    std::string ModelId;
};

ProbeTarget ResolveProbeTarget(const TrackerConfig& cfg, AiProvider provider);

/// The chat's own defaults, so the test and the chat agree on where a blank address goes.
using smatchet::ai::DefaultBaseUrlFor;

/// Build the probe's AiClientConfig from the resolved key + base URL. Strips
/// header-smuggling control characters from the key, then runs the base URL through
/// the endpoint check the chat uses; a refused one sets EndpointError, so nothing is sent.
AiClientConfig BuildProbeClientConfig(const std::string& apiKey, const std::string& baseUrl,
                                      const smatchet::ai::pure::EndpointPolicy& policy);

/// The complete pre-network probe decision: resolved client config + model, plus the
/// default base URL that was substituted for an empty configured slot (recorded so the
/// success callback can persist it back into cfg; empty when no defaulting happened).
/// With `ClientCfg.EndpointError` set nothing is sent: testing the default address instead
/// would report on a server the user did not name.
struct ProbePlan {
    AiClientConfig ClientCfg;
    std::string ModelId;
    std::string ReasoningEffort; // as the chat sends it, so a model that rejects it fails the test too
    std::string DefaultedBaseUrl;
};

ProbePlan PlanProbe(const TrackerConfig& cfg, AiProvider provider, const smatchet::ai::pure::EndpointPolicy& policy);

} // namespace AiPrefsTestConnectionPure

#endif // SMATCHET_WITH_AI
