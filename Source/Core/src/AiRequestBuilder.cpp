#include "AiRequestBuilder.h"

#include "AiEndpointPolicy.h"
#include "AiEndpointSanitize.h"
#include "ConfigManager.h"
#include "Logger.h"

#include <algorithm>
#include <iterator>

namespace smatchet {
namespace ai {

std::string DefaultBaseUrlFor(AiProvider provider) {
    if (provider == AiProvider::OllamaOpenAiCompat) {
        return "http://127.0.0.1:1234";
    }
    if (provider == AiProvider::OllamaNative) {
        return "http://localhost:11434";
    }
    if (provider == AiProvider::DeepSeek) {
        return "https://api.deepseek.com";
    }
    return std::string();
}

void SetEndpoint(AiClientConfig& out, const std::string& raw, const pure::EndpointPolicy& policy, const char* caller) {
    out.BaseUrl.clear();
    out.EndpointError.clear();
    const pure::EndpointVerdict verdict = pure::SanitizeAiEndpointUrl(raw, policy, out.BaseUrl);
    if (verdict == pure::EndpointVerdict::Allowed) {
        return;
    }
    out.BaseUrl.clear();
    out.EndpointError = std::string("nothing was sent, base URL ") + pure::EndpointVerdictDescription(verdict);
    LOG_ERROR("%s: %s. Raw URL withheld.", caller, out.EndpointError.c_str());
}

std::string ResolveChatModel(const TrackerConfig& cfg, AiProvider provider, const std::string& modelOverride) {
    if (!modelOverride.empty()) {
        return modelOverride;
    }
    switch (provider) {
    case AiProvider::Anthropic:
        return cfg.AiModelAnthropic;
    case AiProvider::OllamaNative:
    case AiProvider::OllamaOpenAiCompat:
        return cfg.AiModelOllama;
    case AiProvider::DeepSeek:
        return cfg.AiModelDeepSeek;
    case AiProvider::OpenAi:
    default:
        return cfg.AiModelOpenAi;
    }
}

std::string SanitizeHeaderValue(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    std::copy_if(value.begin(), value.end(), std::back_inserter(out),
                 [](char c) { return c != '\r' && c != '\n' && c != '\0'; });
    return out;
}

AiClientConfig BuildClientConfig(const TrackerConfig& cfg, AiProvider provider) {
    AiClientConfig out;
    const smatchet::ai::pure::EndpointPolicy policy = EndpointPolicyForProvider(cfg, provider);
    std::string baseUrl;
    switch (provider) {
    case AiProvider::Anthropic:
        out.ApiKey = SanitizeHeaderValue(cfg.AiAnthropicApiKey);
        baseUrl = cfg.AiBaseUrl;
        break;
    case AiProvider::OllamaNative:
        out.ApiKey.clear(); // Ollama-native has no API key
        baseUrl = cfg.AiOllamaBaseUrl;
        break;
    case AiProvider::OllamaOpenAiCompat:
        out.ApiKey = SanitizeHeaderValue(cfg.AiApiKey);
        baseUrl = cfg.AiBaseUrl.empty() ? cfg.AiOllamaBaseUrl : cfg.AiBaseUrl;
        break;
    case AiProvider::DeepSeek:
        out.ApiKey = SanitizeHeaderValue(cfg.AiDeepSeekApiKey);
        baseUrl = cfg.AiDeepSeekBaseUrl;
        break;
    case AiProvider::OpenAi:
    default:
        out.ApiKey = SanitizeHeaderValue(cfg.AiApiKey);
        baseUrl = cfg.AiBaseUrl;
        break;
    }
    // The defaults go through the same check: a later rule must hold for them too.
    SetEndpoint(out, baseUrl.empty() ? DefaultBaseUrlFor(provider) : baseUrl, policy, "AiRequestBuilder");
    // Streaming chat replies from reasoning-tuned models routinely exceed the
    // AiClientConfig default of 120s. cpr's `cpr::Timeout` is a total-envelope cap
    // and fires regardless of stream progress, so a long reply gets killed
    // mid-stream. 10 minutes for the chat path; the user-driven Cancel atom is the
    // right abort mechanism for a genuinely stuck stream.
    out.TotalTimeoutMs = 600000;
    return out;
}

} // namespace ai
} // namespace smatchet
