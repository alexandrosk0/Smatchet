// Shared provider->AiClientConfig seam (AGENTIC_INFRA_AUDIT.md B4 / P4) — the
// production BuildClientConfig consumed by both AiAssistantController and the
// debug ai.* commands (ai.dump-request / ai.probe / ai.send-once). Asserts the
// sanitizers the debug path used to skip: header-value control-char stripping
// and the endpoint sanitize-with-consent gate.

#include "AiRequestBuilder.h"
#include "ConfigManager.h"

#include <doctest/doctest.h>

#include <initializer_list>
#include <string>

using smatchet::ai::BuildClientConfig;
using smatchet::ai::SanitizeHeaderValue;

TEST_CASE("SanitizeHeaderValue strips CR/LF/NUL and passes clean values through") {
    CHECK(SanitizeHeaderValue("sk-clean-key") == "sk-clean-key");
    CHECK(SanitizeHeaderValue("sk-a\r\nX-Evil: yes") == "sk-aX-Evil: yes");
    CHECK(SanitizeHeaderValue(std::string("a\0b", 3)) == "ab");
    CHECK(SanitizeHeaderValue(std::string()).empty());
}

TEST_CASE("BuildClientConfig sanitizes the per-provider API key") {
    TrackerConfig cfg;
    cfg.AiApiKey = "sk-open\r\nai";
    cfg.AiAnthropicApiKey = "sk-ant\nhro";
    const AiClientConfig openai = BuildClientConfig(cfg, AiProvider::OpenAi);
    CHECK(openai.ApiKey == "sk-openai");
    const AiClientConfig anthropic = BuildClientConfig(cfg, AiProvider::Anthropic);
    CHECK(anthropic.ApiKey == "sk-anthro");
    // Ollama-native has no API key regardless of what is configured.
    const AiClientConfig ollama = BuildClientConfig(cfg, AiProvider::OllamaNative);
    CHECK(ollama.ApiKey.empty());
}

TEST_CASE("BuildClientConfig rejects an SSRF endpoint and says so") {
    TrackerConfig cfg;
    cfg.AiBaseUrl = "http://169.254.169.254/latest/meta-data";
    const AiClientConfig out = BuildClientConfig(cfg, AiProvider::OpenAi);
    CHECK(out.BaseUrl.empty());
    CHECK(out.EndpointError.find("cloud-metadata") != std::string::npos);
}

TEST_CASE("BuildClientConfig enforces the OpenAI host pin unless consent is granted") {
    TrackerConfig cfg;
    cfg.AiBaseUrl = "https://proxy.example.test/v1";
    cfg.AiAllowCustomEndpointOpenAi = false;
    CHECK(BuildClientConfig(cfg, AiProvider::OpenAi).BaseUrl.empty());
    cfg.AiAllowCustomEndpointOpenAi = true;
    CHECK(BuildClientConfig(cfg, AiProvider::OpenAi).BaseUrl == "https://proxy.example.test/v1");
}

TEST_CASE("BuildClientConfig keeps the loopback Ollama endpoint and the DeepSeek default") {
    TrackerConfig cfg;
    cfg.AiOllamaBaseUrl = "http://localhost:11434";
    CHECK(BuildClientConfig(cfg, AiProvider::OllamaNative).BaseUrl == "http://localhost:11434");
    cfg.AiDeepSeekBaseUrl.clear();
    CHECK(BuildClientConfig(cfg, AiProvider::DeepSeek).BaseUrl == "https://api.deepseek.com");
}

TEST_CASE("BuildClientConfig never leaves a local or DeepSeek prompt without its own address (#3082)") {
    TrackerConfig cfg;
    cfg.AiApiKey = "sk-shared-slot";
    cfg.AiDeepSeekApiKey = "sk-deepseek";
    // An empty BaseUrl means api.openai.com to the client these two providers share with OpenAI, so it must
    // come with an EndpointError, which stops the client.
    SUBCASE("refused address, which consent does not open") {
        cfg.AiAllowCustomEndpointOllama = true;
        cfg.AiAllowCustomEndpointDeepSeek = true;
        cfg.AiBaseUrl = "http://192.168.1.50:1234";
        cfg.AiDeepSeekBaseUrl = "http://10.0.0.7:8000";
        for (const AiProvider p : {AiProvider::OllamaOpenAiCompat, AiProvider::DeepSeek}) {
            const AiClientConfig out = BuildClientConfig(cfg, p);
            CHECK(out.BaseUrl.empty());
            CHECK(out.EndpointError.find("private-network") != std::string::npos);
        }
    }
    SUBCASE("blank address") {
        cfg.AiBaseUrl.clear();
        cfg.AiOllamaBaseUrl.clear();
        cfg.AiDeepSeekBaseUrl.clear();
        const AiClientConfig local = BuildClientConfig(cfg, AiProvider::OllamaOpenAiCompat);
        CHECK(local.BaseUrl == "http://127.0.0.1:1234");
        CHECK(local.EndpointError.empty());
        CHECK(BuildClientConfig(cfg, AiProvider::DeepSeek).BaseUrl == "https://api.deepseek.com");
    }
}

TEST_CASE("BuildClientConfig sends to another host of DeepSeek or a local provider only with consent") {
    const auto refused = [](const TrackerConfig& cfg, AiProvider provider) {
        const AiClientConfig out = BuildClientConfig(cfg, provider);
        return out.BaseUrl.empty() && !out.EndpointError.empty(); // not the default address either
    };
    TrackerConfig cfg;
    cfg.AiDeepSeekBaseUrl = "https://proxy.example.test";
    CHECK(refused(cfg, AiProvider::DeepSeek));
    cfg.AiAllowCustomEndpointDeepSeek = true;
    CHECK(BuildClientConfig(cfg, AiProvider::DeepSeek).BaseUrl == "https://proxy.example.test");

    cfg.AiBaseUrl = "http://gpu-box.example.test:1234";
    cfg.AiOllamaBaseUrl = "http://gpu-box.example.test:11434";
    CHECK(refused(cfg, AiProvider::OllamaOpenAiCompat));
    CHECK(refused(cfg, AiProvider::OllamaNative));
    cfg.AiAllowCustomEndpointOllama = true;
    CHECK(BuildClientConfig(cfg, AiProvider::OllamaOpenAiCompat).BaseUrl == "http://gpu-box.example.test:1234");
    CHECK(BuildClientConfig(cfg, AiProvider::OllamaNative).BaseUrl == "http://gpu-box.example.test:11434");
}

TEST_CASE("BuildClientConfig applies the streaming total timeout") {
    TrackerConfig cfg;
    CHECK(BuildClientConfig(cfg, AiProvider::OpenAi).TotalTimeoutMs == 600000);
}

TEST_CASE("ResolveChatModel: the override wins, else the setting the provider's Model field edits (#3090)") {
    TrackerConfig cfg;
    cfg.AiModelOpenAi = "o";
    cfg.AiModelAnthropic = "a";
    cfg.AiModelOllama = "ol";
    cfg.AiModelDeepSeek = "d";
    using smatchet::ai::ResolveChatModel;
    CHECK(ResolveChatModel(cfg, AiProvider::OpenAi, "override-model") == "override-model");
    CHECK(ResolveChatModel(cfg, AiProvider::OpenAi) == "o");
    CHECK(ResolveChatModel(cfg, AiProvider::Anthropic) == "a");
    CHECK(ResolveChatModel(cfg, AiProvider::OllamaNative) == "ol");
    CHECK(ResolveChatModel(cfg, AiProvider::OllamaOpenAiCompat) == "ol");
    CHECK(ResolveChatModel(cfg, AiProvider::DeepSeek) == "d");
}
