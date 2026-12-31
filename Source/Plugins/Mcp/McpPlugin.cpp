#include "McpPlugin.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#endif

#include "AppController.h"
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
#include "ILuaBindingHost.h" // GetLuaBindingHost()->GetLuaMcpTools() — sol2-free MCP tool snapshot (#19c)
#endif
#include "ConfigManager.h"
#include "Commands/Command.h"
#include "LocalCommandLineSession.h" // is this the instance the local command line started
#include "Json/BoundedJsonParse.h"   // smatchet::json_safe::ParseBounded — depth/node-bounded ingress parse (#1271)
#include "JsonParseUtil.h"           // ParseJsonIntFieldLoose — range-checked int reads of client JSON
#include "McpAuthFailureLimitPure.h"
#include "McpJsonRpcPure.h"
#include "StringUtil.h" // Base64Encode — single-sourced base64 (was duplicated in mcp::pure)
#include "McpListenSocket.h"
#include "McpRateLimitPure.h"
#include "SpawnReadyProofPure.h"
#include <cstdio>  // std::remove, std::fopen/fwrite/fclose
#include <cstdlib> // std::getenv — spawn-token handshake (SMATCHET_MCP_SPAWN_TOKEN)
#if !defined(_WIN32)
#include <signal.h> // kill()
#include <unistd.h> // getpid(), gethostname()
#endif
#include "Commands/CommandRegistry.h"
#include "Logger.h"
#include <httplib.h>
#include <cpr/cpr.h>
#include <nlohmann/json.hpp>
#include <iomanip>
#include <sstream>
#include <thread>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <iterator>
#include <limits>
#include <memory>
#include <random>
#include <unordered_map>
#include <utility>
#include <mutex>

namespace {

using ::smatchet::mcp::OwnPortExclusively;
using ::smatchet::mcp::pure::AppendRegistryToolEntries;
using ::smatchet::mcp::pure::BuildRunLuaSummary;
using ::smatchet::mcp::pure::BuildRunLuaToolEntry;
using ::smatchet::mcp::pure::BuildToolCallSummary;
using ::smatchet::mcp::pure::CanAcceptSseConnection;
using ::smatchet::mcp::pure::ConstantTimeStringEquals;
using ::smatchet::mcp::pure::ExtractHostFromUrl;
using ::smatchet::mcp::pure::ExtractJsonRpcErrorMessage;
using ::smatchet::mcp::pure::IsAllowedAttachmentHostForTracker;
using ::smatchet::mcp::pure::IsLoopbackAddress;
using ::smatchet::mcp::pure::IsMcpHostOriginAllowed;
using ::smatchet::mcp::pure::IsMcpLanHostOriginAllowed;
using ::smatchet::mcp::pure::LooksLikeHttpUrl;
using ::smatchet::mcp::pure::NormalizeDomain;
using ::smatchet::mcp::pure::ResolveSseCorsOrigin;
using ::smatchet::mcp::pure::TruncateOneLine;
using ::smatchet::mcp::pure::UrlHasAmbiguousAuthority;

// The app's MCP activity panel exists only in a build with the server. The posix test lane compiles this file on its
// own against a core without it, so these two calls are the only ones that need the flag.
#if defined(SMATCHET_WITH_MCP)
void AppendMcpActivityLine(AppController* app, const std::string& line) {
    if (app != nullptr) {
        app->AppendMcpActivity(line);
    }
}
void NoteClientActivity(AppController* app) {
    if (app != nullptr) {
        app->NotifyMcpClientHttpActivity();
    }
}
#else
void AppendMcpActivityLine(AppController*, const std::string&) {}
void NoteClientActivity(AppController*) {}
#endif

long long CurrentPid() {
#if defined(_WIN32)
    return static_cast<long long>(GetCurrentProcessId());
#else
    return static_cast<long long>(getpid());
#endif
}

struct FileCloser {
    void operator()(std::FILE* f) const { std::fclose(f); }
};
using FileHandle = std::unique_ptr<std::FILE, FileCloser>; // custom-deleter

FileHandle OpenFile(const std::string& path, const char* mode) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // fopen: cross-platform — fopen_s is MSVC-only
#endif
    return FileHandle(std::fopen(path.c_str(), mode));
#ifdef _MSC_VER
#pragma warning(pop)
#endif
}

// {"pid", "port"} of the server that listens for this profile, so the CLI's attach mode finds it without
// --mcp-host / --mcp-port. Best effort: without the file the CLI falls back to its flags and the default port.
void WriteInstanceFile(const std::string& path, int port) {
    nlohmann::json inst;
    inst["pid"] = CurrentPid();
    inst["port"] = port;
    const std::string text = inst.dump();
    const FileHandle f = OpenFile(path, "wb");
    if (!f || std::fwrite(text.data(), 1, text.size(), f.get()) != text.size()) {
        LOG_DEBUG("MCP: instance JSON write failed");
    }
}

// The record as written by whichever Smatchet did so last; an empty object when there is none or it is damaged.
nlohmann::json ReadInstanceFile(const std::string& path) {
    std::string text;
    {
        const FileHandle f = OpenFile(path, "rb");
        if (!f) {
            return nlohmann::json::object();
        }
        char buf[512]; // the record is a few dozen bytes; a longer file is not ours
        text.assign(buf, std::fread(buf, 1, sizeof(buf), f.get()));
    }
    std::string parseErr;
    nlohmann::json inst = smatchet::json_safe::ParseBounded(text, parseErr, 512u);
    return parseErr.empty() && inst.is_object() ? inst : nlohmann::json::object();
}

// EPERM on POSIX is a live process of another user.
bool IsProcessAlive(long long pid) {
#if defined(_WIN32)
    if (pid <= 0 || pid > static_cast<long long>((std::numeric_limits<DWORD>::max)())) {
        return false;
    }
    struct HandleCloser {
        void operator()(void* h) const { CloseHandle(h); }
    };
    const std::unique_ptr<void, HandleCloser> process( // custom-deleter
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid)));
    DWORD exitCode = 0;
    return process && GetExitCodeProcess(process.get(), &exitCode) != 0 && exitCode == STILL_ACTIVE;
#else
    if (pid <= 0 || pid > static_cast<long long>((std::numeric_limits<pid_t>::max)())) {
        return false;
    }
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

// True when the record names another server that still listens: a second Smatchet on the profile (a `--spawn` child, or
// one started with its own port) must not replace that record, nor remove it when it exits (#3055).
bool AnotherServerIsPublished(const std::string& path, int ownPort) {
    const nlohmann::json inst = ReadInstanceFile(path);
    const int port = ParseJsonIntFieldLoose(inst, "port");
    const int pid = ParseJsonIntFieldLoose(inst, "pid");
    if (port < 1 || port > 65535 || port == ownPort || pid == CurrentPid() || !IsProcessAlive(pid)) {
        return false; // this server just took `ownPort`, so whoever wrote that is gone
    }
    httplib::Server probe;
    probe.set_socket_options(OwnPortExclusively);
    const bool isFree = probe.bind_to_port(SmatchetDefaults::Mcp::kBindLocalhost, port);
    probe.stop();
    return !isFree;
}

// Removes the file only while it names this process: another Smatchet on the same profile may have written it since.
void RemoveOwnInstanceFile(const std::string& path) {
    const nlohmann::json inst = ReadInstanceFile(path);
    const auto pid = inst.find("pid");
    if (pid != inst.end() && pid->is_number_integer() && pid->get<long long>() == CurrentPid()) {
        std::remove(path.c_str()); // best-effort; ignore failure
    }
}

long long NowMonotonicMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// This machine's name, which other machines may use in the Host header; empty when the system gives none.
std::string LocalMachineName() {
    char name[256] = {};
    if (gethostname(name, sizeof(name) - 1) != 0) {
        return std::string();
    }
    return std::string(name);
}

/// Answers a refused request in plain text, and logs who was refused and why (never the token).
void DenyRequest(AppController* app, const httplib::Request& req, httplib::Response& res, int status,
                 const char* reason, const char* body) {
    res.status = status;
    res.set_content(body, "text/plain");
    LOG_WARN("MCP: auth denied remote=%s status=%d reason=%s", req.remote_addr.c_str(), status, reason);
    AppendMcpActivityLine(app, "MCP: auth denied remote=" + req.remote_addr + " status=" + std::to_string(status) +
                                   " reason=" + reason);
}

} // namespace

namespace {

// 128 random bits. Not a credential (the routes that take it still check the token), but one client must not guess
// another's.
std::string NewSseSessionId() {
    std::random_device random;
    char hex[33] = {};
    for (int i = 0; i < 4; ++i) {
        std::snprintf(hex + i * 8, 9, "%08x", static_cast<unsigned int>(random()));
    }
    return std::string(hex, 32);
}

// What waits to be written on one open SSE stream.
struct SseOutbox {
    std::deque<std::string> Replies;
    std::size_t Bytes = 0;
    std::size_t Running = 0; ///< requests let in whose reply is not here yet
};

void RefuseSseRequest(httplib::Response& res, int status, const char* why) {
    res.status = status;
    res.set_content(smatchet::cmd::DumpWireJson({{"jsonrpc", "2.0"}, {"error", {{"code", -32000}, {"message", why}}}}),
                    "application/json");
}

} // namespace

struct McpPlugin::Impl {
    AppController* app = nullptr;
    bool hasStartSettings = false; // StartWith
    bool startAllowRemote = false;
    bool startAllowLuaExecution = false;
    std::string startAuthToken;
    void ApplyStartSettings(TrackerConfig& cfg) const {
        if (hasStartSettings) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
            if (std::getenv("SMATCHET_MCP_ALLOW_REMOTE") == nullptr) { // the environment wins, as in Load
                cfg.McpAllowRemote = startAllowRemote;
            }
#ifdef _MSC_VER
#pragma warning(pop)
#endif
            cfg.McpAllowLuaExecution = startAllowLuaExecution;
            cfg.McpAuthToken = startAuthToken;
        }
    }
    // Shutdown signaling for SSE chunked-content providers. Heartbeat lambdas
    // wait on shutdownCv with a 1s timeout instead of sleeping unconditionally
    // so OnStop() can reclaim worker threads within microseconds rather than
    // up to 1 second per connected client.
    // Declared BEFORE `svr` on purpose: members destroy in reverse order, and
    // `~Server` joins the worker pool in its destructor. If a worker is still
    // executing the chunked-content lambda when ~Impl begins (svr.stop() does
    // not synchronously drain in-flight handlers), it must read these primitives
    // through the raw `impl` pointer. Putting them before `svr` guarantees they
    // outlive `~Server`'s pool join.
    std::mutex shutdownMutex;
    std::condition_variable shutdownCv;
    std::atomic<bool> shuttingDown{false};
    /// McpServerStatus::ListenEnded: this server serves nobody, so the next settings change replaces it (#3056).
    std::atomic<bool> listenEnded{false};
    // Concurrent-SSE bound (security synthesis #20). Each accepted SSE stream parks a worker
    // in the heartbeat wait-loop; the httplib pool is 8, so this caps how many of those
    // workers SSE may hold (CanAcceptSseConnection) and rejects the rest with 503 instead of
    // letting them silently queue forever and exhaust the pool. Incremented on admit,
    // decremented when the chunked-content provider returns (stream closes).
    std::atomic<int> activeSseConnections{0};
    /// Replies waiting to be written on each open SSE stream, by the session id in that stream's endpoint URL (#3057).
    /// Guarded by shutdownMutex and signalled through shutdownCv, which the stream already waits on.
    std::unordered_map<std::string, SseOutbox> sseOutboxes;
    httplib::Server svr;
    std::thread thread;
    bool routes_installed = false;
    std::string bind_host = SmatchetDefaults::Mcp::kBindLocalhost;
    std::string auth_token;
    std::string machine_name; ///< LocalMachineName, for the Host check of the all-interfaces bind
    std::mutex authFailuresMutex;
    smatchet::mcp::pure::McpAuthFailureLimiter authFailures;
    // Spawn token adopted from SMATCHET_MCP_SPAWN_TOKEN by this instance, or by the one it
    // replaces (InheritSpawnToken). Retained because the env var is scrubbed after first
    // adoption, so a restart re-adopts this value instead of coming back tokenless and
    // 401ing every parent request (finding DR12a).
    std::string adopted_spawn_token;
    bool accept_spawn_token = false;   ///< AcceptSpawnToken was called
    std::string replaced_config_token; ///< the configured token that adopted_spawn_token stands in for
    std::vector<std::string> export_fields;
    bool allow_lua_execution = false;
    bool require_token_on_loopback = true;
    // tools/call token bucket (AGENTIC_INFRA_AUDIT.md B3). Guarded by its own mutex —
    // REST and JSON-RPC handlers run on different pool workers. Config-seeded at OnStart.
    std::mutex toolsCallBucketMutex;
    smatchet::mcp::pure::McpToolsCallBucket toolsCallBucket;
    int toolsCallRateBurst = 0;
    int toolsCallRateRefillPerSec = 0;
    /// The instance.json this server wrote after its bind and removes when it stops; empty when it wrote none.
    std::string instanceJsonPath;
    /// Orders the listen thread's bind (and the instance.json that follows it) against a stop: httplib's stop() does
    /// nothing before the bind, so a stop that lost that race would leave a server nobody can stop (#3053). Guards
    /// `instanceJsonPath`; `shuttingDown` is only set under it.
    std::mutex lifecycleMutex;
    /// A busy port is tried again, fast for 30 s and then every 5 s: a server that replaces another may find it held
    /// for as long as the old one has a call in flight (on Windows an accepted connection keeps an exclusively bound
    /// port taken after its listener is closed), and the other Smatchet or program that has it may be closing.
    int bindAttempts = 120;
    std::chrono::milliseconds bindRetryDelay{250};
};

McpPlugin::McpPlugin(int port) : port_(port), impl_(std::make_unique<Impl>()) {} // pimpl — Impl complete here

McpPlugin::~McpPlugin() {
    // cppcheck-suppress virtualCallInConstructor
    OnStop();
}

McpServerStatus McpPlugin::GetStatus() const {
    McpServerStatus s;
    if (!impl_) {
        return s;
    }
    s.PluginRegistered = true;
    s.ListenPort = port_;
    s.BindHost = impl_->bind_host;
    s.AuthRequired = !impl_->auth_token.empty();
    s.RoutesInstalled = impl_->routes_installed;
    s.ThreadJoinable = impl_->thread.joinable();
    s.ServerRunning = impl_->svr.is_running();
    s.ListenEnded = impl_->listenEnded.load();
    return s;
}

bool McpPlugin::AuthTokenMatches(const std::string& cfgToken) const {
    if (!impl_) {
        return true;
    }
    return smatchet::mcp::McpAuthTokenSatisfiesConfig(impl_->auth_token, cfgToken, impl_->adopted_spawn_token,
                                                      impl_->replaced_config_token);
}

bool McpPlugin::LuaExecutionEnabledMatches(const bool enabled) const {
    if (!impl_) {
        return true;
    }
    return impl_->allow_lua_execution == enabled;
}

void McpPlugin::SetBindRetryForTest(int attempts, std::chrono::milliseconds delay) {
    impl_->bindAttempts = attempts;
    impl_->bindRetryDelay = delay;
}

McpAdoptedSpawnToken McpPlugin::AdoptedSpawnToken() const {
    McpAdoptedSpawnToken adopted;
    if (impl_) {
        adopted.Token = impl_->adopted_spawn_token;
        adopted.ReplacedConfigToken = impl_->replaced_config_token;
    }
    return adopted;
}

void McpPlugin::InheritSpawnToken(const McpAdoptedSpawnToken& adopted) {
    if (impl_) {
        impl_->adopted_spawn_token = adopted.Token;
        impl_->replaced_config_token = adopted.ReplacedConfigToken;
    }
}

std::unique_ptr<IPlugin> McpPlugin::CreateStartingWith(int port, const TrackerConfig& live) {
    auto plugin = std::make_unique<McpPlugin>(port);
    plugin->StartWith(live);
    return std::unique_ptr<IPlugin>(std::move(plugin));
}

void McpPlugin::StartWith(const TrackerConfig& live) {
    if (!impl_) {
        return;
    }
    impl_->hasStartSettings = true;
    impl_->startAllowRemote = live.McpAllowRemote;
    impl_->startAllowLuaExecution = live.McpAllowLuaExecution;
    impl_->startAuthToken = live.McpAuthToken;
}

void McpPlugin::AcceptSpawnToken() {
    if (impl_) {
        impl_->accept_spawn_token = true;
    }
}

bool McpPlugin::NeedsRestart(const TrackerConfig& cfg) const {
    const McpServerStatus st = GetStatus();
    const int expectedPort =
        (cfg.McpPort >= 1 && cfg.McpPort <= 65535) ? cfg.McpPort : SmatchetDefaults::Mcp::kDefaultPort;
    const std::string expectedBind =
        cfg.McpAllowRemote ? SmatchetDefaults::Mcp::kBindAny : SmatchetDefaults::Mcp::kBindLocalhost;
    return (impl_ && impl_->listenEnded.load()) || st.ListenPort != expectedPort || st.BindHost != expectedBind ||
           !AuthTokenMatches(cfg.McpAuthToken) || !LuaExecutionEnabledMatches(cfg.McpAllowLuaExecution) ||
           (impl_ && impl_->require_token_on_loopback != cfg.McpRequireTokenOnLoopback) ||
           (impl_ && (impl_->toolsCallRateBurst != cfg.McpToolsCallRateBurst ||
                      impl_->toolsCallRateRefillPerSec != cfg.McpToolsCallRateRefillPerSec));
}

bool McpPlugin::Authorize(const httplib::Request& req, httplib::Response& res) {
    // A request read on a kept-alive connection just as the server stops: the settings it would run under are gone.
    if (impl_->shuttingDown.load()) {
        res.status = 503;
        res.set_content("The MCP server is stopping.", "text/plain");
        return false;
    }
    NoteClientActivity(impl_->app);
    // DNS-rebinding defence (security synthesis #4). When bound to loopback, the
    // only legitimate callers are local MCP clients, which send a loopback-literal
    // Host (`127.0.0.1:<port>` / `localhost`) and no (or a loopback) Origin. A
    // malicious web page that rebinds DNS to 127.0.0.1 reaches this port with the
    // attacker's hostname in Host and the attacker's Origin -- both rejected here,
    // independent of the bearer token. When McpAllowRemote bound us to 0.0.0.0, other machines
    // name this one by its address or name, so the Host rule is wider and the Origin rule the
    // same. Without a token only this machine is served, whatever the bind.
    const bool thisMachineOnly = impl_->bind_host == SmatchetDefaults::Mcp::kBindLocalhost || impl_->auth_token.empty();
    if (impl_->auth_token.empty() && !IsLoopbackAddress(req.remote_addr)) {
        DenyRequest(impl_->app, req, res, 403, "localhost_only", "MCP access denied: localhost only.");
        return false;
    }
    const std::string host = req.get_header_value("Host");
    const std::string origin = req.get_header_value("Origin");
    std::string hoReason;
    if (!(thisMachineOnly ? IsMcpHostOriginAllowed(host, origin, hoReason)
                          : IsMcpLanHostOriginAllowed(host, origin, impl_->machine_name, hoReason))) {
        DenyRequest(impl_->app, req, res, 403, hoReason.c_str(), "MCP access denied: invalid Host/Origin.");
        return false;
    }
    if (impl_->auth_token.empty()) {
        // Security hardening: a tokenless loopback server is reachable by ANY local
        // process. With McpRequireTokenOnLoopback ON (default), deny rather than admit
        // an unauthenticated local caller into the command registry. The operator opts
        // back into the legacy behavior by setting McpRequireTokenOnLoopback=false.
        if (impl_->require_token_on_loopback) {
            res.set_header("WWW-Authenticate", "Token realm=\"Smatchet MCP\"");
            DenyRequest(impl_->app, req, res, 401, "token_required_on_loopback",
                        "MCP requires an auth token. Set mcp_auth_token, or set "
                        "mcp_require_token_on_loopback=false to allow tokenless loopback access.");
            return false;
        }
        return true;
    }
    if (impl_->auth_token.size() < static_cast<size_t>(SmatchetDefaults::Mcp::kMinLanTokenLength) &&
        !IsLoopbackAddress(req.remote_addr)) {
        DenyRequest(impl_->app, req, res, 403, "token_too_short_for_lan",
                    "MCP access denied: other machines may connect only once a longer auth token is set in Smatchet.");
        return false;
    }
    return AuthorizeToken(req, res);
}

bool McpPlugin::AuthorizeToken(const httplib::Request& req, httplib::Response& res) {
    const std::string token = req.get_header_value("X-Smatchet-Token");
    const bool right = ConstantTimeStringEquals(token, impl_->auth_token);
    // A long token cannot be guessed, so the right one always passes: another client on the same address that
    // keeps sending an old one must not lock this one out. A short one has to wait with everyone else, or the
    // answer would keep telling a guesser which one is right.
    if (right && impl_->auth_token.size() >= static_cast<size_t>(SmatchetDefaults::Mcp::kMinLanTokenLength)) {
        return true;
    }
    long long waitMs = 0;
    // Only a sent token can be a guess: a request without one is not counted, and is answered 401 below.
    if (!token.empty()) {
        std::lock_guard<std::mutex> lock(impl_->authFailuresMutex);
        const long long nowMs = NowMonotonicMs();
        waitMs = impl_->authFailures.BlockedForMs(req.remote_addr, nowMs);
        if (waitMs == 0) {
            if (right) {
                return true;
            }
            impl_->authFailures.RecordFailure(req.remote_addr, nowMs);
        }
    }
    if (waitMs > 0) {
        res.set_header("Retry-After", std::to_string((waitMs + 999) / 1000));
        DenyRequest(impl_->app, req, res, 429, "too_many_wrong_tokens", "Too many wrong MCP tokens. Try again later.");
        return false;
    }
    res.set_header("WWW-Authenticate", "Token realm=\"Smatchet MCP\"");
    DenyRequest(impl_->app, req, res, 401, "invalid_or_missing_token", "Missing or invalid MCP token.");
    return false;
}

void McpPlugin::OnStart(AppController& app) {
    if (!impl_) {
        return;
    }
    impl_->app = &app;
    // Reset shutdown signal in case this plugin instance is being restarted
    // after a prior OnStop()/OnStart() cycle.
    impl_->shuttingDown.store(false);
    impl_->listenEnded.store(false);
    TrackerConfig cfg = ConfigManager::Load();
    impl_->ApplyStartSettings(cfg);
    impl_->hasStartSettings = false; // a later start of this instance reads the file again
    impl_->bind_host = cfg.McpAllowRemote ? SmatchetDefaults::Mcp::kBindAny : SmatchetDefaults::Mcp::kBindLocalhost;
    impl_->machine_name = LocalMachineName();
    // Spawn-handshake token adoption. McpRequireTokenOnLoopback is ON by default, so the CLI --spawn parent
    // hands its child a per-spawn random token in the inherited SMATCHET_MCP_SPAWN_TOKEN env var, and the child
    // requires exactly that one: every other local caller is still refused. It is used even when the profile has an
    // mcp_auth_token, so the parent never needs that long-lived token. The env var below is scrubbed after the first
    // read, so the adopted token is retained in impl_->adopted_spawn_token, and SyncMcpPluginWithConfig hands it to
    // the instance that replaces this one (finding DR12a). A changed mcp_auth_token ends the parent's access.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* spawnTokenEnv = std::getenv("SMATCHET_MCP_SPAWN_TOKEN");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    const bool spawnTokenInEnv = spawnTokenEnv != nullptr && spawnTokenEnv[0] != '\0';
    const std::string envSpawnToken =
        (spawnTokenInEnv && impl_->accept_spawn_token) ? std::string(spawnTokenEnv) : std::string();
    if (spawnTokenInEnv && !impl_->accept_spawn_token) {
        LOG_WARN("MCP: ignoring SMATCHET_MCP_SPAWN_TOKEN, this app was not launched by --spawn");
    }
    const smatchet::mcp::McpAuthTokenPlan tokenPlan = smatchet::mcp::PlanMcpAuthToken(
        cfg.McpAuthToken, envSpawnToken, impl_->adopted_spawn_token, impl_->replaced_config_token);
    impl_->auth_token = tokenPlan.effectiveToken;
    impl_->adopted_spawn_token = tokenPlan.retainedSpawnToken;
    impl_->replaced_config_token = tokenPlan.replacedConfigToken;
    if (spawnTokenInEnv) {
        // Scrub it, used or not: any subprocess we later spawn would inherit it.
#if defined(_WIN32)
        _putenv_s("SMATCHET_MCP_SPAWN_TOKEN", ""); // empty value deletes the var on Windows
#else
        ::unsetenv("SMATCHET_MCP_SPAWN_TOKEN");
#endif
    }
    impl_->allow_lua_execution = cfg.McpAllowLuaExecution;
    impl_->require_token_on_loopback = cfg.McpRequireTokenOnLoopback;
    impl_->toolsCallRateBurst = cfg.McpToolsCallRateBurst;
    impl_->toolsCallRateRefillPerSec = cfg.McpToolsCallRateRefillPerSec;
    impl_->toolsCallBucket.Tokens = static_cast<double>(impl_->toolsCallRateBurst);
    impl_->toolsCallBucket.LastRefillMs = NowMonotonicMs();
    if (cfg.McpExportFields.empty()) {
        impl_->export_fields = {
            "summary", "status", "priority", "assignee", "updated", "created", "labels", "issuetype",
        };
    } else {
        impl_->export_fields = cfg.McpExportFields;
    }

    // Limit request body and slow-read abuse when exposed on LAN.
    impl_->svr.set_payload_max_length(1u * 1024u * 1024u);
    impl_->svr.set_read_timeout(10, 0);
    impl_->svr.set_write_timeout(30, 0);
    impl_->svr.set_idle_interval(1, 0);

    // Route registration is order-sensitive (cpp-httplib matches in install
    // order). These phases install disjoint route sets in the same order as the
    // original monolithic OnStart — do not reorder.
    if (!impl_->routes_installed) {
        impl_->routes_installed = true;
        RegisterTicketRoutes();
        RegisterSpawnReadyRoute();
        RegisterToolsListRoute();
        RegisterToolsCallRoute();
        RegisterSseRoute();
        RegisterJsonRpcRoutes();
    }

    StartServerThread();
}

void McpPlugin::RegisterTicketRoutes() {
    impl_->svr.Get("/mcp/list_tickets",
                   [this](const httplib::Request& req, httplib::Response& res) { HandleListTickets(req, res); });

    // Attachment proxy:
    // Tracker attachment URLs generally require Basic Auth headers; Unreal's WebBrowser won't attach them.
    // We proxy through the MCP server (running in the same process) so Unreal can embed/load it.
    impl_->svr.Get("/mcp/attachment_proxy",
                   [this](const httplib::Request& req, httplib::Response& res) { HandleAttachmentProxy(req, res); });

    impl_->svr.Get("/mcp/search",
                   [this](const httplib::Request& req, httplib::Response& res) { HandleSearchTickets(req, res); });
}

void McpPlugin::HandleListTickets(const httplib::Request& req, httplib::Response& res) {
    if (!Authorize(req, res)) {
        return;
    }
    const auto ticketsPtr = impl_->app->GetActiveTicketsSnapshot();
    const auto& tickets = *ticketsPtr;
    nlohmann::json j = nlohmann::json::array();
    for (const auto& t : tickets) {
        nlohmann::json fields = nlohmann::json::object();
        for (const auto& fieldId : impl_->export_fields) {
            const auto it = t.fieldValues.find(fieldId);
            if (it != t.fieldValues.end()) {
                fields[fieldId] = it->second;
            }
        }
        j.push_back({{"id", t.id}, {"fields", std::move(fields)}});
    }
    res.set_content(smatchet::cmd::DumpWireJson(j), "application/json");
}

void McpPlugin::HandleAttachmentProxy(const httplib::Request& req, httplib::Response& res) {
    if (!Authorize(req, res)) {
        return;
    }
    const std::string targetUrl = req.get_param_value("url");
    if (targetUrl.empty()) {
        res.status = 400;
        res.set_content("Missing `url` query parameter.", "text/plain");
        return;
    }
    // Cap the URL length before any further work: the 1 MiB payload limit does
    // not bound query-string params, so an over-long url would otherwise buffer
    // unbounded. A real tracker attachment URL is well under 8 KiB.
    constexpr size_t kMaxAttachmentUrlBytes = 8u * 1024u;
    if (targetUrl.size() > kMaxAttachmentUrlBytes) {
        res.status = 414;
        res.set_content("`url` query parameter is too long.", "text/plain");
        return;
    }
    if (!LooksLikeHttpUrl(targetUrl)) {
        res.status = 400;
        res.set_content("Invalid `url` parameter (expected http/https).", "text/plain");
        return;
    }
    if (targetUrl.rfind("https://", 0) != 0) {
        res.status = 400;
        res.set_content("Attachment proxy requires https URLs.", "text/plain");
        return;
    }
    // Refuse an authority curl could read differently from the allow-list below. A
    // `https://allowed.tracker:x@evil.com/` or `https://evil.com%00.allowed.tracker/` query value (decoded to a NUL,
    // which ends the URL for curl) would otherwise pass it while the fetch, carrying the Basic-auth tracker credential,
    // hits the attacker's host.
    if (UrlHasAmbiguousAuthority(targetUrl)) {
        res.status = 400;
        res.set_content("Attachment URL must name a plain host with an optional port.", "text/plain");
        return;
    }
    const std::string targetHost = ExtractHostFromUrl(targetUrl);
    // One config for the allow-list and the credentials: after a site switch the previous site must not receive the
    // new site's token.
    const TrackerConfig currentCfg = ConfigManager::Load();
    if (!IsAllowedAttachmentHostForTracker(targetHost, NormalizeDomain(currentCfg.Domain), currentCfg.TrackerType)) {
        res.status = 403;
        res.set_content("Attachment host is not allowlisted.", "text/plain");
        return;
    }

    if (currentCfg.Email.empty() || currentCfg.ApiToken.empty() || currentCfg.Domain.empty()) {
        res.status = 500;
        res.set_content("Missing Tracker configuration (email/token/domain).", "text/plain");
        return;
    }

    const std::string basicCred = currentCfg.Email + ":" + currentCfg.ApiToken;
    const std::string authHeader = "Basic " + Base64Encode(basicCred);

    cpr::Header headers{
        {"Accept", "*/*"}, {"Authorization", authHeader}, {"User-Agent", "Smatchet/1.0 Tracker-Attachment-Proxy"}};
    cpr::Redirect redirect(false, false);

    constexpr size_t kMaxAttachmentProxyBytes = 10u * 1024u * 1024u;
    bool sizeExceeded = false;
    std::string bodyAccum;
    bodyAccum.reserve(64 * 1024);
    // A stop does not wait out the timeout below, whether the transfer is running or stalled (#3031).
    const std::atomic<bool>& stopping = impl_->shuttingDown;
    cpr::ProgressCallback progressCb{[&stopping](cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t,
                                                 intptr_t) -> bool { return !stopping.load(); }};
    cpr::WriteCallback writeCb{[&](std::string data, intptr_t) -> bool {
        if (bodyAccum.size() + data.size() > kMaxAttachmentProxyBytes) {
            sizeExceeded = true;
            return false;
        }
        bodyAccum.append(data);
        return true;
    }};
    const auto resp = cpr::Get(cpr::Url{targetUrl}, headers, redirect, writeCb, progressCb, cpr::ConnectTimeout{5000},
                               cpr::Timeout{60000});
    if (sizeExceeded) {
        res.status = 413;
        res.set_content("Attachment too large for proxy.", "text/plain");
        return;
    }
    if (resp.error.code != cpr::ErrorCode::OK || resp.status_code < 200 || resp.status_code >= 300) {
        res.status = 502;
        res.set_content("Attachment upstream fetch failed.", "text/plain");
        return;
    }

    std::string contentType = "application/octet-stream";
    try {
        const auto it = resp.header.find("Content-Type");
        if (it != resp.header.end()) {
            contentType = it->second;
        }
    } catch (...) { // catch-all-ok: keep default contentType on parse failure
    }

    res.status = resp.status_code;
    res.set_content(bodyAccum, contentType);
}

void McpPlugin::HandleSearchTickets(const httplib::Request& req, httplib::Response& res) {
    if (!Authorize(req, res)) {
        return;
    }
    std::string query = req.get_param_value("q");
    if (query.size() > 512) {
        res.status = 400;
        res.set_content("Query too long.", "text/plain");
        return;
    }
    const auto ticketsPtr = impl_->app->GetActiveTicketsSnapshot();
    const auto& tickets = *ticketsPtr;
    nlohmann::json j = nlohmann::json::array();
    for (const auto& t : tickets) {
        bool matches = (t.id.find(query) != std::string::npos);
        if (!matches) {
            for (const auto& fieldId : impl_->export_fields) {
                const auto it = t.fieldValues.find(fieldId);
                if (it == t.fieldValues.end())
                    continue;
                if (it->second.find(query) != std::string::npos) {
                    matches = true;
                    break;
                }
            }
        }
        if (matches) {
            nlohmann::json fields = nlohmann::json::object();
            for (const auto& fieldId : impl_->export_fields) {
                const auto it = t.fieldValues.find(fieldId);
                if (it != t.fieldValues.end()) {
                    fields[fieldId] = it->second;
                }
            }
            j.push_back({{"id", t.id}, {"fields", std::move(fields)}});
        }
    }
    res.set_content(smatchet::cmd::DumpWireJson(j), "application/json");
}

void McpPlugin::RegisterSpawnReadyRoute() {
    // The one route that answers without the token: it is how a --spawn parent learns that this listener is its
    // child before it sends the token anywhere (SpawnReadyProofPure.h). The answer names both ends of this
    // connection, opens nothing and says nothing about the token. An instance without a spawn token says 404. It is
    // signed with the spawn token even while a configured token has replaced it, so the parent still recognises its
    // child and then gets the ordinary 401.
    impl_->svr.Get(smatchet::spawn::kSpawnReadyPath, [this](const httplib::Request& req, httplib::Response& res) {
        if (impl_->shuttingDown.load()) {
            res.status = 503;
            res.set_content("The MCP server is stopping.", "text/plain");
            return;
        }
        std::string hostOriginReason;
        const bool local =
            IsLoopbackAddress(req.remote_addr) &&
            IsMcpHostOriginAllowed(req.get_header_value("Host"), req.get_header_value("Origin"), hostOriginReason);
        const std::string proof =
            local ? smatchet::spawn::SpawnReadyProof(impl_->adopted_spawn_token, req.get_param_value("nonce"),
                                                     req.local_addr, req.local_port, req.remote_addr, req.remote_port)
                  : std::string();
        if (proof.empty()) {
            res.status = 404;
            res.set_content("Not found.", "text/plain");
            return;
        }
        nlohmann::json body = nlohmann::json::object();
        body["proof"] = proof;
        res.set_content(body.dump(), "application/json");
    });
}

void McpPlugin::RegisterToolsListRoute() {
    impl_->svr.Get("/mcp/tools/list", [this](const httplib::Request& req, httplib::Response& res) {
        if (!Authorize(req, res))
            return;
        LOG_TRACE("MCP: GET /mcp/tools/list remote=%s", req.remote_addr.c_str());
        res.set_content(nlohmann::json{{"tools", BuildToolCatalogJson()}}.dump(), "application/json");
    });
}

void McpPlugin::RegisterToolsCallRoute() {
    impl_->svr.Post("/mcp/tools/call",
                    [this](const httplib::Request& req, httplib::Response& res) { HandleToolsCall(req, res); });
}

bool McpPlugin::AllowToolsCall(long long& retryAfterMs) {
    std::lock_guard<std::mutex> lock(impl_->toolsCallBucketMutex);
    const smatchet::mcp::pure::McpRateLimitDecision decision = smatchet::mcp::pure::ConsumeToolsCallToken(
        impl_->toolsCallBucket, impl_->toolsCallRateBurst, static_cast<double>(impl_->toolsCallRateRefillPerSec),
        NowMonotonicMs());
    retryAfterMs = decision.RetryAfterMs;
    return decision.Allow;
}

bool McpPlugin::RestToolsCallWithinRateLimit(const std::string& name, const std::string& remote,
                                             httplib::Response& res) {
    long long retryAfterMs = 0;
    if (AllowToolsCall(retryAfterMs)) {
        return true;
    }
    // Same HTTP-200 canonical-envelope convention as DispatchRegistryToolsCall: the
    // envelope carries the structured error so callers parse it, not the transport.
    const nlohmann::json envelope = {{"ok", false},
                                     {"command", name},
                                     {"error",
                                      {{"code", "rate-limited"},
                                       {"message", "tools/call rate limit exceeded"},
                                       {"details", {{"retry_after_ms", retryAfterMs}}}}}};
    res.set_content(
        nlohmann::json{{"content", {{{"type", "text"}, {"text", smatchet::cmd::DumpWireJson(envelope)}}}}}.dump(),
        "application/json");
    LOG_WARN("MCP: REST tools/call rate-limited tool=%s remote=%s", name.c_str(), remote.c_str());
    AppendMcpActivityLine(impl_->app, "MCP: REST tools/call " + name + " rate-limited remote=" + remote);
    return false;
}

void McpPlugin::DispatchRegistryToolsCall(const std::string& name, const nlohmann::json& arguments,
                                          const std::string& remote, httplib::Response& res) {
    smatchet::cmd::CommandContext cctx;
    cctx.ScenarioHost = impl_->app;
    cctx.Threading = impl_->app;
    cctx.Source = smatchet::cmd::CommandSource::Mcp;
    cctx.FromLocalCommandLine = smatchet::session::LaunchedByLocalCommandLine();
    cctx.ConfirmedDestructive = arguments.value("__confirm", false);
    cctx.McpLuaAllowed = impl_->allow_lua_execution;
    cctx.DryRun = arguments.value("__dry_run", false);
    cctx.TimeoutMs = ParseJsonIntFieldLoose(arguments, "__timeout_ms");
    smatchet::cmd::CommandResult cr = impl_->app->Commands().Dispatch(name, arguments, cctx);
    const nlohmann::json envelope = cr.ToWireJson(name, cctx.DryRun);
    const std::string envelopeStr = smatchet::cmd::DumpWireJson(envelope);
    LOG_TRACE("MCP: REST tools/call registry tool=%s ok=%d", name.c_str(), cr.Ok ? 1 : 0);
    AppendMcpActivityLine(impl_->app, "MCP: REST tools/call " + name +
                                          (cr.Ok ? " ok" : " FAIL(" + TruncateOneLine(cr.Error.Message, 80) + ")") +
                                          " remote=" + remote);
    // Always HTTP 200: the envelope carries ok/error; isError=true only for
    // genuine tool-call failures, not for structured command errors.
    res.set_content(nlohmann::json{{"content", {{{"type", "text"}, {"text", envelopeStr}}}}}.dump(),
                    "application/json");
}

void McpPlugin::EmitUnknownToolsCallEnvelope(const std::string& name, const nlohmann::json& arguments,
                                             const std::string& remote, httplib::Response& res) {
    smatchet::cmd::CommandContext cctx;
    cctx.ScenarioHost = impl_->app;
    cctx.Threading = impl_->app;
    cctx.Source = smatchet::cmd::CommandSource::Mcp;
    cctx.FromLocalCommandLine = smatchet::session::LaunchedByLocalCommandLine();
    smatchet::cmd::CommandResult cr = impl_->app->Commands().Dispatch(name, arguments, cctx);
    const nlohmann::json envelope = cr.ToWireJson(name, false);
    res.set_content(
        nlohmann::json{{"content", {{{"type", "text"}, {"text", smatchet::cmd::DumpWireJson(envelope)}}}}}.dump(),
        "application/json");
    AppendMcpActivityLine(impl_->app, "MCP: REST tools/call " + name + " unknown-command remote=" + remote);
}

void McpPlugin::HandleToolsCall(const httplib::Request& req, httplib::Response& res) {
    if (!Authorize(req, res))
        return;
    const std::string remote = req.remote_addr;
    try {
        // Depth/node-bounded parse of the raw HTTP body (ATTACKER-CONTROLLED). A bare
        // json::parse recurses once per nesting level and stack-overflows on a hostile
        // deep payload BEFORE name/arguments are extracted — the 1 MiB payload cap bounds
        // BYTES only, not depth (Pillar 3 — Never crash). On a cap hit return the same
        // structured HTTP-400 envelope the parse-exception path below produces; never log
        // the raw body.
        std::string parseErr;
        const nlohmann::json body =
            smatchet::json_safe::ParseBounded(req.body, parseErr, /*maxBytes=*/1u * 1024u * 1024u);
        if (!parseErr.empty()) {
            LOG_WARN("MCP: REST tools/call rejected malformed/oversized body remote=%s", remote.c_str());
            res.status = 400;
            res.set_content(smatchet::cmd::DumpWireJson({{"isError", true}, {"error", parseErr}}), "application/json");
            AppendMcpActivityLine(impl_->app, "MCP: REST tools/call FAIL remote=" + remote +
                                                  " err=parse error: " + TruncateOneLine(parseErr, 200));
            return;
        }
        std::string name = body.value("name", "");
        const nlohmann::json arguments = body.value("arguments", nlohmann::json::object());
        std::string paramsStr = arguments.dump();
        LOG_TRACE("MCP: REST POST /mcp/tools/call remote=%s tool=%s args_len=%zu body_len=%zu", req.remote_addr.c_str(),
                  name.c_str(), paramsStr.size(), req.body.size());
        // Token-bucket gate ahead of every dispatch arm (registry / run_lua / Lua MCP
        // tools / unknown-command) — B3: nothing bounded tool-call frequency before.
        if (!RestToolsCallWithinRateLimit(name, remote, res)) {
            return;
        }
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        // error / result are populated and consumed only by the Lua tool paths
        // (run_lua / isLuaMcpTool → EmitToolsCallResult). The registry and no-Lua
        // paths build their own envelopes, so these are unused when Lua is off.
        std::string error;
        std::string result;
#endif
        // Unified Command System: try registry first. Always returns HTTP 200
        // with a canonical envelope {ok, command, data|error} in content[0].text —
        // even for structured errors (confirm-required, not-found, etc.). This lets
        // callers parse the envelope rather than treating every error as a transport fail.
        if (impl_->app->Commands().Contains(name)) {
            DispatchRegistryToolsCall(name, arguments, remote, res);
            return;
        } else
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
            if (name == "run_lua") {
            if (!impl_->allow_lua_execution) {
                error = "run_lua is disabled by configuration";
                LOG_TRACE("MCP: run_lua rejected (disabled in config)");
                AppendMcpActivityLine(impl_->app, "MCP: REST tools/call run_lua FAIL remote=" + remote +
                                                      " err=disabled by configuration");
            } else {
                const nlohmann::json args = arguments;
                const std::string mode = args.value("mode", "");
                LOG_TRACE("MCP: run_lua mode=%s", mode.c_str());
                if (mode == "snippet") {
                    result = impl_->app->ExecuteLuaSnippetForMcp(args.value("code", std::string()),
                                                                 args.value("args", nlohmann::json::object()), error);
                } else if (mode == "script") {
                    result = impl_->app->ExecuteLuaScriptForMcp(args.value("script", std::string()),
                                                                args.value("args", nlohmann::json::object()), error);
                } else {
                    error = "run_lua requires mode='snippet' or mode='script'";
                }
            }
        } else {
            // Check whether this name belongs to an mcp.register_tool Lua tool before
            // trying ExecuteLuaMcpTool. If it's not a Lua MCP tool either, fall back to
            // the registry for a structured unknown-command response with fuzzy suggestions.
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
            const auto luaTools = impl_->app->GetLuaBindingHost()->GetLuaMcpTools();
            const bool isLuaMcpTool =
                std::any_of(luaTools.begin(), luaTools.end(), [&name](const auto& lt) { return lt.name == name; });
            if (isLuaMcpTool) {
                result = impl_->app->ExecuteLuaMcpTool(name, paramsStr, error);
            } else {
#endif
                // Not in registry, not run_lua, not a Lua MCP tool.
                // Dispatch through registry to get a canonical unknown-command envelope
                // with fuzzy suggestions (e.g. "did you mean 'tickets.search_active'?").
                EmitUnknownToolsCallEnvelope(name, arguments, remote, res);
                return;
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
            }
#endif
        }
#else
        // No Lua: unknown name → structured unknown-command from registry.
        {
            smatchet::cmd::CommandContext cctx;
            cctx.ScenarioHost = impl_->app;
            cctx.Threading = impl_->app;
            cctx.Source = smatchet::cmd::CommandSource::Mcp;
            cctx.FromLocalCommandLine = smatchet::session::LaunchedByLocalCommandLine();
            smatchet::cmd::CommandResult cr = impl_->app->Commands().Dispatch(name, arguments, cctx);
            const nlohmann::json envelope = cr.ToWireJson(name, false);
            res.set_content(
                nlohmann::json{{"content", {{{"type", "text"}, {"text", smatchet::cmd::DumpWireJson(envelope)}}}}}
                    .dump(),
                "application/json");
            return;
        }
#endif
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        // Only the Lua paths (run_lua / isLuaMcpTool) fall through to here with a
        // populated `result`; every non-Lua path above returns its own envelope
        // first, so this call is unreachable when Lua is compiled out (C4702 /WX).
        EmitToolsCallResult(res, name, remote, arguments, error, result);
#endif
    } catch (const std::exception& e) {
        LOG_TRACE("MCP: REST tools/call parse_exception %s", e.what());
        res.status = 400;
        res.set_content(smatchet::cmd::DumpWireJson({{"isError", true}, {"error", e.what()}}), "application/json");
        AppendMcpActivityLine(impl_->app, "MCP: REST tools/call FAIL remote=" + remote +
                                              " err=parse error: " + TruncateOneLine(e.what(), 200));
    }
}

void McpPlugin::EmitToolsCallResult(httplib::Response& res, const std::string& name, const std::string& remote,
                                    const nlohmann::json& arguments, const std::string& error,
                                    const std::string& result) {
    // cppcheck-suppress knownConditionTrueFalse  // !error.empty() is condition-
    // dependent on SMATCHET_WITH_LUA_AUTOMATION; only "always true" under #else.
    if (!error.empty()) {
        LOG_TRACE("MCP: REST tools/call error tool=%s %s", name.c_str(), error.c_str());
        res.status = (name == "run_lua" && !impl_->allow_lua_execution) ? 404 : 500;
        res.set_content(
            smatchet::cmd::DumpWireJson({{"isError", true}, {"content", {{{"type", "text"}, {"text", error}}}}}),
            "application/json");
        if (!(name == "run_lua" && !impl_->allow_lua_execution)) {
            AppendMcpActivityLine(impl_->app, "MCP: REST tools/call " + (name.empty() ? "?" : name) +
                                                  " FAIL remote=" + remote + " err=" + TruncateOneLine(error, 200));
        }
    } else {
        LOG_TRACE("MCP: REST tools/call ok tool=%s result_len=%zu", name.c_str(), result.size());
        res.set_content(smatchet::cmd::DumpWireJson({{"content", {{{"type", "text"}, {"text", result}}}}}),
                        "application/json");
        const std::string summary =
            (name == "run_lua") ? BuildRunLuaSummary(arguments) : BuildToolCallSummary(name, arguments);
        AppendMcpActivityLine(impl_->app, "MCP: REST tools/call " + (name.empty() ? "?" : name) +
                                              " ok remote=" + remote + " " + summary);
    }
}

void McpPlugin::RegisterSseRoute() {
    // --- Actual MCP JSON-RPC Specification (SSE) ---

    impl_->svr.Get(SmatchetDefaults::Mcp::kSsePath, [this](const httplib::Request& req, httplib::Response& res) {
        if (!Authorize(req, res))
            return;

        // Concurrent-SSE bound (security synthesis number 20). Reserve a slot BEFORE
        // streaming so a local client cannot open unbounded SSE streams and exhaust the
        // (size-8) httplib worker pool. Increment-then-check is race-free under concurrent
        // connects: claim a slot, and `sseGuard`'s deleter releases it on every exit path
        // (the over-cap 503 below, or when httplib destroys the content provider on close).
        Impl* impl = impl_.get();
        impl->activeSseConnections.fetch_add(1, std::memory_order_acq_rel);
        std::shared_ptr<void> sseGuard(static_cast<void*>(nullptr), [impl](void*) {
            impl->activeSseConnections.fetch_sub(1, std::memory_order_acq_rel);
        });
        // The pre-increment count = (current - 1); admit only if THAT was below the cap.
        if (!CanAcceptSseConnection(impl->activeSseConnections.load(std::memory_order_acquire) - 1)) {
            res.status = 503;
            res.set_header("Retry-After", "5");
            res.set_content("{\"error\":\"too many concurrent SSE connections\"}", "application/json");
            LOG_WARN("MCP: rejected SSE connect — concurrent-connection cap reached (remote=%s)",
                     req.remote_addr.c_str());
            return; // sseGuard releases the reserved slot.
        }

        const std::string sessionId = NewSseSessionId();
        {
            std::lock_guard<std::mutex> lk(impl->shutdownMutex);
            impl->sseOutboxes[sessionId];
        }
        const std::shared_ptr<void> sessionGuard(static_cast<void*>(nullptr), [impl, sessionId](void*) {
            std::lock_guard<std::mutex> lk(impl->shutdownMutex);
            impl->sseOutboxes.erase(sessionId);
        });
        res.set_header("Content-Type", "text/event-stream");
        res.set_header("Cache-Control", "no-cache");
        res.set_header("Connection", "keep-alive");
        // CORS: never wildcard — see ResolveSseCorsOrigin. Echo the Authorize-vetted Origin on
        // the loopback bind; emit no CORS header on the 0.0.0.0 bind.
        const std::string corsOrigin = ResolveSseCorsOrigin(req.get_header_value("Origin"),
                                                            impl->bind_host == SmatchetDefaults::Mcp::kBindLocalhost);
        if (!corsOrigin.empty()) {
            res.set_header("Access-Control-Allow-Origin", corsOrigin);
            // The grant varies by request Origin; without Vary a cache could serve one
            // origin's grant to another.
            res.set_header("Vary", "Origin");
        }

        const std::string endpoint = "/mcp/messages?sessionId=" + sessionId;
        std::string event = "event: endpoint\ndata: " + endpoint + "\n\n";
        res.set_chunked_content_provider(
            "text/event-stream",
            [event, impl, sseGuard, sessionGuard, sessionId](size_t offset, httplib::DataSink& sink) {
                if (offset == 0) {
                    // Initial endpoint event. `sink.write` returns false on client disconnect.
                    return sink.write(event.data(), event.size());
                }
                // Wait up to 1s for a reply to send or for shutdown, which closes the stream: without that
                // early-out a server stop would wait out the sleep of every connected client.
                std::deque<std::string> replies;
                {
                    std::unique_lock<std::mutex> lk(impl->shutdownMutex);
                    SseOutbox& outbox = impl->sseOutboxes[sessionId];
                    impl->shutdownCv.wait_for(lk, std::chrono::seconds(1), [impl, &outbox] {
                        return impl->shuttingDown.load() || !outbox.Replies.empty();
                    });
                    if (impl->shuttingDown.load()) {
                        return false;
                    }
                    replies.swap(outbox.Replies);
                    outbox.Bytes = 0;
                }
                for (const std::string& reply : replies) {
                    if (impl->shuttingDown.load()) {
                        return false; // a client that reads slowly must not hold up the exit
                    }
                    const std::string message = "event: message\ndata: " + reply + "\n\n";
                    if (!sink.write(message.data(), message.size())) {
                        return false;
                    }
                }
                if (!replies.empty()) {
                    return true;
                }
                constexpr char kSseHeartbeat[] = ": heartbeat\n\n";
                return sink.write(kSseHeartbeat, sizeof(kSseHeartbeat) - 1);
            },
            nullptr);
    });
}

bool McpPlugin::AdmitSseRequest(const std::string& sessionId, bool wantsReply, httplib::Response& res) {
    // Decided before the request runs: one that ran and is then refused would be sent again, and its write repeated.
    // A client that posts without reading its stream must not grow the outbox without end.
    constexpr std::size_t kMaxWaitingReplies = 64;
    constexpr std::size_t kMaxWaitingBytes = 8u * 1024u * 1024u;
    std::lock_guard<std::mutex> lk(impl_->shutdownMutex);
    const auto it = impl_->sseOutboxes.find(sessionId);
    if (it == impl_->sseOutboxes.end()) {
        RefuseSseRequest(res, 404, "Unknown session: open GET /mcp/sse again. The request was not run.");
        return false;
    }
    SseOutbox& outbox = it->second;
    if (!wantsReply) {
        return true;
    }
    if (outbox.Replies.size() + outbox.Running >= kMaxWaitingReplies || outbox.Bytes >= kMaxWaitingBytes) {
        RefuseSseRequest(res, 503, "The session's stream is not being read. The request was not run.");
        return false;
    }
    ++outbox.Running;
    return true;
}

void McpPlugin::SendJsonRpcReply(const std::string& sessionId, const nlohmann::json& reply, httplib::Response& res) {
    std::string text = smatchet::cmd::DumpWireJson(reply);
    if (!sessionId.empty()) {
        std::lock_guard<std::mutex> lk(impl_->shutdownMutex);
        const auto it = impl_->sseOutboxes.find(sessionId);
        if (it != impl_->sseOutboxes.end() && !impl_->shuttingDown.load()) {
            SseOutbox& outbox = it->second;
            const std::size_t bytes = text.size();
            outbox.Replies.push_back(std::move(text));
            outbox.Bytes += bytes;
            --outbox.Running;
            impl_->shutdownCv.notify_all();
            res.status = 202;
            res.set_content("Accepted", "text/plain");
            return;
        }
        // The stream closed, or closes now, while the request ran: say here that it did, or the client would repeat it.
    }
    res.set_content(text, "application/json");
}

void McpPlugin::HandleJsonRpcRegistryCall(const std::string& name, const nlohmann::json& params,
                                          const std::string& rpcRemote, nlohmann::json& jres) {
    const nlohmann::json args = params.value("arguments", nlohmann::json::object());
    smatchet::cmd::CommandContext cctx;
    cctx.ScenarioHost = impl_->app;
    cctx.Threading = impl_->app;
    cctx.Source = smatchet::cmd::CommandSource::Mcp;
    cctx.FromLocalCommandLine = smatchet::session::LaunchedByLocalCommandLine();
    cctx.ConfirmedDestructive = args.value("__confirm", false);
    cctx.McpLuaAllowed = impl_->allow_lua_execution;
    cctx.DryRun = args.value("__dry_run", false);
    cctx.TimeoutMs = ParseJsonIntFieldLoose(args, "__timeout_ms");
    smatchet::cmd::CommandResult cr = impl_->app->Commands().Dispatch(name, args, cctx);
    const nlohmann::json envelope = cr.ToWireJson(name, cctx.DryRun);
    // MCP `result.content[0].text` carries the envelope as a string —
    // that's the standard MCP shape and what hosts know to parse. The
    // envelope itself stays the canonical JSON contract for agents.
    jres["result"] = {{"content", {{{"type", "text"}, {"text", smatchet::cmd::DumpWireJson(envelope)}}}}};
    AppendMcpActivityLine(impl_->app,
                          "MCP: JSON-RPC tools/call " + name + (cr.Ok ? " ok" : " FAIL") + " remote=" + rpcRemote);
}

void McpPlugin::HandleJsonRpcRunLua(const nlohmann::json& params, const std::string& rpcRemote, nlohmann::json& jres) {
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    const nlohmann::json luaArgs = params.value("arguments", nlohmann::json::object());
    if (!impl_->allow_lua_execution) {
        jres["error"] = {{"code", -32601}, {"message", "Method not found"}};
        AppendMcpActivityLine(impl_->app, "MCP: JSON-RPC tools/call run_lua FAIL remote=" + rpcRemote +
                                              " err=disabled by configuration");
    } else {
        std::string error;
        std::string result;
        const std::string mode = luaArgs.value("mode", "");
        if (mode == "snippet") {
            result = impl_->app->ExecuteLuaSnippetForMcp(luaArgs.value("code", std::string()),
                                                         luaArgs.value("args", nlohmann::json::object()), error);
        } else if (mode == "script") {
            result = impl_->app->ExecuteLuaScriptForMcp(luaArgs.value("script", std::string()),
                                                        luaArgs.value("args", nlohmann::json::object()), error);
        } else {
            error = "run_lua requires mode='snippet' or mode='script'";
        }
        if (!error.empty()) {
            jres["error"] = {{"code", -32603}, {"message", error}};
        } else {
            jres["result"] = {{"content", {{{"type", "text"}, {"text", result}}}}};
        }
        if (jres.contains("error")) {
            AppendMcpActivityLine(impl_->app, "MCP: JSON-RPC tools/call run_lua FAIL remote=" + rpcRemote +
                                                  " err=" + ExtractJsonRpcErrorMessage(jres, 256));
        } else {
            AppendMcpActivityLine(impl_->app, "MCP: JSON-RPC tools/call run_lua ok remote=" + rpcRemote + " " +
                                                  BuildRunLuaSummary(luaArgs));
        }
    }
#else
    (void)params;
    jres["error"] = {{"code", -32601}, {"message", "Method not found"}};
    AppendMcpActivityLine(impl_->app,
                          "MCP: JSON-RPC tools/call run_lua FAIL remote=" + rpcRemote + " err=Lua automation disabled");
#endif
}

void McpPlugin::HandleJsonRpcToolsCall(const std::string& remote, const nlohmann::json& params, nlohmann::json& jres) {
    const std::string name = params.value("name", "");
    const std::string rpcRemote = remote;
    LOG_TRACE("MCP: JSON-RPC tools/call tool=%s", name.c_str());

    // Same token-bucket gate as the REST route — both entry points share one bucket.
    long long retryAfterMs = 0;
    if (!AllowToolsCall(retryAfterMs)) {
        jres["error"] = {{"code", -32000},
                         {"message", "rate-limited: tools/call rate limit exceeded; retry after " +
                                         std::to_string(retryAfterMs) + " ms"}};
        LOG_WARN("MCP: JSON-RPC tools/call rate-limited tool=%s remote=%s", name.c_str(), rpcRemote.c_str());
        AppendMcpActivityLine(impl_->app, "MCP: JSON-RPC tools/call " + name + " rate-limited remote=" + rpcRemote);
        return;
    }

    if (impl_->app->Commands().Contains(name)) {
        HandleJsonRpcRegistryCall(name, params, rpcRemote, jres);
    } else if (name == "run_lua") {
        HandleJsonRpcRunLua(params, rpcRemote, jres);
    } else if (name == "list_active_tickets") {
        const auto ticketsPtr = impl_->app->GetActiveTicketsSnapshot();
        nlohmann::json ticketIds = nlohmann::json::array();
        std::transform(ticketsPtr->begin(), ticketsPtr->end(), std::back_inserter(ticketIds),
                       [](const auto& t) { return t.id; });
        jres["result"] = {
            {"content", {{{"type", "text"}, {"text", "Active Tickets: " + smatchet::cmd::DumpWireJson(ticketIds)}}}}};
        AppendMcpActivityLine(impl_->app, "MCP: JSON-RPC tools/call list_active_tickets ok remote=" + rpcRemote +
                                              " count=" + std::to_string(ticketIds.size()));
    } else if (name == "search_active_tickets") {
        auto args = params.value("arguments", nlohmann::json::object());
        std::string query = args.value("query", "");
        const auto ticketsPtr = impl_->app->GetActiveTicketsSnapshot();
        nlohmann::json matches = nlohmann::json::array();
        for (const auto& t : *ticketsPtr) {
            const bool hit = (t.id.find(query) != std::string::npos) ||
                             std::any_of(t.fieldValues.begin(), t.fieldValues.end(),
                                         [&](const auto& kv) { return kv.second.find(query) != std::string::npos; });
            if (hit) {
                matches.push_back(t.id);
            }
        }
        jres["result"] = {
            {"content",
             {{{"type", "text"},
               {"text", "Search Results for '" + query + "': " + smatchet::cmd::DumpWireJson(matches)}}}}};
        AppendMcpActivityLine(impl_->app, "MCP: JSON-RPC tools/call search_active_tickets ok remote=" + rpcRemote +
                                              " query=" + TruncateOneLine(query, 80) +
                                              " matches=" + std::to_string(matches.size()));
    } else {
        // Check Lua tools
        const nlohmann::json argObj = params.value("arguments", nlohmann::json::object());
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        std::string argsStr = argObj.dump();
        std::string error;
        const std::string result = impl_->app->ExecuteLuaMcpTool(name, argsStr, error);
        smatchet::mcp::pure::SetLuaToolReply(jres, result, error);
#else
        jres["error"] = {{"code", -32601}, {"message", "Method not found"}};
#endif
        if (jres.contains("error")) {
            AppendMcpActivityLine(impl_->app, "MCP: JSON-RPC tools/call " + (name.empty() ? "?" : name) +
                                                  " FAIL remote=" + rpcRemote +
                                                  " err=" + ExtractJsonRpcErrorMessage(jres, 256));
        } else {
            AppendMcpActivityLine(impl_->app, "MCP: JSON-RPC tools/call " + (name.empty() ? "?" : name) +
                                                  " ok remote=" + rpcRemote + " " + BuildToolCallSummary(name, argObj));
        }
    }
}

nlohmann::json McpPlugin::BuildToolCatalogJson() const {
    nlohmann::json toolList = nlohmann::json::array();

    // Unified Command System — canonical command catalog. Legacy names
    // `list_active_tickets` / `search_active_tickets` are aliases on the matching
    // registry commands, so they route through tools/call without a duplicate entry.
    AppendRegistryToolEntries(impl_->app->Commands().All(), smatchet::session::LaunchedByLocalCommandLine(),
                              impl_->allow_lua_execution, toolList);

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    if (impl_->allow_lua_execution) {
        toolList.push_back(BuildRunLuaToolEntry());
    }
    const auto tools = impl_->app->GetLuaBindingHost()->GetLuaMcpTools();
    std::transform(tools.begin(), tools.end(), std::back_inserter(toolList), [](const auto& t) {
        return nlohmann::json{{"name", t.name}, {"description", t.description}, {"inputSchema", t.parametersSchema}};
    });
#endif
    return toolList;
}

void McpPlugin::HandleJsonRpcResourcesRead(const nlohmann::json& params, nlohmann::json& jres) {
    const std::string uri = params.value("uri", std::string());
    if (uri == "smatchet://commands") {
        // The command catalog is generated in-process (no shipped-binary
        // filesystem dependency) — serialize the SAME array tools/list returns.
        nlohmann::json entry;
        entry["uri"] = uri;
        entry["mimeType"] = "application/json";
        entry["text"] = BuildToolCatalogJson().dump();
        nlohmann::json contents = nlohmann::json::array();
        contents.push_back(entry);
        jres["result"]["contents"] = contents;
    } else {
        jres["error"] = {{"code", -32602},
                         {"message", std::string("Unknown resource URI: ") + TruncateOneLine(uri, 120)}};
    }
}

void McpPlugin::RegisterJsonRpcRoutes() {
    // Streamable HTTP clients (e.g. Cursor) POST JSON-RPC to the same URL as the SSE endpoint; legacy clients
    // POST to /mcp/messages after reading the endpoint event from GET /mcp/sse.
    auto handleMcpJsonRpcPost = [this](const httplib::Request& req, httplib::Response& res) {
        if (!Authorize(req, res))
            return;

        std::string sessionId; // set once the stream of the SSE client waits for this request's reply
        nlohmann::json jres = {{"jsonrpc", "2.0"}};
        try {
            // Depth/node-bounded parse of the raw HTTP body (ATTACKER-CONTROLLED). A bare
            // json::parse recurses once per nesting level and stack-overflows on a hostile
            // deep payload — the 1 MiB payload cap bounds BYTES only, not depth (Pillar 3 —
            // Never crash). On a cap hit return the JSON-RPC -32700 parse error the
            // parse-exception path below produces; never log the raw body.
            std::string parseErr;
            const nlohmann::json jreq =
                smatchet::json_safe::ParseBounded(req.body, parseErr, /*maxBytes=*/1u * 1024u * 1024u);
            if (!parseErr.empty()) {
                LOG_WARN("MCP: JSON-RPC rejected malformed/oversized body remote=%s", req.remote_addr.c_str());
                res.status = 400;
                res.set_content(
                    smatchet::cmd::DumpWireJson(
                        {{"jsonrpc", "2.0"},
                         {"error", {{"code", -32700}, {"message", std::string("Parse error: ") + parseErr}}}}),
                    "application/json");
                AppendMcpActivityLine(impl_->app, std::string("MCP: JSON-RPC parse FAIL remote=") + req.remote_addr +
                                                      " err=" + TruncateOneLine(parseErr, 200));
                return;
            }
            std::string method = jreq.value("method", "");
            const bool isNotification = !jreq.contains("id");
            LOG_TRACE("MCP: JSON-RPC remote=%s method=%s notification=%d body_len=%zu", req.remote_addr.c_str(),
                      method.c_str(), isNotification ? 1 : 0, req.body.size());
            const std::string requestedSession = req.get_param_value("sessionId");
            if (!requestedSession.empty() && !AdmitSseRequest(requestedSession, !isNotification, res)) {
                return;
            }
            if (isNotification) {
                res.status = requestedSession.empty() ? 200 : 202;
                return;
            }
            sessionId = requestedSession; // from here on the stream waits for a reply
            jres["id"] = jreq["id"];

            if (method == "initialize") {
                const auto initParams = jreq.value("params", nlohmann::json::object());
                std::string negotiatedProtocol = initParams.value("protocolVersion", std::string("2024-11-05"));
                if (negotiatedProtocol.empty()) {
                    negotiatedProtocol = "2024-11-05";
                }
                jres["result"] = {
                    {"protocolVersion", negotiatedProtocol},
                    {"capabilities", {{"tools", nlohmann::json::object()}, {"resources", nlohmann::json::object()}}},
                    {"serverInfo", {{"name", "Smatchet"}, {"version", "1.2"}}}};
                AppendMcpActivityLine(impl_->app, std::string("MCP: JSON-RPC initialize ok remote=") + req.remote_addr +
                                                      " protocol=" + TruncateOneLine(negotiatedProtocol, 64));
            } else if (method == "tools/list") {
                const nlohmann::json toolList = BuildToolCatalogJson();
                jres["result"] = {{"tools", toolList}};
                AppendMcpActivityLine(impl_->app, std::string("MCP: JSON-RPC tools/list ok remote=") + req.remote_addr +
                                                      " tools=" + std::to_string(toolList.size()));
            } else if (method == "tools/call") {
                const auto params = jreq.value("params", nlohmann::json::object());
                HandleJsonRpcToolsCall(req.remote_addr, params, jres);
            } else if (method == "resources/list") {
                // In-process resources only (P2): the command catalog is the one
                // resource always available in a shipped binary; dev-repo docs are
                // NOT on disk beside the app, so they are deliberately not exposed.
                nlohmann::json resource;
                resource["uri"] = "smatchet://commands";
                resource["name"] = "Smatchet command catalog";
                resource["description"] =
                    "The full Smatchet command registry (same catalog as tools/list) as a JSON array of "
                    "{name, description, inputSchema}. Read it to orient before calling tools/call.";
                resource["mimeType"] = "application/json";
                nlohmann::json resourceList = nlohmann::json::array();
                resourceList.push_back(resource);
                jres["result"]["resources"] = resourceList;
                AppendMcpActivityLine(impl_->app,
                                      std::string("MCP: JSON-RPC resources/list ok remote=") + req.remote_addr);
            } else if (method == "resources/read") {
                const auto params = jreq.value("params", nlohmann::json::object());
                HandleJsonRpcResourcesRead(params, jres);
                AppendMcpActivityLine(impl_->app,
                                      std::string("MCP: JSON-RPC resources/read remote=") + req.remote_addr +
                                          " uri=" + TruncateOneLine(params.value("uri", std::string()), 120));
            } else {
                jres["error"] = {{"code", -32601}, {"message", "Method not found"}};
                AppendMcpActivityLine(impl_->app, std::string("MCP: JSON-RPC FAIL remote=") + req.remote_addr +
                                                      " method=" + TruncateOneLine(method, 120) +
                                                      " err=method not found");
            }

            SendJsonRpcReply(sessionId, jres, res);
        } catch (const std::exception& e) {
            if (!sessionId.empty()) { // the client reads the stream, so the error goes there, with its id
                jres.erase("result");
                jres["error"] = {{"code", -32603}, {"message", std::string("Internal error: ") + e.what()}};
                SendJsonRpcReply(sessionId, jres, res);
                AppendMcpActivityLine(impl_->app, std::string("MCP: JSON-RPC FAIL remote=") + req.remote_addr +
                                                      " err=" + TruncateOneLine(e.what(), 200));
                return;
            }
            res.status = 400;
            res.set_content(smatchet::cmd::DumpWireJson(
                                {{"jsonrpc", "2.0"},
                                 {"error", {{"code", -32700}, {"message", std::string("Parse error: ") + e.what()}}}}),
                            "application/json");
            AppendMcpActivityLine(impl_->app, std::string("MCP: JSON-RPC parse FAIL remote=") + req.remote_addr +
                                                  " err=" + TruncateOneLine(e.what(), 200));
        }
    };

    impl_->svr.Post("/mcp/messages", handleMcpJsonRpcPost);
    impl_->svr.Post(SmatchetDefaults::Mcp::kSsePath, handleMcpJsonRpcPost);
}

void McpPlugin::StartServerThread() {
    if (impl_->thread.joinable()) {
        return;
    }

    // #987: cap httplib's worker pool — the default queue spawns
    // max(8, hardware_concurrency()-1) threads (a 47-thread burst on a 48-core
    // box; one failed std::thread ctor under build load = std::system_error).
    // 8 (not the notify server's 2): EACH connected client parks ~2 workers — an
    // SSE stream sits permanently in the heartbeat wait loop AND keep-alive parks
    // one per persistent POST channel — so two clients already consume ~4. A pool
    // that small would silently exhaust (the next connection queues forever in
    // httplib's unbounded job deque with no log line — a hang that is worse to
    // diagnose than the crash). 8 covers a few concurrent MCP hosts + long tool
    // calls while still killing the 47-thread burst and its ~47 MB stack reserve.
    impl_->svr.new_task_queue = [] {
        return new httplib::ThreadPool(8); // httplib owns the queue
    };

    // #987 review HIGH-2: guard the std::thread CONSTRUCTOR — it throws
    // std::system_error under the same thread-exhaustion pressure, and unguarded
    // it would escape StartServerThread() to std::terminate. The listen lambda's
    // own body is already guarded below; this covers the spawn itself.
    try {
        impl_->thread = std::thread([this]() { RunServer(); });
    } catch (const std::exception& e) {
        AppendMcpActivityLine(impl_->app, std::string("MCP: listen thread spawn failed: ") + e.what());
        LOG_WARN("MCP server: listen thread spawn failed (%s); saving the MCP settings again retries", e.what());
        impl_->svr.stop();
        impl_->listenEnded.store(true);
    }
}

bool McpPlugin::BindAndPublish() {
    impl_->svr.set_socket_options(OwnPortExclusively);
    AppendMcpActivityLine(impl_->app,
                          std::string("MCP: binding ") + impl_->bind_host + ":" + std::to_string(port_) + "...");
    constexpr std::chrono::seconds kSlowRetry(5);
    // A server that `--ephemeral` starts tries its port once, and one that replaces it (it inherits the spawn token)
    // stops after the quick tries: their parent waits for a limited time only.
    const bool givesUp = impl_->accept_spawn_token || !impl_->adopted_spawn_token.empty();
    const int quickTries = impl_->accept_spawn_token ? 1 : impl_->bindAttempts;
    for (int attempt = 0;; ++attempt) {
        {
            std::lock_guard<std::mutex> lifecycle(impl_->lifecycleMutex);
            if (impl_->shuttingDown.load()) {
                return false;
            }
            if (impl_->svr.bind_to_port(impl_->bind_host, port_)) {
                impl_->listenEnded.store(false);
                // Only the instance that owns the port names itself: one that failed to bind must not hide the one
                // still serving (#3055).
                const std::string record = ConfigManager::GetUserDataDirectory() + "instance.json";
                if (!AnotherServerIsPublished(record, port_)) {
                    WriteInstanceFile(record, port_);
                    impl_->instanceJsonPath = record;
                }
                return true;
            }
            impl_->svr.stop(); // clears the failed bind, which would refuse the next one
        }
        if (attempt == 0 && quickTries > 1) {
            AppendMcpActivityLine(impl_->app, "MCP: the port is in use or not permitted; trying again for a while.");
        }
        const bool patient = attempt + 1 < quickTries;
        if (attempt + 1 == quickTries) {
            impl_->listenEnded.store(true);
            AppendMcpActivityLine(impl_->app, std::string("MCP: bind failed (port in use or permission denied)") +
                                                  (givesUp ? "." : "; still trying."));
            LOG_ERROR("MCP server: bind_to_port failed for %s:%d", impl_->bind_host.c_str(), port_);
            if (givesUp) {
                return false;
            }
        }
        // Any other server keeps trying: on Windows the port stays taken until the last call of a stopped server has
        // ended.
        const std::chrono::milliseconds delay = patient ? impl_->bindRetryDelay : kSlowRetry;
        std::unique_lock<std::mutex> lk(impl_->shutdownMutex);
        if (impl_->shutdownCv.wait_for(lk, delay, [this]() { return impl_->shuttingDown.load(); })) {
            return false;
        }
    }
}

void McpPlugin::RunServer() {
    try {
        // `listen()` blocks until `stop()`, so activity would stay empty during normal use.
        // Split bind vs accept loop so we can log as soon as the port is open.
        if (!BindAndPublish()) {
            impl_->listenEnded.store(true);
            return;
        }
        AppendMcpActivityLine(impl_->app, std::string("MCP: listening on http://") + impl_->bind_host + ":" +
                                              std::to_string(port_) + " (MCP routes ready).");
        const bool ok = impl_->svr.listen_after_bind();
        AppendMcpActivityLine(impl_->app, std::string("MCP: HTTP server stopped (listen returned ") +
                                              (ok ? "true" : "false") + ").");
    } catch (const std::exception& e) {
        AppendMcpActivityLine(impl_->app, std::string("MCP: listen thread exception: ") + e.what());
        LOG_ERROR("MCP server thread error: %s", e.what());
    } catch (...) {
        AppendMcpActivityLine(impl_->app, "MCP: listen thread unknown exception.");
        LOG_ERROR("MCP server thread unknown error");
    }
    impl_->listenEnded.store(true);
}

void McpPlugin::BeginStop() {
    if (!impl_) {
        return;
    }
    {
        std::lock_guard<std::mutex> lifecycle(impl_->lifecycleMutex);
        {
            std::lock_guard<std::mutex> lk(impl_->shutdownMutex);
            impl_->shuttingDown.store(true);
        }
        impl_->svr.stop(); // closes the listen socket, so a replacement can take the port
        // The CLI must not find a server that is gone. Before a replacement writes its own record.
        if (!impl_->instanceJsonPath.empty()) {
            RemoveOwnInstanceFile(impl_->instanceJsonPath);
            impl_->instanceJsonPath.clear();
        }
    }
    // Wake any SSE heartbeat lambdas blocked in shutdownCv.wait_for, so the join does not wait out their cycle.
    impl_->shutdownCv.notify_all();
}

void McpPlugin::OnStop() {
    if (!impl_ || !impl_->thread.joinable()) {
        return;
    }
    BeginStop();
    impl_->thread.join();
}
