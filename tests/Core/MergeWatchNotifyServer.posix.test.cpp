// The merge-watch notify server's port, as it is today: with httplib's own socket options two servers can both listen
// on it, and the kernel hands each notification to either one (#3603).

#include "Commands/IMainThreadPoster.h"
#include "SmatchetMergeWatchNotifyServer.h"

#include <doctest/doctest.h>
#include <httplib.h>

#include <cstdint>
#include <functional>

namespace {

class DroppingPoster : public IMainThreadPoster {
  public:
    bool IsOnUiThread() const override { return false; }
    void PostToMainThread(std::function<void()>) override {}
};

std::uint16_t FreePort() {
    httplib::Server probe;
    const int port = probe.bind_to_any_port("127.0.0.1");
    probe.stop();
    REQUIRE(port > 0);
    return static_cast<std::uint16_t>(port);
}

} // namespace

TEST_CASE("merge-watch notify: a second server shares the port") {
    DroppingPoster poster;
    const std::uint16_t port = FreePort();
    SmatchetMergeWatchNotifyServer first;
    REQUIRE(first.Start(poster, port));

    SmatchetMergeWatchNotifyServer second;
    CHECK(second.Start(poster, port));
    CHECK(second.IsRunning());

    httplib::Client client("127.0.0.1", port);
    const auto health = client.Get("/merge-watch/health");
    REQUIRE(health);
    CHECK(health->status == 200);

    first.Stop();
    CHECK(second.IsRunning());
}
