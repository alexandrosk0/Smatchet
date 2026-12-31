// The real MCP server over loopback HTTP and a real headless AppController: stopping it, replacing it and sharing the
// profile's instance.json. Linked into SmatchetCommandsTests with McpPlugin.cpp itself, so it runs in a build whose
// SMATCHET_WITH_MCP is off too.

#include <doctest/doctest.h>

#include "../../support/TestEnvGuard.h"
#include "McpPlugin.h"

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/MainThreadDispatch.h"
#include "ConfigManager.h"
#include "RetiredPlugins.h"
#include "ScopeExit.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using smatchet::cmd::Command;
using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandResult;

namespace {

constexpr const char* kToken = "lifecycle-test-token";
constexpr std::chrono::seconds kPatience(20);

bool WaitFor(const std::function<bool()>& done, const std::function<void()>& step = nullptr) {
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        if (step) {
            step();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

int FreePort() {
    httplib::Server probe;
    const int port = probe.bind_to_any_port("127.0.0.1");
    probe.stop();
    return port;
}

TrackerConfig ServerConfig(int port) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.McpEnabled = true;
    cfg.McpPort = port;
    cfg.McpAuthToken = kToken;
    return cfg;
}

std::unique_ptr<IPlugin> StartServer(AppController& app, int port) {
    std::unique_ptr<IPlugin> plugin = McpPlugin::CreateStartingWith(port, ServerConfig(port));
    plugin->OnStart(app);
    return plugin;
}

const McpPlugin& AsMcp(const std::unique_ptr<IPlugin>& plugin) { return static_cast<const McpPlugin&>(*plugin); }

bool Running(const std::unique_ptr<IPlugin>& plugin) { return AsMcp(plugin).GetStatus().ServerRunning; }

httplib::Client MakeClient(int port) {
    httplib::Client client("127.0.0.1", port);
    client.set_default_headers({{"X-Smatchet-Token", kToken}});
    client.set_read_timeout(30, 0);
    return client;
}

std::string InstancePath() { return ConfigManager::GetUserDataDirectory() + "instance.json"; }

std::string ReadInstance() {
    std::ifstream in(InstancePath(), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// test.hop answers from the UI thread; `entered` says the call is about to wait for it.
void RegisterHop(AppController& app, std::atomic<bool>& entered) {
    Command c;
    c.Name = "test.hop";
    c.Summary = "Answers from the UI thread.";
    c.Handler = [&app, &entered](const nlohmann::json&, const CommandContext&) {
        entered = true;
        return smatchet::cmd::RunOnUiThreadAsCommandResult(app,
                                                           []() { return CommandResult::Success({{"hopped", true}}); });
    };
    app.Commands().Register(std::move(c));
}

} // namespace

TEST_CASE("replacing the MCP server while a tool call waits for the UI thread does not block that thread (#3031)") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    std::atomic<bool> entered{false};
    RegisterHop(app, entered);
    const int port = FreePort();
    RetiredPlugins retired;
    std::unique_ptr<IPlugin> server = StartServer(app, port);
    REQUIRE(WaitFor([&]() { return Running(server); }));

    std::atomic<bool> answered{false};
    std::string body;
    std::thread caller([&]() {
        httplib::Client client = MakeClient(port);
        const httplib::Result r = client.Post("/mcp/tools/call", R"({"name":"test.hop"})", "application/json");
        body = r ? r->body : std::string();
        answered = true;
    });
    REQUIRE(WaitFor([&]() { return entered.load(); }));

    // This thread is the UI thread: no frame drains the queue until Retire is back. A stop that joined here would
    // wait for the call, which waits for this thread.
    retired.Retire(std::move(server));
    CHECK_FALSE(answered.load());

    std::unique_ptr<IPlugin> replacement = StartServer(app, port); // the port is free although the call still runs
    CHECK(WaitFor([&]() { return Running(replacement); }));
    CHECK_FALSE(answered.load());

    CHECK(WaitFor([&]() { return answered.load(); }, [&]() { app.DrainMainThreadOnce(); }));
    caller.join();
    CHECK(body.find("hopped") != std::string::npos); // the call in flight still got its answer
    retired.JoinAll();
    CHECK(Running(replacement));
    CHECK_FALSE(ReadInstance().empty()); // the old server's stop left the new one's record alone
    replacement->OnStop();
    CHECK(ReadInstance().empty());
}

TEST_CASE("an MCP server stopped right after its start ends, whichever thread came first (#3053)") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    const int port = FreePort();
    for (int i = 0; i < 200; ++i) {
        std::unique_ptr<IPlugin> server = StartServer(app, port);
        if (i % 2 == 1) {
            std::this_thread::sleep_for(std::chrono::microseconds(i * 5)); // move the stop across the bind
        }
        server->OnStop(); // hung for ever when the bind came after it
    }
    CHECK(ReadInstance().empty());
}

TEST_CASE("an MCP server that cannot bind leaves the running one's instance.json alone and asks for a restart") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    httplib::Server other; // another program on the port, with options that would let two servers share it
    const int port = other.bind_to_any_port("127.0.0.1");
    const std::string foreign = R"({"pid":1,"port":20157})"; // gone; no port the system lends out
    std::ofstream(InstancePath(), std::ios::binary) << foreign;

    std::unique_ptr<IPlugin> server = StartServer(app, port);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK_FALSE(Running(server));
    CHECK(ReadInstance() == foreign); // #3055: written only by the server that owns the port
    CHECK_FALSE(server->NeedsRestart(ServerConfig(port)));

    SUBCASE("it takes the port once the other program closes") {
        other.stop();
        CHECK(WaitFor([&]() { return Running(server); }));
        CHECK(ReadInstance() != foreign);
        std::ofstream(InstancePath(), std::ios::binary) << foreign; // the other Smatchet started since
        server->OnStop();
        CHECK(ReadInstance() == foreign); // #3055: only its own record is removed
    }
    SUBCASE("it stops at once while it is still trying") {
        const auto began = std::chrono::steady_clock::now();
        server->OnStop();
        CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(5));
        CHECK(ReadInstance() == foreign);
    }
    std::remove(InstancePath().c_str());
}

TEST_CASE("an MCP server whose port stays busy says it needs a restart and still takes it once free (#3056)") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    const int port = FreePort();
    TrackerConfig cfg = ServerConfig(port);
    McpPlugin server(port);
    server.StartWith(cfg);
    server.SetBindRetryForTest(2, std::chrono::milliseconds(1));
    httplib::Server other;
    REQUIRE(other.bind_to_port("127.0.0.1", port));
    server.OnStart(app);
    CHECK(WaitFor([&]() { return server.NeedsRestart(cfg); }));
    other.stop();
    REQUIRE(WaitFor([&]() { return server.GetStatus().ServerRunning; }));
    CHECK_FALSE(server.NeedsRestart(cfg));
    server.OnStop();
}

TEST_CASE("an MCP server of a spawned instance tries its port once") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    const int port = FreePort();
    const TrackerConfig cfg = ServerConfig(port);
    McpPlugin server(port);
    server.StartWith(cfg);
    server.AcceptSpawnToken();
    server.SetBindRetryForTest(100, std::chrono::milliseconds(5));
    httplib::Server other;
    REQUIRE(other.bind_to_port("127.0.0.1", port));
    server.OnStart(app);
    CHECK(WaitFor([&]() { return server.GetStatus().ListenEnded; }));
    CHECK(server.NeedsRestart(cfg)); // the next settings sync replaces it
    other.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK_FALSE(server.GetStatus().ServerRunning);
    server.OnStop();
}

TEST_CASE("a spawned instance's MCP server takes its spawn token and nothing else") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    const int port = FreePort();
    const std::string spawnToken = "00112233445566778899aabbccddeeff";
    ::setenv("SMATCHET_MCP_SPAWN_TOKEN", spawnToken.c_str(), 1);
    McpPlugin server(port);
    server.StartWith(ServerConfig(port));
    server.AcceptSpawnToken();
    server.OnStart(app);
    ::unsetenv("SMATCHET_MCP_SPAWN_TOKEN"); // the server scrubs it too
    REQUIRE(WaitFor([&]() { return server.GetStatus().ServerRunning; }));

    httplib::Client plain("127.0.0.1", port); // no token
    const auto refused = plain.Get("/mcp/tools/list");
    REQUIRE(refused);
    CHECK(refused->status == 401);

    httplib::Client profile = MakeClient(port); // the profile's own token: not accepted by a spawned instance
    const auto alsoRefused = profile.Get("/mcp/tools/list");
    REQUIRE(alsoRefused);
    CHECK(alsoRefused->status == 401);

    httplib::Client parent("127.0.0.1", port);
    parent.set_default_headers({{"X-Smatchet-Token", spawnToken}});
    const auto served = parent.Get("/mcp/tools/list");
    REQUIRE(served);
    CHECK(served->status == 200);
    server.OnStop();
}

TEST_CASE("an MCP server that replaces a spawned one stops after its quick tries") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    const int port = FreePort();
    McpPlugin server(port);
    server.StartWith(ServerConfig(port));
    server.InheritSpawnToken({"spawn-token-for-this-test", kToken});
    server.SetBindRetryForTest(3, std::chrono::milliseconds(5));
    httplib::Server other;
    REQUIRE(other.bind_to_port("127.0.0.1", port));
    server.OnStart(app);
    CHECK(WaitFor([&]() { return server.GetStatus().ListenEnded; }));
    other.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(5500)); // longer than the 5 s between the slow tries
    CHECK_FALSE(server.GetStatus().ServerRunning);
    server.OnStop();
}

TEST_CASE("a second Smatchet on its own port leaves the record of the one still serving alone (#3055)") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    httplib::Server first;
    const int firstPort = first.bind_to_any_port("127.0.0.1");
    const std::string foreign = R"({"pid":1,"port":)" + std::to_string(firstPort) + "}";
    std::ofstream(InstancePath(), std::ios::binary) << foreign;

    std::unique_ptr<IPlugin> server = StartServer(app, FreePort());
    REQUIRE(WaitFor([&]() { return Running(server); }));
    CHECK(ReadInstance() == foreign);
    server->OnStop();
    CHECK(ReadInstance() == foreign);

    first.stop(); // crashed without removing its record: the next one takes over
    server = StartServer(app, FreePort());
    REQUIRE(WaitFor([&]() { return Running(server); }));
    CHECK(ReadInstance() != foreign);
    server->OnStop();
    CHECK(ReadInstance().empty());
}

TEST_CASE("a client of the SSE transport gets its replies on its stream (#3057)") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    const int port = FreePort();
    std::unique_ptr<IPlugin> server = StartServer(app, port);
    REQUIRE(WaitFor([&]() { return Running(server); }));

    std::mutex streamMutex;
    std::string stream;
    std::atomic<bool> leave{false};
    std::thread reader([&]() {
        httplib::Client client = MakeClient(port);
        client.Get("/mcp/sse", [&](const char* data, std::size_t size) {
            std::lock_guard<std::mutex> lock(streamMutex);
            stream.append(data, size);
            return !leave.load();
        });
    });
    const smatchet::ScopeExit endReader([&]() {
        leave = true;
        if (reader.joinable()) {
            reader.join(); // a failed REQUIRE must not leave it running
        }
    });
    const auto received = [&]() {
        std::lock_guard<std::mutex> lock(streamMutex);
        return stream;
    };
    const std::string prefix = "event: endpoint\ndata: ";
    REQUIRE(WaitFor([&]() { return received().find("\n\n") != std::string::npos; }));
    const std::string head = received();
    REQUIRE(head.compare(0, prefix.size(), prefix) == 0);
    const std::string endpoint = head.substr(prefix.size(), head.find("\n\n") - prefix.size());
    CHECK(endpoint.find("/mcp/messages?sessionId=") == 0);

    const std::string ping = R"({"jsonrpc":"2.0","id":7,"method":"tools/list"})";
    httplib::Client client = MakeClient(port);
    const httplib::Result accepted = client.Post(endpoint, ping, "application/json");
    REQUIRE(accepted);
    CHECK(accepted->status == 202);
    REQUIRE(WaitFor([&]() { return received().find("event: message\ndata: ") != std::string::npos; }));
    REQUIRE(WaitFor([&]() { return received().find("\"id\":7") != std::string::npos; }));

    const httplib::Result broken =
        client.Post(endpoint, R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":null})", "application/json");
    REQUIRE(broken);
    CHECK(broken->status == 202); // the stream is the only place this client looks
    REQUIRE(WaitFor([&]() { return received().find("\"id\":8") != std::string::npos; }));

    int refused = 0; // more requests than one stream may have waiting: each reply frees its place, a failed one too
    for (int id = 100; id < 170; ++id) {
        const std::string tail = id % 2 ? R"(,"method":"tools/list"})" : R"(,"method":"tools/call","params":null})";
        const std::string body = R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + tail;
        const httplib::Result r = client.Post(endpoint, body, "application/json");
        REQUIRE(r);
        refused += r->status == 202 ? 0 : 1;
        const std::string reply = "\"id\":" + std::to_string(id);
        REQUIRE(WaitFor([&]() { return received().find(reply) != std::string::npos; }));
    }
    CHECK(refused == 0);

    const httplib::Result unknown = client.Post("/mcp/messages?sessionId=nope", ping, "application/json");
    REQUIRE(unknown);
    CHECK(unknown->status == 404);
    const httplib::Result direct = client.Post("/mcp/messages", ping, "application/json");
    REQUIRE(direct);
    CHECK(direct->status == 200);
    CHECK(direct->body.find("\"id\":7") != std::string::npos);

    leave = true;
    reader.join(); // ends at the next heartbeat
    CHECK(WaitFor([&]() {
        const httplib::Result r = client.Post(endpoint, ping, "application/json");
        return r && r->status == 404; // the closed stream's session is gone
    }));
    server->OnStop();
}

TEST_CASE("a command result that is not UTF-8 still reaches the MCP client (#3101)") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    Command c;
    c.Name = "test.broken_text";
    c.Summary = "Returns text cut inside a character.";
    c.Handler = [](const nlohmann::json&, const CommandContext&) {
        return CommandResult::Success({{"line", "cut \xC3"}});
    };
    app.Commands().Register(std::move(c));
    const int port = FreePort();
    std::unique_ptr<IPlugin> server = StartServer(app, port);
    REQUIRE(WaitFor([&]() { return Running(server); }));
    httplib::Client client = MakeClient(port);
    const httplib::Result rest = client.Post("/mcp/tools/call", R"({"name":"test.broken_text"})", "application/json");
    REQUIRE(rest);
    CHECK(rest->status == 200);
    CHECK(rest->body.find("cut ") != std::string::npos);
    const httplib::Result rpc = client.Post(
        "/mcp/messages", R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"test.broken_text"}})",
        "application/json");
    REQUIRE(rpc);
    CHECK(rpc->body.find("cut ") != std::string::npos);
    server->OnStop();
}

namespace {

// One SSE client whose reader the test can hold up, as a client that does not read its stream does.
class SseReader {
  public:
    explicit SseReader(int port) {
        thread_ = std::thread([this, port]() {
            httplib::Client client = MakeClient(port);
            client.Get("/mcp/sse", [this](const char* data, std::size_t size) {
                while (hold.load() && !leave.load()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                std::lock_guard<std::mutex> lock(mutex_);
                text_.append(data, size);
                return !leave.load();
            });
        });
    }
    ~SseReader() { Leave(); }
    SseReader(const SseReader&) = delete;
    SseReader& operator=(const SseReader&) = delete;

    void Leave() {
        leave = true;
        if (thread_.joinable()) {
            thread_.join();
        }
    }
    /// The path the stream's first event names; empty until it came.
    std::string Endpoint() {
        const std::string prefix = "event: endpoint\ndata: ";
        std::lock_guard<std::mutex> lock(mutex_);
        const std::size_t end = text_.find("\n\n");
        return end == std::string::npos ? std::string() : text_.substr(prefix.size(), end - prefix.size());
    }

    std::atomic<bool> hold{false};
    std::atomic<bool> leave{false};

  private:
    std::mutex mutex_;
    std::string text_;
    std::thread thread_;
};

std::string CallBody(int id, const char* name) {
    return R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + R"(,"method":"tools/call","params":{"name":")" + name +
           "\"}}";
}

} // namespace

TEST_CASE("a reply whose SSE stream closed during the call comes in the response body (#3057)") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    std::atomic<bool> entered{false};
    std::atomic<bool> go{false};
    Command c;
    c.Name = "test.slow";
    c.Summary = "Answers when the test says so.";
    c.Handler = [&entered, &go](const nlohmann::json&, const CommandContext&) {
        entered = true;
        (void)WaitFor([&go]() { return go.load(); });
        return CommandResult::Success({{"slow", "finished"}});
    };
    app.Commands().Register(std::move(c));
    const int port = FreePort();
    std::unique_ptr<IPlugin> server = StartServer(app, port);
    REQUIRE(WaitFor([&]() { return Running(server); }));
    SseReader reader(port);
    REQUIRE(WaitFor([&]() { return !reader.Endpoint().empty(); }));
    const std::string endpoint = reader.Endpoint();

    int status = 0;
    std::string body;
    std::thread caller([&]() {
        httplib::Client client = MakeClient(port);
        const httplib::Result r = client.Post(endpoint, CallBody(5, "test.slow"), "application/json");
        status = r ? r->status : -1;
        body = r ? r->body : std::string();
    });
    const bool started = WaitFor([&]() { return entered.load(); });
    reader.Leave();
    httplib::Client probe = MakeClient(port);
    const bool closed = WaitFor([&]() {
        const httplib::Result r = probe.Post(endpoint, "{}", "application/json");
        return r && r->status == 404;
    });
    go = true;
    caller.join();
    CHECK(started);
    CHECK(closed);
    CHECK(status == 200);
    CHECK(body.find("finished") != std::string::npos);
    server->OnStop();
}

TEST_CASE("a request to an SSE stream nobody reads is refused before it runs (#3057)") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    std::atomic<int> runs{0};
    Command c;
    c.Name = "test.big";
    c.Summary = "Returns three megabytes.";
    c.Handler = [&runs](const nlohmann::json&, const CommandContext&) {
        ++runs;
        return CommandResult::Success({{"text", std::string(3u * 1024u * 1024u, 'x')}});
    };
    app.Commands().Register(std::move(c));
    const int port = FreePort();
    std::unique_ptr<IPlugin> server = StartServer(app, port);
    REQUIRE(WaitFor([&]() { return Running(server); }));
    SseReader reader(port);
    REQUIRE(WaitFor([&]() { return !reader.Endpoint().empty(); }));
    const std::string endpoint = reader.Endpoint();
    reader.hold = true;

    httplib::Client client = MakeClient(port);
    int accepted = 0;
    int refused = 0;
    for (int id = 1; id <= 20 && refused == 0; ++id) {
        const httplib::Result r = client.Post(endpoint, CallBody(id, "test.big"), "application/json");
        REQUIRE(r);
        ++(r->status == 503 ? refused : accepted);
    }
    CHECK(refused == 1);
    CHECK(runs.load() == accepted);
    reader.Leave();
    server->OnStop();
}
