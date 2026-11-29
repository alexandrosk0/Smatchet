#pragma once

// MCP status capability. Included only from MCP-gated translation units.

#include "McpServerStatus.h"
#include "PluginCapabilities.h"

class IPluginMcpStatus {
  public:
    static PluginCapabilityId CapabilityId() { return PluginCapabilityId::McpStatus; }
    /// Fills `out` and returns true. Lets PluginHost surface the MCP server status without
    /// RTTI or an McpPlugin include.
    virtual bool TryGetMcpStatusSnapshot(McpServerStatus& out) const = 0;

  protected:
    ~IPluginMcpStatus() = default;
};
