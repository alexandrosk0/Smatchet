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

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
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
    const std::string foreign = R"({"pid":1,"port":50000})"; // another Smatchet on this profile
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
