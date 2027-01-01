## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

`Smatchet.exe cmd <command> --spawn` picks a free port, starts a hidden instance on it with a one-time token, and talks to that port. The parent now sends the token, and the command, only to a listener that has proved it is that instance.

- **Proof:** the instance answers `GET /mcp/spawn-ready` with a keyed hash (HMAC-SHA256 under the token) of a fresh random value and both ends of the connection it was asked on. It never sends the token, and the answer is worth nothing on another connection.
- **Parent:** every request to the instance goes through `SpawnedChildClient`, which asks for the proof first and sends the token with that request alone. The readiness wait, the command and the final `app.quit` all use it.
- **Outcomes:** if the port is not answered by the instance, the command sends nothing, stops the instance it started and fails (`not-connected` before the command was sent, `transport` after). A child that does not answer is left alone, as before.
- **Server:** `/mcp/spawn-ready` is the one route that does not call `Authorize`. It checks the loopback peer and the loopback `Host`/`Origin` rule, exists only in an instance that was given a spawn token, and admits nobody. `Source/Plugins/Mcp/AGENTS.md` names the exception.
- **Residual risk**, stated in `docs/security/attack-surface.md`: the proof and the request that follows are two requests on one kept-alive connection.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches the spawn path.

## Test plan

- [x] `SmatchetCommandsTests` (posix-core-check, Clang, Linux): 590 cases pass. New cases in `tests/Plugins/Mcp/McpPluginLifecycle.posix.test.cpp` cover the route, the client, the readiness wait's four outcomes, a program that is not the child, a program that passes the child's answer on, an instance that listens on every address, a listener that never answers and one that says it is unavailable.
- [x] `tests/Core/SpawnReadyProofPure.test.cpp` (RFC 4231 vectors and what the proof depends on): compiled and run on its own with Clang, 3 cases pass. It is part of `SmatchetTests`, which was not built in this worktree.
- [x] With the connection left out of the proof on purpose, three of the new cases fail.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] `Source/Standalone/CliDispatch.cpp` and `CliSpawn.cpp` were only syntax-checked locally (with MCP on); no local build links or runs them. The first end-to-end run is `test-spawn-outcome` and `test-spawn-mcp-default-auth` in CI: check that both ran.
- [ ] No test covers the branch that turns "the port is not answered by the instance" into exit code 6 and its message.
- [ ] Not built locally: MSVC, Windows (the client reads its socket's addresses through Winsock there).
- [ ] Manual residue: none.

VERDICT_LINE
INDEPENDENT_LINE
security-review: a separate security-review agent, three passes; its High and Medium findings are fixed in this head; the remaining window between proof and request is rated Low and stated in the docs
test-first: characterization d4778bb — which token a spawned instance's MCP server accepts

## Decisions taken (autonomous mode)

- The parent proves the listener over HTTP instead of letting the child pick its own port and report it, which the plan suggested: this also covers every later connection, and needs no new channel between the processes.
- Left for a follow-up: binding a hidden `--ephemeral` instance to this computer only, whatever the profile's remote setting says.

## Plan revision

n/a

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
