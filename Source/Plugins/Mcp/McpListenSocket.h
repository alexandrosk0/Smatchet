#ifndef SMATCHET_PLUGINS_MCP_MCP_LISTEN_SOCKET_H
#define SMATCHET_PLUGINS_MCP_MCP_LISTEN_SOCKET_H

// The option of the MCP server's listening socket. Apart from McpPlugin.cpp so that a test can check it on Windows,
// where McpPlugin.cpp is not linked into a test target.

#include "Logger.h"

#include <httplib.h>

namespace smatchet {
namespace mcp {

/// One server per port, for httplib's `set_socket_options`. httplib's defaults (SO_REUSEPORT on Linux, SO_REUSEADDR on
/// Windows) let a second process bind a port that is being served, so a bind would not mean that this server owns it,
/// and calls with their token could reach the other one. SO_REUSEADDR on POSIX only skips the wait for closed
/// connections.
inline void OwnPortExclusively(socket_t sock) {
    const int on = 1;
#if defined(_WIN32)
    const int result =
        setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on));
#else
    const int result = setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
#endif
    if (result != 0) {
        LOG_WARN("MCP server: the listen socket's options could not be set");
    }
}

} // namespace mcp
} // namespace smatchet

#endif // SMATCHET_PLUGINS_MCP_MCP_LISTEN_SOCKET_H
