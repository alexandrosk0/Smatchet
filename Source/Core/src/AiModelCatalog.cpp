#include "AiModelCatalog.h"

#include <algorithm>

namespace smatchet {
namespace ai {

std::vector<ModelOption> KnownModels(AiProvider provider) {
    std::vector<ModelOption> out;
    switch (provider) {
    case AiProvider::OpenAi:
        // Chat models listed in OpenAI's public API specification, without the
        // ones it has already shut down. gpt-5 and later are reasoning models.
        out.push_back({"gpt-4o-mini", "GPT-4o mini"});
        out.push_back({"gpt-4o", "GPT-4o"});
        out.push_back({"gpt-5.4-mini", "GPT-5.4 mini (reasoning)"});
        out.push_back({"gpt-5.4", "GPT-5.4 (reasoning)"});
        out.push_back({"gpt-5.5", "GPT-5.5 (reasoning)"});
        break;
    case AiProvider::Anthropic:
        // Sourced from https://docs.anthropic.com/en/docs/about-claude/models
        // (latest models comparison table). Pinned snapshot IDs — every entry
        // here is a stable identifier that resolves to a specific release.
        out.push_back({"claude-opus-4-7", "Claude Opus 4.7"});
        out.push_back({"claude-sonnet-4-6", "Claude Sonnet 4.6"});
        out.push_back({"claude-haiku-4-5", "Claude Haiku 4.5"});
        out.push_back({"claude-opus-4-6", "Claude Opus 4.6 (legacy)"});
        out.push_back({"claude-sonnet-4-5", "Claude Sonnet 4.5 (legacy)"});
        out.push_back({"claude-opus-4-5", "Claude Opus 4.5 (legacy)"});
        out.push_back({"claude-opus-4-1", "Claude Opus 4.1 (legacy)"});
        break;
    case AiProvider::OllamaNative:
    case AiProvider::OllamaOpenAiCompat:
        // Free-form — a local server names its own models (`ollama list`).
        // The Preferences UI falls back to an InputText when KnownModels()
        // returns empty.
        break;
    case AiProvider::DeepSeek:
        // DeepSeek's published model catalog. The wire is OpenAI-compatible
        // (served at https://api.deepseek.com/v1/chat/completions) but the
        // model IDs are DeepSeek-specific — `deepseek-chat` is the general
        // chat model, `deepseek-reasoner` is the reasoning-tuned variant
        // which accepts the OpenAI-style `reasoning_effort` parameter.
        out.push_back({"deepseek-chat", "DeepSeek Chat"});
        out.push_back({"deepseek-reasoner", "DeepSeek Reasoner"});
        break;
    }
    return out;
}

bool IsKnownModel(AiProvider provider, const std::string& modelId) {
    if (modelId.empty()) {
        return false;
    }
    const std::vector<ModelOption> catalog = KnownModels(provider);
    return std::any_of(catalog.begin(), catalog.end(), [&modelId](const ModelOption& m) { return m.Id == modelId; });
}

} // namespace ai
} // namespace smatchet
