#include "AiEndpointPolicy.h"

#include "ConfigManager.h"

namespace smatchet {
namespace ai {

pure::EndpointPolicy EndpointPolicyForProvider(const TrackerConfig& cfg, AiProvider provider) {
    pure::EndpointPolicy p;
    switch (provider) {
    case AiProvider::OpenAi:
        p.CanonicalHost = "api.openai.com";
        p.AllowCustomHost = cfg.AiAllowCustomEndpointOpenAi;
        p.AllowInsecureHttp = cfg.AiAllowCustomEndpointOpenAi;
        break;
    case AiProvider::Anthropic:
        p.CanonicalHost = "api.anthropic.com";
        p.AllowCustomHost = cfg.AiAllowCustomEndpointAnthropic;
        p.AllowInsecureHttp = cfg.AiAllowCustomEndpointAnthropic;
        break;
    case AiProvider::DeepSeek:
        p.CanonicalHost = "api.deepseek.com";
        p.AllowCustomHost = cfg.AiAllowCustomEndpointDeepSeek;
        p.AllowInsecureHttp = cfg.AiAllowCustomEndpointDeepSeek;
        break;
    case AiProvider::OllamaNative:
    case AiProvider::OllamaOpenAiCompat:
        p.AllowCustomHost = cfg.AiAllowCustomEndpointOllama; // no canonical host: this machine only
        break;
    }
    return p;
}

std::string DefaultBaseUrlFor(AiProvider provider) {
    switch (provider) {
    case AiProvider::OllamaOpenAiCompat:
        return "http://127.0.0.1:1234";
    case AiProvider::OllamaNative:
        return "http://localhost:11434";
    case AiProvider::DeepSeek:
        return "https://api.deepseek.com";
    case AiProvider::OpenAi:
    case AiProvider::Anthropic:
        break;
    }
    return std::string();
}

} // namespace ai
} // namespace smatchet
