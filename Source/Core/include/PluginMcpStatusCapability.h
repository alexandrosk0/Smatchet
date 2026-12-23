#pragma once

// MCP status capability. Included only from MCP-gated translation units.

#include "McpServerStatus.h"
#include "PluginCapabilities.h"

#include <string>

class IPluginMcpStatus {
  public:
    static PluginCapabilityId CapabilityId() { return PluginCapabilityId::McpStatus; }
    /// Fills `out` and returns true. Lets PluginHost surface the MCP server status without
    /// RTTI or an McpPlugin include.
    virtual bool TryGetMcpStatusSnapshot(McpServerStatus& out) const = 0;

    /// The `--spawn` token this instance adopted from its environment, empty when it adopted none. The environment
    /// no longer holds it, so PluginHost carries it to the instance that replaces this one.
    virtual std::string AdoptedSpawnToken() const { return std::string(); }
    /// Gives a new instance, before OnStart, the token an earlier one adopted.
    virtual void InheritSpawnToken(const std::string& /*token*/) {}

  protected:
    ~IPluginMcpStatus() = default;
};
