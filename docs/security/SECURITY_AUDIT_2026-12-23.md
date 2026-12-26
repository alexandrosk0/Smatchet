<!-- tier: project -->
# Smatchet security audit, 2026-12-23

**Scope:** the application (all trust boundaries in the [threat model](THREAT_MODEL.md)), the build and release pipeline, and the repository's own automation.
**Base:** `develop` at `c2fdd2b`.
**Question asked:** is this safe for an organisation to deploy, given that an attacker, including one using AI tooling, can read every line of the source?
**Method:** review of each trust boundary by parallel read-only reviewers, with every reported finding re-read against the code before it was accepted; fixes written with a test that fails without them wherever the behaviour is testable on the build host.

This report describes each problem at the level needed to judge it and to confirm the fix. It does not give exploitation steps. Releases before the one that contains these fixes are affected; see "What an operator should do".

## Result

| Severity | Found | Fixed | Open |
|---|---|---|---|
| High | 6 | 6 | 0 |
| Medium | 12 | 12 | 0 |
| Low / hardening | 18 | 18 | 0 |

The six High and twelve Medium findings and five hardening items were fixed in the first change. The other twelve Low findings, L1 to L12, and one more found while fixing them, L13, were fixed in a second change on 2026-12-25.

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
| M12 | **Bundled libcurl was 7.80.0 (November 2021)** and was absent from the SBOM, so the dependency scan never saw it | Pinned to 8.24.0 with only HTTP and HTTPS compiled in, and listed in the SBOM together with bundled SQLite and the vendored decoders. Listing SQLite showed that the bundled 3.43.0 had known advisories; SQLiteCpp was moved to 3.4.0, which bundles SQLite 3.53.4. Advisories against newer SQLite versions remain and are reported by the scan on every run; the ones seen concern extensions this build does not compile in (FTS, R-Tree, session, zipfile) SQL that only the application itself supplies, or a database file that only the user's own account can write. CI has since built and tested it on Windows and Android |

## Low and hardening

**Fixed**

- Release and test binaries are built with exploit mitigations: Control Flow Guard, ASLR with high entropy and DEP on Windows; stack protector, stack-clash protection, `_FORTIFY_SOURCE=2`, PIE and full RELRO elsewhere (`cmake/Hardening.cmake`).
- Icon decoding fails closed when the image header cannot be read.
- Perforce annotate output with over-long lines is matched on a bounded prefix.
- Workflow tokens default to read-only in the seven workflows that had no `permissions` block.
- The review bot now also reviews the agent-harness directories.

**Fixed in the second change**

| ID | Finding | Fix | Evidence |
|---|---|---|---|
| L1 | The MCP token was chosen by the user, with no minimum strength and no pause after wrong tokens | Preferences can generate a random token. Requests from another machine are refused while the token has fewer than 16 characters. After ten wrong tokens an address has to wait. On this machine only, a short token still works, with a warning | `McpAuthFailureLimit.test.cpp`, `SecureRandom.test.cpp`, `mcp_live_http_auth.test.cpp` |
| L2 | A script could catch the error of the Lua instruction budget, and there was no memory limit | The budget can no longer be caught (fixed separately on `develop`). Each Lua state is limited to 256 MiB, and a script that reaches it is stopped even if it catches the error | `LuaMemoryLimit.test.cpp` |
| L3 | API tables were shared between scripts, so one could alter what another sees | Every script gets its own copies | `LuaSandbox.test.cpp` |
| L4 | DeepSeek and local (Ollama, OpenAI-compatible) AI addresses were not tied to a host | DeepSeek keeps to its official host and local providers to this machine, unless the user allows another in Preferences. A configuration that already names another server keeps working (the address shared by the OpenAI, Anthropic and compatible-server choices counts only while the compatible server is the one selected at the upgrade). A refused address falls back to the provider's own default | `AiRequestBuilder.test.cpp`, `AiPrefsValidator.test.cpp`, `ConfigManager.test.cpp` |
| L5 | The bug-report relay and the crash-dump upload address were not checked | The relay must be HTTPS (or on this machine). A crash dump is uploaded only to GitHub's upload host, or to the configured GitHub Enterprise server | `BugReportBody.test.cpp` |
| L6 | Log redaction did not know the Linear and Plane token prefixes | It removes tokens by the prefixes of Linear, Plane, GitHub, Atlassian and the AI providers | `TextRedactionScan.test.cpp` |
| L7 | Two translated strings were used directly as format strings | They go through the checked formatter | Review |
| L8 | The image decoder accepted more formats than trackers serve | Only PNG, JPEG, GIF and BMP are compiled in | `SmatchetImageTextureCacheTeardown.test.cpp` |
| L9 | Tracker API answers had no size limit | Tracker answers, AI connection tests and dictation answers are dropped past 64 MiB. Chat streams keep the limits they had | `TrackerHttpFaults.test.cpp` |
| L10 | With MCP on all interfaces, the Host and Origin checks were skipped | Host must be an IP address, this computer's name or a local-network name, and Origin must match | `McpHostOrigin.test.cpp` |
| L11 | Values passed to the Perforce client were not checked for option-like text or a network path | Both are refused | `P4ArgumentPure.test.cpp`, `P4AnnotateE2E.test.cpp` |
| L12 | The release job installed its installer compiler from a package manager without a fixed hash | One exact version is downloaded from the vendor and checked against a fixed SHA-256, in the release job and in both installer tests | `.github/actions/install-innosetup/action.yml` |
| L13 | Release builds did not check the types of the arguments a script passes to the application, so a faulty or hostile approved script could crash it or worse | Every host function checks its arguments and raises an ordinary script error | `LuaBindings.test.cpp`, `LuaSandbox.test.cpp` |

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
