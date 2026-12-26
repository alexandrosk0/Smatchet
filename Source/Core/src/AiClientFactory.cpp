#include "AiClientFactory.h"

#include "AnthropicClient.h"
#include "Logger.h"
#include "OllamaClient.h"
#include "OpenAiClient.h"

#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

namespace AiClientFactory {

namespace {
TestOverrideFn s_testOverride = nullptr;
}

void SetTestOverride(TestOverrideFn fn) { s_testOverride = fn; }

std::unique_ptr<IAiClient> MakeAiClient(AiProvider provider) {
    if (s_testOverride) {
        return s_testOverride(provider);
    }
    switch (provider) {
    case AiProvider::OpenAi:
    case AiProvider::OllamaOpenAiCompat:
    case AiProvider::DeepSeek:
        // DeepSeek's wire is OpenAI-protocol-compatible (`/v1/chat/completions`
        // with the same streaming SSE shape + body fields). Reuse OpenAiClient;
        // the base URL + model ID select between OpenAI / DeepSeek at request
        // time.
        return std::make_unique<OpenAiClient>();
    case AiProvider::Anthropic:
        return std::make_unique<AnthropicClient>();
    case AiProvider::OllamaNative:
        return std::make_unique<OllamaClient>();
    }
    LOG_ERROR("AiClientFactory: unknown AiProvider enum value %d", static_cast<int>(provider));
    return nullptr;
}

std::string ProviderToString(AiProvider provider) {
    switch (provider) {
    case AiProvider::OpenAi:
        return "openai";
    case AiProvider::Anthropic:
        return "anthropic";
    case AiProvider::OllamaOpenAiCompat:
        return "ollama-openai";
    case AiProvider::OllamaNative:
        return "ollama-native";
    case AiProvider::DeepSeek:
        return "deepseek";
    }
    return "openai";
}

bool ProviderFromString(const std::string& s, AiProvider& out) {
    if (s == "openai") {
        out = AiProvider::OpenAi;
        return true;
    }
    if (s == "anthropic") {
        out = AiProvider::Anthropic;
        return true;
    }
    if (s == "ollama-openai") {
        out = AiProvider::OllamaOpenAiCompat;
        return true;
    }
    if (s == "ollama-native") {
        out = AiProvider::OllamaNative;
        return true;
    }
    if (s == "deepseek") {
        out = AiProvider::DeepSeek;
        return true;
    }
    return false;
}

std::vector<ProviderEntry> EnumeratedProviders() {
    std::vector<ProviderEntry> v;
    for (const AiProvider p : {AiProvider::OpenAi, AiProvider::Anthropic, AiProvider::OllamaOpenAiCompat,
                               AiProvider::OllamaNative, AiProvider::DeepSeek}) {
        v.push_back({p, ProviderToString(p), DisplayName(p)});
    }
    return v;
}

const char* DisplayName(AiProvider provider) {
    switch (provider) {
    case AiProvider::OpenAi:
        return "OpenAI (or OpenAI-compatible)";
    case AiProvider::Anthropic:
        return "Anthropic";
    case AiProvider::OllamaOpenAiCompat:
        return "OpenAI-compatible local (LM Studio / Ollama / LocalAI / vLLM)";
    case AiProvider::OllamaNative:
        return "Ollama (native /api/chat)";
    case AiProvider::DeepSeek:
        return "DeepSeek";
    }
    return "unknown provider";
}

} // namespace AiClientFactory
