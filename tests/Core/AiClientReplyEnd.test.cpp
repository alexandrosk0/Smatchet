// How each real AI client reports the end of a reply that did not go well: an error event in the stream, a body that
// is no chat reply, a stream that just stops, an HTTP error with a reason. Drives the production clients over a
// loopback server (tests/support/AiHttpFixture.h), as AiClientErrorRedact.test.cpp does.

#include <doctest/doctest.h>

#include "AiHttpFixture.h"

#include "AiRequestBuilder.h"
#include "AiTypes.h"
#include "AnthropicClient.h"
#include "ConfigManager.h"
#include "IAiClient.h"
#include "OllamaClient.h"
#include "OpenAiClient.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using smatchet_tests::AiHttpFixture;
using smatchet_tests::AiWireProtocol;

struct Outcome {
    std::string text;
    int finals = 0;
    std::string finishReason;
    int errors = 0;
    AiStreamError error;
};

Outcome Send(IAiClient& client, const AiHttpFixture& fx, const std::string& prompt = "hello") {
    AiClientConfig cfg;
    cfg.BaseUrl = fx.BaseUrl();
    cfg.ApiKey = "key";
    cfg.ConnectTimeoutMs = 2000;
    cfg.TotalTimeoutMs = 30000;
    AiChatRequest req;
    req.Model = "test-model";
    AiMessage msg;
    msg.Role = "user";
    msg.Content = prompt;
    req.History.push_back(msg);
    Outcome out;
    client.SendStreaming(
        cfg, req,
        [&out](const AiStreamDelta& d) {
            out.text += d.TokenChunk;
            if (d.IsFinal) {
                ++out.finals;
                out.finishReason = d.FinishReason;
            }
        },
        [&out](const AiStreamError& e) {
            ++out.errors;
            out.error = e;
        },
        std::make_shared<std::atomic<bool>>(false));
    return out;
}

const char* const kOpenAiHi = "data: {\"choices\":[{\"delta\":{\"content\":\"Hi\"},\"finish_reason\":null}]}\n\n";

} // namespace

TEST_CASE("OpenAiClient: an error event after the 200 headers is an error, not a complete reply (#3140)") {
    OpenAiClient client;
    AiHttpFixture fx;
    SUBCASE("object") {
        fx.ScriptRaw(AiWireProtocol::OpenAiSse,
                     {kOpenAiHi, "data: {\"error\":{\"message\":\"model overloaded\",\"type\":\"server_error\"}}\n\n",
                      "data: [DONE]\n\n"});
    }
    SUBCASE("plain string") {
        fx.ScriptRaw(AiWireProtocol::OpenAiSse, {kOpenAiHi, "data: {\"error\":\"model overloaded\"}\n\n"});
    }
    const Outcome out = Send(client, fx);
    CHECK(out.text == "Hi");
    CHECK(out.finals == 0);
    CHECK(out.errors == 1);
    CHECK(out.error.Message == "model overloaded");
}

TEST_CASE("OpenAiClient: a null error member is no error") {
    OpenAiClient client;
    AiHttpFixture fx;
    fx.ScriptRaw(AiWireProtocol::OpenAiSse,
                 {"data: {\"error\":null,\"choices\":[{\"delta\":{\"content\":\"Hi\"},\"finish_reason\":null}]}\n\n",
                  "data: [DONE]\n\n"});
    const Outcome out = Send(client, fx);
    CHECK(out.text == "Hi");
    CHECK(out.finals == 1);
    CHECK(out.errors == 0);
}

TEST_CASE("AI clients: a 200 response that is no chat reply is an error that shows its text (#3139)") {
    std::unique_ptr<IAiClient> client;
    AiWireProtocol proto = AiWireProtocol::OpenAiSse;
    SUBCASE("OpenAI") { client = std::make_unique<OpenAiClient>(); }
    SUBCASE("Anthropic") {
        client = std::make_unique<AnthropicClient>();
        proto = AiWireProtocol::AnthropicSse;
    }
    SUBCASE("Ollama") {
        client = std::make_unique<OllamaClient>();
        proto = AiWireProtocol::OllamaNdjson;
    }
    if (client == nullptr) {
        return;
    }
    AiHttpFixture fx;
    fx.ScriptRaw(proto, {"<html>Please sign in to the proxy</html>\n"});
    const Outcome out = Send(*client, fx);
    CHECK(out.finals == 0);
    CHECK(out.errors == 1);
    CHECK(out.error.Message.find("Please sign in") != std::string::npos);
}

TEST_CASE("AI clients: a stream that stops before its end mark") {
    SUBCASE("OpenAI-compatible: complete as far as we know, reason \"eof\"") {
        OpenAiClient client;
        AiHttpFixture fx;
        fx.ScriptRaw(AiWireProtocol::OpenAiSse, {kOpenAiHi});
        const Outcome out = Send(client, fx);
        CHECK(out.text == "Hi");
        CHECK(out.finals == 1);
        CHECK(out.finishReason == "eof");
        CHECK(out.errors == 0);
    }
    SUBCASE("Anthropic always ends with message_stop, so the reply was cut off") {
        AnthropicClient client;
        AiHttpFixture fx;
        fx.ScriptRaw(AiWireProtocol::AnthropicSse,
                     {"event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"delta\":{\"type\":"
                      "\"text_delta\",\"text\":\"Hi\"}}\n\n"});
        const Outcome out = Send(client, fx);
        CHECK(out.text == "Hi");
        CHECK(out.finals == 0);
        CHECK(out.errors == 1);
        CHECK(out.error.Message == "the reply ended before it was complete");
    }
}

TEST_CASE("AI clients: an HTTP error shows the reason the server gave (#3138)") {
    std::unique_ptr<IAiClient> client;
    SUBCASE("OpenAI") { client = std::make_unique<OpenAiClient>(); }
    SUBCASE("Anthropic") { client = std::make_unique<AnthropicClient>(); }
    SUBCASE("Ollama") { client = std::make_unique<OllamaClient>(); }
    if (client == nullptr) {
        return;
    }
    AiHttpFixture fx;
    fx.ScriptError(400, R"({"error":{"message":"context length exceeded"}})");
    const Outcome out = Send(*client, fx);
    CHECK(out.finals == 0);
    CHECK(out.errors == 1);
    CHECK(out.error.HttpStatus == 400);
    CHECK(out.error.Message.find("context length exceeded") != std::string::npos);
}

TEST_CASE("AI clients: a prompt with invalid UTF-8 is sent with the bad byte replaced (#3226)") {
    std::unique_ptr<IAiClient> client;
    AiWireProtocol proto = AiWireProtocol::OpenAiSse;
    SUBCASE("OpenAI") { client = std::make_unique<OpenAiClient>(); }
    SUBCASE("Anthropic") {
        client = std::make_unique<AnthropicClient>();
        proto = AiWireProtocol::AnthropicSse;
    }
    SUBCASE("Ollama") {
        client = std::make_unique<OllamaClient>();
        proto = AiWireProtocol::OllamaNdjson;
    }
    if (client == nullptr) {
        return;
    }
    AiHttpFixture fx;
    fx.ScriptStream(proto, {"ok"}, 0);
    Outcome out;
    CHECK_NOTHROW(out = Send(*client, fx, "caf\xC3"));
    CHECK(out.text == "ok");
    CHECK(out.errors == 0);
    CHECK(fx.LastRequestBody().find("caf\xEF\xBF\xBD") != std::string::npos);
}

TEST_CASE("Every client sends nothing while the configured address is refused (#3082)") {
    OpenAiClient openAi;
    AnthropicClient anthropic;
    OllamaClient ollama;
    AiHttpFixture fx;
    for (IAiClient* const client : std::vector<IAiClient*>{&openAi, &anthropic, &ollama}) {
        AiClientConfig cfg;
        cfg.BaseUrl = fx.BaseUrl(); // reachable, so a request that slips through is counted
        cfg.EndpointError = "base URL rejected";
        int errors = 0;
        AiStreamError error;
        client->SendStreaming(
            cfg, AiChatRequest(), [](const AiStreamDelta&) { FAIL_CHECK("no reply expected"); },
            [&](const AiStreamError& e) {
                ++errors;
                error = e;
            },
            nullptr);
        CHECK(errors == 1);
        CHECK(error.Message == "base URL rejected");
        CHECK_FALSE(error.WasCancelled);
        CHECK(client->ProbeReachability(cfg) == "base URL rejected");
    }
    CHECK(fx.RequestCount() == 0);
}

TEST_CASE("A cloud provider without a key gets no prompt, as after a damaged settings file") {
    const auto send = [](const std::string& baseUrl, const std::string& key = std::string()) {
        AiClientConfig cfg = smatchet::ai::BuildClientConfig(TrackerConfig(), AiProvider::OpenAi);
        REQUIRE(cfg.ApiKey.empty());
        cfg.ApiKey = key;
        cfg.BaseUrl = baseUrl;
        cfg.ConnectTimeoutMs = 1; // a request that is made after all fails with another message
        cfg.TotalTimeoutMs = 1;
        std::string error;
        const auto client = [&]() -> std::unique_ptr<IAiClient> {
            if (baseUrl.find("anthropic") != std::string::npos) {
                return std::unique_ptr<IAiClient>(new AnthropicClient());
            }
            return std::unique_ptr<IAiClient>(new OpenAiClient());
        }();
        client->SendStreaming(
            cfg, AiChatRequest(), [](const AiStreamDelta&) {}, [&error](const AiStreamError& e) { error += e.Message; },
            nullptr);
        return error;
    };
    CHECK(send("") == "nothing was sent, no API key is set for api.openai.com");
    CHECK(send("", "  ") == "nothing was sent, no API key is set for api.openai.com");
    CHECK(send("https://api.openai.com/v1") == "nothing was sent, no API key is set for api.openai.com");
    CHECK(send("https://api.deepseek.com") == "nothing was sent, no API key is set for api.deepseek.com");
    CHECK(send("https://api.anthropic.com") == "nothing was sent, no API key is set for api.anthropic.com");
}

TEST_CASE("A server of the user's own needs no key") {
    AiHttpFixture fx;
    fx.ScriptStream(AiWireProtocol::OpenAiSse, {"hi"}, 0);
    AiClientConfig cfg;
    cfg.BaseUrl = fx.BaseUrl();
    std::string text;
    int errors = 0;
    OpenAiClient().SendStreaming(
        cfg, AiChatRequest(), [&text](const AiStreamDelta& d) { text += d.TokenChunk; },
        [&errors](const AiStreamError&) { ++errors; }, nullptr);
    CHECK(text == "hi");
    CHECK(errors == 0);
}

TEST_CASE("Every client can be cancelled while the server is silent (#3089)") {
    OpenAiClient openAi;
    AnthropicClient anthropic;
    OllamaClient ollama;
    std::vector<IAiClient*> clients{&openAi, &anthropic, &ollama};
    std::vector<std::thread> threads;
    std::vector<AiStreamError> errors(clients.size());
    AiHttpFixture fx;
    fx.ScriptSilence(20000);
    const auto cancel = std::make_shared<std::atomic<bool>>(false);
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < clients.size(); ++i) {
        threads.emplace_back([&, i]() {
            AiClientConfig cfg;
            cfg.BaseUrl = fx.BaseUrl();
            cfg.TotalTimeoutMs = 60000;
            clients[i]->SendStreaming(
                cfg, AiChatRequest(), [](const AiStreamDelta&) {}, [&, i](const AiStreamError& e) { errors[i] = e; },
                cancel);
        });
    }
    const auto waitUntil = start + std::chrono::seconds(10);
    while (fx.RequestCount() < 3 && std::chrono::steady_clock::now() < waitUntil) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(fx.RequestCount() == 3);
    cancel->store(true);
    for (std::thread& t : threads) {
        t.join();
    }
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(15));
    for (const AiStreamError& e : errors) {
        CHECK(e.WasCancelled);
    }
}

TEST_CASE("Every client reports a provider that cannot be reached as one transport error") {
    OpenAiClient openAi;
    AnthropicClient anthropic;
    OllamaClient ollama;
    std::string closedUrl;
    {
        const AiHttpFixture closed; // its port is free again after this block
        closedUrl = closed.BaseUrl();
    }
    for (IAiClient* const client : std::vector<IAiClient*>{&openAi, &anthropic, &ollama}) {
        AiClientConfig cfg;
        cfg.BaseUrl = closedUrl;
        cfg.ApiKey = "key";
        cfg.ConnectTimeoutMs = 2000;
        int errors = 0;
        AiStreamError error;
        client->SendStreaming(
            cfg, AiChatRequest(), [](const AiStreamDelta&) { FAIL_CHECK("no reply expected"); },
            [&](const AiStreamError& e) {
                ++errors;
                error = e;
            },
            nullptr);
        CHECK(errors == 1);
        CHECK(error.HttpStatus == 0);
        CHECK_FALSE(error.WasCancelled);
        CHECK_FALSE(error.Message.empty());
        CHECK_FALSE(client->ProbeReachability(cfg).empty());
    }
}
