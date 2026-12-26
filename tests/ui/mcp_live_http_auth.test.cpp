// mcp_live_http_auth.test.cpp — bucket-E integration coverage for the MCP
// live-HTTP `Authorize` path (AGENTIC_INFRA_AUDIT.md finding C6).
//
// WHY THIS EXISTS: `IsMcpHostOriginAllowed`, `ConstantTimeStringEquals`, and
// `CanAcceptSseConnection` all have pure-helper doctests, but nothing drove
// `McpPlugin::Authorize` over a REAL httplib socket — the layer where route
// registration order and header plumbing could silently diverge from the pure
// helpers. This test starts a real `McpPlugin` and asserts the wire behaviour
// a hostile local client would observe.
//
// TEST-LOCAL SERVER, NOT THE RIG'S: the bucket-E run itself is driven over MCP
// (the CLI parent spawns this exe with --mcp-port and dispatches ui_test.run
// through the registered plugin). Restarting THAT plugin via
// PluginHost::SyncMcpPluginWithConfig would sever the parent's connection
// mid-run — so this test constructs a SECOND McpPlugin instance on its own
// port and starts it directly with OnStart(app). The fixture snapshots and
// restores both the persisted config (OnStart re-reads ConfigManager::Load()
// for the auth token) and instance.json (OnStart of the test plugin overwrites
// it; OnStop deletes it — either would orphan the rig's own discovery file).
// The one exception is SpawnedInstance_LaunchPinsEndpoint: it syncs the rig's
// own host to prove that an --ephemeral launch keeps its server.
//
// ASSERTED OVER REAL HTTP (loopback bind, token configured,
// require_token_on_loopback ON — the secure defaults):
//   1. valid token, loopback Host, no Origin          → 200 (tools/list body)
//   2. no token                                        → 401 + WWW-Authenticate
//   3. wrong token                                     → 401
//   4. hostile Host (DNS-rebind shape) + VALID token   → 403 (Host gate fires
//      before the token check — cpp-httplib (v0.49+) honours a caller-supplied
//      Host header: it only auto-fills when the request has none)
//   5. hostile Origin + VALID token                    → 403
//   6. kMaxConcurrentSseConnections (4) streams held   → 5th SSE connect → 503

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_MCP)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "ConfigManager.h"
#include "LocalCommandLineSession.h"
#include "McpAuthFailureLimitPure.h"
#include "McpJsonRpcPure.h"
#include "McpPlugin.h"
#include "PluginHost.h"
#include "Ui/SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <httplib.h>

#include <atomic>
#include <cstdlib>
#include <chrono>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

const char kTestToken[] = "bucket-e-mcp-live-auth-token";

// Fixture with unconditional teardown: IM_CHECK returns out of TestFunc on
// failure, so every cleanup step lives in the destructor — SSE holder threads
// joined, the test server stopped, instance.json and the persisted config
// restored — no matter where the test bails.
struct LiveMcpFixture {
    std::unique_ptr<McpPlugin> Plugin;
    TrackerConfig OriginalCfg;
    bool CfgSnapshotted = false;
    std::string InstancePath;
    std::string InstanceJsonBackup;
    bool HadInstanceJson = false;
    std::atomic<bool> SseRelease{false};
    std::atomic<int> SseConnected{0};
    std::vector<std::thread> SseHolders;
    // The rig starts this process with --spawn, so its MCP callers count as the user's own command line. Off here: the
    // test's client has to look like one that reaches the user's open window.
    const bool WasLocalCommandLine =
        smatchet::session::detail::LaunchedByLocalCommandLineFlag().exchange(false, std::memory_order_relaxed);

    ~LiveMcpFixture() {
        SseRelease.store(true, std::memory_order_release);
        for (size_t i = 0; i < SseHolders.size(); ++i) {
            if (SseHolders[i].joinable()) {
                SseHolders[i].join();
            }
        }
        if (Plugin) {
            Plugin->OnStop(); // also deletes instance.json (ours, restored below)
            Plugin.reset();
        }
        if (HadInstanceJson && !InstancePath.empty()) {
            std::ofstream out(InstancePath.c_str(), std::ios::binary | std::ios::trunc);
            if (out.is_open()) {
                out << InstanceJsonBackup;
            }
        }
        if (CfgSnapshotted) {
            ConfigManager::Save(OriginalCfg);
        }
        smatchet::session::detail::LaunchedByLocalCommandLineFlag().store(WasLocalCommandLine,
                                                                          std::memory_order_relaxed);
    }
};

httplib::Client MakeClient(int port) {
    httplib::Client cli("127.0.0.1", port);
    cli.set_connection_timeout(5, 0);
    cli.set_read_timeout(5, 0);
    cli.set_write_timeout(5, 0);
    return cli;
}

// Keep the rig parent's instance.json: our plugin's OnStart overwrites it with the test port and OnStop deletes it.
void SnapshotInstanceJson(LiveMcpFixture& fx) {
    fx.InstancePath = ConfigManager::GetUserDataDirectory() + "instance.json";
    /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - test harness (TestFunc coroutine), not the product UI thread
    std::ifstream in(fx.InstancePath.c_str(), std::ios::binary);
    if (in.is_open()) {
        std::ostringstream buf;
        buf << in.rdbuf();
        fx.InstanceJsonBackup = buf.str();
        fx.HadInstanceJson = true;
    }
}

// Start a test-local server; a busy candidate port just fails the bind (ServerRunning stays false), so try the next
// one. `startWith`, when given, goes to McpPlugin::StartWith first; `beforeStart` runs last before each start. Returns
// the port, or 0.
int StartOnFreePort(LiveMcpFixture& fx, AppController& app, const TrackerConfig* startWith,
                    const std::function<void(McpPlugin&)>& beforeStart = nullptr) {
    const int kCandidatePorts[] = {38763, 45817, 52929};
    for (size_t p = 0; p < sizeof(kCandidatePorts) / sizeof(kCandidatePorts[0]); ++p) {
        fx.Plugin = std::make_unique<McpPlugin>(kCandidatePorts[p]);
        if (startWith != nullptr) {
            fx.Plugin->StartWith(*startWith);
        }
        if (beforeStart) {
            beforeStart(*fx.Plugin);
        }
        fx.Plugin->OnStart(app);
        for (int i = 0; i < 300 && !fx.Plugin->GetStatus().ServerRunning; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (fx.Plugin->GetStatus().ServerRunning) {
            return kCandidatePorts[p];
        }
        fx.Plugin->OnStop();
    }
    return 0;
}

// The environment's bind wins over McpPlugin::StartWith, so a test whose token is in the source skips when it is set.
bool EnvironmentSetsBind() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    return std::getenv("SMATCHET_MCP_ALLOW_REMOTE") != nullptr;
#ifdef _MSC_VER
#pragma warning(pop)
#endif
}

// A Preferences change of an MCP restart setting reaches the file only with its debounced save, and Load() gives a
// restart key's running value while a config.set of it waits for the next start. The restart Preferences drives must
// still run what Preferences shows: turning Lua execution off there must turn it off now, and a new token saved with
// the change guards the restarted server at once.
void RegisterStartWithTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "McpLiveHttp", "StartWith_RunsWhatPreferencesShows");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        // Loopback only: this server's token is in the source.
        const TrackerConfig loaded = ConfigManager::Load();
        if (EnvironmentSetsBind() || loaded.McpAllowRemote) {
            ctx->LogInfo("SKIP: the profile or SMATCHET_MCP_ALLOW_REMOTE binds MCP to the network");
            return;
        }
        LiveMcpFixture fx;
        SnapshotInstanceJson(fx);
        TrackerConfig shown = loaded;
        shown.McpAllowRemote = false;
        shown.McpAllowLuaExecution = !loaded.McpAllowLuaExecution;
        shown.McpAuthToken = "bucket-e-start-with-token"; // the token saved with the change, not the file's
        const int port = StartOnFreePort(fx, *app, &shown);
        IM_CHECK(port != 0);
        shown.McpPort = port;
        TrackerConfig fromFile = loaded;
        fromFile.McpPort = port;
        IM_CHECK(!fx.Plugin->NeedsRestart(shown)); // runs the shown Lua setting and token
        IM_CHECK(fx.Plugin->AuthTokenMatches("bucket-e-start-with-token"));
        IM_CHECK(fx.Plugin->NeedsRestart(fromFile));
    };
}

const char kSpawnTokenVar[] = "SMATCHET_MCP_SPAWN_TOKEN";

void SetSpawnTokenVar(const char* value) {
#if defined(_WIN32)
    _putenv_s(kSpawnTokenVar, value);
#else
    ::setenv(kSpawnTokenVar, value, 1);
#endif
}

bool SpawnTokenVarIsSet() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* const value = std::getenv(kSpawnTokenVar);
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return value != nullptr && value[0] != '\0';
}

// The status of a tools/list request, retried while the server is still binding; 0 when it never answers.
int ToolsListStatus(int port, const char* token) {
    for (int i = 0; i < 30; ++i) {
        httplib::Client cli = MakeClient(port);
        httplib::Headers h;
        if (token != nullptr) {
            h.emplace("X-Smatchet-Token", token);
        }
        httplib::Result httpRes = cli.Get("/mcp/tools/list", h);
        if (httpRes) {
            return httpRes->status;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return 0;
}

// The one-time token of `cmd --spawn` replaces the configured one only in the app that was launched for it. A value
// left in the environment of any other app changes nothing. Both drop the variable, so no child process inherits it.
void RegisterSpawnTokenTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "McpLiveHttp", "SpawnToken_OnlyInASpawnedApp");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        TrackerConfig shown = ConfigManager::Load();
        shown.McpAuthToken = kTestToken;
        shown.McpAllowRemote = false;
        const char spawnToken[] = "bucket-e-spawn-token";
        for (const bool spawned : {false, true}) {
            LiveMcpFixture fx;
            SnapshotInstanceJson(fx);
            const int port = StartOnFreePort(fx, *app, &shown, [&](McpPlugin& plugin) {
                SetSpawnTokenVar(spawnToken);
                if (spawned) {
                    plugin.AcceptSpawnToken();
                }
            });
            const bool variableLeft = SpawnTokenVarIsSet();
            SetSpawnTokenVar("");
            IM_CHECK(port != 0);
            IM_CHECK(!variableLeft);
            IM_CHECK_EQ(ToolsListStatus(port, kTestToken), spawned ? 401 : 200);
            IM_CHECK_EQ(ToolsListStatus(port, spawnToken), spawned ? 200 : 401);
        }
    };
}

// After too many wrong tokens an address waits, whichever token it sends; a request without one is still a 401.
void RegisterWrongTokenLimitTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "McpLiveHttp", "WrongTokens_AreLimited");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        TrackerConfig shown = ConfigManager::Load();
        shown.McpAuthToken = kTestToken;
        shown.McpAllowRemote = false;
        LiveMcpFixture fx;
        SnapshotInstanceJson(fx);
        const int port = StartOnFreePort(fx, *app, &shown);
        IM_CHECK(port != 0);
        IM_CHECK_EQ(ToolsListStatus(port, kTestToken), 200);
        for (int i = 0; i < smatchet::mcp::pure::kAuthFailureBurst; ++i) {
            IM_CHECK_EQ(ToolsListStatus(port, "not-the-token"), 401);
        }
        // One failure is forgotten every few seconds, so more are sent until the limit is met.
        int status = 401;
        for (int i = 0; i < 5 && status == 401; ++i) {
            status = ToolsListStatus(port, "not-the-token");
        }
        IM_CHECK_EQ(status, 429);
        IM_CHECK_EQ(ToolsListStatus(port, nullptr), 401);
    };
}

void RegisterLiveHttpAuthTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "McpLiveHttp", "Authorize_RealSocket");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        LiveMcpFixture fx;

        // Snapshot instance.json BEFORE our plugin's OnStart overwrites it with
        // the test port (and OnStop later deletes it) — the rig's parent CLI
        // owns that file.
        SnapshotInstanceJson(fx);

        // OnStart reads the persisted config for the auth token + hardening
        // knobs; persist a known token, then restore the snapshot as soon as
        // the server is up (the plugin never re-reads config after OnStart).
        fx.OriginalCfg = ConfigManager::Load();
        fx.CfgSnapshotted = true;
        {
            TrackerConfig cfg = fx.OriginalCfg;
            cfg.McpAuthToken = kTestToken;
            cfg.McpRequireTokenOnLoopback = true;
            cfg.McpAllowRemote = false; // loopback bind → Host/Origin gate armed
            cfg.McpAllowLuaExecution = false;
            ConfigManager::Save(cfg);
        }

        const int port = StartOnFreePort(fx, *app, nullptr);
        IM_CHECK(port != 0);
        ConfigManager::Save(fx.OriginalCfg); // token captured by the server; restore early
        IM_CHECK(fx.Plugin->GetStatus().AuthRequired);

        // 1. Valid token, loopback Host (client auto-fills 127.0.0.1:<port>),
        //    no Origin → 200 with the tools/list payload.
        {
            httplib::Client cli = MakeClient(port);
            httplib::Headers h;
            h.emplace("X-Smatchet-Token", kTestToken);
            httplib::Result httpRes = cli.Get("/mcp/tools/list", h);
            IM_CHECK(httpRes.error() == httplib::Error::Success);
            IM_CHECK_EQ(httpRes->status, 200);
            IM_CHECK(httpRes->body.find("tools") != std::string::npos);
            // Lua execution is off: nothing that evaluates Lua is offered, and a call by name is refused.
            IM_CHECK(httpRes->body.find(R"("name":"debug.lua_)") == std::string::npos);
            IM_CHECK(httpRes->body.find(R"("name":"run_lua")") == std::string::npos);
            // Nor is approving a script, whatever the setting.
            IM_CHECK(httpRes->body.find(R"("name":"lua.approve-script")") == std::string::npos);
            httpRes = cli.Post("/mcp/tools/call", h,
                               R"({"name":"debug.lua_eval","arguments":{"code":"return 1","__confirm":true}})",
                               "application/json");
            IM_CHECK(httpRes.error() == httplib::Error::Success);
            IM_CHECK_EQ(httpRes->status, 200);
            IM_CHECK(httpRes->body.find("mcpAllowLuaExecution") != std::string::npos);
            // A client cannot approve a script or turn the setting on for itself, though it confirms the call.
            for (
                const char* call :
                {R"({"name":"lua.approve-script","arguments":{"script":"SmatchetHooks.lua","__confirm":true}})",
                 R"({"name":"config.set","arguments":{"key":"mcpAllowLuaExecution","value":"true","__confirm":true}})"}) {
                httpRes = cli.Post("/mcp/tools/call", h, call, "application/json");
                IM_CHECK(httpRes.error() == httplib::Error::Success);
                IM_CHECK_EQ(httpRes->status, 200);
                IM_CHECK(httpRes->body.find("forbidden") != std::string::npos);
            }
            IM_CHECK_EQ(ConfigManager::LoadSaved().McpAllowLuaExecution, fx.OriginalCfg.McpAllowLuaExecution);
        }

        // 2. No token → 401 + WWW-Authenticate challenge.
        {
            httplib::Client cli = MakeClient(port);
            httplib::Result httpRes = cli.Get("/mcp/tools/list");
            IM_CHECK(httpRes.error() == httplib::Error::Success);
            IM_CHECK_EQ(httpRes->status, 401);
            IM_CHECK(httpRes->has_header("WWW-Authenticate"));
        }

        // 3. Wrong token → 401 (constant-time compare rejects).
        {
            httplib::Client cli = MakeClient(port);
            httplib::Headers h;
            h.emplace("X-Smatchet-Token", "not-the-token");
            httplib::Result httpRes = cli.Get("/mcp/tools/list", h);
            IM_CHECK(httpRes.error() == httplib::Error::Success);
            IM_CHECK_EQ(httpRes->status, 401);
        }

        // 4. DNS-rebind shape: attacker's hostname in Host, token VALID —
        //    the Host gate must fire before the token is even considered.
        {
            httplib::Client cli = MakeClient(port);
            httplib::Headers h;
            h.emplace("Host", "evil.example");
            h.emplace("X-Smatchet-Token", kTestToken);
            httplib::Result httpRes = cli.Get("/mcp/tools/list", h);
            IM_CHECK(httpRes.error() == httplib::Error::Success);
            IM_CHECK_EQ(httpRes->status, 403);
        }

        // 5. Cross-origin browser shape: hostile Origin, token VALID → 403.
        {
            httplib::Client cli = MakeClient(port);
            httplib::Headers h;
            h.emplace("Origin", "https://evil.example");
            h.emplace("X-Smatchet-Token", kTestToken);
            httplib::Result httpRes = cli.Get("/mcp/tools/list", h);
            IM_CHECK(httpRes.error() == httplib::Error::Success);
            IM_CHECK_EQ(httpRes->status, 403);
        }

        // 6. SSE cap: hold kMaxConcurrentSseConnections streams open (each
        //    holder counts itself connected on the initial `endpoint` event and
        //    then keeps the stream alive until SseRelease), then assert the
        //    next connect is rejected 503 with Retry-After.
        {
            const int kCap = smatchet::mcp::pure::kMaxConcurrentSseConnections;
            LiveMcpFixture* fxp = &fx;
            for (int i = 0; i < kCap; ++i) {
                fx.SseHolders.emplace_back([fxp, port]() {
                    httplib::Client cli("127.0.0.1", port);
                    cli.set_connection_timeout(5, 0);
                    // Read timeout must exceed the server's 1 s heartbeat cadence.
                    cli.set_read_timeout(10, 0);
                    httplib::Headers h;
                    h.emplace("X-Smatchet-Token", kTestToken);
                    bool counted = false;
                    cli.Get("/mcp/sse", h, [fxp, &counted](const char*, size_t) {
                        if (!counted) {
                            counted = true;
                            fxp->SseConnected.fetch_add(1, std::memory_order_acq_rel);
                        }
                        // false aborts the stream — released by the fixture.
                        return !fxp->SseRelease.load(std::memory_order_acquire);
                    });
                });
            }
            for (int i = 0; i < 500 && fx.SseConnected.load(std::memory_order_acquire) < kCap; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            IM_CHECK_EQ(fx.SseConnected.load(std::memory_order_acquire), kCap);

            httplib::Client cli = MakeClient(port);
            httplib::Headers h;
            h.emplace("X-Smatchet-Token", kTestToken);
            httplib::Result httpRes = cli.Get("/mcp/sse", h);
            IM_CHECK(httpRes.error() == httplib::Error::Success);
            IM_CHECK_EQ(httpRes->status, 503);
            IM_CHECK(httpRes->has_header("Retry-After"));
        }
        // Fixture destructor: release + join SSE holders, stop the test server,
        // restore instance.json and the persisted config.
    };
}

// The attachment proxy sends the tracker credentials, so its allow-list must be the site they belong to: a server
// started before a site switch must not send the new site's token to the previous one. The
// config has no email, so an allowed URL stops at "missing configuration" and nothing is ever sent.
void RegisterAttachmentProxySiteTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "McpLiveHttp", "AttachmentProxy_FollowsSiteSwitch");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        LiveMcpFixture fx;
        SnapshotInstanceJson(fx);
        fx.OriginalCfg = ConfigManager::Load();
        fx.CfgSnapshotted = true;
        TrackerConfig cfg = fx.OriginalCfg;
        cfg.McpAuthToken = kTestToken;
        cfg.McpAllowRemote = false;
        cfg.Email.clear();
        cfg.Domain = "old-site.invalid";
        ConfigManager::Save(cfg);
        const int port = StartOnFreePort(fx, *app, nullptr);
        IM_CHECK(port != 0);
        cfg.Domain = "new-site.invalid";
        ConfigManager::Save(cfg);

        const auto proxyStatus = [port](const char* encodedUrl) {
            httplib::Client cli = MakeClient(port);
            httplib::Headers h;
            h.emplace("X-Smatchet-Token", kTestToken);
            httplib::Result httpRes = cli.Get(std::string("/mcp/attachment_proxy?url=") + encodedUrl, h);
            return httpRes ? httpRes->status : 0;
        };
        IM_CHECK_EQ(proxyStatus("https://old-site.invalid/a.png"), 403);
        IM_CHECK_EQ(proxyStatus("https://new-site.invalid/a.png"), 500); // allowed, then no email to sign in with
        IM_CHECK_EQ(proxyStatus("https://evil.invalid%00.new-site.invalid/a.png"), 400);
        IM_CHECK_EQ(proxyStatus("https://new-site.invalid:x@evil.invalid/a.png"), 400);
    };
}

struct SpawnTokenEnvGuard {
    explicit SpawnTokenEnvGuard(const char* value) { SetSpawnTokenVar(value); }
    ~SpawnTokenEnvGuard() { SetSpawnTokenVar(""); }
};

// Starts `host` the way a `--spawn` child starts: one MCP plugin, its token in the environment. Returns the port, or 0.
int StartSpawnedHost(std::unique_ptr<PluginHost>& host, AppController& app, const TrackerConfig& cfg,
                     const char* token) {
    const int kCandidatePorts[] = {39847, 46901, 53011};
    for (size_t p = 0; p < sizeof(kCandidatePorts) / sizeof(kCandidatePorts[0]); ++p) {
        SetSpawnTokenVar(token);
        host = std::make_unique<PluginHost>();
        host->SetMcpPluginFactory(&McpPlugin::CreateStartingWith);
        auto plugin = std::make_unique<McpPlugin>(kCandidatePorts[p]);
        plugin->StartWith(cfg);
        plugin->AcceptSpawnToken();
        host->Register(std::move(plugin));
        host->OnStart(app);
        for (int i = 0; i < 300 && !host->GetMcpServerStatus().ServerRunning; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (host->GetMcpServerStatus().ServerRunning) {
            return kCandidatePorts[p];
        }
        host->OnStop();
    }
    return 0;
}

// Drives the real restart: PluginHost replaces the plugin instance, so a token kept only in the old one is lost and
// the parent process gets 401 for every later request, its quit included.
void RegisterSpawnedRestartTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "McpLiveHttp", "SpawnedInstance_KeepsTokenAndEndpoint");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const char* const kSpawnToken = "bucket-e-spawn-token";
        const char* const kConfiguredToken = "bucket-e-configured-token";
        TrackerConfig cfg = ConfigManager::Load();
        if (EnvironmentSetsBind() || !cfg.McpRequireTokenOnLoopback) {
            ctx->LogInfo("SKIP: SMATCHET_MCP_ALLOW_REMOTE is set, or loopback needs no token here");
            return;
        }
        cfg.McpAuthToken = kConfiguredToken; // the spawn token stands in for it, also after a restart
        cfg.McpAllowRemote = false;
        cfg.McpEnabled = true;

        LiveMcpFixture fx; // restores the rig's instance.json after the host below stops
        SnapshotInstanceJson(fx);
        const SpawnTokenEnvGuard env("");
        std::unique_ptr<PluginHost> host;
        const int port = StartSpawnedHost(host, *app, cfg, kSpawnToken);
        IM_CHECK(port != 0);
        cfg.McpPort = port;
        IM_CHECK_EQ(ToolsListStatus(port, kSpawnToken), 200);

        // A setting that restarts the server.
        cfg.McpAllowLuaExecution = !cfg.McpAllowLuaExecution;
        host->SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(ToolsListStatus(port, kSpawnToken), 200);
        IM_CHECK_EQ(ToolsListStatus(port, kConfiguredToken), 401);
        IM_CHECK_EQ(ToolsListStatus(port, nullptr), 401);

        // Off and on again.
        cfg.McpEnabled = false;
        host->SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK(!host->GetMcpServerStatus().PluginRegistered);
        cfg.McpEnabled = true;
        host->SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(ToolsListStatus(port, kSpawnToken), 200);

        // A different token configured since then wins.
        cfg.McpAuthToken = kTestToken;
        host->SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(ToolsListStatus(port, kTestToken), 200);
        IM_CHECK_EQ(ToolsListStatus(port, kSpawnToken), 401);
        cfg.McpAuthToken = kConfiguredToken;

        // Launched with --ephemeral: the saved settings say MCP is off, on another port. The server stays put.
        host->PinMcpEndpoint(port);
        cfg.McpEnabled = false;
        cfg.McpPort = port + 1;
        host->SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(host->GetMcpServerStatus().ListenPort, port);
        IM_CHECK_EQ(ToolsListStatus(port, kSpawnToken), 200);
    };
}

// Holds a port the way another program would, so an MCP server on it cannot bind.
class PortBlocker {
  public:
    explicit PortBlocker(int port) {
        svr_.set_socket_options([](socket_t sock) {
#if defined(_WIN32)
            httplib::set_socket_opt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
            httplib::set_socket_opt(sock, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
        });
        holds_ = svr_.bind_to_port("127.0.0.1", port);
    }
    ~PortBlocker() { Release(); }
    bool Holds() const { return holds_; }
    void Release() { svr_.stop(); }

  private:
    httplib::Server svr_;
    bool holds_ = false;
};

// The launch port was busy. A pinned server cannot be turned off and on, so the next sync retries it; one that
// listens is left alone.
void RegisterPinnedBindRetryTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "McpLiveHttp", "SpawnedInstance_RetriesBusyPort");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        TrackerConfig cfg = ConfigManager::Load();
        if (app == nullptr || EnvironmentSetsBind() || !cfg.McpRequireTokenOnLoopback) {
            ctx->LogInfo("SKIP: app not booted, SMATCHET_MCP_ALLOW_REMOTE is set, or loopback needs no token here");
            return;
        }
        const char* const kSpawnToken = "bucket-e-spawn-token";
        const int kPort = 41873;
        cfg.McpAuthToken.clear();
        cfg.McpAllowRemote = false;
        cfg.McpEnabled = false; // the saved settings of a spawned instance
        cfg.McpPort = kPort;

        LiveMcpFixture fx; // restores the rig's instance.json after the host below stops
        SnapshotInstanceJson(fx);
        PortBlocker blocker(kPort);
        IM_CHECK(blocker.Holds());

        const SpawnTokenEnvGuard env(kSpawnToken);
        int built = 0;
        PluginHost host;
        host.SetMcpPluginFactory([&built](int port, const TrackerConfig& live) {
            ++built;
            return McpPlugin::CreateStartingWith(port, live);
        });
        auto plugin = std::make_unique<McpPlugin>(kPort);
        plugin->StartWith(cfg);
        plugin->AcceptSpawnToken();
        plugin->SetBindRetryForTest(1, std::chrono::milliseconds(10)); // reports the busy port after one try, not 30 s
        host.Register(std::move(plugin));
        host.PinMcpEndpoint(kPort);
        host.OnStart(*app);
        for (int i = 0; i < 500 && !host.GetMcpServerStatus().ListenEnded; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        IM_CHECK(host.GetMcpServerStatus().ListenEnded);

        blocker.Release();
        host.SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(built, 1);
        IM_CHECK_EQ(ToolsListStatus(kPort, kSpawnToken), 200);

        host.SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK_EQ(built, 1);
        host.OnStop();
    };
}

// The instance running this test was itself launched with --ephemeral, and its profile has MCP off: saving that profile
// must leave the server its parent talks to running.
void RegisterEphemeralLaunchPinTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "McpLiveHttp", "SpawnedInstance_LaunchPinsEndpoint");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        PluginHost* host = app != nullptr ? app->RuntimePluginHost() : nullptr;
        if (host == nullptr || !g_ui.ephemeralSession) {
            ctx->LogInfo("SKIP: not an --ephemeral launch");
            return;
        }
        const int port = host->GetMcpServerStatus().ListenPort;
        TrackerConfig cfg = ConfigManager::Load();
        cfg.McpEnabled = false;
        host->SyncMcpPluginWithConfig(*app, cfg);
        const McpServerStatus after = host->GetMcpServerStatus();
        cfg.McpEnabled = true; // when the pin is broken, give the parent its server back so it can still quit us
        cfg.McpPort = port;
        host->SyncMcpPluginWithConfig(*app, cfg);
        IM_CHECK(after.ServerRunning);
        IM_CHECK_EQ(after.ListenPort, port);
    };
}

} // namespace

extern "C" void SmatchetRegisterMcpLiveHttpAuthTests(ImGuiTestEngine* engine) {
    RegisterLiveHttpAuthTest(engine);
    RegisterStartWithTest(engine);
    RegisterSpawnTokenTest(engine);
    RegisterWrongTokenLimitTest(engine);
    RegisterAttachmentProxySiteTest(engine);
    RegisterSpawnedRestartTest(engine);
    RegisterPinnedBindRetryTest(engine);
    RegisterEphemeralLaunchPinTest(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_MCP
