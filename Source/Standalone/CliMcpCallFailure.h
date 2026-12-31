#ifndef SMATCHET_CLI_MCP_CALL_FAILURE_H
#define SMATCHET_CLI_MCP_CALL_FAILURE_H

// What a tool call without an HTTP response means to the CLI (#3199). "Not connected" is the only kind after
// which starting an instance, or telling the user to start one, is right: in the other two the command was
// sent and may still be running. Include only in SMATCHET_WITH_MCP code.

#include <httplib.h>

#include <chrono>
#include <string>

namespace smatchet {
namespace cli {

enum class McpCallFailure { NotConnected, TimedOut, ConnectionLost };

/// Read timeout for a call without `--timeout`: above the longest wait of a command handler (cache.recreate,
/// 5 minutes), so the server gives up first and its answer, not a guess, reaches the user.
constexpr int kUncappedReadTimeoutSec = 10 * 60;

/// The server gets the `--timeout` budget; the socket waits 5 s longer for its answer.
inline int McpCallReadTimeoutSec(int timeoutMs) {
    return (timeoutMs > 0) ? (timeoutMs / 1000 + 5) : kUncappedReadTimeoutSec;
}

/// Performs `call` (a function returning httplib::Result) and measures how long it took: httplib reports a read
/// timeout as Error::Read, the same as a lost connection, so only the time tells them apart.
template <typename Call> httplib::Result TimedMcpCall(Call&& call, std::chrono::milliseconds& outElapsed) {
    const auto start = std::chrono::steady_clock::now();
    httplib::Result result = call();
    outElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    return result;
}

inline McpCallFailure ClassifyMcpCallFailure(httplib::Error error, std::chrono::milliseconds elapsed,
                                             std::chrono::milliseconds readTimeout) {
    // A wait can end up to a timer tick early, and `elapsed` is rounded down.
    const std::chrono::milliseconds timerSlack(50);
    switch (error) {
    case httplib::Error::Timeout:
        return McpCallFailure::TimedOut;
    case httplib::Error::Read:
        return elapsed + timerSlack >= readTimeout ? McpCallFailure::TimedOut : McpCallFailure::ConnectionLost;
    case httplib::Error::Write:
    case httplib::Error::ConnectionClosed:
        return McpCallFailure::ConnectionLost;
    default:
        return McpCallFailure::NotConnected;
    }
}

/// How long `cmd --spawn` waits for the listener on its port to show that it answers at all. The app does so from a
/// server thread, also while its UI thread is busy.
constexpr std::chrono::seconds kListenerAnswerTimeout(5);

enum class McpListener {
    None,   ///< nothing takes the connection
    Silent, ///< it is taken, and no HTTP answer comes: not a server that a command can be handed to
    Answers
};

/// Asks for headers only and sends no command, so that starting an instance afterwards cannot run one twice.
inline McpListener ProbeMcpListener(const std::string& host, int port, std::chrono::milliseconds answerTimeout) {
    httplib::Client client(host, port);
    client.set_connection_timeout(2, 0);
    client.set_max_timeout(answerTimeout); // for the whole answer: one byte at a time never reaches a read timeout
    std::chrono::milliseconds elapsed{0};
    const httplib::Result result = TimedMcpCall([&client] { return client.Head("/"); }, elapsed);
    if (result) {
        return McpListener::Answers;
    }
    return ClassifyMcpCallFailure(result.error(), elapsed, answerTimeout) == McpCallFailure::NotConnected
               ? McpListener::None
               : McpListener::Silent;
}

} // namespace cli
} // namespace smatchet

#endif // SMATCHET_CLI_MCP_CALL_FAILURE_H
