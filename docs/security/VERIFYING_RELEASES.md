<!-- tier: project -->
# Verifying a Smatchet release

A download page can be tampered with, and so can a mirror. This page shows how to check, independently, that a release file is the one this repository's release workflow built, and what it contains. Each check answers a different question; an organisation packaging Smatchet for internal distribution should run all four once per release and then distribute the verified file.

| Check | Question it answers | Trust it rests on |
|---|---|---|
| 1. Build provenance | Was this exact file built by the `alexandrosk0/Smatchet` release workflow, and from which commit? | GitHub's workflow identity and the public Sigstore transparency log |
| 2. Checksum | Is my copy complete and identical to the published file? | The `SHA256SUMS.txt` you downloaded (itself covered by check 1 through the files it lists) |
| 3. Code signature | Is the Windows binary signed by the publisher, and unmodified since signing? | The publisher's code-signing certificate and Windows' trusted roots |
| 4. Bill of materials | Which third-party components, at which versions, are inside? | The SBOM attached to the release and attested with it |

Checks 1 and 3 are independent of each other: provenance does not use the code-signing certificate, and the signature does not use GitHub. An attacker would need to compromise both to pass both.

Release files, where `<tag>` is for example `v0.7.1`:

```text
Smatchet-<tag>-windows-setup.exe            installer
Smatchet-<tag>-windows-portable.zip         portable build
Smatchet-<tag>-windows-light-portable.zip   portable build without MCP, AI and dictation
Smatchet-<tag>-source.zip                   source snapshot
Smatchet-<tag>-sbom.cdx.json                CycloneDX bill of materials
SHA256SUMS.txt                              SHA-256 of every file above
```

Provenance, checksums and the bill of materials are published for releases made after this guide was added (December 2026). Earlier releases carry the code signature only.

## 1. Build provenance

Requires the [GitHub CLI](https://cli.github.com/) (`gh`) 2.49 or later. No GitHub account permissions on the repository are needed.

```bash
gh attestation verify Smatchet-v0.7.1-windows-setup.exe --repo alexandrosk0/Smatchet --signer-workflow alexandrosk0/Smatchet/.github/workflows/release.yml
```

A passing result prints the workflow, the tag and the source commit. The command fails if the file differs by a single byte from what the workflow produced, if the attestation was made by another repository or another workflow, or if no attestation exists.

To read the details (commit, runner, trigger) as JSON:

```bash
gh attestation verify Smatchet-v0.7.1-windows-setup.exe --repo alexandrosk0/Smatchet --format json
```

Check in the output that the source ref is the release tag and that the commit is on the `develop` branch of the repository. The release workflow itself refuses a tag that is not.

For an air-gapped environment, download the attestation bundle on a connected machine and verify offline:

```bash
gh attestation download Smatchet-v0.7.1-windows-setup.exe --repo alexandrosk0/Smatchet
```

```bash
gh attestation verify Smatchet-v0.7.1-windows-setup.exe --repo alexandrosk0/Smatchet --bundle sha256:<digest>.jsonl
```

## 2. Checksum

Download `SHA256SUMS.txt` into the same folder as the files.

Linux, macOS, Git Bash:

```bash
sha256sum --check --ignore-missing SHA256SUMS.txt
```

Windows PowerShell:

```powershell
$expected = (Select-String -Path SHA256SUMS.txt -Pattern 'Smatchet-v0.7.1-windows-setup.exe').Line.Split(' ')[0]
$actual = (Get-FileHash -Algorithm SHA256 .\Smatchet-v0.7.1-windows-setup.exe).Hash.ToLower()
if ($actual -eq $expected) { 'OK' } else { 'MISMATCH - do not run this file' }
```

A checksum alone only proves your copy matches the list. It is check 1 that ties the file to the build.

## 3. Code signature (Windows)

```powershell
Get-AuthenticodeSignature .\Smatchet-v0.7.1-windows-setup.exe | Format-List Status, StatusMessage, SignerCertificate, TimeStamperCertificate
```

`Status` must be `Valid`. Record the `Subject` of `SignerCertificate` from a release you have verified with check 1, and require the same subject for later releases: a valid signature from a different publisher is not a Smatchet release. The portable zip is not itself signed; extract it and check `Smatchet.exe` inside the same way.

With the Windows SDK, `signtool` also checks the timestamp and the full chain:

```powershell
signtool verify /pa /all /v .\Smatchet-v0.7.1-windows-setup.exe
```

The application's own updater applies this check automatically: it refuses an installer that is unsigned, whose certificate is revoked, or whose publisher differs from the running application's.

## 4. Bill of materials

`Smatchet-<tag>-sbom.cdx.json` is a CycloneDX document listing each bundled third-party component with the exact commit or version it was built from. Verify that it belongs to the release:

```bash
gh attestation verify Smatchet-v0.7.1-windows-setup.exe --repo alexandrosk0/Smatchet --predicate-type https://cyclonedx.org/bom
```

Then feed it to your own tooling. Two examples:

```bash
osv-scanner --sbom Smatchet-v0.7.1-sbom.cdx.json
```

```bash
grype sbom:Smatchet-v0.7.1-sbom.cdx.json
```

The project runs the same kind of scan against the OSV database in CI (`.github/workflows/dep-cve-sbom.yml`) on every change and fails on a high-severity finding. Licences are listed in [`THIRD_PARTY_LICENSES.md`](../../THIRD_PARTY_LICENSES.md).

## Rebuilding from source

Everything needed to rebuild is in the repository: dependency versions are pinned by commit or by archive hash in `CMakeLists.txt`, and the build presets are in `CMakePresets.json`. See [`BUILD.md`](../../BUILD.md). A local rebuild will not be byte-identical to the release (timestamps, signing), but it lets you run exactly the source you reviewed.

## Checking the binary's exploit mitigations

On Windows, with the Visual Studio tools:

```powershell
dumpbin /headers /loadconfig .\Smatchet.exe | Select-String 'Dynamic base|NX compatible|High Entropy|Guard'
```

Expect `Dynamic base`, `NX compatible`, `High Entropy Virtual Addresses` and Control Flow Guard (`Guard CF`) entries.

## What the release workflow checked before publishing

The four checks above tell you that a file is the one the release workflow built. They do not tell you how much testing stood behind it. For releases made after this section was added, the workflow publishes only when all of this held for the exact commit and the exact files (the first point can be waived by the maintainer for one run, with a written reason; the other three cannot):

- every required CI lane on the tagged commit passed, including the lanes that run after a merge and the nightly lanes (sanitizers, fuzzing, UI monkey, performance), which are run against the tag; a cancelled or skipped lane does not count. A lane that only starts when certain files change is held to its result when it ran on that commit, and is not required to have run;
- the packages attached to the release were themselves installed, started and exercised on DX12, and their file lists were compared with the previous release;
- the unit tests and the UI test suite passed on a build with the release's optimisation settings;
- the files made public are byte-for-byte the files that were tested.

The run that built a release is linked from its provenance attestation (check 1 prints the workflow run). Its `prove-commit` job summary lists every lane it relied on, and whether the maintainer overrode the commit proof for that release (`allow_unproven_commit`); the tests of the shipped packages cannot be overridden. The procedure is in [`scripts/publish/SIGNING.md`](../../scripts/publish/SIGNING.md), "What a release run checks".

## If a check fails

Do not run the file. Download it again from the [releases page](https://github.com/alexandrosk0/Smatchet/releases) and repeat the checks. If it still fails, report it privately as described in [`SECURITY.md`](../../SECURITY.md), with the file's SHA-256 and where you obtained it.
