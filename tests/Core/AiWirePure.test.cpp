#include <doctest/doctest.h>

#include "AiWirePure.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using smatchet::ai::pure::BuildChatMessages;
using smatchet::ai::pure::BuildHistoryMessages;
using smatchet::ai::pure::JoinUrl;
using smatchet::ai::pure::ResolveBaseUrlOr;

namespace {

AiMessage MakeMsg(const char* role, const char* content) {
    AiMessage m;
    m.Role = role;
    m.Content = content;
    m.CreatedAtUnixMs = 1700000000000;
    m.Pinned = true;
    return m;
}

} // namespace

TEST_CASE("JoinUrl puts exactly one slash between base and path") {
    SUBCASE("base without a trailing slash") { CHECK(JoinUrl("http://h:1", "/api/chat") == "http://h:1/api/chat"); }
    SUBCASE("base with one trailing slash") { CHECK(JoinUrl("http://h:1/", "/api/chat") == "http://h:1/api/chat"); }
    SUBCASE("base with many trailing slashes") {
        CHECK(JoinUrl("http://h:1//", "/api/chat") == "http://h:1/api/chat");
        CHECK(JoinUrl("http://h:1/////", "/api/chat") == "http://h:1/api/chat");
    }
    SUBCASE("path without a leading slash") {
        CHECK(JoinUrl("http://h:1", "api/chat") == "http://h:1/api/chat");
        CHECK(JoinUrl("http://h:1/", "api/chat") == "http://h:1/api/chat");
    }
    SUBCASE("path with many leading slashes") { CHECK(JoinUrl("http://h:1/", "//api/chat") == "http://h:1/api/chat"); }
    SUBCASE("base path segments are kept") {
        CHECK(JoinUrl("http://proxy/prefix", "/v1/messages") == "http://proxy/prefix/v1/messages");
        CHECK(JoinUrl("http://proxy/prefix//", "/v1/messages") == "http://proxy/prefix/v1/messages");
    }
    SUBCASE("slashes inside the path are untouched") {
        CHECK(JoinUrl("http://h:1", "/v1//models/") == "http://h:1/v1//models/");
    }
}

TEST_CASE("JoinUrl edge inputs") {
    SUBCASE("empty path yields the trimmed base plus one slash") {
        CHECK(JoinUrl("http://h:1", "") == "http://h:1/");
        CHECK(JoinUrl("http://h:1///", "") == "http://h:1/");
        CHECK(JoinUrl("http://h:1", nullptr) == "http://h:1/");
    }
    SUBCASE("empty or all-slash base yields a rooted path") {
        CHECK(JoinUrl("", "/api/chat") == "/api/chat");
        CHECK(JoinUrl("", "api/chat") == "/api/chat");
        CHECK(JoinUrl("//", "/api/chat") == "/api/chat");
        CHECK(JoinUrl("", "") == "/");
    }
}

TEST_CASE("ResolveBaseUrlOr prefers the configured base URL") {
    CHECK(ResolveBaseUrlOr("http://custom:8080", "https://api.default") == "http://custom:8080");
    CHECK(ResolveBaseUrlOr("", "https://api.default") == "https://api.default");
    CHECK(ResolveBaseUrlOr("", nullptr).empty());
}

TEST_CASE("ResolveBaseUrlOr drops every trailing slash") {
    CHECK(ResolveBaseUrlOr("http://custom:8080/", "https://api.default") == "http://custom:8080");
    CHECK(ResolveBaseUrlOr("http://custom:8080/v1//", "https://api.default") == "http://custom:8080/v1");
    CHECK(ResolveBaseUrlOr("", "https://api.default///") == "https://api.default");
    // A set but malformed base stays the user's choice; it never becomes the default host.
    CHECK(ResolveBaseUrlOr("///", "https://api.default").empty());
}

TEST_CASE("AppendHistoryMessages appends role + content only, in order") {
    nlohmann::json messages = nlohmann::json::array();
    messages.push_back("already-there");
    const std::vector<AiMessage> history{MakeMsg("user", "hi"), MakeMsg("assistant", "hello")};
    smatchet::ai::pure::detail::AppendHistoryMessages(messages, history);
    REQUIRE(messages.size() == 3);
    CHECK(messages[0] == "already-there");
    CHECK(messages[1] == nlohmann::json({{"role", "user"}, {"content", "hi"}}));
    CHECK(messages[2] == nlohmann::json({{"role", "assistant"}, {"content", "hello"}}));
    // Local-only AiMessage members (timestamp, pin) never reach the wire.
    CHECK(messages[1].size() == 2);
}

TEST_CASE("BuildHistoryMessages carries no system entry") {
    const std::vector<AiMessage> history{MakeMsg("user", "q"), MakeMsg("assistant", "a")};
    const nlohmann::json messages = BuildHistoryMessages(history);
    REQUIRE(messages.is_array());
    REQUIRE(messages.size() == 2);
    CHECK(messages[0] == nlohmann::json({{"role", "user"}, {"content", "q"}}));
    CHECK(messages[1] == nlohmann::json({{"role", "assistant"}, {"content", "a"}}));
    CHECK(BuildHistoryMessages(std::vector<AiMessage>()) == nlohmann::json::array());
}

TEST_CASE("BuildChatMessages leads with a system entry only when a system prompt is set") {
    const std::vector<AiMessage> history{MakeMsg("user", "q")};
    SUBCASE("with a system prompt") {
        const nlohmann::json messages = BuildChatMessages("be terse", history);
        REQUIRE(messages.size() == 2);
        CHECK(messages[0] == nlohmann::json({{"role", "system"}, {"content", "be terse"}}));
        CHECK(messages[1] == nlohmann::json({{"role", "user"}, {"content", "q"}}));
    }
    SUBCASE("without a system prompt") {
        const nlohmann::json messages = BuildChatMessages("", history);
        REQUIRE(messages.size() == 1);
        CHECK(messages[0]["role"] == "user");
    }
    SUBCASE("empty history and no system prompt is an empty array, not null") {
        const nlohmann::json messages = BuildChatMessages("", std::vector<AiMessage>());
        CHECK(messages.is_array());
        CHECK(messages.empty());
        CHECK(messages.dump() == "[]");
    }
}

TEST_CASE("IsOpenAiReasoningModel knows the o-series and gpt-5 and later") {
    using smatchet::ai::pure::IsOpenAiReasoningModel;
    for (const char* id : {"o1", "o3", "o4-mini", "gpt-5", "gpt-5.4-mini", "gpt-6", "gpt-10"}) {
        CAPTURE(id);
        CHECK(IsOpenAiReasoningModel(id));
    }
    for (const char* id : {"", "o", "ollama", "gpt-", "gpt-4o", "gpt-4.1", "gpt-3.5-turbo", "gpt-35-turbo",
                           "gpt-oss-20b", "gpt-5-chat-latest", "qwen3", "llama3"}) {
        CAPTURE(id);
        CHECK_FALSE(IsOpenAiReasoningModel(id));
    }
}

TEST_CASE("DumpRequestBody replaces invalid UTF-8 instead of throwing (#3226)") {
    nlohmann::json body;
    body["content"] = std::string("a\xC3");
    CHECK(smatchet::ai::pure::DumpRequestBody(body) == "{\"content\":\"a\xEF\xBF\xBD\"}");
}

TEST_CASE("ResponseBodyPrefix keeps a bounded start and never half a secret" * doctest::test_suite("[high-risk]")) {
    const std::string key = "opaque-key-99";
    smatchet::ai::pure::ResponseBodyPrefix prefix(key);
    CHECK(prefix.Redacted().empty());
    prefix.Add("{\"error\":\"bad ");
    prefix.Add("request\"}");
    CHECK(prefix.Redacted() == "{\"error\":\"bad request\"}");

    // The cap falls inside the key: the part before it is dropped with it.
    smatchet::ai::pure::ResponseBodyPrefix cut(key);
    cut.Add(std::string(4090, ' ') + "sk-secret1234567890");
    cut.Add("more");
    CHECK(cut.Redacted().find("sk-") == std::string::npos);
    // No separator at all: none of it is shown.
    smatchet::ai::pure::ResponseBodyPrefix solid(key);
    solid.Add(std::string(5000, 'x'));
    CHECK(solid.Redacted().find("xx") == std::string::npos);
    // The key that was sent is removed wherever the server quotes it.
    smatchet::ai::pure::ResponseBodyPrefix echo(key);
    echo.Add("<td>opaque-key-99</td>");
    CHECK(echo.Redacted() == "<td>[REDACTED]</td>");
}

TEST_CASE("StreamErrorText reads the message, then the type, of an error member") {
    using smatchet::ai::pure::StreamErrorText;
    CHECK(StreamErrorText(nlohmann::json("boom"), "") == "boom");
    CHECK(StreamErrorText(nlohmann::json({{"message", "m"}, {"type", "t"}}), "") == "m");
    CHECK(StreamErrorText(nlohmann::json({{"message", nullptr}, {"type", "t"}}), "") == "t");
    CHECK(StreamErrorText(nlohmann::json::object(), "") == "provider stream error");
}
