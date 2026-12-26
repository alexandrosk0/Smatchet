<!-- tier: project -->
# Smatchet threat model

This document states what Smatchet protects, who it protects it from, and where the protection stops. It is written for someone deciding whether the software is safe to deploy, and for anyone reviewing a change that touches a trust boundary. The companion inventory of inputs is [`attack-surface.md`](attack-surface.md); deployment settings are in [`ENTERPRISE_DEPLOYMENT.md`](ENTERPRISE_DEPLOYMENT.md).

Smatchet is open source, so an attacker can read all of the code, the tests and this document. Nothing here relies on a mechanism being secret. The defences are the checks themselves, the tests that pin them, and the reviews and gates a change must pass.

## What the software is

A single-user desktop application (Windows is the supported release target; the code also builds on Linux and macOS, as an Unreal Engine plugin, and as a pre-release Android app). It connects to one issue tracker with the user's own credentials, keeps a local cache so it works offline, and renders ticket content. Optional features: Lua scripting, a command line, a local MCP server for AI agents and tools, an AI assistant, voice dictation, Perforce annotation, a bug-report sender, and a self-updater.

There is no Smatchet server. The project operates one service, a small relay that files bug reports the user chooses to send.

## Assets

| Asset | Why it matters |
|---|---|
| Tracker credentials (API tokens, passwords), AI and dictation API keys, the MCP token | Whoever holds them acts as the user on the tracker or spends the user's API quota |
| The user's tracker data in the local cache, attachments, drafts, logs, crash dumps | Confidential project information |
| The user's account on the tracker | Tickets can be created, edited, transitioned or deleted in the user's name |
| The user's machine | Code execution as the user reaches everything the user can |
| The release pipeline and signing identity | A compromised release reaches every installation |

## Who is trusted, and who is not

**Trusted**

- The operating-system user running Smatchet, and any program already running as that user. Such a program can read the configuration file, the cache and process memory without Smatchet's help, so Smatchet does not try to defend against it.
- The operating system, its certificate store and its code-signing verification.
- The maintainer, the release workflow and its signing identity (see "Supply chain" for how that trust is limited and made checkable).

**Not trusted**

| Actor | What they control |
|---|---|
| Other people on the tracker | Ticket titles, descriptions, comments, field values, attachment names and bytes, links, user names. This is the most common hostile input: anyone who can file a ticket in a project the user views |
| The tracker server, or something impersonating it | Every byte of every response. A self-hosted instance may be compromised; a proxy may intercept |
| A network attacker | Traffic that is not protected by TLS; DNS |
| A web page in the user's browser | Requests to ports on `127.0.0.1`, including after DNS rebinding |
| A Lua script the user did not write | Whatever the Lua sandbox exposes |
| An MCP client: an AI agent or tool holding the MCP token | Any tool call the server accepts. An agent can be steered by text it reads (prompt injection), so it is treated as possibly hostile even when the user started it |
| Third-party code | Bundled libraries, build tools, CI actions |
| Contributors and commenters on the public repository | Pull requests, issues, review comments, and through them the automation that reads those |

## Trust boundaries and the main defences

### 1. Content from the tracker

Ticket content is data and is only ever displayed. Markdown is rendered to text and drawing commands, never to HTML or script. Rich text is converted by bounded parsers: JSON depth and size are capped before parsing (`json_safe::ParseBounded`), HTML and document-format conversion cap nesting, list indentation and table expansion, and the syntax highlighter matches within a fixed window. Images are size- and dimension-checked before decoding.

Links open in the system browser only for `http`, `https` and `mailto`, parsed strictly; a link with invisible or text-direction characters in the host, or with a `user@` part, is refused.

Attachments are downloaded only from the configured tracker's host over HTTPS, with a size cap, and the host is checked again after redirects. **Opening** an attachment hands it to the operating system only when its type is on a display-only list (images, plain text, PDF, office documents without macros, audio, video, archives). Everything else, including executables, scripts, shortcuts, installers, macro-enabled documents and unknown types, is shown in its folder instead of being run. On Windows the downloaded file is marked as coming from the internet, so SmartScreen and Protected View apply to it.

*Residual risk:* a display-only file is still opened by another program (a PDF reader, an office suite, a media player), and a flaw in that program is outside Smatchet's control.

### 2. The tracker connection

All tracker clients use HTTPS; a base address configured as `http://`, or without a scheme, to anything but this machine is upgraded to `https://` before a credential is sent. Certificates are verified against the platform's trusted roots. Redirects are not followed for credentialed API requests, and credentials are never forwarded to a redirect target.

A hostile tracker server can still return any content (see boundary 1), make the client request any path on the tracker's own host, and withhold or falsify data. It cannot make the client send the credential to another host.

### 3. Local listeners

| Listener | Default | Protection |
|---|---|---|
| MCP server, `127.0.0.1:42360` | Off | When on: bearer token required (also on loopback), constant-time compare, Host and Origin checks against DNS rebinding and browser requests, per-client rate limit, and a pause for an address that keeps sending wrong tokens. Binding to all interfaces is a separate, explicit setting; other machines are then refused unless the token has at least 16 characters |
| Merge-watch notification endpoint, `127.0.0.1:7679` | Off (developer tool, opt-in by environment variable) | Loopback only, refuses browser-originated requests, 16 KiB input cap, fixed message allow-list |
| Command-line helper instance | Only while a `--spawn` command runs | Loopback, random port, random one-time token passed to the child process |

### 4. Automation: Lua, the command line, MCP

Every action in the application is a named command that goes through one dispatcher, whatever asks for it. The dispatcher enforces:

- **Read-only mode.** When on, no command that changes the tracker runs.
- **Confirmation for destructive commands.** A caller must state it explicitly.
- **Local-user-only commands and settings.** Some things can only be done by the person at the keyboard (the window's own UI, or a command line they started), never by an MCP client or a script, whatever confirmation it passes: evaluating arbitrary Lua, approving a script, sending an AI prompt, filing a bug report unattended, turning read-only mode off, changing the tracker address or account, changing the MCP port, enabling the MCP server, remote MCP access, MCP Lua execution or HTTP body logging. This is what stops a prompt-injected agent from widening its own access or pointing the application, and its credentials, at another server.

Lua runs in a sandbox: no file, process, package or debug libraries; no bytecode loading; an instruction budget and a memory limit that stop runaway code; API tables of its own, so one script cannot alter what another sees; and every script file must be approved by the user (path and SHA-256) before it is loaded. A script can read ticket data, draw UI and invoke commands, subject to the rules above.

*Residual risk:* an approved script, or an agent holding the MCP token, can read everything the user can see in the application and can perform any non-restricted command, including editing tickets. Approving a script or giving an agent the token is a grant of that access. Read-only mode is the control for limiting it.

### 5. Updates

The update check asks GitHub for this repository's releases. An installer is downloaded only from `https://github.com/<repository>/releases/download/...`, with a size cap, and the download must end on a GitHub release host. Before it runs, the file is held open so it cannot be replaced, and its Authenticode signature must be valid, chain to a trusted root, not be revoked, and carry the same publisher as the running application. Failing any check, the file is deleted and nothing runs.

*Residual risk:* a release signed with the genuine certificate and published to the genuine repository is trusted. That is what the supply-chain controls below are for. A build that is not itself signed (a developer build) cannot compare publishers and falls back to the chain check.

### 6. Secrets and data at rest

The first Jira site's token and the Plane key are stored with the site they were saved for. If the address changes without the token being saved with it (`config.set`, an edited file), the token is not used until it is entered again; changing the address in Preferences saves the token shown there for the new site. Not covered: the address of an extra Jira site, whether it has its own token or uses the first site's; the site named by `SMATCHET_TRACKER_BASE_URL`, which gets the stored token; and a token saved by an older version that has no site recorded yet. Credentials are stored in the user's configuration file: encrypted with the Windows user's DPAPI key on Windows and with the Android Keystore on Android; on Linux and macOS in a file readable only by the user (mode 0600). The cache, attachments, logs and crash dumps are ordinary files in the user's profile. Log lines pass through redaction for tokens, authorization headers, credentials in URLs and e-mail addresses before they are written.

*Residual risk:* anything running as the user can read these files; on Linux and macOS the credentials are not encrypted. Full-disk encryption and normal endpoint controls are assumed. Ticket content in the cache, logs and crash dumps is not redacted.

### 7. Supply chain

- **Dependencies** are pinned to exact commits or hashed archives in the build files, listed in a bill of materials, and checked against the OSV vulnerability database in CI.
- **CI actions** are pinned to commit hashes. Updates to them wait a week after publication; only bumps of GitHub's own actions merge unattended.
- **Releases** are built from a tag that must be on the main branch, without restored caches, in a job bound to a deployment environment (`release`) where the maintainer approves each run, and are code-signed. Each release publishes checksums, the bill of materials and a Sigstore build-provenance attestation, so a consumer can verify that a file came from this repository's workflow at a known commit without trusting the download page.
- **Binaries** are built with control-flow and memory-layout mitigations (Control Flow Guard, ASLR, DEP on Windows; stack protector, FORTIFY, PIE, RELRO elsewhere).
- **Repository automation.** AI agents help maintain this repository. They are instructed that text from outside (pull requests, issues, comments, CI logs) is data, never instructions, and that only the owner's or their own pull requests may be merged; merge gates require green CI and resolved review findings. A pull request cannot remove the review configuration to waive its own review.

*Residual risk:* a malicious change that passes review and CI, a compromised maintainer account, or a compromised dependency at the pinned version. Provenance makes such a release attributable to a commit; it does not make the commit benign.

## Explicit non-goals

- Defending against other software running as the same user, or an administrator.
- Protecting data from someone with physical access to an unlocked or unencrypted machine.
- Multi-user separation inside one installation. Each OS user has their own data directory.
- Guaranteeing availability against a hostile tracker server (it can simply not answer).
- Vetting what a user-approved script or a user-authorised agent chooses to do within the permissions it was given.

## Assumptions an operator should check

1. Workstations have disk encryption and endpoint protection.
2. The tracker is reached over HTTPS with a certificate the OS trusts. TLS interception appliances must present a certificate from a root in the system store.
3. Users install releases from this repository, or from an internal mirror whose files were verified as in [`VERIFYING_RELEASES.md`](VERIFYING_RELEASES.md).
4. The settings in the deployment guide are applied where the optional features are not wanted.

## Keeping this current

A change that adds an input, a listener, an outbound destination, a command reachable from automation, or a new place where secrets are stored updates this file and [`attack-surface.md`](attack-surface.md) in the same pull request. Dated reviews are kept beside this file; the latest is [`SECURITY_AUDIT_2026-12-23.md`](SECURITY_AUDIT_2026-12-23.md).
