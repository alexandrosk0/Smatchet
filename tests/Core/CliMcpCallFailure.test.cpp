// What a CLI tool call without an HTTP response is reported as (#3199): only a call that reached nobody may be
// called "not connected". Runs a real httplib client against a loopback server, so the error values are the
// library's own.

#include <doctest/doctest.h>

#include "CliMcpCallFailure.h"

#include <atomic>
#include <chrono>
#include <thread>

using std::chrono::milliseconds;
using std::chrono::seconds;

using smatchet::cli::ClassifyMcpCallFailure;
using smatchet::cli::McpCallFailure;
using smatchet::cli::McpCallReadTimeoutSec;

namespace {

/// A loopback server whose handler blocks until Release() (or destruction).
class SlowServer {
  public:
    SlowServer() {
        server_.Post("/call", [this](const httplib::Request&, httplib::Response& res) {
            while (!released_.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            res.set_content("{}", "application/json");
        });
        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this] { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }
    ~SlowServer() {
        released_.store(true);
        server_.stop();
        thread_.join();
    }
    SlowServer(const SlowServer&) = delete;
    SlowServer& operator=(const SlowServer&) = delete;

    int Port() const { return port_; }

  private:
    httplib::Server server_;
    std::atomic<bool> released_{false};
    std::thread thread_;
    int port_ = 0;
};

} // namespace

TEST_CASE("CLI: a command that outlasts the read timeout is a timeout, not a missing server") {
    SlowServer server;
    httplib::Client client("127.0.0.1", server.Port());
    client.set_connection_timeout(2, 0);
    client.set_read_timeout(0, 200000);
    milliseconds elapsed{0};
    const auto res =
        smatchet::cli::TimedMcpCall([&] { return client.Post("/call", "{}", "application/json"); }, elapsed);
    REQUIRE_FALSE(static_cast<bool>(res));
    CHECK(ClassifyMcpCallFailure(res.error(), elapsed, milliseconds(200)) == McpCallFailure::TimedOut);
}

TEST_CASE("CLI: nobody listening is not-connected") {
    int freePort = 0;
    {
        SlowServer server;
        freePort = server.Port();
    }
    httplib::Client client("127.0.0.1", freePort);
    client.set_connection_timeout(2, 0);
    const auto res = client.Post("/call", "{}", "application/json");
    REQUIRE_FALSE(static_cast<bool>(res));
    CHECK(ClassifyMcpCallFailure(res.error(), milliseconds(0), seconds(30)) == McpCallFailure::NotConnected);
}

TEST_CASE("CLI: a program that holds the port without answering is told from a server and from a free port") {
    using smatchet::cli::McpListener;
    using smatchet::cli::ProbeMcpListener;

    httplib::Server silent; // takes connections from bind on, and never serves one
    const int silentPort = silent.bind_to_any_port("127.0.0.1");
    REQUIRE(silentPort > 0);
    CHECK(ProbeMcpListener("127.0.0.1", silentPort, milliseconds(200)) == McpListener::Silent);
    silent.stop();

    int freePort = 0;
    {
        SlowServer server; // has no answer for "/" but 404, and that is an answer
        freePort = server.Port();
        CHECK(ProbeMcpListener("127.0.0.1", freePort, seconds(5)) == McpListener::Answers);
    }
    CHECK(ProbeMcpListener("127.0.0.1", freePort, seconds(5)) == McpListener::None);
}

TEST_CASE("CLI: errors after the connection was made are not not-connected") {
    const auto classify = [](httplib::Error error) {
        return ClassifyMcpCallFailure(error, milliseconds(100), seconds(30));
    };
    CHECK(classify(httplib::Error::Read) == McpCallFailure::ConnectionLost);
    CHECK(ClassifyMcpCallFailure(httplib::Error::Read, milliseconds(29985), seconds(30)) == McpCallFailure::TimedOut);
    CHECK(classify(httplib::Error::Write) == McpCallFailure::ConnectionLost);
    CHECK(classify(httplib::Error::ConnectionClosed) == McpCallFailure::ConnectionLost);
    CHECK(classify(httplib::Error::ConnectionTimeout) == McpCallFailure::NotConnected);
}

TEST_CASE("CLI: without --timeout the read timeout outlasts the longest command wait") {
    CHECK(McpCallReadTimeoutSec(0) > 5 * 60); // cache.recreate waits 5 minutes
    CHECK(McpCallReadTimeoutSec(1000) == 6);
    CHECK(McpCallReadTimeoutSec(600000) == 605);
}
