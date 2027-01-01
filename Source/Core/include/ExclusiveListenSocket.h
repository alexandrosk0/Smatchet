#ifndef SMATCHET_EXCLUSIVE_LISTEN_SOCKET_H
#define SMATCHET_EXCLUSIVE_LISTEN_SOCKET_H

// The option of the listening socket of every local server (MCP, merge-watch notify). Apart from them so that a test
// can check it on Windows, where neither is linked into a test target. Includes httplib.h: for .cpp files only.

#include "Logger.h"

#include <httplib.h>

namespace smatchet {
namespace net {

/// One server per port, for httplib's `set_socket_options`. httplib's defaults (SO_REUSEPORT on Linux, SO_REUSEADDR on
/// Windows) would let a second process bind it. SO_REUSEADDR on POSIX only skips the wait for closed connections.
inline void OwnPortExclusively(socket_t sock) {
    const int on = 1;
#if defined(_WIN32)
    const int result =
        setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on));
#else
    const int result = setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
#endif
    if (result != 0) {
        LOG_WARN("A local server's listen socket option could not be set");
    }
}

} // namespace net
} // namespace smatchet

#endif // SMATCHET_EXCLUSIVE_LISTEN_SOCKET_H
