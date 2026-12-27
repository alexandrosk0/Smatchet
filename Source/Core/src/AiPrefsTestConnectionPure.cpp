#if defined(SMATCHET_WITH_AI)

#include "AiPrefsTestConnectionPure.h"

#include "AiRequestBuilder.h"

namespace AiPrefsTestConnectionPure {

ProbeTarget ResolveProbeTarget(const TrackerConfig& cfg, AiProvider provider) {
    ProbeTarget t;
    t.ModelId = smatchet::ai::ResolveChatModel(cfg, provider);
    switch (provider) {
    case AiProvider::Anthropic:
        t.ApiKey = cfg.AiAnthropicApiKey;
        t.BaseUrl = cfg.AiBaseUrl;
        break;
    case AiProvider::OllamaNative:
        t.ApiKey.clear();
        t.BaseUrl = cfg.AiOllamaBaseUrl;
        break;
    case AiProvider::OllamaOpenAiCompat:
        t.ApiKey = cfg.AiApiKey;
        t.BaseUrl = cfg.AiBaseUrl.empty() ? cfg.AiOllamaBaseUrl : cfg.AiBaseUrl;
        break;
    case AiProvider::DeepSeek:
        t.ApiKey = cfg.AiDeepSeekApiKey;
        t.BaseUrl = cfg.AiDeepSeekBaseUrl;
        break;
    case AiProvider::OpenAi:
    default:
        t.ApiKey = cfg.AiApiKey;
        t.BaseUrl = cfg.AiBaseUrl;
        break;
    }
    return t;
}

AiClientConfig BuildProbeClientConfig(const std::string& apiKey, const std::string& baseUrl,
                                      const smatchet::ai::pure::EndpointPolicy& policy) {
    AiClientConfig clientCfg;
    clientCfg.ApiKey = smatchet::ai::SanitizeHeaderValue(apiKey);
    smatchet::ai::SetEndpoint(clientCfg, baseUrl, policy, "AiPrefsTestConnection");
    clientCfg.ConnectTimeoutMs = 5000;
    clientCfg.TotalTimeoutMs = 15000;
    return clientCfg;
}

ProbePlan PlanProbe(const TrackerConfig& cfg, AiProvider provider, const smatchet::ai::pure::EndpointPolicy& policy) {
    ProbeTarget target = ResolveProbeTarget(cfg, provider);

    // When the configured base URL is empty for a local provider, fall back to the
    // canonical default so the user can click Test connection right after picking
    // the provider — no manual URL entry needed. The default is also recorded so
    // the success callback can persist it back into cfg.
    ProbePlan plan;
    if (target.BaseUrl.empty()) {
        plan.DefaultedBaseUrl = DefaultBaseUrlFor(provider);
        target.BaseUrl = plan.DefaultedBaseUrl;
    }
    plan.ClientCfg = BuildProbeClientConfig(target.ApiKey, target.BaseUrl, policy);
    plan.ModelId = target.ModelId;
    plan.ReasoningEffort = cfg.AiReasoningEffort;
    return plan;
}

} // namespace AiPrefsTestConnectionPure

#endif // SMATCHET_WITH_AI
