#ifndef SMATCHET_TARGET_STANDALONE_CLI_COMMAND_RUNNER_INTERNAL_H
#define SMATCHET_TARGET_STANDALONE_CLI_COMMAND_RUNNER_INTERNAL_H

// Implementation-detail header shared by the CliCommandRunner spine and its companion
// stage TUs (`CliArgs.cpp`, `CliEnvelope.cpp`, `CliSpawn.cpp`, `CliDispatch.cpp`, `CliHelpAndAttach.cpp`).
// Part of the god-file-splits partition of the former single `CliCommandRunner.cpp`:
// each stage TU is a byte-identical body move; helpers used across the new TU boundary
// were promoted from the old anonymous namespace into `smatchet::cli::detail` and are
// declared here (declaration-only — every function is defined in exactly one TU). Not
// part of the public surface — never include from `CliCommandRunner.h` or any other
// public header; the public entry points stay in `CliCommandRunner.h`.
//
// Defining TU per group:
//   * pure arg/env helpers (unguarded)                -> CliArgs.cpp
//   * JSON readers (Safe*) + envelope emitters        -> CliEnvelope.cpp
//   * MCP-only spawn primitives                        -> CliSpawn.cpp
//   * MCP-only SpawnAndRun orchestration + extract     -> CliDispatch.cpp
//   * MCP-only RunCmdAttach phase helpers              -> CliHelpAndAttach.cpp
// The non-MCP in-process runner + public entry points stay in the spine and are not
// re-exposed here (they call the promoted helpers via `using namespace detail;`).

#include "CliMcpTokenPolicy.h"

#include <functional>
#include <string>

#include <nlohmann/json.hpp>

namespace smatchet {
namespace cli {

// Only references are taken here, so this header does not drag CliSpawnProof.h and <httplib.h> (and its winsock
// preamble) into every TU.
class SpawnedChildClient;
namespace detail {

struct ParsedArgs {
    std::string commandName;   ///< first positional after `cmd`
    bool wantHelp = false;     ///< --help / -h after a command name
    bool wantListHelp = false; ///< `cmd --help` with no command name
    bool pretty = false;
    bool quiet = false;
    bool yes = false;
    bool dryRun = false;                            ///< --dry-run → inject __dry_run:true
    bool tokens = false;                            ///< --tokens → estimate output size, print to stderr, no stdout
    bool spawn = false;                             ///< --spawn → launch app subprocess if no instance reachable
    int timeoutMs = 0;                              ///< --timeout=<ms> → passed as __timeout_ms; 0=no cap
    std::string mcpHost;                            ///< empty -> default
    int mcpPort = 0;                                ///< 0 -> resolve from env / default
    bool mcpSendToken = false;                      ///< --mcp-send-token -> DecideMcpToken sends to any address
    nlohmann::json args = nlohmann::json::object(); ///< collected --key=value arguments
};

// Process exit-code map — kept in sync with the plan / CliCommandRunner.h header.
// `constexpr int` at namespace scope has internal linkage, so each including TU gets its
// own copy (no ODR object, no linker symbol) — the SmatchetDefaults.h precedent.
constexpr int kExitOk = 0;
constexpr int kExitUnknownCommand = 2;
constexpr int kExitValidation = 3;
constexpr int kExitHandler = 4;
constexpr int kExitConfirmRequired = 5;
constexpr int kExitNotConnected = 6;
constexpr int kExitTransport = 7;
constexpr int kExitTimeout = 8;
// 9 (dry-run-unsupported) is reachable once dry-run lands.

// -------- pure arg / JSON / env / emit helpers (defined in CliArgs.cpp and CliEnvelope.cpp) ---------------
// Defaults are declared here (visible to every caller); the definitions omit them.
bool SafeBool(const nlohmann::json& j, const char* key, bool fallback);
std::string SafeString(const nlohmann::json& j, const char* key, const std::string& fallback = {});
int SafeInt(const nlohmann::json& j, const char* key, int fallback);
nlohmann::json SafeObject(const nlohmann::json& j, const char* key);
bool SafeParseJson(const std::string& text, nlohmann::json& out);
nlohmann::json MakeErrorEnvelope(const std::string& command, const std::string& code, const std::string& message,
                                 const std::string& hint = {});
int ExitCodeForErrorCode(const std::string& code);
std::string GetExePath();
bool WaitForFile(const std::string& outPath, int timeoutMs);
std::string EnvOr(const char* name, std::string fallback);
int EnvIntOr(const char* name, int fallback);
bool ParseArgs(int argc, char** argv, ParsedArgs& out, std::string& outError);
void EmitEnvelope(const nlohmann::json& envelope, bool pretty, bool quiet);
void EmitErrorToStderr(const nlohmann::json& envelope);

// -------- how a --spawn child ended (defined in CliSpawnExit.cpp) ---------------------
enum class SpawnedChildStatus {
    Running, ///< child is (or must be presumed) still alive
    Exited,  ///< child has exited; outExitCode is filled (POSIX signal deaths map to 128+sig)
    Unknown  ///< liveness not observable (untracked handle / query failed) — treat as Running
};

/// How the child ended after app.quit.
enum class SpawnShutdown {
    Clean,        ///< exited with code 0
    Failed,       ///< exited with another code: it crashed, before or during its shutdown
    StillRunning, ///< has not exited within the wait
    NotObservable ///< its state cannot be read
};

/// Polls until the child exits or `timeoutMs` has passed, and says how it ended. `outExitCode` is set for Clean and
/// Failed only. Polls at least once, so a zero timeout still sees a child that is already gone.
SpawnShutdown AwaitSpawnedChildExit(const std::function<SpawnedChildStatus(int&)>& poll, int timeoutMs, int pollMs,
                                    int& outExitCode);

/// The exit code of a --spawn run whose command succeeded and whose child then ended this way. Only a crash fails it.
int ExitCodeForSpawnShutdown(SpawnShutdown shutdown);

/// Why the child did not take the parent's app.quit: "HTTP 401" (it no longer accepts the parent's token), or the error
/// code of its answer. Empty when it took it, and when there was no answer (`httpStatus` 0): a child that ends or hangs
/// while it is asked has refused nothing.
std::string AppQuitRefusal(int httpStatus, const nlohmann::json& envelope);

/// What the parent does after it asked its child to quit.
enum class SpawnQuitStep {
    Leave,    ///< It took the request, did not answer, or has ended by itself: its exit code still counts.
    AskAgain, ///< Rate-limited: it still accepts the parent, only not this soon.
    Stop      ///< It refused, so it was never asked to end.
};
SpawnQuitStep NextSpawnQuitStep(const std::string& refusal, bool askedAgain, bool childExited);

/// Remembers how a child exited, because POSIX hands out an exit status only once.
class ChildExitMemory {
  public:
    /// The remembered exit, or else what `query` reports now, remembered when that is an exit.
    SpawnedChildStatus Poll(const std::function<SpawnedChildStatus(int&)>& query, int& outExitCode);

  private:
    bool exited_ = false;
    int exitCode_ = 0;
};

/// The success envelope of a finished command.
nlohmann::json MakeResultEnvelope(const std::string& command, nlohmann::json data);

/// The `child-died` error envelope. It carries nothing of a result the child wrote before it crashed: drivers look for
/// pass counts in the output, and a crashed run must not hand them any.
nlohmann::json MakeChildDiedEnvelope(const std::string& command, const std::string& message, int exitCode,
                                     const std::string& logPath, const std::string& logTail);

#if defined(SMATCHET_WITH_MCP)
// -------- MCP-only spawn primitives (defined in CliSpawn.cpp) -------------------------
int FindFreePort();
std::string SpawnLogRandomToken();
std::string SpawnAuthToken();

/// Tracks the spawned ephemeral child so the --spawn result wait can tell "child died
/// before writing its result" apart from "child still running at the deadline" — a
/// dead child used to burn the full wait and then be misreported as a timeout with a
/// --timeout hint that cannot fix a crash (test 2026-08-03 teardown-assert entry).
/// Owns the Windows process HANDLE (void* keeps <windows.h> out of this header;
/// released in the destructor); POSIX tracks the fork pid (waitpid(WNOHANG) needs no
/// release). Move-only — copying would double-close the HANDLE.
class SpawnedChild {
  public:
    SpawnedChild() = default;
    ~SpawnedChild();
    SpawnedChild(const SpawnedChild&) = delete;
    SpawnedChild& operator=(const SpawnedChild&) = delete;
    SpawnedChild(SpawnedChild&& other) noexcept;
    SpawnedChild& operator=(SpawnedChild&& other) noexcept;

    void* processHandle = nullptr; ///< Windows HANDLE; nullptr = not tracked
    long long pid = -1;            ///< POSIX child pid; -1 = not tracked
    ChildExitMemory exitMemory;    ///< the exit, once PollSpawnedChild has seen it
    std::string logPath;           ///< child stdout/stderr capture file ("" = capture unavailable)
};

/// Ends a child that is no use to the caller (it never became ready, or refused the token): asks it to stop, and kills
/// it when it is still there a moment later. Does nothing for a child that has exited or is not tracked.
void StopSpawnedChild(SpawnedChild& child);

/// Remembers the exit it reports, so every later poll reports it again.
SpawnedChildStatus PollSpawnedChild(SpawnedChild& child, int& outExitCode);

/// Launches the ephemeral --spawn instance. On success fills outChild (process
/// handle/pid + the child's stdout/stderr capture path) when non-null.
bool LaunchEphemeralInstance(const std::string& exePath, int port, SpawnedChild* outChild,
                             const std::string& authToken);
/// Returns the AppQuitRefusal; never throws.
std::string PostAppQuitBestEffort(SpawnedChildClient& cli);
/// Asks the child to quit, and stops it when it refuses: it was then never asked to end and would run on, hidden, for
/// good. That happens when the command changed the MCP token, because the app then rightly refuses the parent's
/// one-time token (#3479), and when another program answers on the child's port, which is then sent nothing. A child
/// that takes the request, does not answer or has already exited is left alone. Returns whether it was stopped.
bool QuitSpawnedChild(SpawnedChildClient& cli, SpawnedChild& child);
bool QuitSpawnedChild(const std::string& host, int port, const std::string& authToken, SpawnedChild& child);
/// The same after the command ran out of time. With SMATCHET_SPAWN_KEEP_REFUSING_APP=1 an app that refuses is left
/// running and its process id is printed: it may hang, and the caller (scripts/ci/ui-monkey-soak.sh) takes a dump of it
/// and ends it.
void QuitTimedOutChild(SpawnedChildClient& cli, SpawnedChild& child);
std::string SwapOutLogForConfineSafeBasename(nlohmann::json& args);
void RelocateChildOutLog(const std::string& requestedOutLog, const std::string& childResolvedOutLog);

// -------- MCP-only dispatch orchestration (defined in CliDispatch.cpp) ----------------
nlohmann::json ExtractEnvelopeFromMcpResult(const nlohmann::json& body);
int SpawnAndRun(const ParsedArgs& pa, const std::string& commandName, const nlohmann::json& argsToSendRaw);

// -------- MCP-only RunCmdAttach phase helpers (defined in CliHelpAndAttach.cpp) -------
bool RunCmdAttachResolveHostPort(int argc, char** argv, ParsedArgs& outPa, McpEndpoint& outEndpoint);
bool RunCmdAttachHandleHelp(const ParsedArgs& pa, const std::string& host, int port, std::string& outToolName,
                            nlohmann::json& outArgs);
int RunCmdAttachDispatch(const ParsedArgs& pa, const McpEndpoint& endpoint, const std::string& toolName,
                         const nlohmann::json& argsToSend, nlohmann::json& outEnvelope, bool& outSpawnHandled);
int RunCmdAttachProcessResult(const ParsedArgs& pa, const nlohmann::json& envelope, bool doTokenEstimate);
#endif // SMATCHET_WITH_MCP

} // namespace detail

} // namespace cli
} // namespace smatchet

#endif // SMATCHET_TARGET_STANDALONE_CLI_COMMAND_RUNNER_INTERNAL_H
