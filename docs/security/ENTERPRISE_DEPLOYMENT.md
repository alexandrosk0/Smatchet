<!-- tier: project -->
# Deploying Smatchet in an organisation

This guide is for the person who approves and rolls out desktop software: what Smatchet does on a workstation and on the network, which settings to apply, and what to watch. It describes the Windows release build unless it says otherwise. For what the software defends against, read the [threat model](THREAT_MODEL.md) first.

## At a glance

| Question | Answer |
|---|---|
| Does it need administrator rights? | No. It installs per user and runs as the user. A portable zip needs no installation |
| Is there a vendor cloud service or account? | No. It talks to your tracker with the user's own credentials. The only project-operated service is a relay for bug reports the user chooses to send |
| Telemetry or analytics? | None |
| What does it contact without being asked? | Your tracker, and GitHub once at startup to check for a new release (can be turned off) |
| Does it listen on the network? | Not by default. The optional MCP server listens on `127.0.0.1` when the user enables it |
| Where are credentials stored? | In the user's profile; encrypted with the Windows user's DPAPI key |
| Can it run code from tickets? | No. Ticket content is displayed, not executed. Attachments of executable types are shown in their folder, never opened |
| Is the source available? | Yes, MIT licence, with pinned dependencies, a bill of materials and build provenance for each release |

## 1. Obtain and verify

Download from the repository's [releases page](https://github.com/alexandrosk0/Smatchet/releases) and run the four checks in [Verifying a release](VERIFYING_RELEASES.md): build provenance, checksum, code signature, bill of materials. Distribute the verified file from your own software catalogue so that users do not download it individually.

Two builds are published. The **light** portable build is compiled without the MCP server, the AI assistant and dictation; those features are absent from the binary, not merely switched off. If you do not want them, deploy the light build.

## 2. Recommended settings

Settings live in `smatchet_config.json` in the user's data folder (`%LOCALAPPDATA%\Smatchet`). A file named `default_settings.json` next to the executable supplies defaults for new users. It is a convenience for pre-seeding, not an enforcement mechanism: a user can change any setting afterwards. Where you need a guarantee, use the build without the feature or the operating-system controls in section 6.

| Setting (JSON key) | Default | Recommendation |
|---|---|---|
| `read_only_mode` | on at first launch, then the user's choice | Keep **on** for users who only need to read. No command, script or agent can change the tracker while it is on, and only the person at the keyboard can turn it off |
| `mcp_enabled` | `false` | Leave off unless the user works with a local AI agent or tool that needs it |
| `mcp_auth_token` | empty | If MCP is used: a long random value (the **Generate** button in Preferences makes one). Treat it like a password: whoever has it can drive the application |
| `mcp_require_token_on_loopback` | `true` | Keep `true` |
| `mcp_allow_remote` | `false` | Keep `false`. `true` binds the server to all network interfaces; other machines are refused unless the token has at least 16 characters |
| `mcp_allow_lua_execution` | `false` | Keep `false` unless an agent must run scripts |
| `lua_script_consent_enforced` | `true` | Keep `true`: every script file must be approved by the user before it loads |
| `log_tracker_http_bodies` | `false` | Keep `false`. When on, tracker responses (ticket content) are written to the log |
| `annotate_allow_custom_commands` | `false` | Keep `false`. When on, configured annotate commands run arbitrary programs |
| `update_check_enabled` | `true` | Set `false` if you distribute updates yourself (section 5) |
| `update_github_repo` | `alexandrosk0/Smatchet` | Leave unchanged |
| `ai_allow_custom_endpoint_openai`, `ai_allow_custom_endpoint_anthropic`, `ai_allow_custom_endpoint_deepseek`, `ai_allow_custom_endpoint_ollama` | `false` | Keep `false`: requests to those providers go only to their official hosts, and to a local AI provider only on this machine |
| `whisper_enabled` | `false` | Leave off, or set `whisper_mode` to `local` so recordings never leave the machine |
| `bugreport_persist_pat` | `false` | Keep `false` |

What an MCP client or a Lua script can never do, whatever the settings: evaluate arbitrary Lua through the debug command, approve a script, send an AI prompt on its own, file a bug report unattended, turn read-only mode off, change the tracker address or account, change the MCP port, or enable the MCP server, remote access, MCP Lua execution or HTTP body logging. Those need the application window or a command line the user starts.

### Environment variables to control

These override settings or safeguards. On managed machines, make sure they are **not** set in user or system environment, login scripts or shortcuts:

| Variable | Effect when set |
|---|---|
| `SMATCHET_UPDATE_ALLOW_UNSIGNED` | Nothing. Earlier releases let it skip the updater's signature and publisher checks; this release ignores it. Remove it wherever it is set |
| `SMATCHET_LUA_CONSENT=off` | Turns the script approval gate off |
| `SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK=false` | Allows MCP without a token on loopback |
| `SMATCHET_MCP_ALLOW_REMOTE` | Binds MCP to all interfaces |
| `SMATCHET_TRACKER_TOKEN`, `SMATCHET_TRACKER_BASE_URL` | Supply a credential or redirect the tracker connection |
| `SMATCHET_MERGE_WATCH_NOTIFY=1` | Opens a developer notification listener on `127.0.0.1:7679` |
| `SMATCHET_USER_DATA`, `SMATCHET_DB_PATH`, `SMATCHET_DEBUG_LOG` | Move the data folder, cache or log |

One is useful to set deliberately: `SMATCHET_UPDATE_CHECK=0` turns the startup update check off regardless of the user's setting.

## 3. Network

### Outbound (all HTTPS, port 443)

| Destination | When | Needed for |
|---|---|---|
| Your tracker: your Jira site, `api.github.com`, `api.linear.app`, `api.plane.so` or your self-hosted address | Always | Core function |
| `api.media.atlassian.com` | Jira attachments | Attachment download |
| `api.github.com` | Startup, if the update check is on | Update check |
| `github.com`, `objects.githubusercontent.com`, `release-assets.githubusercontent.com` | When the user installs an update | Update download |
| `smatchet-bug-report-relay.smatchet.workers.dev` | Only when the user submits a bug report | Bug reports |
| `api.openai.com`, `api.anthropic.com`, `api.deepseek.com`, or a local Ollama on `localhost:11434` | Only if the user configures an AI provider and uses the assistant | AI assistant |
| `api.openai.com` | Only if cloud dictation is enabled | Dictation |
| `huggingface.co` | Only when the user downloads a local speech model | Dictation |
| Your Perforce server, through the installed `p4` client | Only if Perforce annotation is configured | Blame view |

A minimal allow-list for a read-and-edit deployment is the tracker host alone (plus `api.media.atlassian.com` for Jira). Everything else in the table can be blocked at the proxy without breaking the core.

Credentials are sent only to the configured tracker over HTTPS; a tracker address given as `http://`, or without a scheme, is upgraded to `https://` unless it is this machine. Redirects are not followed for API requests. Certificate validation uses the operating system's trust store, so a TLS-inspecting proxy works only if its root certificate is deployed to workstations.

### Inbound

None by default. With the MCP server enabled: TCP `127.0.0.1:42360` (configurable), token-protected, reachable only from the same machine. A host firewall rule denying inbound connections to the Smatchet executable costs nothing and guarantees that a mistaken `mcp_allow_remote` exposes nothing.

## 4. Data on the workstation

Folder: `%LOCALAPPDATA%\Smatchet` (Linux: `~/.config/Smatchet`; macOS: `~/Library/Application Support/Smatchet`). In portable mode everything sits beside the executable instead.

| Item | Content | Protection |
|---|---|---|
| `smatchet_config.json` | Settings and credentials (tracker tokens, AI keys, MCP token) | Windows: secrets encrypted with the user's DPAPI key. Linux and macOS: plain text in a file readable only by the user |
| `Smatchet_LocalCache.sqlite` | Tickets and fields the user has viewed | File permissions; not encrypted |
| `attachment_cache`, `staged_attachments` | Attachments viewed or queued for upload | File permissions |
| `Smatchet-<pid>.log` | Diagnostic log. Tokens, authorization headers, credentials in URLs and e-mail addresses are redacted as lines are written | File permissions |
| `crashes`, `agent-dumps` | Minidumps (stacks, no heap), five newest kept | File permissions. Never uploaded automatically |
| `smatchet_backend_audit.jsonl` | A record of every change the application sent to the tracker | File permissions |
| `Scripts` (beside the executable) | Lua scripts | Loaded only after the user approves each file |

Because the cache and logs hold project data in clear, rely on full-disk encryption (BitLocker, FileVault, LUKS) and your normal endpoint controls. Uninstalling does not delete the data folder; remove it when a workstation is reassigned. To revoke access for a departed user, revoke their tracker API token at the tracker: nothing else holds a credential.

Use the least-privileged tracker credential that fits the role. A read-only token together with `read_only_mode` gives two independent limits.

## 5. Updates

With the update check on, the application asks GitHub for the latest release at startup and offers it to the user. On install it downloads the installer only from this repository's releases, and runs it only if the Authenticode signature is valid, not revoked, and from the same publisher as the running application.

If you control software versions centrally, turn the check off (`update_check_enabled: false`, or `SMATCHET_UPDATE_CHECK=0`), watch the repository's releases and security advisories (the **Watch** menu on GitHub offers "Releases" and "Security alerts"), verify each release, and deploy it yourself. Security fixes are only made in the latest release.

## 6. Operating-system controls

- **Application control** (AppLocker, WDAC): allow by publisher using the certificate subject you recorded when verifying the release. This also blocks a tampered copy.
- **Attachments**: files Smatchet downloads on Windows carry the "downloaded from the internet" mark, so SmartScreen, Office Protected View and Attack Surface Reduction rules apply to them as they do to browser downloads. Keep those enabled.
- **Scripts folder**: the installer is per-user (`%LOCALAPPDATA%\Programs\Smatchet`), so the `Scripts` folder beside the executable is writable by the user. The control is the approval gate: a script loads only after the user approves that exact file (path and SHA-256), and an edited file must be approved again. If users must not run scripts at all, deploy to a location they cannot write to and ship no scripts.
- **Firewall**: deny inbound to the executable (section 3).

## 7. AI agents and the MCP server

The MCP server lets an AI agent or tool on the same machine read tickets and run application commands. Decide deliberately whether users may enable it.

- An agent that holds the token can read everything the user can see in Smatchet and, unless read-only mode is on, change tickets. Agents can be manipulated by text they read, including ticket content.
- Keep `read_only_mode` on for agent sessions that only need to read.
- `mcp_export_fields` limits which ticket fields the MCP REST endpoints return. Leave it at the default (summary, status, priority, assignee, dates, labels, type) unless more is needed.
- The agent cannot widen its own access: the settings that would do so are refused from MCP and from scripts.
- Tool calls are logged in the application's MCP activity view and the log file.

## 8. What to monitor

| Signal | Where | Meaning |
|---|---|---|
| `forbidden` results, `MCP: auth denied` lines | Log file | Something tried to use a restricted command or reach the MCP server without the token |
| "refusing installer" / "not signed by the publisher" | Log file | An update failed verification. Investigate before retrying |
| Outbound connections to hosts not in section 3 | Proxy logs | Not expected. Report it (see `SECURITY.md`) |
| A listening socket other than `127.0.0.1:42360` | Endpoint tooling | `mcp_allow_remote` or a changed port |
| New security advisories | The repository's Security tab | Update |

## 9. Review checklist

- [ ] Release verified: provenance, checksum, signature, SBOM scanned with your own tool.
- [ ] Build chosen (full or light) and packaged internally.
- [ ] `default_settings.json` prepared; environment variables in section 2 confirmed absent.
- [ ] Proxy allow-list set from section 3; TLS inspection root deployed if used.
- [ ] Disk encryption and application control in place; inbound firewall rule added.
- [ ] Tracker tokens issued with least privilege; offboarding step (revoke token, delete data folder) documented.
- [ ] Update route decided (built-in check, or central deployment with the check off).
- [ ] Decision recorded on MCP, AI assistant, dictation and Lua scripts.
- [ ] Someone subscribed to the repository's releases and security advisories.

To report a problem found during evaluation, follow [`SECURITY.md`](../../SECURITY.md).
