# Security policy

Smatchet is a desktop client for issue trackers (Jira, GitHub, Plane, Linear). It holds tracker credentials, displays content written by other people, and can be automated through Lua scripts, a command line and a local MCP server. This page says how to report a vulnerability, which versions get fixes, and where to find the material a security team needs to evaluate the software.

## Reporting a vulnerability

**Please report privately. Do not open a public issue, pull request or discussion for a suspected vulnerability.**

Use GitHub's private reporting form: **[Report a vulnerability](https://github.com/alexandrosk0/Smatchet/security/advisories/new)** (repository **Security** tab, then **Advisories**). The report is visible only to you and the maintainer.

If the form is not available to you, open a public issue that says only "I would like to report a security problem privately" and nothing about the problem itself; the maintainer will arrange a private channel.

A useful report has:

- the version (Help > About, or the release tag) and the operating system;
- which feature is affected (tracker sync, attachments, Lua, MCP, command line, updater, AI, dictation, the Unreal plugin, the build or release pipeline);
- what an attacker needs (for example: "can write a comment on a ticket the victim opens") and what they gain;
- steps or a proof of concept. A failing test against the repository is ideal.

### What to expect

This is a small open-source project maintained on a best-effort basis; there is no paid support and no bug bounty.

| Step | Target |
|---|---|
| Acknowledgement of the report | within 7 days |
| First assessment (accepted, need more information, or not a vulnerability, with the reason) | within 14 days |
| Fix or mitigation for a confirmed high-severity problem | as soon as practical, normally within 30 days |
| Public advisory | published with the fixed release; reporters are credited unless they ask not to be |

Please allow up to 90 days before publishing details yourself, and tell the maintainer if you need to publish sooner.

### Good-faith research

Testing against your own installation, your own tracker accounts and your own fork is welcome. Please do not access other people's data, degrade a service you do not own (including GitHub and the tracker vendors), or use social engineering against the maintainer or contributors. Research that keeps to this is treated as authorised, and the project will not pursue or support action against you for it.

## Supported versions

Smatchet is pre-1.0. Security fixes are made on the `develop` branch and shipped in the next release.

| Version | Supported |
|---|---|
| Latest release | Yes |
| Older releases | No. Update to the latest release |

The application checks for a newer release at startup (this can be turned off; see the deployment guide).

## What counts as a vulnerability

The [threat model](docs/security/THREAT_MODEL.md) states what Smatchet defends and what it does not. In short:

**In scope:** anything that lets someone other than the local user run code, read or change local files, obtain credentials, or act on the tracker as the user. That includes ticket text or attachments written by another person, a malicious or impersonated tracker server, a network attacker, a web page open in the user's browser reaching a local port, a Lua script escaping its sandbox, an MCP client exceeding what it was allowed, and a compromise of the build or release pipeline.

**Out of scope:** an attacker who already runs code as the same operating-system user (they can read the user's files directly); a user who deliberately approves and runs a hostile script or turns a documented safeguard off; vulnerabilities in the tracker services themselves; denial of service that needs the user's own cooperation.

## Release integrity

Every published release from this repository carries:

- **A code signature** on the Windows installer and executables (Authenticode).
- **`SHA256SUMS.txt`**, the SHA-256 of every release file.
- **A software bill of materials** (`Smatchet-<tag>-sbom.cdx.json`, CycloneDX) listing the pinned third-party components.
- **Build provenance**: a Sigstore-signed attestation, recorded in a public transparency log, that the exact bytes were built by this repository's release workflow from a commit on the `develop` branch. It is independent of the code-signing certificate.

[Verifying a release](docs/security/VERIFYING_RELEASES.md) gives the commands. Releases are built without restored caches, from a tag that must be on `develop`, and the release job runs in a GitHub deployment environment (`release`) where the maintainer approves each run. A release is published only after the packages attached to it passed their own tests and, unless the maintainer waived it for that run with a written reason that the run records, every required CI lane passed on the tagged commit; until then it is a draft that neither users nor the updater can see ([what a release run checks](scripts/publish/SIGNING.md#what-a-release-run-checks)).

The built-in updater only downloads from this repository's GitHub releases over HTTPS and refuses an installer that is unsigned, revoked, or signed by a different publisher than the running application.

## For security teams

| Document | What it answers |
|---|---|
| [Threat model](docs/security/THREAT_MODEL.md) | What is protected, from whom, the trust boundaries, and known limits |
| [Deployment and hardening guide](docs/security/ENTERPRISE_DEPLOYMENT.md) | Recommended settings, network destinations, data at rest, what to monitor |
| [Verifying a release](docs/security/VERIFYING_RELEASES.md) | Checking signature, checksum, provenance and the bill of materials |
| [Security audit, December 2026](docs/security/SECURITY_AUDIT_2026-12-23.md) | The latest review: findings, fixes, what remains open |
| [Attack surface](docs/security/attack-surface.md) | Inventory of inputs and interfaces |
| [Privacy policy](PRIVACY.md) | What data leaves the machine, and when |
| [Third-party licences](THIRD_PARTY_LICENSES.md) | Bundled components and their licences |

The whole product is open source under the MIT licence. Anyone can rebuild a release from its tag with the presets in `CMakePresets.json`; dependency versions are pinned by commit in `CMakeLists.txt`, and a CI job checks them against the OSV vulnerability database on every change.
