<!-- tier: project -->
# Smatchet MCP (Model Context Protocol) Guide

Smatchet includes a built-in **Model Context Protocol (MCP)** server. This allows AI agents (like Claude Desktop, cursor, or custom IDE plugins) to connect directly to your running Smatchet instance to discover tools, search Jira tickets, and perform automated actions on your behalf.

---

## 1. Overview

The MCP server in Smatchet acts as a bridge between your local Jira data and external AI models. It provides:
- **Real-time visibility**: AI can see exactly what tickets you have loaded in your grid.
- **Bi-directional interaction**: AI can trigger Jira actions (edits, transitions) via custom tools.
- **Dynamic Extensibility**: You can define new "AI tools" on-the-fly using Lua.

---

## 2. Configuration & Setup

### Enabling the Server
1. Open Smatchet.
2. Go to **File** → **Preferences**.
3. Locate the **MCP (Model Context Protocol)** section.
4. Check **Enable MCP server**.
5. (Optional) Set a custom **MCP Port** (default is `42360`).
6. Set an **MCP auth token**: a long random value from a password generator. It is required: without one the server answers `401` to every request, including requests from this machine (unless `mcp_require_token_on_loopback` is turned off).
7. (Optional, default off) Enable **Allow MCP run_lua tool (dangerous)** if you want MCP clients to execute Lua snippets/scripts.

### Connecting an AI Client
Smatchet uses the **SSE (Server-Sent Events)** transport for MCP.

To connect a client (like Claude Desktop), use the following configuration pattern:

**Claude Desktop Config (`claude_desktop_config.json`):**
```json
{
  "mcpServers": {
    "smatchet": {
      "url": "http://127.0.0.1:42360/mcp/sse"
    }
  }
}
```

> [!NOTE]
> If you have set an authentication token in Smatchet, the client must include the `X-Smatchet-Token` header in its requests. Some standard MCP clients may require a proxy or custom shim to support this header.

### Instances started with `--spawn`

`Smatchet.exe cmd <command> --spawn` starts a hidden Smatchet (`--ephemeral`) when none is reachable, and talks to it over MCP. For that hidden instance:

- **Port:** MCP stays on, on the port the instance was launched with, whatever **Enable MCP server** and **MCP Port** say. The launching command picks a free port. If another program takes it first, that command can fail: run it again.
- **Token:** the launching process passes a one-time token, which the instance uses in place of **MCP auth token** and keeps when its MCP server restarts. While a different **MCP auth token** is set in that instance, that one is required instead. Clearing it or restoring the earlier one makes the one-time token valid again.
- **Proof before the token:** the launching command sends the token, and any command, only after the listener on that port has proved, on that same connection, that it holds the token (`GET /mcp/spawn-ready`, which answers with a keyed hash of a fresh random value and both ends of the connection, never the token). It asks again before every request. If another program answers on the port, the command sends it nothing, stops the instance it started and fails (`not-connected` when this happens before the command was sent, `transport` after): run it again.

---

## 3. Built-in Tools

Smatchet exposes several core tools to connected AI agents by default:

| Tool Name | Description | Parameters |
| :--- | :--- | :--- |
| `list_active_tickets` | Returns a list of all Jira issue keys currently loaded in Smatchet's project grid. | None |
| `search_active_tickets` | Searches for a specific string within the IDs and field values of all loaded tickets. | `query` (string) |
| `run_lua` (opt-in) | Executes sandboxed Lua from MCP. Hidden unless **Allow MCP run_lua tool (dangerous)** is enabled. | `mode` (`snippet`/`script`), plus `code` or `script`, optional `args` object |

In addition, **every command in the unified command registry auto-publishes as an MCP tool, except the local-user-only ones** (see [Security](#6-security)) (its `inputSchema` is generated from the command's param specs). This includes the `view.*` (saved-view CRUD, plus `view.refresh_active` with `full`, `view.save_active` / `view.save_as_new` and `view.dashboard.*`), `issue.new_draft` and `pane.*` (grid-pane scripting) groups — e.g. `pane.list`, `pane.focus` (one of `id`, `index`, `last`), `pane.next` / `pane.prev`, `pane.new` / `pane.duplicate` / `pane.split` (`direction?`), `pane.close` (`id?`), `pane.reopen`, and `pane.rename` (`title`, `id?`). Ticket writes include `ticket.set_field_bulk` (`ids` array, `field`, `value` / `values`, `mode?`), which sets one field on several tickets with a result for each row, and `ticket.revert_bulk` (`jobId`), which writes back the values such a job replaced. Call `tools/list` against your running instance for the live, schema-complete set.

> **Destructive tools require explicit confirmation.** MCP is a non-UI automation source: authenticating with the loopback token grants *reach*, not *blanket destructive authority*. A destructive tool (e.g. `view.delete`, `cache.recreate`, `app.quit`) returns the structured envelope `{"ok":false,"error":{"code":"confirm-required"}}` unless the `arguments` object carries `"__confirm": true` — a deliberate per-call flag the server never auto-sets. Pass `"__dry_run": true` to preview without mutating. Every destructive call from MCP is audit-logged server-side (security audit 2026-06-13 #2/#3).

---

## 4. Custom Tools via Lua

You can extend the AI's capabilities by registering custom tools in `SmatchetHooks.lua`. This is the most powerful way to automate studio-specific workflows.

### Registration Example
Use `mcp.register_tool(schema, callback)` to define a new tool.

```lua
-- SmatchetHooks.lua
mcp.register_tool({
    name = "set_ticket_priority",
    description = "Changes the priority of a specific Jira ticket.",
    parameters_json = [[
        {
            "type": "object",
            "properties": {
                "ticket_id": { "type": "string", "description": "The Jira key, e.g. PROJ-123" },
                "priority": { "type": "string", "enum": ["Highest", "High", "Medium", "Low", "Lowest"] }
            },
            "required": ["ticket_id", "priority"]
        }
    ]]
}, function(params_json)
    local params = decode_json(params_json)
    local ticket, err = smatchet.get_ticket(params.ticket_id)
    
    if not ticket then
        return '{"status": "error", "message": "Ticket not found."}'
    end
    
    local ok, edit_err = ticket:set_field("priority", params.priority)
    if not ok then
        return '{"status": "error", "message": "' .. edit_err .. '"}'
    end
    
    return '{"status": "success", "message": "Priority updated for ' .. params.ticket_id .. '"}'
end)
```

---

## 5. API Endpoints (Technical Reference)

If you are building a custom integration or debugging, the following endpoints are available:

| Endpoint | Method | Description |
| :--- | :--- | :--- |
| `/mcp/sse` | `GET` | The primary SSE connection endpoint. Its first event, `endpoint`, holds the message path with this stream's `sessionId`; the replies to messages posted there arrive as `message` events. |
| `/mcp/messages` | `POST` | The JSON-RPC endpoint where MCP protocol messages are sent. With the `sessionId` from the `endpoint` event it answers `202` and the reply comes on the stream (`404` once that stream is closed, `503` while it is not being read: the request was not run; a stream that closes during the call gets the reply in the response body; a reply that waits when Smatchet quits is lost). Without one, the reply is the response body. |
| `/mcp/list_tickets` | `GET` | A simple JSON export of all tickets in the current grid. |
| `/mcp/search?q=...` | `GET` | Simple search endpoint for quick queries. |
| `/mcp/attachment_proxy?url=...` | `GET` | Proxies Jira attachment downloads using Smatchet's credentials. Useful for embedding images in external browsers/tools. |

---

## 6. Security

- **Loopback Only**: By default, the MCP server only listens on `127.0.0.1`. It will reject any request from outside your machine.
- **LAN Access**: If you enable **Bind on all interfaces (LAN)** in Preferences, the server will listen on `0.0.0.0`. Other machines are served only when the token has at least 16 characters, and must address this machine by an IP address, a name without a dot, a `.local`, `.lan`, `.internal` or `.home.arpa` name, or a full name that starts with this machine's own name. A request that carries any other public host name (a reverse proxy that keeps its own `Host`, for example) gets `403`.
- **Authentication**: Clients must provide the **Auth Token** via the `X-Smatchet-Token` HTTP header, on loopback as well as on the LAN. Whoever holds the token can read every ticket loaded in Smatchet and, unless read-only mode is on, change tickets: treat it like a password and give it only to tools you trust. **Generate** in Preferences fills an empty field with a random one.
- **Wrong tokens are limited**: after 10 wrong tokens an address gets `429` with `Retry-After`, and then one more try every 6 seconds. The right token still works from that address if it has at least 16 characters; a shorter one has to wait too. A request without a token is answered `401` and not counted.
- **Browser requests are refused**: in loopback mode a request must carry a loopback `Host`, and in both modes a request with a web `Origin` (including `Origin: null`) is rejected, so a web page cannot drive the server.
- **What an MCP client can never do**: evaluate arbitrary Lua through `debug.lua_eval`, approve a script, start a scenario or the UI tests (`scenario.run`, `ui_test.run`: listed as tools, and refused) or cancel one the user started, send an AI prompt, file a bug report unattended, turn read-only mode off, change the tracker address or account, change the MCP port, or turn on the MCP server, LAN access, `run_lua` or HTTP body logging. These return `error.code = "forbidden"` whatever confirmation is passed. Two answers come first: an unconfirmed destructive command returns `confirm-required`, and `debug.lua_eval` / `debug.lua_log_test` return `handler-error` while `mcpAllowLuaExecution` is off. The commands that are closed to MCP as a whole are absent from `tools/list`. The full list is in the [CLI guide](cli.md#local-user-only-commands-and-settings). Keep **read-only mode** on for agent sessions that only need to read.
- **Instruction Limits**: All custom Lua tool callbacks are subject to a **100,000 instruction limit** to prevent AI-triggered infinite loops or hangs.
- **run_lua Gating**: `run_lua` is disabled by default and only appears in `tools/list` after you enable the dangerous opt-in in Preferences -> Connections -> MCP server. Saving Preferences restarts MCP so the toggle applies immediately. The `debug.lua_eval` and `debug.lua_log_test` commands are never available to an MCP client; the same setting decides whether the command line may run them with `--spawn`. The setting does not cover `automation.run-script`, `automation.run-flat` and `automation.reload-hooks`: with it off, a client can still run any approved script, including those approved automatically because they were there when Smatchet first ran the approval check.

---

## 7. Troubleshooting

- **Server won't start**: Ensure the port (default `42360`) isn't being used by another application (like a local web server or another dev tool). Check the **MCP Activity Log** in Smatchet (**Automation** -> **Agent Bridge (MCP)...**) for error messages.
- **Connection Refused**: Check your firewall settings. If the client is on the same machine, ensure it's trying to connect to `127.0.0.1` and not your external IP (unless LAN access is enabled).
- **`403` from another machine**: read the reason in the MCP Activity Log. `token_too_short_for_lan`: set a token of 16 characters or more. `bad_host`: use the IP address or the machine name in the URL. `localhost_only`: no token is set.
- **`429 Too many wrong MCP tokens`**: a client on that machine sends an old or mistyped token. Correct it and wait for the time in `Retry-After`.
- **Tools not appearing**: Ensure your `SmatchetHooks.lua` script is saved and you have used **Save and Reload Hooks** in **Automation -> Scripts & Actions...** (`SmatchetHooks.lua`).

---

## 8. Changing the server (contributors)

A new tool is a registered command (see [`Source/Core/src/Commands/AGENTS.md`](../../Source/Core/src/Commands/AGENTS.md)) or a Lua tool (section 4); its description reaches the client's model verbatim. The rules for C++ changes to the server, its file map and the smoke recipe are in [`Source/Plugins/Mcp/AGENTS.md`](../../Source/Plugins/Mcp/AGENTS.md). A change to the tool surface, routes, auth or settings updates this guide.
