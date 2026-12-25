# The `cmd` client sends the saved MCP token to whoever answers on the port

- **Category**: security
- **Priority**: P3
- **Date**: 2026-12-23
- **Observed on**: the security review of the `--spawn` crash-reporting PR; read from the source, not exploited.
- **Status**: open

## What happened

`RunCmdAttachDispatch` (`Source/Standalone/CliHelpAndAttach.cpp`) puts the saved `mcp_auth_token` on its request before it knows who is listening. It has a token only when `SMATCHET_USER_DATA` names the profile (or the current directory holds a config), so an ordinary `cmd` call sends none. With one, another account on the same machine that holds the port reads it. Three things make that easier:

1. `McpPlugin::OnStart` writes `instance.json` before it binds the port and leaves it there when the bind fails, so the client's PID check passes while the port belongs to someone else.
2. `--mcp-host=localhost` may resolve to `::1` first, but the app binds only `127.0.0.1`.
3. `--mcp-host=<another machine>` sends the token over plain HTTP.

The app that `--spawn` launches is not affected, because it runs on a per-spawn token. The attach attempt before the launch sends the saved token like any other call.

## Concrete next action

- Write `instance.json` only after a successful bind.
- Connect to `127.0.0.1` when the host is `localhost`.
- Send the token on the default-port fallback only when a PID-verified `instance.json` names that port, and to a non-loopback host only on request.
- An explicitly named port stays exposed after all of these, because the client cannot tell who owns the listener. Check the owner, or record it as residual risk in `docs/security/attack-surface.md`.
- Do this before anyone makes `cmd` read the platform profile by default: that would put the token on every call.

Last-reviewed: 2026-12-23
