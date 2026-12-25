#ifndef SMATCHET_PLUGINS_MCP_MCP_AUTH_TOKEN_PURE_H
#define SMATCHET_PLUGINS_MCP_MCP_AUTH_TOKEN_PURE_H

// Pure MCP spawn-token adoption + restart-decision policy (finding DR12a). Kept
// free of IPlugin / httplib so it can be unit-tested without pulling the full
// McpPlugin class (whose virtual overrides are gated behind the MCP build).

#include <string>

namespace smatchet {
namespace mcp {

/// Outcome of the MCP spawn-token adoption decision at (re)start (finding DR12a).
struct McpAuthTokenPlan {
    std::string effectiveToken;      ///< value the running server's auth token should take
    std::string retainedSpawnToken;  ///< spawn token to persist for a later restart re-adoption
    std::string replacedConfigToken; ///< configured token the spawn token stands in for; persisted with it
};

/// Pure spawn-token adoption policy (finding DR12a). A --spawn child gets a one-time token from its parent
/// (`envSpawnToken`; empty in any other app). It is used in place of the token configured at that moment (or of none),
/// so the parent never needs the operator's own token. The child scrubs the env var, so the spawn token is retained in
/// plugin state: a later start of the same plugin instance re-adopts it instead of 401ing every parent request. Once
/// the configured token changes to another non-empty value, that one wins. `retainedSpawnToken` and
/// `replacedConfigToken` are the values of the previous plan (empty on the first start).
inline McpAuthTokenPlan PlanMcpAuthToken(const std::string& configToken, const std::string& envSpawnToken,
                                         const std::string& retainedSpawnToken,
                                         const std::string& replacedConfigToken) {
    McpAuthTokenPlan plan;
    if (!envSpawnToken.empty()) {
        plan.effectiveToken = envSpawnToken;
        plan.retainedSpawnToken = envSpawnToken;
        plan.replacedConfigToken = configToken;
        return plan;
    }
    plan.retainedSpawnToken = retainedSpawnToken;
    plan.replacedConfigToken = replacedConfigToken;
    const bool spawnTokenStands =
        !retainedSpawnToken.empty() && (configToken.empty() || configToken == replacedConfigToken);
    plan.effectiveToken = spawnTokenStands ? retainedSpawnToken : configToken;
    return plan;
}

/// Pure restart-decision helper (finding DR12a). Answers whether the running server's token
/// already satisfies the config, so NeedsRestart does not force a spurious restart: it does when a
/// start with this config would run the same token.
inline bool McpAuthTokenSatisfiesConfig(const std::string& runningToken, const std::string& configToken,
                                        const std::string& retainedSpawnToken, const std::string& replacedConfigToken) {
    return runningToken ==
           PlanMcpAuthToken(configToken, std::string(), retainedSpawnToken, replacedConfigToken).effectiveToken;
}

} // namespace mcp
} // namespace smatchet

#endif // SMATCHET_PLUGINS_MCP_MCP_AUTH_TOKEN_PURE_H
