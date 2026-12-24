// AiModelCatalog pure-logic tests - asserts the hardcoded model catalog for
// each provider is what we expect at link time. Sourced from the providers'
// public model docs; updates here track the providers' model lifecycle.

#include "AiModelCatalog.h"

#include "AiTypes.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace {

bool ContainsId(const std::vector<smatchet::ai::ModelOption>& models, const std::string& id) {
    return std::any_of(models.begin(), models.end(), [&id](const smatchet::ai::ModelOption& m) { return m.Id == id; });
}

} // namespace

TEST_CASE("AiModelCatalog: OpenAi seed contains expected public IDs") {
    const auto v = smatchet::ai::KnownModels(AiProvider::OpenAi);
    REQUIRE(v.size() >= 3);
    CHECK(ContainsId(v, "gpt-4o"));
    CHECK(ContainsId(v, "gpt-4o-mini"));
    CHECK(ContainsId(v, "gpt-5.4-mini")); // at least one reasoning model
    // Shut down by OpenAI (#3141).
    CHECK_FALSE(ContainsId(v, "o1-mini"));
    CHECK_FALSE(ContainsId(v, "o1-preview"));
    CHECK_FALSE(ContainsId(v, "gpt-3.5-turbo"));
    CHECK_FALSE(ContainsId(v, "gpt-4-turbo"));
    for (std::size_t i = 0; i < v.size(); ++i) {
        CHECK_FALSE(v[i].Id.empty());
        CHECK_FALSE(v[i].DisplayName.empty());
    }
}

TEST_CASE("AiModelCatalog: Anthropic seed contains current public IDs") {
    const auto v = smatchet::ai::KnownModels(AiProvider::Anthropic);
    REQUIRE(v.size() >= 3);
    CHECK(ContainsId(v, "claude-opus-4-7"));
    CHECK(ContainsId(v, "claude-sonnet-4-6"));
    CHECK(ContainsId(v, "claude-haiku-4-5"));
    for (std::size_t i = 0; i < v.size(); ++i) {
        CHECK_FALSE(v[i].Id.empty());
        CHECK_FALSE(v[i].DisplayName.empty());
    }
}

TEST_CASE("AiModelCatalog: OllamaNative returns empty (free-form)") {
    const auto v = smatchet::ai::KnownModels(AiProvider::OllamaNative);
    CHECK(v.empty());
}

TEST_CASE("AiModelCatalog: DeepSeek seed contains the two published IDs") {
    const auto v = smatchet::ai::KnownModels(AiProvider::DeepSeek);
    REQUIRE(v.size() == 2);
    CHECK(ContainsId(v, "deepseek-chat"));
    CHECK(ContainsId(v, "deepseek-reasoner"));
    for (std::size_t i = 0; i < v.size(); ++i) {
        CHECK_FALSE(v[i].Id.empty());
        CHECK_FALSE(v[i].DisplayName.empty());
    }
}

TEST_CASE("AiModelCatalog: IsKnownModel recognises DeepSeek IDs") {
    CHECK(smatchet::ai::IsKnownModel(AiProvider::DeepSeek, "deepseek-chat"));
    CHECK(smatchet::ai::IsKnownModel(AiProvider::DeepSeek, "deepseek-reasoner"));
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::DeepSeek, ""));
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::DeepSeek, "gpt-4o-mini"));
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::OpenAi, "deepseek-chat"));
}

TEST_CASE("AiModelCatalog: OllamaOpenAiCompat returns empty: a local server names its own models (#3136)") {
    CHECK(smatchet::ai::KnownModels(AiProvider::OllamaOpenAiCompat).empty());
}

TEST_CASE("AiModelCatalog: IsKnownModel exact match true / non-match false") {
    CHECK(smatchet::ai::IsKnownModel(AiProvider::OpenAi, "gpt-4o-mini"));
    CHECK(smatchet::ai::IsKnownModel(AiProvider::Anthropic, "claude-sonnet-4-6"));
    CHECK(smatchet::ai::IsKnownModel(AiProvider::Anthropic, "claude-opus-4-7"));
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::OpenAi, ""));
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::OpenAi, "gpt-99-invented"));
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::Anthropic, "claude-fictional-model"));
    // Cross-provider miss: OpenAI ID never matches Anthropic catalog.
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::Anthropic, "gpt-4o-mini"));
}

TEST_CASE("AiModelCatalog: IsKnownModel handles empty-catalog providers") {
    // OllamaNative has no fixed catalog - every ID is "unknown" by this API,
    // but the validator carefully skips the unknown-model warning for
    // empty-catalog providers so users with local-installed models don't get
    // nagged.
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::OllamaNative, "llama3"));
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::OllamaNative, "anything"));
    CHECK_FALSE(smatchet::ai::IsKnownModel(AiProvider::OllamaNative, ""));
}
