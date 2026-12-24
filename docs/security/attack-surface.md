<!-- tier: project -->
# Smatchet — attack surface

**When to read this file**: a diff touches a trust boundary — MCP, the CLI, Lua bindings or the Lua console, AI assistant clients, p4, tracker HTTP, SQLite, config / cache / attachment paths, image fetches, the merge-watch notify endpoint — or you are running `security-review`, a security audit, or the security leg of a pre-merge review. The `security-review` subagent reaches this file through the review checklist ([`docs/guides/review-checklist.md`](../guides/review-checklist.md) § Security).

The agent layer's own surfaces (the intent-capture pipeline and the merge-watcher notify contract) are in `agent-layer/docs/agent-rules/security-surface.md`. Dated findings and the escalation playbook: [`SECURITY_AUDIT_2026-06-13.md`](SECURITY_AUDIT_2026-06-13.md), [`DEEPER_AUDIT_PLAYBOOK.md`](DEEPER_AUDIT_PLAYBOOK.md).

## Where external input enters

- **MCP server** (`Source/Plugins/Mcp/McpPlugin.cpp`, `SmatchetMcpServerUi`): HTTP-exposed while running; JSON-RPC tool arguments are attacker-controlled. Tool schemas validate their arguments, a missing field defaults to `{}`, and errors return structured envelopes. Loopback bind is the default; `McpAllowRemote` binds `0.0.0.0` as an explicit operator choice. On loopback, `McpPlugin::Authorize` rejects a non-loopback `Host` / `Origin` (the DNS-rebinding defence) before the bearer-token check.
- **CLI** (`Source/Standalone/CliCommandRunner.cpp`): JSON arguments from shells, pipes and `--spawn` scenarios. Command dispatch never crashes on null, a wrong type or a missing key; a new command keeps that defence in depth.
- **Lua** (`scripts/*.lua`, the console in `Source/Plugins/LuaConsole/`): user code in a sandbox bounded by an instruction-count `lua_sethook` (`Lua/LuaHookGuard.h`). The hook does not bound outbound AI HTTP calls; those have their own rate limit (`AiLuaPromptRateLimit.h`).
- **Scenario cell provider** (`AppController::ScenarioRegisterLuaCachedProvider`, called by the `priority-grid-scroll` and `lua-recorder-fuzz` scenarios). Untrusted: the Lua function name, a `scenario.run` argument that any command source can set. The bound function is called with tracker data. Controls: only a name of the form `render_<name>` is accepted (`LuaScenarioProviderNamePure.h`), and it is checked before any lookup or script load. A missing function is looked for in fixed script names under the configured scripts root only, never relative to the working directory. Each script is read once, consent-checked on those bytes, and run in a sandbox under the instruction hook (`Lua/LuaSandboxedFunctionLoad.h`), where `_G` is the sandbox itself and the standard library tables are copies. Only Lua source is loaded, not precompiled chunks. Residual risk: a caller can bind any `render_*` function that is already a global of the main state or that one of those scripts defines, and each start can run the top level of the approved scripts again. `scenario.run` itself is not `EvaluatesLua`, because it never runs Lua text from its arguments. Tests: `tests/Core/LuaScenarioProviderNamePure.test.cpp`, `tests/Lua/LuaSandboxedFunctionLoad.test.cpp`, `tests/ui/scenario_lua_provider_bind.test.cpp`.
- **Tracker HTTP** (`TrackerHttpClient` and the Jira, Plane, GitHub and Linear clients): the server may be hostile (a compromised proxy, a malicious self-hosted instance). Parse defensively.
- **P4 CLI** (`P4Annotate`): the depot server may craft data; the CLI runs with the user-configured workspace.
- **Local config and cache** (`ConfigManager`, `LocalCacheManager`, attachment and image-cache dirs): files under user control — the attacker-with-filesystem-access scenario.
- **Image fetches** (`SmatchetImageTextureCache`): URLs come from issue data and hooks; each image is size- and dimension-capped.
- **Attachment download** (`AttachmentAppUpdateService.cpp`; `attach.download_preview` and `attach.open` reach it): the URL comes from issue data or a command argument, and the request carries the tracker credentials. Only `https` URLs on the configured Jira site, its subdomains or `api.media.atlassian.com` are fetched. A URL whose host two parsers could read differently (userinfo `@`, a NUL, a backslash, `%`, a space or a control character in the authority, or anything but a port after the host) is never fetched; `attach.open` then hands it to the browser like any link, without credentials. The host the redirects ended on is checked again before the file is saved, so a redirect can cause a request to another host, but one without credentials whose result is discarded. The MCP attachment proxy (`McpPlugin.cpp`) sends the same credentials and refuses the same URLs; both use `UrlAuthorityPure.h`. Redirects: the download follows them itself, only the original scheme, host and port receive the credentials and the cookies set on the way, and a step from https to http is refused (`TrackerDownloadLogged`); the proxy follows none. The proxy's allowlist and credentials come from one config read, so a site switch moves both. Tests: `tests/Core/AttachmentAppUpdateService.test.cpp`, `tests/Core/TrackerDownloadRedirect.posix.test.cpp`, `tests/Plugins/Mcp/McpRequestParser.test.cpp`, `tests/ui/mcp_live_http_auth.test.cpp`.
- **Priority and field icon fetch** (`SmatchetFieldIconRender.cpp`, pure checks in `SmatchetFieldIconRender_detail.cpp`, disk half in `SmatchetFieldIconDiskCache.cpp`). Untrusted: the priority `iconUrl` the tracker sends in issue data (absolute, protocol-relative `//host/…` or site-relative `/…`), and the bytes it serves. A hostile or compromised tracker could aim this unauthenticated GET at another host, or at another service on its own host (the cloud-metadata IP, an internal port), and could serve a huge body. Controls:
  - `ParseHttpOrigin` is a strict origin parse. It accepts only `http://` or `https://` followed by an LDH host or a bracketed IPv6 literal and an optional `:1..65535` port, and it refuses anything two URL parsers could read differently: userinfo (`@`), a backslash anywhere in the URL, `%`, whitespace or control bytes in the authority, and an empty or out-of-range port.
  - `IconUrlHostAllowed` requires the full origin, scheme, host and effective port, to equal the site's. A different port on the tracker's host is another service and is refused. A bare relative reference is refused, and a `/…` path is joined to the site origin.
  - `EnsureSiteOrigin` upgrades a cleartext `http://` site to `https://` for a non-loopback host, as `NormalizeBaseUrl` does for the tracker connection itself. So a cleartext icon URL is accepted only for a loopback tracker.
  - The fetch follows no redirects (`MakeTrackerRedirectPolicy`). A 3xx is treated as a failure, so the fetch cannot be carried to a host the same-origin check never saw. It uses the tracker's TLS options (`MakeTrackerSslOptions`), sends no tracker credentials, and times out after 3 s.
  - The fetch runs only on the `LaunchIconResolve` worker, never on the UI thread (Pillar 2). It is skipped while the tracker is offline (`MakeOfflineGatedFetch`).
  - Every body is capped at `kMaxIconFileBytes` (512 KiB). A `CappedBodyAccumulator` behind the cpr write callback aborts the transfer as soon as the cap would be crossed, so an oversized body is never buffered whole. The disk-cache read is also bounded, and `DecodeWithStb` checks the image dimensions from the header before it decodes.

  Residual risk: the tracker can still make the client GET any path on its own origin and feed attacker-chosen image bytes to stb_image. DNS for the site's host is trusted as the tracker connection trusts it. Lua icon-map URLs come from the user's own scripts and are not origin-confined, although the cap, the no-redirect policy and the worker-only fetch still apply to them. Tests: `tests/Core/SmatchetFieldIconRender_detail.test.cpp` (origin parse and the parser-differential shapes), `tests/Core/SmatchetFieldIconDiskCache.test.cpp` (the read and fetch caps), `tests/Core/SmatchetFieldIconFetch.posix.test.cpp` (the real cpr fetch against a loopback server: the streaming cap stops an oversized body, no redirect is followed), `tests/Core/CappedBodyAccumulator.test.cpp`, and the libFuzzer driver `tests/fuzz/fuzz_icon_origin.cpp`.
- **Links handed to the OS** (`Ui/ExternalUrlOpen.cpp`, policy in `ExternalUrlPolicyPure.h`): ticket and Markdown content chooses the URL. Only `http`, `https` and `mailto` pass; a host with invisible or bidirectional characters and a `mailto:` that names a file to attach are refused. The URL is percent-encoded before launch and goes to the opener as one argument (`SystemOpener.cpp`, `ShellExecuteW`), never through a shell. ImGui's own shell opener is compiled out (`SmatchetImConfig.h`). Residual risk: look-alike letters in a host are not detected.
- **AI assistant**: the provider clients (`OpenAiClient`, `AnthropicClient`, `OllamaClient`), the streaming parsers (`AiSseParser`, `AiNdjsonParser`), `AgentsMdLoader` (a filesystem read into the prompt), `AiContextBuilder` (an exfiltration channel for ticket, view and audit data) and `AiAssistantController` (worker thread, cancel flag, Lua glue). Per client: the URL allow-list and sanitiser (`AiEndpointSanitize`), error-body redaction so no API key reaches a log (`AiErrorRedact`), buffer caps on streamed responses, `AgentsMdLoader` path validation (no `..` traversal), the Lua `ai.*` rate limit and sandbox, and `AssistantContextBlockAuditTrail` defaulting to `false` (PII is opt-in, never opt-out).
- **Merge-watch notify endpoint** (`SmatchetMergeWatchNotifyServer`, decision logic in `MergeWatchNotifyPure::PlanMergeWatchNotify`, doctested in `tests/Core/MergeWatchNotifyPure.test.cpp`): the receiver for the agent layer's merge watcher. Its contract is in the layer's `security-surface.md` § Merge-watcher notify endpoint.

## Known crash class: JSON DOM teardown

nlohmann's DOM parser is iterative, but destroying a deeply nested tree recurses once per level, so a bare `nlohmann::json::parse` (or a `stream >> json` slurp) of attacker-controlled text overflows the stack on teardown — a `try`/`catch` does not help. Untrusted JSON goes through `smatchet::json_safe::ParseBounded` (`Json/BoundedJsonParse.h`), which caps depth, node count and bytes and returns an error string instead of throwing; the `bare-json-parse-untrusted` lint rule blocks a bare parse. The Lua `decode_json` global already routes through it and returns `nil, err` to Lua; a new binding that accepts a raw string from Lua does the same, never a parse that can throw across the sol2 boundary.

## Checklist

**Injection and command construction**
- `p4 …` in `P4Annotate.cpp`: arguments go as an argv array through `SubprocessCapture::Run`, never concatenated into a shell command. Flag `system()` / `popen` / `&&` chains.
- SQLite in `LocalCacheManager` / `OfflineQueueService`: `?` placeholders only; flag string concatenation into SQL.
- HTTP URLs built from user input (`TrackerHttpClient`): URL-encoded; no host override from user-controlled fields.
- File paths from config (`PathRemaps`, the attachment download dir, the image cache): flag `..` traversal, absolute paths into system dirs, and symlink dereference.

**Input validation at trust boundaries**
- MCP tool arguments: JSON Schema validation present, missing keys handled, size caps on strings.
- CLI arguments: never crash on null, a wrong type or a missing key.
- Lua bindings never accept callables, file paths or raw pointers crossing back into C++.

**Secret handling**
- Auth tokens (Jira API token, Plane PAT, GitHub / Linear tokens, the P4 password) never reach a `LOG_*` call site; run `gitleaks` over the diff.
- Tokens are never serialized into views, scenarios, the audit trail, or error envelopes returned to MCP.
- Config dump commands (`config.get`) redact token-bearing fields.
- A stored Jira token or Plane API key is loaded only for the site recorded beside it (`WithholdSecretsOfOtherSites`); flag a path that changes `domain` / `plane_url` without `RecordSecretSiteBeforeChange`, or a client that reads a URL differently from `SecretSiteOf`. Extra Jira sites and `SMATCHET_TRACKER_BASE_URL` are outside this rule.

**Deserialization and parsing**
- Untrusted JSON through `json_safe::ParseBounded` (above); never `.at()` without a presence check, never crash on a missing key.
- Markdown (`md4c`, `MarkdownConvert`) renders as ImGui text, not HTML; verify no path re-injects raw content elsewhere.
- Image decode (`SmatchetImageTextureCache`): the size cap is enforced BEFORE decode, not after.

**Lua sandbox integrity**
- The `lua_sethook` instruction-count protection stays enabled; flag any binding that disables or extends it without justification.
- A Lua function chosen by a command argument passes a name allow-list before the lookup; flag a lookup of a caller-supplied name in the globals.
- A script loaded from disk is read once: the consent check and the run use the same bytes. Flag a check followed by a reopen (`script_file`, `load_file`).
- A new binding exposing filesystem, process or network access is default-deny and needs an explicit rationale.

**MCP server hardening**
- A command that runs Lua from its arguments sets `EvaluatesLua`, so it is refused over MCP while `mcpAllowLuaExecution` is off.
- The default listen address stays loopback; flag any change to the default or to the `McpAllowRemote` gate.
- The loopback Host / Origin check stays ahead of authentication.
- No CORS wildcard when cross-origin is enabled.
- A per-request body cap (`set_payload_max_length`) and the concurrent-SSE cap stay in place.
- Errors return structured envelopes: no stack traces, file paths or token-bearing config keys.

**Dependency hygiene**
- A new or bumped FetchContent version (cpr, curl transitively, SQLiteCpp, nlohmann/json, sol2, Lua, cpp-httplib, md4c, stb): check it against known CVEs in the release notes.
