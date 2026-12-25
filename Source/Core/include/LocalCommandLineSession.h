#ifndef SMATCHET_LOCAL_COMMAND_LINE_SESSION_H
#define SMATCHET_LOCAL_COMMAND_LINE_SESSION_H

// Whether this process is the short-lived instance the local command line starts for one command
// (`Smatchet cmd <name> --spawn`, which launches the app with `--ephemeral`).
//
// Such an instance is driven by the person at the terminal that started it: the commands it receives on
// its MCP port are theirs, typed on this machine, unlike the commands an MCP client sends to the user's
// open window. The command system uses this to tell the two apart (CommandContext::FromLocalCommandLine).
//
// It is not a security boundary against code already running as this user: anything that can start
// processes here can pass `--ephemeral`, and could as easily edit the settings file. It separates the
// user's terminal from an agent or script that only holds the window's MCP token.

#include <atomic>

namespace smatchet {
namespace session {

namespace detail {
inline std::atomic<bool>& LaunchedByLocalCommandLineFlag() {
    static std::atomic<bool> flag{false};
    return flag;
}
} // namespace detail

/// Called once at boot, before any plugin starts, when the process was started with `--ephemeral`.
inline void MarkLaunchedByLocalCommandLine() {
    detail::LaunchedByLocalCommandLineFlag().store(true, std::memory_order_relaxed);
}

inline bool LaunchedByLocalCommandLine() {
    return detail::LaunchedByLocalCommandLineFlag().load(std::memory_order_relaxed);
}

} // namespace session
} // namespace smatchet

#endif // SMATCHET_LOCAL_COMMAND_LINE_SESSION_H
