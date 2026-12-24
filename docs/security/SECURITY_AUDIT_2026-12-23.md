<!-- tier: project -->
# Smatchet security audit, 2026-12-23

**Scope:** the application (all trust boundaries in the [threat model](THREAT_MODEL.md)), the build and release pipeline, and the repository's own automation.
**Base:** `develop` at `c2fdd2b`.
**Question asked:** is this safe for an organisation to deploy, given that an attacker, including one using AI tooling, can read every line of the source?
**Method:** review of each trust boundary by parallel read-only reviewers, with every reported finding re-read against the code before it was accepted; fixes written with a test that fails without them wherever the behaviour is testable on the build host.

This report describes each problem at the level needed to judge it and to confirm the fix. It does not give exploitation steps. Releases before the one that contains these fixes are affected; see "What an operator should do".

## Result

| Severity | Found | Fixed in this change | Open |
|---|---|---|---|
| High | 6 | 6 | 0 |
| Medium | 12 | 11 | 1 |
| Low / hardening | 17 | 5 | 12 |

No finding allowed an attacker with no relationship to the user to act: each High finding needed one foothold from the threat model's list (content on a ticket the user opens, a script or agent the user runs, a position on the release path, or a pull request to this repository).

Severity is rated for the single-user desktop model: **High** = code execution, credential disclosure or tracker takeover from one of the untrusted positions; **Medium** = the same but needing an unusual configuration or a second step, or a reliable crash or hang from hostile content; **Low** = defence in depth.

## High

| ID | Finding | Fix | Evidence |
|---|---|---|---|
| H1 | **Script sandbox escape.** A Lua script could reach the unrestricted global environment and load precompiled bytecode, leaving the sandbox | Sandbox environments no longer expose the real globals; chunk loading is text-only; file loaders are removed. One shared construction (`Lua/LuaSandboxEnv.h`) is used by every binding and by the test fixture | `tests/Lua/LuaSandbox.test.cpp` |
| H2 | **Opening an attachment executed it.** "Open" passed any downloaded file to the operating system's default handler, so a file of an executable or script type ran | Files open only when their type is on a display-only list (`AttachmentOpenPolicyPure.h`); everything else is revealed in its folder. Downloads carry the Windows "from the internet" mark. Stored names have text-direction control characters removed | `tests/Core/AttachmentOpenPolicyPure.test.cpp`, `ExternalOpen.posix.test.cpp`, `AttachmentCachePure.test.cpp` |
| H3 | **Automation could grant itself more access.** An MCP client or a script could, by passing its own confirmation, evaluate arbitrary Lua, approve scripts, send AI prompts, file bug reports unattended, turn read-only mode off, change the tracker address or account, and enable remote MCP access or HTTP body logging | A `LocalUserOnly` class of commands and settings, enforced in the single dispatcher: refused for MCP and Lua callers with the new `forbidden` error, and omitted from the MCP tool list. A command line the user starts (`--spawn`) still works, with an explicit `--yes` for the tracker site and type. The first Jira site's token and the Plane key are also recorded with the site they were saved for, so a changed address alone does not send them elsewhere (limits: [`THREAT_MODEL.md`](THREAT_MODEL.md)) | `tests/Core/CommandSourceTrust.test.cpp`, `tests/Commands/ConfigSetLiveUi.posix.test.cpp`, `tests/Commands/BuiltinFacetCommands.test.cpp` |
| H4 | **Updater trusted too much.** Any validly signed installer was accepted regardless of who signed it; the download address came from release metadata without a host check; revocation was not checked; the file could be replaced between verification and launch | Download only from this repository's GitHub release path over HTTPS, with a size cap and a final-host check; signature must chain to a trusted root, not be revoked, and carry the running application's publisher; the file is held open from verification until launch | `tests/Core/UpdateInstallerSignaturePolicy.test.cpp` (policy); Windows verification code is exercised in CI only |
| H5 | **Releases were not independently verifiable**, and the release job restored build caches and could build a tag that was not on the main branch | Release job requires approval through the `release` environment, builds cold, refuses a tag not on `develop`, and publishes `SHA256SUMS.txt`, a CycloneDX SBOM and Sigstore build-provenance and SBOM attestations | `.github/workflows/release.yml`; see [`VERIFYING_RELEASES.md`](VERIFYING_RELEASES.md) |
| H6 | **A pull request could weaken its own review.** Removing the review-bot configuration in a PR waived the review gate for that PR; dependency-update PRs for third-party CI actions merged unattended | The gate reads the configuration from the default branch when the PR removes it; unattended merge is limited to GitHub's own actions; all updates wait seven days after publication; agent rules now state that outside text is data and outside PRs are never merged by an agent | `.github/actions/cr-finding-gate/action.yml`, `.github/workflows/dependabot-auto-merge.yml`, `AGENTS.md` |

## Medium

| ID | Finding | Status |
|---|---|---|
| M1 | A developer notification listener (`127.0.0.1:7679`) was always on, with no check that a request came from a local tool rather than a web page | Fixed: off unless `SMATCHET_MERGE_WATCH_NOTIFY` is set; refuses requests with an `Origin` or a non-loopback `Host`; input capped at 16 KiB with short timeouts |
| M2 | The MCP server accepted `Origin: null`, the origin of sandboxed and file-loaded web pages | Fixed: refused |
| M3 | A tracker address configured as `http://`, or without a scheme, sent credentials in clear for GitHub, Linear and Plane (Jira already upgraded) | Fixed: upgraded to `https://` except for this machine |
| M4 | Links containing `user@` before the host were opened, allowing a link that displays one site and opens another | Fixed: refused as a deceptive host |
| M5 | The Atlassian media host was accepted as an attachment host for every tracker type | Fixed: Jira only |
| M6 | Syntax highlighting of ticket code blocks could overflow the stack on a long token, or hold the window for seconds on a large block | Fixed: patterns compiled once, tried only where they can match, and matched in a bounded window with a bounded number of attempts |
| M7 | A rich-text field with an unexpected JSON type threw out of the field editor | Fixed: type checked before use |
| M8 | HTML and document-format tables and lists from ticket content could expand without bound | Fixed: caps on nesting, indentation and padded cells; linear escaping |
| M9 | Results of background work were read on the UI thread without a guard in four panels; a failure terminated the application | Fixed: `Ui/GuardedFutureGet.h` converts a failure into an error state |
| M10 | A script could load an image from an arbitrary web address through a second binding; an icon-map path that failed validation fell back to the raw path | Fixed: same policy on both bindings; refusal is final |
| M11 | "Local only" dictation sent the recording to the cloud service when no local model was installed | Fixed: fails with a message instead |
| M12 | **Bundled libcurl was 7.80.0 (November 2021)** and was absent from the SBOM, so the dependency scan never saw it | Pinned to 8.24.0 with only HTTP and HTTPS compiled in, and listed in the SBOM together with bundled SQLite and the vendored decoders. Listing SQLite showed that the bundled 3.43.0 had known advisories; SQLiteCpp was moved to 3.4.0, which bundles SQLite 3.53.4. Advisories against newer SQLite versions remain and are reported by the scan on every run; the ones seen concern extensions this build does not compile in (FTS, R-Tree, session, zipfile) SQL that only the application itself supplies, or a database file that only the user's own account can write. **Open until CI confirms the Windows and Android builds**; if they cannot be made to pass, the pin is reverted and this stays open |

## Low and hardening

**Fixed**

- Release and test binaries are built with exploit mitigations: Control Flow Guard, ASLR with high entropy and DEP on Windows; stack protector, stack-clash protection, `_FORTIFY_SOURCE=2`, PIE and full RELRO elsewhere (`cmake/Hardening.cmake`).
- Icon decoding fails closed when the image header cannot be read.
- Perforce annotate output with over-long lines is matched on a bounded prefix.
- Workflow tokens default to read-only in the seven workflows that had no `permissions` block.
- The review bot now also reviews the agent-harness directories.

**Open (accepted for now, tracked)**

| ID | Item | Why it is acceptable today |
|---|---|---|
| L1 | The MCP token is chosen by the user; there is no minimum strength and no lockout, only a rate limit | Loopback only by default; guidance to use a generated token is in the deployment guide |
| L2 | The Lua instruction budget can be caught by a script's own error handler, and there is no memory cap | A script must be approved by the user before it runs; impact is a hang of the script host |
| L3 | API tables are shared between sandboxes, so one approved script can alter what another sees | Same trust level: both are user-approved |
| L4 | Ollama- and DeepSeek-compatible AI endpoints are not pinned to a host | By design for self-hosted models; OpenAI and Anthropic are pinned. Only the local user can change the setting |
| L5 | The bug-report relay address and its upload address are not restricted to a host list | Sent only when the user submits a report; only the local user can change the setting |
| L6 | Log redaction does not recognise Linear and Plane token prefixes specifically | Tokens of 40 or more characters and authorization headers are redacted generically |
| L7 | Translated strings are used as format strings | Translations ship with the application; not attacker-supplied |
| L8 | Image decoders accept more formats than the application displays | Size and dimension caps apply before decoding |
| L9 | No response-size cap on ordinary tracker API responses (attachments and icons are capped) | A hostile tracker can exhaust memory; it cannot do more |
| L10 | With MCP bound to all interfaces, the Host and Origin checks are skipped | That mode requires the token and an explicit setting only the local user can turn on |
| L11 | Paths passed to the Perforce client are not checked for a leading `-` or a network path | Paths come from the user's own workspace mapping |
| L12 | The release job installs its packaging tools from package managers at run time rather than from pinned hashes | The job is approval-gated and its output is attested; pinning is planned |

## Not confirmed

- A report that the attachment download would send credentials to another port or subdomain of the tracker host was assessed as low: the check is by host, redirects are re-checked, and the behaviour is covered by existing tests.
- A report that rendered Markdown could carry a script link was closed: the output is the user's own text, rendered as drawing commands, and links pass the link policy when opened.

## What was verified, and how

| Area | Verified by |
|---|---|
| Sandbox, command gating, attachment policy, link policy, updater policy, listener admission, transport upgrade, parsers | Unit tests added with the fixes; run on Linux (Clang, C++14) |
| Windows-only code (updater signature verification, attachment marking, shell hand-off) | Type-checked with a Windows cross-compiler; behaviour verified only by Windows CI |
| Release workflow, attestations | Syntax and logic review; first exercised by the next release |
| Dependency-update hold logic | Run locally against sample pull-request payloads |
| Unreal plugin and Android builds | CI only |

## Requires the repository owner

These cannot be set from a pull request:

1. Enable **private vulnerability reporting**, **Dependabot alerts**, and **secret scanning with push protection** (Settings > Code security).
2. Protect `develop` (require pull request, required checks, no force push) and add a tag ruleset for `v*` so only the owner can create release tags.
3. Create the **`release` environment** with a required reviewer, and move the signing secrets from repository secrets into it. Until then the approval step in the workflow has no effect.
4. Require approval before workflows run for outside contributors (Settings > Actions > General).
5. Record the code-signing certificate's subject in [`VERIFYING_RELEASES.md`](VERIFYING_RELEASES.md) after the next release, so consumers can pin it.

## What an operator should do

Deploy the first release that contains these changes, verified as in [`VERIFYING_RELEASES.md`](VERIFYING_RELEASES.md), with the settings in [`ENTERPRISE_DEPLOYMENT.md`](ENTERPRISE_DEPLOYMENT.md). On earlier releases: do not use "Open" on attachments from untrusted tickets, do not run Lua scripts you did not write, and leave the MCP server off.

## Earlier reviews

[`SECURITY_AUDIT_2026-06-13.md`](SECURITY_AUDIT_2026-06-13.md) and [`DEEPER_AUDIT_PLAYBOOK.md`](DEEPER_AUDIT_PLAYBOOK.md). The inventory of inputs is [`attack-surface.md`](attack-surface.md).
