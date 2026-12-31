#pragma once

// MCP status capability. Included only under SMATCHET_WITH_MCP.

#include "McpServerStatus.h"
#include "PluginCapabilities.h"

#include <string>

struct McpAdoptedSpawnToken {
    std::string Token;               ///< empty when none was adopted
    std::string ReplacedConfigToken; ///< the configured token it stands in for; a different one ends its use
};

class IPluginMcpStatus {
  public:
    static PluginCapabilityId CapabilityId() { return PluginCapabilityId::McpStatus; }
    /// Fills `out` and returns true. Lets PluginHost surface the MCP server status without
    /// RTTI or an McpPlugin include.
    virtual bool TryGetMcpStatusSnapshot(McpServerStatus& out) const = 0;

    /// The `--spawn` token this instance adopted from its environment, empty when it adopted none. The environment
    /// no longer holds it, so PluginHost carries it to the instance that replaces this one.
    virtual McpAdoptedSpawnToken AdoptedSpawnToken() const { return McpAdoptedSpawnToken(); }
    /// Gives a new instance, before OnStart, the token an earlier one adopted.
    virtual void InheritSpawnToken(const McpAdoptedSpawnToken& /*adopted*/) {}

  protected:
    virtual ~IPluginMcpStatus() = default;
};
