#ifndef SMATCHET_TARGET_STANDALONE_CLI_MCP_TOKEN_POLICY_H
#define SMATCHET_TARGET_STANDALONE_CLI_MCP_TOKEN_POLICY_H

// Whether a `cmd` call may carry the saved MCP token. The client cannot ask who is listening before it sends the
// request, so it decides from how the address was chosen. Pure: no sockets, no files.

#include "StringUtil.h"

#include <string>

namespace smatchet {
namespace cli {

/// Where the port of a `cmd` call came from.
enum class McpPortSource {
    Named,          ///< --mcp-port or SMATCHET_MCP_PORT: the user chose it
    InstanceRecord, ///< the profile's instance.json, whose process is running
    Default,        ///< a guess: nothing says that Smatchet has this port
};

/// The address a `cmd` call goes to.
struct McpEndpoint {
    std::string host;
    int port = 0;
    McpPortSource portSource = McpPortSource::Default;
};

enum class McpTokenDecision {
    Send,
    WithheldUnverifiedPort, ///< the default port, and no running instance is recorded on it
    WithheldOtherHost,      ///< not the local address the app listens on
};

/// The address to connect to for `host`. `localhost` can resolve to ::1 first, where the app never listens and
/// another program may.
inline std::string McpConnectHost(const std::string& host) {
    return ToLowerAsciiCopy(host) == "localhost" ? std::string("127.0.0.1") : host;
}

/// `sendAnywhere` is the user's --mcp-send-token. An endpoint the user named on this machine still gets the token.
inline McpTokenDecision DecideMcpToken(const McpEndpoint& endpoint, bool sendAnywhere) {
    if (sendAnywhere) {
        return McpTokenDecision::Send;
    }
    if (McpConnectHost(endpoint.host) != "127.0.0.1") {
        return McpTokenDecision::WithheldOtherHost;
    }
    return endpoint.portSource == McpPortSource::Default ? McpTokenDecision::WithheldUnverifiedPort
                                                         : McpTokenDecision::Send;
}

/// What to do about a 401 that followed a withheld token; empty when the token was sent.
inline const char* McpWithheldTokenHint(McpTokenDecision decision) {
    switch (decision) {
    case McpTokenDecision::WithheldUnverifiedPort:
        return "The saved MCP token was not sent: no running Smatchet of this profile is recorded on the default "
               "port. If Smatchet does listen there, name the port with --mcp-port.";
    case McpTokenDecision::WithheldOtherHost:
        return "The saved MCP token was not sent, because it would leave for another address over plain HTTP. Add "
               "--mcp-send-token if you trust that address and the network.";
    case McpTokenDecision::Send:
        break;
    }
    return "";
}

} // namespace cli
} // namespace smatchet

#endif // SMATCHET_TARGET_STANDALONE_CLI_MCP_TOKEN_POLICY_H
