// The merge-watch notify server's port: with httplib's own socket options two Smatchet processes could both listen on
// it, and the kernel would hand each notification to either one.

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

TEST_CASE("merge-watch notify: a second server does not share the port, and gets it once the first one stopped") {
    DroppingPoster poster;
    const std::uint16_t port = FreePort();
    SmatchetMergeWatchNotifyServer first;
    REQUIRE(first.Start(poster, port));

    SmatchetMergeWatchNotifyServer second;
    CHECK_FALSE(second.Start(poster, port));
    CHECK_FALSE(second.IsRunning());

    httplib::Client client("127.0.0.1", port);
    const auto health = client.Get("/merge-watch/health");
    REQUIRE(health);
    CHECK(health->status == 200);

    // The answered request leaves a closed connection on the port; that must not keep the next server off it.
    first.Stop();
    CHECK(second.Start(poster, port));
    CHECK(second.IsRunning());
}
