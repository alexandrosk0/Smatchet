#pragma once

// Agent rules for this plugin: Source/Plugins/Mcp/AGENTS.md.

#include "IPlugin.h"
#include "McpAuthTokenPure.h"
#include "SmatchetDefaults.h"
#include "McpServerStatus.h"
#include "PluginMcpStatusCapability.h"
#include <chrono>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>

namespace httplib {
class Request;
class Response;
} // namespace httplib

class McpPlugin : public IPlugin, public IPluginMcpStatus {
  public:
    explicit McpPlugin(int port = SmatchetDefaults::Mcp::kDefaultPort);
    ~McpPlugin() override;
    /// Start with the remote bind, Lua execution and auth token of `live`, the settings this restart is for, in place
    /// of `ConfigManager::Load()`'s: a change made in Preferences reaches the file only with its debounced save, and
    /// `Load` gives a restart key's running value until the next start. The bind and its token come from the same
    /// config, so a restart never opens remote access under the token being replaced. The port comes from the
    /// constructor.
    void StartWith(const TrackerConfig& live);
    /// Lets the next OnStart run on the one-time token in SMATCHET_MCP_SPAWN_TOKEN, in place of the configured one.
    /// Only the app that `cmd --spawn` launched may: any other app ignores the variable, so a value left in the
    /// environment never replaces the operator's token.
    void AcceptSpawnToken();
    /// A plugin on `port` that starts with `live` (StartWith): what the host programs give PluginHost as its factory.
    static std::unique_ptr<IPlugin> CreateStartingWith(int port, const TrackerConfig& live);

    const char* Id() const override { return "mcp"; }
    void OnStart(AppController& app) override;
    /// Closes the listen port, removes this server's instance.json, and wakes and refuses requests. Never waits for a
    /// request in flight; OnStop does.
    void BeginStop() override;
    // cppcheck-suppress virtualCallInConstructor // invoked from ~McpPlugin for non-dynamic teardown
    void OnStop() override;

    bool NeedsRestart(const TrackerConfig& cfg) const override;
    /// Answers the McpStatus capability. static_cast to the base first: under multiple
    /// inheritance a void* taken from `this` would point at the IPlugin subobject.
    void* QueryCapability(PluginCapabilityId id) override {
        if (id == PluginCapabilityId::McpStatus) {
            return static_cast<IPluginMcpStatus*>(this);
        }
        return nullptr;
    }
    bool TryGetMcpStatusSnapshot(McpServerStatus& out) const override {
        out = GetStatus();
        return true;
    }
    McpAdoptedSpawnToken AdoptedSpawnToken() const override;
    void InheritSpawnToken(const McpAdoptedSpawnToken& adopted) override;

    McpServerStatus GetStatus() const;
    /** Compare bound auth token to current config (for restart-on-change). */
    bool AuthTokenMatches(const std::string& cfgToken) const;
    /** Compare run_lua exposure toggle to current config (for restart-on-change). */
    bool LuaExecutionEnabledMatches(bool enabled) const;
    /// Test seam: how often, and how far apart, a busy port is tried. Before OnStart.
    void SetBindRetryForTest(int attempts, std::chrono::milliseconds delay);

  private:
    /// Shared authorization gate for every MCP route. Returns true when the
    /// request may proceed; on rejection it has already populated `res` with the
    /// appropriate 401/403 status and body. Must be called first in each handler.
    bool Authorize(const httplib::Request& req, httplib::Response& res);
    /// Authorize's last step: the token itself, with the limit on wrong ones (McpAuthFailureLimiter).
    bool AuthorizeToken(const httplib::Request& req, httplib::Response& res);

    /// OnStart registration phases. Each installs a disjoint set of routes on
    /// `impl_->svr`; OnStart calls them in declaration order, preserving the
    /// original route-registration order (route precedence is order-sensitive).
    void RegisterTicketRoutes();    ///< /mcp/list_tickets, /mcp/attachment_proxy, /mcp/search
    void RegisterSpawnReadyRoute(); ///< GET /mcp/spawn-ready (a spawned instance proves it holds its token)
    void RegisterToolsListRoute();  ///< GET /mcp/tools/list
    void RegisterToolsCallRoute();  ///< POST /mcp/tools/call (REST)
    void RegisterSseRoute();        ///< GET <kSsePath> (SSE event stream)
    void RegisterJsonRpcRoutes();   ///< POST /mcp/messages + POST <kSsePath>
    void StartServerThread();       ///< bind + listen on the worker thread
    void RunServer();               ///< the worker thread's body
    /// Binds the port and publishes instance.json, trying a busy port again until it is free. False when a stop
    /// came first, or when a spawned instance gave up. Worker thread.
    bool BindAndPublish();

    /// Per-route REST handlers, extracted from the registration phases above so
    /// each registrar stays a thin sequence of route installs under the size
    /// cap. Each is the verbatim lambda body the registrar used to inline;
    /// behaviour and wire shape are byte-for-byte identical.
    void HandleListTickets(const httplib::Request& req, httplib::Response& res);
    void HandleAttachmentProxy(const httplib::Request& req, httplib::Response& res);
    void HandleSearchTickets(const httplib::Request& req, httplib::Response& res);
    void HandleToolsCall(const httplib::Request& req, httplib::Response& res);

    /// Emit the REST `tools/call` success/error envelope once the dispatch arm
    /// has produced either `result` or `error`. Extracted from HandleToolsCall's
    /// tail so that handler stays under the line cap; wire shape and status-code
    /// selection are byte-for-byte identical to the inlined form.
    void EmitToolsCallResult(httplib::Response& res, const std::string& name, const std::string& remote,
                             const nlohmann::json& arguments, const std::string& error, const std::string& result);

    /// tools/call token-bucket gate (AGENTIC_INFRA_AUDIT.md B3), shared by the REST and
    /// JSON-RPC entry points. Consumes one token; on deny returns false and sets
    /// `retryAfterMs` to the minimum wait until a token refills.
    bool AllowToolsCall(long long& retryAfterMs);

    /// REST-side wrapper around AllowToolsCall: on deny populates `res` with the
    /// canonical HTTP-200 rate-limited envelope and returns false.
    bool RestToolsCallWithinRateLimit(const std::string& name, const std::string& remote, httplib::Response& res);

    /// REST `tools/call` registry-hit arm: dispatch a registered command and emit the canonical
    /// envelope. Extracted from HandleToolsCall; wire shape byte-for-byte identical.
    void DispatchRegistryToolsCall(const std::string& name, const nlohmann::json& arguments, const std::string& remote,
                                   httplib::Response& res);

    /// REST `tools/call` unknown-name arm: dispatch through the registry to produce a canonical
    /// unknown-command envelope with fuzzy suggestions. Wire shape byte-for-byte identical.
    void EmitUnknownToolsCallEnvelope(const std::string& name, const nlohmann::json& arguments,
                                      const std::string& remote, httplib::Response& res);

    /// Handle a JSON-RPC `tools/call` request. Populates `jres["result"]` or
    /// `jres["error"]` (the caller already seeded jres with jsonrpc/id). Split
    /// out of RegisterJsonRpcRoutes to keep that registration phase under the
    /// branch cap; behaviour is byte-for-byte identical to the inlined form.
    void HandleJsonRpcToolsCall(const std::string& remote, const nlohmann::json& params, nlohmann::json& jres);

    /// JSON-RPC `tools/call` registry-hit arm: dispatch a registered command into `jres`.
    void HandleJsonRpcRegistryCall(const std::string& name, const nlohmann::json& params, const std::string& rpcRemote,
                                   nlohmann::json& jres);

    /// Lets in a request posted for the SSE stream `sessionId` (GET /mcp/sse), or answers `res` with why not. A request
    /// that `wantsReply` is owed one SendJsonRpcReply. Any thread.
    bool AdmitSseRequest(const std::string& sessionId, bool wantsReply, httplib::Response& res);
    /// Sends `reply` on that stream, or in `res` when `sessionId` is empty or its stream has closed. Any thread.
    void SendJsonRpcReply(const std::string& sessionId, const nlohmann::json& reply, httplib::Response& res);

    /// JSON-RPC `tools/call` `run_lua` arm: execute (or reject) a Lua snippet/script into `jres`.
    void HandleJsonRpcRunLua(const nlohmann::json& params, const std::string& rpcRemote, nlohmann::json& jres);

    /// The canonical tool/command catalog as a JSON array of {name, description,
    /// inputSchema} — the single source shared by `tools/list` and the
    /// `smatchet://commands` resource (`resources/read`) so the two can never
    /// drift. Includes the Lua tool entries when Lua automation is compiled in.
    nlohmann::json BuildToolCatalogJson() const;

    /// JSON-RPC `resources/read` arm: serve the in-process `smatchet://commands`
    /// resource (the command catalog) into `jres`, or a -32602 for an unknown
    /// URI. Resources are in-process only (no shipped-binary filesystem
    /// dependency) — AGENTIC_INFRA_AUDIT.md Proposal P2.
    void HandleJsonRpcResourcesRead(const nlohmann::json& params, nlohmann::json& jres);

    int port_;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
