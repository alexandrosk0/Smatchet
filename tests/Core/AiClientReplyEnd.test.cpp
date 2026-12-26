// How each real AI client reports the end of a reply that did not go well: an error event in the stream, a body that
// is no chat reply, a stream that just stops, an HTTP error with a reason. Drives the production clients over a
// loopback server (tests/support/AiHttpFixture.h), as AiClientErrorRedact.test.cpp does.
//
// These tests pin what the clients do today. "Pinned bug" marks behaviour that an open Issue calls wrong: its fix
// changes that expectation here.

#include <doctest/doctest.h>

#include "AiHttpFixture.h"

#include "AiTypes.h"
#include "AnthropicClient.h"
#include "IAiClient.h"
#include "OllamaClient.h"
#include "OpenAiClient.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <memory>
#include <string>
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

TEST_CASE("OpenAiClient: an error event after the 200 headers is ignored and the reply looks complete (#3140)") {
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
    CHECK(out.finals == 1); // pinned bug
    CHECK(out.errors == 0);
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

TEST_CASE("AI clients: a 200 response that is no chat reply ends as an empty finished reply (#3139)") {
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
    CHECK(out.text.empty());
    CHECK(out.finals == 1); // pinned bug
    CHECK(out.finishReason == "eof");
    CHECK(out.errors == 0);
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
    SUBCASE("Anthropic, which always ends with message_stop: also taken as complete (#3139)") {
        AnthropicClient client;
        AiHttpFixture fx;
        fx.ScriptRaw(AiWireProtocol::AnthropicSse,
                     {"event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"delta\":{\"type\":"
                      "\"text_delta\",\"text\":\"Hi\"}}\n\n"});
        const Outcome out = Send(client, fx);
        CHECK(out.text == "Hi");
        CHECK(out.finals == 1); // pinned bug
        CHECK(out.finishReason == "eof");
        CHECK(out.errors == 0);
    }
}

TEST_CASE("AI clients: an HTTP error reports the status without the reason the server gave (#3138)") {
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
    CHECK(out.error.Message.find("400") != std::string::npos);
    CHECK(out.error.Message.find("context length exceeded") == std::string::npos); // pinned bug
}

TEST_CASE("AI clients: a prompt with invalid UTF-8 throws and nothing is sent (#3226)") {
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
    CHECK_THROWS_AS(Send(*client, fx, "caf\xC3"), nlohmann::json::type_error); // pinned bug
    CHECK(fx.RequestCount() == 0);
}

TEST_CASE("AI clients: a cancel is not seen while the server is silent (#3089)") {
    std::unique_ptr<IAiClient> client;
    SUBCASE("OpenAI") { client = std::make_unique<OpenAiClient>(); }
    SUBCASE("Anthropic") { client = std::make_unique<AnthropicClient>(); }
    SUBCASE("Ollama") { client = std::make_unique<OllamaClient>(); }
    if (client == nullptr) {
        return;
    }
    AiHttpFixture fx;
    fx.ScriptSilence(20000);
    AiClientConfig cfg;
    cfg.BaseUrl = fx.BaseUrl();
    cfg.TotalTimeoutMs = 700;
    int errors = 0;
    AiStreamError error;
    // Cancelled before the first byte: only the total timeout ends the request.
    client->SendStreaming(
        cfg, AiChatRequest(), [](const AiStreamDelta&) { FAIL_CHECK("no reply expected"); },
        [&](const AiStreamError& e) {
            ++errors;
            error = e;
        },
        std::make_shared<std::atomic<bool>>(true));
    CHECK(errors == 1);
    CHECK(fx.RequestCount() == 1);
    CHECK_FALSE(error.WasCancelled); // pinned bug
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
