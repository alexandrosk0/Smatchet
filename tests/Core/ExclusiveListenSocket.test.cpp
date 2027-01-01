// Two servers on one port, on every platform: the second must fail to bind. The servers' own port tests are
// POSIX-only (McpPluginLifecycle, MergeWatchNotifyServer), and Windows needs a different socket option.

#include "ExclusiveListenSocket.h"

#include <doctest/doctest.h>

TEST_CASE("a port a local server listens on is taken for every other server") {
    httplib::Server running;
    running.set_socket_options(smatchet::net::OwnPortExclusively);
    const int port = running.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);

    SUBCASE("for a second local server, until the first one stops") {
        httplib::Server second;
        second.set_socket_options(smatchet::net::OwnPortExclusively);
        CHECK_FALSE(second.bind_to_port("127.0.0.1", port));
        second.stop(); // clears the failed bind, which would refuse the next one
        running.stop();
        CHECK(second.bind_to_port("127.0.0.1", port));
        second.stop();
    }
    SUBCASE("for a server with httplib's own options") {
        httplib::Server other;
        CHECK_FALSE(other.bind_to_port("127.0.0.1", port));
        other.stop();
    }
    running.stop();
}
