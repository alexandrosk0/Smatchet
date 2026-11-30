// The production field-icon fetch (ProductionFetch in SmatchetFieldIconRender.cpp) over a real cpr GET against an
// in-process loopback server. The replaceable fetch slot (SetIconFetchFnForTest) swaps this function out, so only a
// live round-trip shows what it does with a hostile tracker's body: the streaming cap must stop the transfer once
// kMaxIconFileBytes is crossed instead of buffering the whole body and checking it afterwards, and a redirect must
// not be followed. Needs cpr + httplib + the core archive, hence this cpr-bearing POSIX rig.

#include <doctest/doctest.h>

#include "SmatchetFieldIconDiskCache.h"
#include "SmatchetFieldIconRender.h"

#include <httplib.h>

#include <atomic>
#include <cstddef>
#include <string>
#include <thread>

namespace {

using SmatchetFieldIconDiskCache::kMaxIconFileBytes;

// 64 MiB streamed in 64 KiB chunks: far more than the loopback socket buffers can hold, so a client that stops
// reading at the cap leaves most of it unsent.
constexpr std::size_t kHugeBodyBytes = 64u * 1024u * 1024u;
constexpr std::size_t kChunkBytes = 64u * 1024u;

class IconServer {
  public:
    IconServer() {
        server_.Get("/exact.png", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(std::string(kMaxIconFileBytes, 'P'), "image/png");
        });
        server_.Get("/over.png", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(std::string(kMaxIconFileBytes + 1, 'P'), "image/png");
        });
        server_.Get("/huge.png", [this](const httplib::Request&, httplib::Response& res) {
            res.set_chunked_content_provider("image/png", [this](std::size_t, httplib::DataSink& sink) -> bool {
                const std::string chunk(kChunkBytes, 'P');
                for (std::size_t sent = 0; sent < kHugeBodyBytes; sent += kChunkBytes) {
                    // write() fails once the client hangs up: stop there so the count shows where it stopped.
                    if (!sink.write(chunk.data(), chunk.size())) {
                        return true;
                    }
                    hugeBytesSent_.fetch_add(chunk.size());
                }
                sink.done();
                return true;
            });
        });
        server_.Get("/redirect.png", [this](const httplib::Request&, httplib::Response& res) {
            res.status = 302;
            res.set_header("Location", BaseUrl() + "/exact.png");
        });
        server_.Get("/missing.png", [](const httplib::Request&, httplib::Response& res) { res.status = 404; });
        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this]() { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }

    ~IconServer() {
        server_.stop();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    IconServer(const IconServer&) = delete;
    IconServer& operator=(const IconServer&) = delete;

    std::string BaseUrl() const { return "http://127.0.0.1:" + std::to_string(port_); }
    std::size_t HugeBytesSent() const { return hugeBytesSent_.load(); }

  private:
    httplib::Server server_;
    std::thread thread_;
    int port_ = 0;
    std::atomic<std::size_t> hugeBytesSent_{0};
};

} // namespace

TEST_SUITE("SmatchetFieldIconFetch") {

    TEST_CASE("a body of exactly kMaxIconFileBytes is returned whole") {
        IconServer server;
        const auto result = SmatchetFieldIconRender::ProductionFetchForTest(server.BaseUrl() + "/exact.png");
        REQUIRE(result.has_value());
        CHECK(result.value().size() == kMaxIconFileBytes);
    }

    TEST_CASE("one byte over the cap is refused") {
        IconServer server;
        const auto result = SmatchetFieldIconRender::ProductionFetchForTest(server.BaseUrl() + "/over.png");
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == "Response too large.");
    }

    TEST_CASE("an unbounded body is cut off while it streams, not buffered and checked afterwards") {
        IconServer server;
        const auto result = SmatchetFieldIconRender::ProductionFetchForTest(server.BaseUrl() + "/huge.png");
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == "Response too large.");
        // The server's provider stops when the client hangs up. Socket buffers let it get ahead of the client by a
        // few MiB at most; a fetch that read the whole body would let all 64 MiB through.
        CHECK(server.HugeBytesSent() < kHugeBodyBytes / 4);
    }

    TEST_CASE("a redirect is not followed and counts as a failure") {
        IconServer server;
        const auto result = SmatchetFieldIconRender::ProductionFetchForTest(server.BaseUrl() + "/redirect.png");
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == "HTTP status 302");
    }

    TEST_CASE("a non-2xx status is a failure") {
        IconServer server;
        const auto result = SmatchetFieldIconRender::ProductionFetchForTest(server.BaseUrl() + "/missing.png");
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == "HTTP status 404");
    }
}
