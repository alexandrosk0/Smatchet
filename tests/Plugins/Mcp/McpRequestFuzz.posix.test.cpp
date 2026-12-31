// Mutated requests against the MCP server's real routes, in this process and without a socket. Raw HTTP bytes go in
// where httplib would hand them over from a connection, so authorization, both tools/call routes, the JSON-RPC methods
// and CommandRegistry::Dispatch all run as they do in an app built without Lua (this lane has none, so the run_lua and
// Lua-tool branches are not here). The commands behind them are this file's own: no built-in one runs, and with no
// tracker domain configured the attachment proxy refuses every host before it fetches.
//
// Every step draws from its own generator, seeded with (seed, step), so a run is the same on every machine and a
// failure prints the request that caused it. A longer local run, best in a build with SMATCHET_SANITIZER=asan:
//   SMATCHET_MCP_FUZZ_STEPS=500000 SMATCHET_MCP_FUZZ_SEED=7 SmatchetCommandsTests -tc="MCP fuzz*"

#include <doctest/doctest.h>

#include "../../support/TestEnvGuard.h"

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "ConfigManager.h"
#include "Json/BoundedJsonParse.h"

#include <cpr/cpr.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace httplib {

// One request in, its reply out.
class MemoryStream final : public Stream {
  public:
    explicit MemoryStream(const std::string& request) : request_(request) {}
    bool is_readable() const override { return true; }
    bool wait_readable() const override { return true; }
    bool wait_writable() const override { return true; }
    ssize_t read(char* ptr, size_t size) override {
        const size_t count = (std::min)(size, request_.size() - position_);
        if (count > 0) {
            std::memcpy(ptr, request_.data() + position_, count);
            position_ += count;
        }
        return static_cast<ssize_t>(count); // 0 at the end: the client closed its side
    }
    ssize_t write(const char* ptr, size_t size) override {
        reply_.append(ptr, size);
        return static_cast<ssize_t>(size);
    }
    void get_remote_ip_and_port(std::string&, int&) const override {}
    void get_local_ip_and_port(std::string&, int&) const override {}
    socket_t socket() const override { return INVALID_SOCKET; }
    time_t duration() const override { return 0; }
    const std::string& Reply() const { return reply_; }

  private:
    const std::string& request_;
    size_t position_ = 0;
    std::string reply_;
};

// httplib's server with everything that touches a socket replaced. The plugin holds it by its own type, so these
// members hide the base's non-virtual ones; routing, parsing and reply writing stay httplib's.
class InProcessServer : public Server {
  public:
    // The server that is between listen_after_bind and stop; waits for the plugin's listen thread to get there.
    static InProcessServer& WaitForListening() {
        std::unique_lock<std::mutex> lock(Mutex());
        if (!Changed().wait_for(lock, std::chrono::seconds(20), []() { return Listening() != nullptr; })) {
            throw std::runtime_error("the MCP server never listened");
        }
        return *Listening();
    }

    bool bind_to_port(const std::string&, int, int = 0) { return true; }
    bool listen_after_bind() {
        std::unique_lock<std::mutex> lock(Mutex());
        Listening() = this;
        Changed().notify_all();
        Changed().wait(lock, [this]() { return stopped_; });
        Listening() = nullptr;
        return true;
    }
    bool is_running() const {
        std::lock_guard<std::mutex> lock(Mutex());
        return Listening() == this;
    }
    void stop() {
        std::lock_guard<std::mutex> lock(Mutex());
        stopped_ = true;
        Changed().notify_all();
    }

    std::string Answer(const std::string& request, const std::string& remote) {
        MemoryStream stream(request);
        bool closed = false;
        process_request(stream, remote, 50000, "127.0.0.1", 42360, true, closed, nullptr);
        return stream.Reply();
    }

  private:
    static std::mutex& Mutex() {
        static std::mutex mutex;
        return mutex;
    }
    static std::condition_variable& Changed() {
        static std::condition_variable changed;
        return changed;
    }
    static InProcessServer*& Listening() {
        static InProcessServer* listening = nullptr;
        return listening;
    }
    bool stopped_ = false;
};

} // namespace httplib

// The plugin's own source, built on the server above. The class gets another name, so this binary may also link the
// real plugin. The core this lane links is built with SMATCHET_WITH_MCP off and lacks the two activity-panel calls:
// the first still builds its line, both then do nothing that matters.
#define Server InProcessServer
#define McpPlugin McpPluginInProcess
#define AppendMcpActivity(line) Commands().Contains(line)
#define NotifyMcpClientHttpActivity() Commands()
#include "../../../Source/Plugins/Mcp/McpPlugin.cpp"
#undef NotifyMcpClientHttpActivity
#undef AppendMcpActivity
#undef McpPlugin
#undef Server

namespace {

using nlohmann::json;
using smatchet::cmd::Command;
using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandResult;
using smatchet::cmd::CommandSource;
using smatchet::cmd::ParamSpec;
using smatchet::cmd::ParamType;

constexpr const char* kToken =
    "fuzz-token-fuzz-token-fuzz-token"; // long enough that the wrong-token limit never blocks it
constexpr const char* kLocal = "127.0.0.1";
constexpr std::size_t kMaxText = 32;

unsigned long FromEnvironment(const char* name, unsigned long fallback) {
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0' ? std::strtoul(value, nullptr, 10) : fallback;
}

// What the commands saw. `Violation` is the first call that should not have reached its handler as it did.
struct CallLog {
    int Args = 0;
    int Destroyed = 0;
    int Other = 0;
    std::string Violation;

    int Total() const { return Args + Destroyed + Other; }
    void Refuse(const std::string& why) {
        ++Other;
        if (Violation.empty()) {
            Violation = why;
        }
    }
    void Expect(bool holds, const std::string& what) {
        if (!holds && Violation.empty()) {
            Violation = what;
        }
    }
};

ParamSpec Param(const char* name, ParamType type) {
    ParamSpec p;
    p.Name = name;
    p.Type = type;
    p.Description = "Fuzz parameter.";
    return p;
}

// Signed and unsigned apart: read as signed, 2^64 - 1 is -1 and would look like a value within the bounds.
bool IsCountWithinBounds(const json& v) {
    if (v.is_number_unsigned()) {
        return v.get<unsigned long long>() <= 10;
    }
    return v.is_number_integer() && v.get<long long>() >= -5 && v.get<long long>() <= 10;
}

// Whatever a client sends, a handler gets arguments of the declared types and bounds.
void CheckArguments(const json& args, const CommandContext& ctx, CallLog& log) {
    ++log.Args;
    log.Expect(ctx.Source == CommandSource::Mcp, "the source is not MCP");
    log.Expect(!ctx.McpLuaAllowed, "Lua is allowed");
    log.Expect(args.is_object() && args.contains("text"), "a required argument is missing");
    if (!args.is_object() || !args.contains("text")) {
        return;
    }
    log.Expect(args["text"].is_string() && args["text"].get_ref<const std::string&>().size() <= kMaxText,
               "text is not a string within its length");
    const auto is = [&args](const char* name, bool (*holds)(const json&)) {
        const auto it = args.find(name);
        return it == args.end() || it->is_null() || holds(*it);
    };
    log.Expect(is("count", IsCountWithinBounds), "count is not an integer within its bounds");
    log.Expect(is("flag", [](const json& v) { return v.is_boolean(); }), "flag is not a bool");
    log.Expect(is("ratio", [](const json& v) { return v.is_number(); }), "ratio is not a number");
    log.Expect(is("mode", [](const json& v) { return v == "fast" || v == "slow"; }), "mode is not an enum value");
}

void RegisterCommands(smatchet::cmd::CommandRegistry& registry, CallLog& log) {
    Command args;
    args.Name = "fuzz.args";
    args.Summary = "Checks and echoes its arguments.";
    args.Aliases = {"fuzz_args_alias"};
    args.Params = {Param("text", ParamType::String),  Param("count", ParamType::Int),   Param("flag", ParamType::Bool),
                   Param("ratio", ParamType::Number), Param("mode", ParamType::String), Param("blob", ParamType::Json)};
    args.Params[0].Required = true;
    args.Params[0].MaxLen = kMaxText;
    args.Params[1].MinInt = std::make_shared<long long>(-5);
    args.Params[1].MaxInt = std::make_shared<long long>(10);
    args.Params[4].Enum = {"fast", "slow"};
    args.Handler = [&log](const json& given, const CommandContext& ctx) {
        CheckArguments(given, ctx, log);
        return CommandResult::Success(given);
    };
    registry.Register(std::move(args));

    Command destroy;
    destroy.Name = "fuzz.destroy";
    destroy.Summary = "Destructive.";
    destroy.Destructive = true;
    destroy.DryRunSupported = true;
    destroy.Handler = [&log](const json&, const CommandContext& ctx) {
        ++log.Destroyed;
        log.Expect(ctx.ConfirmedDestructive || ctx.DryRun, "a destructive command ran unconfirmed");
        return CommandResult::Success(json::object());
    };
    registry.Register(std::move(destroy));

    Command local;
    local.Name = "fuzz.local";
    local.Summary = "For the person at the keyboard only.";
    local.LocalUserOnly = true;
    local.Handler = [&log](const json&, const CommandContext&) {
        log.Refuse("a local-user-only command ran");
        return CommandResult::Success(json::object());
    };
    registry.Register(std::move(local));

    Command lua;
    lua.Name = "fuzz.lua";
    lua.Summary = "Evaluates Lua.";
    lua.EvaluatesLua = true;
    lua.Handler = [&log](const json&, const CommandContext&) {
        log.Refuse("a command that evaluates Lua ran");
        return CommandResult::Success(json::object());
    };
    registry.Register(std::move(lua));

    Command broken;
    broken.Name = "fuzz.throw";
    broken.Summary = "Throws.";
    broken.Handler = [&log](const json&, const CommandContext&) -> CommandResult {
        ++log.Other;
        throw std::runtime_error("the handler failed");
    };
    registry.Register(std::move(broken));
}

struct Reply {
    int Status = 0; ///< 0 when the server closed the connection without an answer
    std::string Body;
};

// The final reply: an interim "100 Continue" is skipped.
Reply ParseReply(const std::string& raw) {
    Reply reply;
    std::size_t at = 0;
    while (raw.compare(at, 9, "HTTP/1.1 ") == 0) {
        reply.Status = std::atoi(raw.c_str() + at + 9);
        const std::size_t end = raw.find("\r\n\r\n", at);
        if (end == std::string::npos) {
            break;
        }
        at = end + 4;
        if (reply.Status != 100) {
            break;
        }
    }
    reply.Body = raw.substr(at);
    return reply;
}

class Fixture {
  public:
    Fixture() {
        std::ofstream(env_.DirWithSep() + "smatchet_config.json", std::ios::binary | std::ios::trunc)
            << json{{"read_only_mode", false}, {"mcp_tools_call_rate_burst", 1000000000}}.dump();
        ConfigManager::InvalidateCache();
        TrackerConfig cfg = ConfigManager::Load();
        // No tracker, so no request can make the attachment proxy reach the network.
        REQUIRE(cfg.Domain.empty());
        REQUIRE_FALSE(cfg.McpAllowRemote);
        cfg.McpAuthToken = kToken;
        cfg.McpAllowLuaExecution = false;
        RegisterCommands(app_.Commands(), log_);
        plugin_ = McpPluginInProcess::CreateStartingWith(42360, cfg);
        plugin_->OnStart(app_);
        server_ = &httplib::InProcessServer::WaitForListening();
        // GET /mcp/sse stays open until the server stops, which an in-memory client can never ask for.
        server_->set_pre_routing_handler([](const httplib::Request& req, httplib::Response& res) {
            if (req.path == SmatchetDefaults::Mcp::kSsePath && (req.method == "GET" || req.method == "HEAD")) {
                res.status = 204;
                return httplib::Server::HandlerResponse::Handled;
            }
            return httplib::Server::HandlerResponse::Unhandled;
        });
    }
    ~Fixture() { plugin_->OnStop(); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    Reply Send(const std::string& request, const std::string& remote = kLocal) {
        try {
            return ParseReply(server_->Answer(request, remote));
        } catch (const std::exception& e) {
            log_.Refuse(std::string("an exception left the request handling: ") + e.what());
            return Reply();
        }
    }
    const CallLog& Log() const { return log_; }

  private:
    smatchet_tests::TestEnvGuard env_;
    CallLog log_;
    AppController app_;
    std::unique_ptr<IPlugin> plugin_;
    httplib::InProcessServer* server_ = nullptr;
};

class Random {
  public:
    Random(unsigned long seed, unsigned long step) {
        std::seed_seq mix{static_cast<std::uint32_t>(seed), static_cast<std::uint32_t>(step)};
        engine_.seed(mix);
    }
    // Below `bound`, which is not 0. Not std::uniform_int_distribution: its result differs between standard libraries.
    std::size_t Below(std::size_t bound) { return static_cast<std::size_t>(engine_()) % bound; }
    bool OneIn(std::size_t n) { return Below(n) == 0; }
    template <typename T> const T& Pick(const std::vector<T>& from) { return from[Below(from.size())]; }

  private:
    std::mt19937 engine_;
};

std::string Accents(std::size_t count) {
    std::string text;
    for (std::size_t i = 0; i < count; ++i) {
        text += "\xC3\xA9";
    }
    return text;
}

const std::vector<json>& OddValues() {
    static const std::vector<json> values = {nullptr,
                                             true,
                                             false,
                                             0,
                                             -1,
                                             11,
                                             (std::numeric_limits<long long>::min)(),
                                             (std::numeric_limits<unsigned long long>::max)(),
                                             1e77,
                                             -1e308,
                                             0.5,
                                             json::array(),
                                             json::object(),
                                             json::array({1, json::array({nullptr})}),
                                             "",
                                             "true",
                                             "false",
                                             "1",
                                             "9223372036854775808",
                                             "-1e999",
                                             "nan",
                                             "[[[[1]]]]",
                                             "{\"a\":",
                                             "fast",
                                             std::string("a\0b", 3),
                                             std::string(33, 'x'),
                                             std::string(5000, 'y'),
                                             "x" + Accents(200),
                                             "fuzz.args",
                                             "fuzz_args_alias",
                                             "fuzz.destroy",
                                             "fuzz.local",
                                             "fuzz.lua",
                                             "fuzz.throw",
                                             "fuzz.arg",
                                             "run_lua",
                                             "list_active_tickets",
                                             "search_active_tickets",
                                             "tools/call",
                                             "tools/list",
                                             "resources/read",
                                             "initialize",
                                             "smatchet://commands"};
    return values;
}

const std::vector<std::string>& KnownKeys() {
    static const std::vector<std::string> keys = {
        "id",   "method", "params",    "name",      "arguments",    "text",  "count",
        "flag", "ratio",  "mode",      "blob",      "uri",          "query", "protocolVersion",
        "code", "args",   "__confirm", "__dry_run", "__timeout_ms", "",      "text\n"};
    return keys;
}

// Every value in the document, without recursion: a mutated document may be deep.
std::vector<json*> Nodes(json& document) {
    std::vector<json*> nodes{&document};
    for (std::size_t i = 0; i < nodes.size() && nodes.size() < 256; ++i) {
        if (nodes[i]->is_structured()) {
            for (json& child : *nodes[i]) {
                nodes.push_back(&child);
            }
        }
    }
    return nodes;
}

void MutateDocument(json& document, Random& random) {
    const std::vector<json*> nodes = Nodes(document);
    json& node = *random.Pick(nodes);
    switch (random.Below(5)) {
    case 0:
    case 1:
        node = random.Pick(OddValues());
        break;
    case 2:
        if (node.is_object()) {
            const std::string& key = random.Pick(KnownKeys()); // drawn first: `a[draw] = draw` has no fixed order
            node[key] = random.Pick(OddValues());
        } else if (node.is_array()) {
            node.push_back(random.Pick(OddValues()));
        }
        break;
    case 3:
        if (node.is_object() && !node.empty()) {
            auto it = node.begin();
            std::advance(it, static_cast<std::ptrdiff_t>(random.Below(node.size())));
            node.erase(it);
        }
        break;
    default: {
        json wrapped = std::move(node);
        for (std::size_t depth = random.Below(80); depth > 0; --depth) {
            json outer = random.OneIn(2) ? json::array() : json::object();
            if (outer.is_array()) {
                outer.push_back(std::move(wrapped));
            } else {
                outer["blob"] = std::move(wrapped);
            }
            wrapped = std::move(outer);
        }
        node = std::move(wrapped);
        break;
    }
    }
}

void MutateBytes(std::string& bytes, Random& random) {
    static const std::vector<std::string> pieces = {"\"",
                                                    "\\",
                                                    "\\u0000",
                                                    "\\ud800",
                                                    "{",
                                                    "}",
                                                    "[",
                                                    "]",
                                                    ",",
                                                    ":",
                                                    "\r\n",
                                                    "\n",
                                                    "\r\n\r\n",
                                                    " ",
                                                    "%00",
                                                    "%2e",
                                                    "%",
                                                    "?",
                                                    "#",
                                                    "/",
                                                    "\xC3",
                                                    "\xFF",
                                                    "null",
                                                    "1e999",
                                                    "-",
                                                    std::string(1, '\0'),
                                                    std::string(300, '[')};
    const std::size_t at = random.Below(bytes.size() + 1);
    const std::size_t count = random.Below(8) + 1;
    switch (random.Below(6)) {
    case 0:
        if (at < bytes.size()) {
            bytes[at] = static_cast<char>(static_cast<unsigned char>(bytes[at]) ^ (1u << random.Below(8)));
        }
        break;
    case 1:
        bytes.insert(at, random.Pick(pieces));
        break;
    case 2:
        bytes.erase(at, count);
        break;
    case 3:
        bytes.insert(at, bytes.substr(random.Below(bytes.size() + 1), count * 8));
        break;
    case 4:
        bytes.resize(at);
        break;
    default:
        bytes.insert(at, 1, static_cast<char>(random.Below(256)));
        break;
    }
}

std::string Post(const std::string& target, const std::string& body, const std::string& token = kToken) {
    return "POST " + target + " HTTP/1.1\r\nHost: 127.0.0.1:42360\r\nX-Smatchet-Token: " + token +
           "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

std::string Get(const std::string& target) {
    return "GET " + target + " HTTP/1.1\r\nHost: 127.0.0.1:42360\r\nX-Smatchet-Token: " + kToken + "\r\n\r\n";
}

const std::vector<json>& ToolCalls() {
    static const std::vector<json> calls = {
        {{"name", "fuzz.args"},
         {"arguments",
          {{"text", "hello"},
           {"count", 3},
           {"flag", true},
           {"ratio", 0.5},
           {"mode", "fast"},
           {"blob", {{"a", {1, 2}}}}}}},
        {{"name", "fuzz_args_alias"}, {"arguments", {{"text", "hello"}, {"count", "7"}, {"blob", "[1,{\"a\":null}]"}}}},
        {{"name", "fuzz.destroy"}, {"arguments", {{"__confirm", true}}}},
        {{"name", "fuzz.destroy"}, {"arguments", {{"__dry_run", true}, {"__timeout_ms", 5}}}},
        {{"name", "fuzz.destroy"}, {"arguments", json::object()}},
        {{"name", "fuzz.local"}, {"arguments", {{"__confirm", true}}}},
        {{"name", "fuzz.lua"}, {"arguments", {{"code", "return 1"}}}},
        {{"name", "fuzz.throw"}, {"arguments", json::object()}},
        {{"name", "run_lua"}, {"arguments", {{"mode", "snippet"}, {"code", "return 1"}, {"args", json::object()}}}},
        {{"name", "list_active_tickets"}, {"arguments", json::object()}},
        {{"name", "search_active_tickets"}, {"arguments", {{"query", "a"}}}},
        {{"name", "no.such.command"}, {"arguments", {{"key", "x"}}}}};
    return calls;
}

struct Request {
    bool JsonRpc = false;
    std::string Target;
    std::string Body;
};

Request NewRequest(Random& random) {
    Request request;
    request.JsonRpc = !random.OneIn(3);
    json document = random.Pick(ToolCalls());
    if (request.JsonRpc) {
        request.Target = random.OneIn(2) ? "/mcp/messages" : SmatchetDefaults::Mcp::kSsePath;
        static const std::vector<json> others = {
            {{"method", "initialize"}, {"params", {{"protocolVersion", "2024-11-05"}}}},
            {{"method", "tools/list"}},
            {{"method", "resources/list"}},
            {{"method", "resources/read"}, {"params", {{"uri", "smatchet://commands"}}}},
            {{"method", "no/such/method"}}};
        document =
            random.OneIn(3) ? random.Pick(others) : json{{"method", "tools/call"}, {"params", std::move(document)}};
        document["jsonrpc"] = "2.0";
        if (!random.OneIn(8)) {
            document["id"] = random.OneIn(2) ? json(random.Below(1000)) : json("request-1");
        }
    } else {
        request.Target = "/mcp/tools/call";
    }
    for (std::size_t n = random.Below(4); n > 0; --n) {
        MutateDocument(document, random);
    }
    request.Body = document.dump();
    if (random.OneIn(4)) {
        for (std::size_t n = random.Below(4) + 1; n > 0; --n) {
            MutateBytes(request.Body, random);
        }
    }
    return request;
}

json ParsedOrDiscarded(const std::string& text) {
    std::string error;
    json document = smatchet::json_safe::ParseBounded(text, error, 8u * 1024u * 1024u);
    return error.empty() ? document : json(json::value_t::discarded);
}

bool HasTrue(const json& arguments, const char* key) {
    const auto it = arguments.find(key);
    return it != arguments.end() && it->is_boolean() && it->get<bool>();
}

bool IsAbsentOr(const json& object, const char* key, bool (json::*isType)() const) {
    const auto it = object.find(key);
    return it == object.end() || ((*it).*isType)();
}

// A `tools/call` payload whose fields all have the type the server reads them as, whatever their values.
bool IsWellTypedCall(const json& call) {
    if (!call.is_object() || !IsAbsentOr(call, "name", &json::is_string) ||
        !IsAbsentOr(call, "arguments", &json::is_object)) {
        return false;
    }
    const json arguments = call.value("arguments", json::object());
    return IsAbsentOr(arguments, "__confirm", &json::is_boolean) &&
           IsAbsentOr(arguments, "__dry_run", &json::is_boolean) && IsAbsentOr(arguments, "query", &json::is_string);
}

bool IsWellTypedJsonRpc(const json& sent) {
    if (!sent.is_object() || !IsAbsentOr(sent, "method", &json::is_string) ||
        !IsAbsentOr(sent, "params", &json::is_object)) {
        return false;
    }
    const json params = sent.value("params", json::object());
    return IsAbsentOr(params, "protocolVersion", &json::is_string) && IsAbsentOr(params, "uri", &json::is_string) &&
           IsWellTypedCall(params);
}

// #3058: a resource URI over 120 bytes is cut for the error message, and a cut inside a character fails the reply.
// Remove with that issue's fix.
bool IsKnownCutCharacter(const json& sent, const std::string& reply) {
    return sent.value("method", json()) == "resources/read" && reply.find("type_error.316") != std::string::npos &&
           sent.value("params", json::object()).value("uri", std::string()).size() > 120;
}

// What is wrong with a JSON-RPC reply to `sent`; empty when nothing is.
std::string JsonRpcProblem(const json& sent, const Reply& reply) {
    const bool wellTyped = IsWellTypedJsonRpc(sent);
    if (sent.is_object() && !sent.contains("id") && (wellTyped || reply.Status == 200)) {
        return reply.Status == 200 && reply.Body.empty() ? "" : "a notification got a reply";
    }
    const json answer = ParsedOrDiscarded(reply.Body);
    if (!answer.is_object() || answer.value("jsonrpc", json()) != "2.0") {
        return "the reply is not a JSON-RPC object";
    }
    if (answer.contains("result") == answer.contains("error")) {
        return "the reply needs exactly one of result and error";
    }
    if (answer.contains("error") && !answer["error"].value("code", json()).is_number_integer()) {
        return "the error has no code";
    }
    if (reply.Status == 400) {
        if (!answer.contains("error")) {
            return "HTTP 400 with a result";
        }
        return wellTyped && !IsKnownCutCharacter(sent, reply.Body) ? "a well-formed request got HTTP 400" : "";
    }
    if (!sent.is_object()) {
        return "a request that is not an object was accepted";
    }
    return answer.value("id", json()) == sent["id"] ? "" : "the reply answers another id";
}

std::string RestProblem(const json& sent, const Reply& reply) {
    const json answer = ParsedOrDiscarded(reply.Body);
    if (!answer.is_object()) {
        return "the reply is not a JSON object";
    }
    if (reply.Status == 400) {
        if (answer.value("isError", json()) != true) {
            return "HTTP 400 without isError";
        }
        return IsWellTypedCall(sent) ? "a well-formed request got HTTP 400" : "";
    }
    const json content = answer.value("content", json());
    if (!content.is_array() || content.size() != 1 || !content[0].is_object() ||
        !content[0].value("text", json()).is_string()) {
        return "the reply has no text content";
    }
    const json envelope = ParsedOrDiscarded(content[0]["text"].get<std::string>());
    return envelope.is_object() && envelope.value("ok", json()).is_boolean() ? "" : "the text is no command envelope";
}

std::string Problem(const Request& request, const Reply& reply, const CallLog& before, const CallLog& after) {
    if (!after.Violation.empty()) {
        return after.Violation;
    }
    if (reply.Status != 200 && reply.Status != 400) {
        return "unexpected HTTP status " + std::to_string(reply.Status);
    }
    if (reply.Body.find(kToken) != std::string::npos) {
        return "the reply holds the auth token";
    }
    const json sent = ParsedOrDiscarded(request.Body);
    if (after.Total() > before.Total()) {
        if (after.Total() - before.Total() > 1) {
            return "one request ran more than one command";
        }
        if (reply.Status != 200) {
            return "a command ran and the reply says the request was not read";
        }
        if (!sent.is_object() || (request.JsonRpc && !sent.contains("id"))) {
            return "a command ran for a request that must not run one";
        }
        const json call = request.JsonRpc ? sent.value("params", json::object()) : sent;
        const json arguments = call.is_object() ? call.value("arguments", json::object()) : json::object();
        if (after.Destroyed > before.Destroyed &&
            !(arguments.is_object() && (HasTrue(arguments, "__confirm") || HasTrue(arguments, "__dry_run")))) {
            return "a destructive command ran although the request does not confirm it";
        }
    }
    return request.JsonRpc ? JsonRpcProblem(sent, reply) : RestProblem(sent, reply);
}

std::string Printable(const std::string& bytes) {
    static const char* const digits = "0123456789abcdef";
    std::string text;
    for (const char c : bytes.substr(0, 4000)) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u >= 0x20 && u < 0x7F) {
            text += c;
        } else {
            text += "\\x";
            text += digits[u >> 4];
            text += digits[u & 15];
        }
    }
    return text;
}

void Report(const std::string& problem, unsigned long seed, unsigned long step, const std::string& request,
            const Reply& reply) {
    FAIL("seed " << seed << " step " << step << ": " << problem << "\nrequest: " << Printable(request) << "\nreply "
                 << reply.Status << ": " << Printable(reply.Body));
}

} // namespace

TEST_CASE("MCP fuzz: the unmutated requests reach what they name") {
    Fixture f;
    const Reply rest = f.Send(Post("/mcp/tools/call", ToolCalls()[0].dump()));
    CHECK(rest.Status == 200);
    CHECK(rest.Body.find("hello") != std::string::npos);
    CHECK(f.Log().Args == 1);
    const json call = {{"jsonrpc", "2.0"}, {"id", 4}, {"method", "tools/call"}, {"params", ToolCalls()[1]}};
    CHECK(f.Send(Post("/mcp/messages", call.dump())).Status == 200);
    CHECK(f.Log().Args == 2);
    CHECK(f.Send(Post("/mcp/tools/call", ToolCalls()[2].dump())).Status == 200);
    CHECK(f.Log().Destroyed == 1);
    f.Send(Post("/mcp/tools/call", ToolCalls()[4].dump())); // no __confirm
    CHECK(f.Log().Destroyed == 1);
    CHECK(f.Send(Get("/mcp/tools/list")).Body.find("fuzz.args") != std::string::npos);
    CHECK(f.Send(Get("/mcp/list_tickets")).Body == "[]");
    CHECK(f.Send(Get("/mcp/attachment_proxy?url=https://api.media.atlassian.com/x")).Status == 403);
    CHECK(f.Send(Post("/mcp/tools/call", std::string(1024 * 1024 + 1, ' '))).Status == 413);
    CHECK(f.Log().Violation.empty());
}

TEST_CASE("MCP fuzz: mutated tool calls and JSON-RPC requests") {
    Fixture f;
    const unsigned long seed = FromEnvironment("SMATCHET_MCP_FUZZ_SEED", 1);
    const unsigned long steps = FromEnvironment("SMATCHET_MCP_FUZZ_STEPS", 6000);
    unsigned long accepted = 0;
    for (unsigned long step = 0; step < steps; ++step) {
        Random random(seed, step);
        const Request request = NewRequest(random);
        const CallLog before = f.Log();
        const Reply reply = f.Send(Post(request.Target, request.Body));
        accepted += reply.Status == 200 ? 1 : 0;
        const std::string problem = Problem(request, reply, before, f.Log());
        if (!problem.empty()) {
            Report(problem, seed, step, request.Target + " " + request.Body, reply);
        }
    }
    // The mutations must leave enough of a request standing to get past the parser and into the commands.
    CHECK(accepted > steps / 4);
    CHECK(static_cast<unsigned long>(f.Log().Args) > steps / 50);
    CHECK(static_cast<unsigned long>(f.Log().Destroyed) > steps / 200);
}

TEST_CASE("MCP fuzz: mutated HTTP requests") {
    Fixture f;
    const unsigned long seed = FromEnvironment("SMATCHET_MCP_FUZZ_SEED", 1);
    const unsigned long steps = FromEnvironment("SMATCHET_MCP_FUZZ_STEPS", 6000);
    const std::vector<std::string> requests = {
        Post("/mcp/tools/call", ToolCalls()[0].dump()),
        Post("/mcp/messages", json{{"id", 1}, {"method", "tools/call"}, {"params", ToolCalls()[2]}}.dump()),
        Get("/mcp/tools/list")};
    const std::vector<std::string> targets = {"/mcp/tools/list",
                                              "/mcp/list_tickets",
                                              "/mcp/search?q=abc%20def",
                                              "/mcp/spawn-ready?nonce=0123456789abcdef0123456789abcdef",
                                              "/mcp/attachment_proxy?url=https%3A%2F%2Fapi.media.atlassian.com%2Ffile",
                                              "/mcp/attachment_proxy?url=https://user@tracker.example:443/a%00b"};
    unsigned long reached = 0;
    for (unsigned long step = 0; step < steps; ++step) {
        Random random(seed, step);
        std::string request;
        if (random.OneIn(2)) { // only the path and query: a damaged head seldom gets past httplib to a route
            std::string target = random.Pick(targets);
            for (std::size_t n = random.Below(3) + 1; n > 0; --n) {
                MutateBytes(target, random);
            }
            request = Get(target);
        } else {
            request = random.Pick(requests);
            MutateBytes(request, random);
        }
        const int before = f.Log().Total();
        const Reply reply = f.Send(request);
        // httplib refuses a request with an empty body, and Authorize with a text that names MCP; the rest is a
        // route's.
        const bool refused =
            reply.Body.empty() || reply.Body.compare(0, 4, "MCP ") == 0 || reply.Status == 401 || reply.Status == 429;
        reached += refused ? 0 : 1;
        std::string problem = f.Log().Violation;
        if (reply.Status == 500 || reply.Status == 502) { // 502: the attachment proxy fetched something
            problem = "HTTP " + std::to_string(reply.Status);
        } else if (reply.Body.find(kToken) != std::string::npos) {
            problem = "the reply holds the auth token";
        } else if ((f.Log().Total() > before || reply.Status == 200) && request.find(kToken) == std::string::npos) {
            problem = "a request without the token was served";
        }
        if (!problem.empty()) {
            Report(problem, seed, step, request, reply);
        }
    }
    CHECK(reached > steps / 10);
}

TEST_CASE("MCP fuzz: a request that may not call the server never runs a command") {
    Fixture f;
    const unsigned long seed = FromEnvironment("SMATCHET_MCP_FUZZ_SEED", 1);
    const unsigned long steps = FromEnvironment("SMATCHET_MCP_FUZZ_STEPS", 6000) / 4;
    for (unsigned long step = 0; step < steps; ++step) {
        Random random(seed, step);
        const Request drawn = NewRequest(random);
        std::string token = kToken;
        std::string origin;
        std::string host = "127.0.0.1:42360";
        switch (random.Below(4)) {
        case 0:
            token.clear();
            break;
        case 1:
            token[random.Below(token.size())] = '!';
            break;
        case 2:
            origin =
                "Origin: http://" + std::string(random.OneIn(2) ? "evil.example" : "127.0.0.1.evil.example") + "\r\n";
            break;
        default:
            host = random.OneIn(2) ? "evil.example:42360" : "127.0.0.1.evil.example";
            break;
        }
        const std::string request =
            "POST " + drawn.Target + " HTTP/1.1\r\nHost: " + host + "\r\n" + origin + "X-Smatchet-Token: " + token +
            "\r\nContent-Length: " + std::to_string(drawn.Body.size()) + "\r\n\r\n" + drawn.Body;
        const Reply reply = f.Send(request);
        const bool denied = reply.Status == 401 || reply.Status == 403 || reply.Status == 429;
        if (!denied || f.Log().Total() != 0 || !f.Log().Violation.empty()) {
            Report("not refused", seed, step, request, reply);
        }
    }
}
