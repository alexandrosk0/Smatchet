#include "CliCommandRunner.h"
#include "CliCommandRunner_Internal.h"

#include "ChildProcessSpawn.h"
#include "CliArgCoercion.h"
#include "StandaloneAppBootstrap.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/SpawnOutLogBasename.h"
#include "ConfigManager.h"
#include "Json/BoundedJsonParse.h"
#include "SecureRandom.h"
#include "SmatchetDefaults.h"

#include <nlohmann/json.hpp>

#if defined(SMATCHET_WITH_MCP)
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#endif

#include <httplib.h>

#include "CliSpawnProof.h"
#endif // SMATCHET_WITH_MCP

#include <ghc/filesystem.hpp>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#if !defined(_WIN32)
#include <signal.h>
#include <sys/wait.h> // waitpid(WNOHANG) — PollSpawnedChild liveness probe
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h> // _NSGetExecutablePath (CPP_CODE_AUDIT.md #33g — was only transitively included)
#endif
#endif

namespace fs = ghc::filesystem;

namespace smatchet {
namespace cli {

// Bring the promoted `cli::detail` helpers (declared in CliCommandRunner_Internal.h)
// into scope so the moved bodies below call them exactly as before, unqualified.
using namespace detail;

#if defined(SMATCHET_WITH_MCP)

namespace {

/// Compute a per-spawn log file path so child stdout/stderr survive the
/// parent's --spawn redirection. Format:
/// $TMPDIR/Smatchet-spawn-<pid>-<port>-<rand>.log. The random suffix makes the
/// path unpredictable so it can't be pre-planted (audit #19); the open below
/// pairs it with an exclusive / no-follow create as the actual race guard.
std::string ComputeSpawnLogPath(int port) {
#if defined(_WIN32)
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* tmpEnv = std::getenv("TMP");
    if (!tmpEnv)
        tmpEnv = std::getenv("TEMP");
    if (!tmpEnv)
        tmpEnv = "C:\\Windows\\Temp";
    const DWORD parentPid = GetCurrentProcessId();
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#else
    const char* tmpEnv = std::getenv("TMPDIR");
    if (!tmpEnv)
        tmpEnv = "/tmp";
    const pid_t parentPid = getpid();
#endif
    return std::string(tmpEnv) + "/Smatchet-spawn-" + std::to_string(static_cast<long long>(parentPid)) + "-" +
           std::to_string(port) + "-" + SpawnLogRandomToken() + ".log";
}

} // namespace

namespace detail {

/// Bind to port 0, read back the OS-assigned port, close the socket.
/// Small TOCTOU race is acceptable for ephemeral test scenarios.
int FindFreePort() {
#if defined(_WIN32)
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET)
        return 0;
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = 0;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(s);
        return 0;
    }
    int len = sizeof(addr);
    if (getsockname(s, reinterpret_cast<struct sockaddr*>(&addr), &len) == SOCKET_ERROR) {
        closesocket(s);
        return 0;
    }
    int port = ntohs(addr.sin_port);
    closesocket(s);
    return port;
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return 0;
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = 0;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        close(s);
        return 0;
    }
    socklen_t len = sizeof(addr);
    if (getsockname(s, reinterpret_cast<struct sockaddr*>(&addr), &len) < 0) {
        close(s);
        return 0;
    }
    int port = ntohs(addr.sin_port);
    close(s);
    return port;
#endif
}

/// 16 hex chars (64 bits) of randomness for the spawn-log filename. A predictable
/// `<pid>-<port>` name let any same-user-or-not process pre-plant a file or
/// symlink at the known path that the spawn redirect then wrote through (audit #19).
std::string SpawnLogRandomToken() { return SecureRandomHex(8); }

/// 32 hex chars (128 bits) of per-spawn entropy for the ephemeral MCP auth token.
/// The --spawn parent hands this to its child via SMATCHET_MCP_SPAWN_TOKEN so the
/// child, whatever mcp_auth_token its profile has, requires + accepts exactly this
/// token under the secure McpRequireTokenOnLoopback default — every other local
/// caller is still denied. Ephemeral, never persisted, cleared from the parent
/// env right after the child is spawned.
std::string SpawnAuthToken() { return SecureRandomHex(16); }

SpawnedChild::~SpawnedChild() {
#if defined(_WIN32)
    if (processHandle)
        CloseHandle(static_cast<HANDLE>(processHandle));
#endif
}

SpawnedChild::SpawnedChild(SpawnedChild&& other) noexcept
    : processHandle(other.processHandle), pid(other.pid), exitMemory(other.exitMemory),
      logPath(std::move(other.logPath)) {
    other.processHandle = nullptr;
    other.pid = -1;
}

SpawnedChild& SpawnedChild::operator=(SpawnedChild&& other) noexcept {
    if (this != &other) {
#if defined(_WIN32)
        if (processHandle)
            CloseHandle(static_cast<HANDLE>(processHandle));
#endif
        processHandle = other.processHandle;
        pid = other.pid;
        exitMemory = other.exitMemory;
        logPath = std::move(other.logPath);
        other.processHandle = nullptr;
        other.pid = -1;
    }
    return *this;
}

void StopSpawnedChild(SpawnedChild& child) {
    int exitCode = 0;
    // Only a child seen running is touched: once it is reaped, its POSIX pid may belong to another process.
    if (PollSpawnedChild(child, exitCode) != SpawnedChildStatus::Running)
        return;
    const auto poll = [&child](int& code) { return PollSpawnedChild(child, code); };
#if defined(_WIN32)
    TerminateProcess(static_cast<HANDLE>(child.processHandle), 1);
#else
    ::kill(static_cast<pid_t>(child.pid), SIGTERM);
    if (AwaitSpawnedChildExit(poll, 2000, 50, exitCode) != SpawnShutdown::StillRunning)
        return;
    ::kill(static_cast<pid_t>(child.pid), SIGKILL);
#endif
    if (AwaitSpawnedChildExit(poll, 2000, 50, exitCode) == SpawnShutdown::StillRunning)
        std::fprintf(stderr, "[spawn] WARN: could not stop the ephemeral instance\n"); // CLI stdout — product output
}

/// Asks the OS. On POSIX an exit is reported once only.
static SpawnedChildStatus QueryChild(const SpawnedChild& child, int& outExitCode) {
#if defined(_WIN32)
    if (!child.processHandle)
        return SpawnedChildStatus::Unknown;
    const DWORD wait = WaitForSingleObject(static_cast<HANDLE>(child.processHandle), 0);
    if (wait == WAIT_TIMEOUT)
        return SpawnedChildStatus::Running;
    if (wait != WAIT_OBJECT_0)
        return SpawnedChildStatus::Unknown; // WAIT_FAILED — never misreport a live child as dead
    DWORD code = 0;
    if (!GetExitCodeProcess(static_cast<HANDLE>(child.processHandle), &code))
        return SpawnedChildStatus::Unknown;
    outExitCode = static_cast<int>(code);
    return SpawnedChildStatus::Exited;
#else
    if (child.pid <= 0)
        return SpawnedChildStatus::Unknown;
    int status = 0;
    const pid_t r = waitpid(static_cast<pid_t>(child.pid), &status, WNOHANG);
    if (r == 0)
        return SpawnedChildStatus::Running;
    if (r < 0)
        return SpawnedChildStatus::Unknown; // ECHILD (already reaped) / EINVAL — not observable
    if (WIFEXITED(status)) {
        outExitCode = WEXITSTATUS(status);
        return SpawnedChildStatus::Exited;
    }
    if (WIFSIGNALED(status)) {
        outExitCode = 128 + WTERMSIG(status); // shell convention for signal deaths
        return SpawnedChildStatus::Exited;
    }
    return SpawnedChildStatus::Running; // stopped/continued — the process still exists
#endif
}

SpawnedChildStatus PollSpawnedChild(SpawnedChild& child, int& outExitCode) {
    return child.exitMemory.Poll([&child](int& code) { return QueryChild(child, code); }, outExitCode);
}

bool LaunchEphemeralInstance(const std::string& exePath, int port, SpawnedChild* outChild,
                             const std::string& authToken) {
    if (exePath.empty())
        return false;
    // main.cpp parses `--mcp-port <port>` as two separate argv entries (space-separated),
    // NOT `--mcp-port=<port>` — using the equals form would silently fall through.
    ChildProcessSpawn::DetachedSpawnRequest req;
    req.exePath = exePath;
    req.args = {"--ephemeral", "--mcp-port", std::to_string(port)};
    // Child stdout/stderr go to a per-spawn log so they survive the parent's --spawn
    // redirection. The child inherits ONLY that log and a null stdin — never the
    // parent's own stdout/stderr, whose inherited write end kept a caller's `$(...)`
    // capture open after the parent exited (infra 2026-12-11-bucket-e-timeout-520-
    // does-not-bound-spawn-child). The child reports results over its MCP port.
    req.logPath = ComputeSpawnLogPath(port);
    // M1: the per-spawn MCP token reaches the child through the child's environment
    // only — never by mutating the parent's own global env (which raced concurrent
    // readers and briefly exposed the secret in the long-lived parent). An inherited
    // SMATCHET_MCP_SPAWN_TOKEN entry (case-insensitively on Windows) is replaced, so
    // a stale or planted duplicate cannot resolve ahead of ours.
    if (!authToken.empty())
        req.extraEnv.emplace_back("SMATCHET_MCP_SPAWN_TOKEN", authToken);

    ChildProcessSpawn::DetachedSpawnResult spawned;
    if (!ChildProcessSpawn::SpawnDetached(req, spawned))
        return false;
    // Keep the process handle / pid so the --spawn result wait can poll child
    // liveness (the SpawnedChild dtor releases the handle); a discarded handle made
    // a crashed child indistinguishable from a slow one.
    SpawnedChild child;
    child.processHandle = spawned.processHandle;
#if !defined(_WIN32)
    child.pid = spawned.pid; // waitpid(WNOHANG) liveness — setsid detaches the session, not the parent link
#endif
    child.logPath = spawned.logCaptured ? req.logPath : std::string();
    if (outChild)
        *outChild = std::move(child);
    return true; // without outChild, `child` releases the process handle here
}

std::string PostAppQuitBestEffort(SpawnedChildClient& cli) {
    try {
        nlohmann::json quitBody;
        quitBody["name"] = "app.quit";
        quitBody["arguments"] = {{"__confirm", true}}; // app.quit is Destructive
        SpawnProof proof = SpawnProof::NoAnswer;
        const auto res = cli.PostToolCall(quitBody.dump(), &proof);
        const std::string unasked = SpawnQuitRefusalFor(proof);
        if (!unasked.empty())
            return unasked;
        if (!res)
            return std::string();
        nlohmann::json body;
        nlohmann::json envelope;
        if (res->status == 200 && SafeParseJson(res->body, body))
            envelope = ExtractEnvelopeFromMcpResult(body);
        return AppQuitRefusal(res->status, envelope);
    } catch (...) { // catch-all-ok: spawn teardown must not overwrite the already-emitted command result.
        return std::string();
    }
}

static bool HasExited(SpawnedChild& child) {
    int exitCode = 0;
    return PollSpawnedChild(child, exitCode) == SpawnedChildStatus::Exited;
}

/// Asks the child to quit, twice at most. Returns why it refused when it has to be stopped, and is empty otherwise.
static std::string AskSpawnedChildToQuit(SpawnedChildClient& cli, SpawnedChild& child) {
    std::string refusal = PostAppQuitBestEffort(cli);
    SpawnQuitStep step = NextSpawnQuitStep(refusal, false, HasExited(child));
    if (step == SpawnQuitStep::AskAgain) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        refusal = PostAppQuitBestEffort(cli);
        step = NextSpawnQuitStep(refusal, true, HasExited(child));
    }
    return step == SpawnQuitStep::Stop ? refusal : std::string();
}

static void StopRefusingChild(SpawnedChild& child, const std::string& refusal) {
    std::fprintf(stderr, "[spawn] WARN: app.quit was refused (%s); stopping the ephemeral instance\n",
                 refusal.c_str()); // CLI stdout — product output, not logging
    StopSpawnedChild(child);
}

bool QuitSpawnedChild(SpawnedChildClient& cli, SpawnedChild& child) {
    const std::string refusal = AskSpawnedChildToQuit(cli, child);
    if (refusal.empty())
        return false;
    StopRefusingChild(child, refusal);
    return true;
}

void QuitTimedOutChild(SpawnedChildClient& cli, SpawnedChild& child) {
    const std::string refusal = AskSpawnedChildToQuit(cli, child);
    if (refusal.empty())
        return;
    if (EnvOr("SMATCHET_SPAWN_KEEP_REFUSING_APP", std::string()) != "1") {
        StopRefusingChild(child, refusal);
        return;
    }
#if defined(_WIN32)
    const long long pid =
        child.processHandle ? static_cast<long long>(GetProcessId(static_cast<HANDLE>(child.processHandle))) : 0;
#else
    const long long pid = child.pid;
#endif
    // Other words than StopRefusingChild's: scripts read those as "stopped".
    std::fprintf(stderr, "[spawn] WARN: the app does not take app.quit (%s) and is left running (pid %lld)\n",
                 refusal.c_str(), pid); // CLI stdout — product output, not logging
}

bool QuitSpawnedChild(const std::string& host, int port, const std::string& authToken, SpawnedChild& child) {
    if (host.empty() || port <= 0)
        return false;
    try {
        SpawnedChildClient cli(host, port, authToken);
        cli.Http().set_connection_timeout(1, 0);
        cli.Http().set_read_timeout(1, 0);
        return QuitSpawnedChild(cli, child);
    } catch (...) { // catch-all-ok: exception cleanup is best-effort after a spawn failure.
        return false;
    }
}

/// Swap an ABSOLUTE caller-supplied `outLog` for a confinement-safe basename before the command
/// is forwarded to the spawned child, returning the caller's absolute target for the post-run
/// copy-back. A RELATIVE `outLog` is left untouched (returns empty): develop's forward-raw
/// contract already covers it — the child confines a relative value under <userData>/ui-tests/,
/// which both processes resolve identically without CWD translation. Only an ABSOLUTE outLog is
/// rejected outright by the child's #1566 confinement (ConfinePathUnderSubdir, ui_test.run —
/// absolute / `..` rejected), so only that case needs the trusted --spawn parent to send a
/// confine-safe leaf basename (MakeConfineSafeSpawnOutLogBasename — no separators, entropy-suffixed
/// so concurrent/successive spawns don't collide inside the shared base) and relocate the child's
/// result back to the caller's path afterwards (RelocateChildOutLog). `outPath` and a relative
/// `outLog` are forwarded RAW, unchanged — this COEXISTS with, rather than reverts, develop's
/// forward-raw decision (the relative case CI exercises); it only adds absolute-path support that
/// forward-raw fails closed on.
std::string SwapOutLogForConfineSafeBasename(nlohmann::json& args) {
    if (!args.contains("outLog") || !args["outLog"].is_string())
        return std::string();
    const std::string requested = args["outLog"].get<std::string>();
    if (requested.empty())
        return std::string();

    // Relative outLog: forwarded RAW (develop forward-raw contract — the child confines it under
    // <userData>/ui-tests/). Nothing to swap and nothing to relocate afterwards.
    if (!fs::path(requested).is_absolute())
        return std::string();

    // Absolute outLog: the child's confinement rejects it, so send a confine-safe basename the
    // child accepts and return the caller's (already-absolute) target for the copy-back step.
    args["outLog"] = smatchet::cmd::MakeConfineSafeSpawnOutLogBasename(requested);
    return requested;
}

/// Copy the spawned child's confinement-anchored outLog (the path the child reported in its
/// result JSON, under <userData>/ui-tests/) back to the caller's originally-requested location
/// `requestedOutLog`. This is the relocation half of the basename-swap performed before the
/// command was forwarded (absolute-outLog case only): the child satisfied #1566 by writing inside
/// its confinement base, and the trusted parent now fulfils the caller's absolute target.
/// Best-effort + non-fatal — a missing/identical source only means there is nothing to relocate
/// (e.g. no tests ran, or the caller passed a relative outLog that was forwarded raw).
void RelocateChildOutLog(const std::string& requestedOutLog, const std::string& childResolvedOutLog) {
    if (requestedOutLog.empty() || childResolvedOutLog.empty())
        return;
    std::error_code ec;
    const fs::path src(childResolvedOutLog);
    const fs::path dst(requestedOutLog);
    if (fs::equivalent(src, dst, ec)) // already the same file (e.g. caller targeted the base)
        return;
    ec.clear();
    if (!fs::exists(src, ec) || ec) {
        std::fprintf(stderr, "[spawn] outLog: child wrote no log at %s (nothing to relocate)\n",
                     childResolvedOutLog.c_str()); // CLI stdout — product output, not logging
        return;
    }
    const fs::path parent = dst.parent_path();
    if (!parent.empty()) {
        ec.clear();
        fs::create_directories(parent, ec); // idempotent; copy below surfaces a real failure
    }
    ec.clear();
    fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        std::fprintf(stderr, "[spawn] outLog: could not relocate %s -> %s (%s)\n", childResolvedOutLog.c_str(),
                     requestedOutLog.c_str(), ec.message().c_str()); // CLI stdout — product output, not logging
        return;
    }
    std::fprintf(stderr, "[spawn] outLog: relocated child log -> %s\n",
                 requestedOutLog.c_str()); // CLI stdout — product output, not logging
}

} // namespace detail

#endif // SMATCHET_WITH_MCP

} // namespace cli
} // namespace smatchet
