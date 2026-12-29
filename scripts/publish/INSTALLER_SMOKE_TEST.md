# Installer Smoke Test

This guide documents the Windows installer smoke test used for Smatchet release validation and provides the exact scripts to run it repeatably.

## What the smoke test covers

- release assets exist
- portable Windows ZIP contains the expected standalone exe
- Windows version metadata is readable from the packaged exe
- installer runs silently
- installed `Smatchet.exe` exists and launches
- uninstall registration is created
- installed uninstaller exists
- the install directory is removed on uninstall, except the Lua scripts the user can edit
  (`upgrade-matrix.py` checks the same after an upgrade from each published release)
- a reinstall keeps an edited Lua script
- user data is written under `%LocalAppData%\Smatchet`
- Unreal plugin ZIP contains synced plugin version metadata
- Fab submission bundle contains synced version metadata
- each package's file list against the previous release (see "Package contents")
- with `--launch-packages`: the portable and the light app each start and answer a command
- with `--require-valid-signatures`: every exe and the installer carry a valid signature

`.github/workflows/release.yml` runs all of this on the signed packages before a release becomes
public, and the "Windows x64 installer smoke" lane of `build-and-test.yml` runs it on every
`develop` commit, both through `scripts/publish/verify-shipped-binaries.sh`.

Upgrading from a published release is a separate check: `scripts/publish/upgrade-matrix.py`
installs each of the newest published releases, creates data with that build, installs the new
installer over it and checks the data, the offline queue and the layout, then uninstalls, and does
one downgrade and, per release, a way back and forward again. It installs per-user and uses the real `%LocalAppData%\Smatchet`, so it runs only on
a throwaway machine and refuses to start without `--disposable-machine`. The release workflow runs
it as `verify-upgrade`, the installer lane runs it on every `develop` commit, and the workflow
"Release upgrade matrix" runs it with the newest published installer as the candidate when the script changes
(`SIGNING.md`, "What a release run checks").

## Scripts

- `scripts/publish/test-windows-version-info.py`
- `scripts/publish/test-installer-smoke.sh`
- `scripts/publish/test-release-smoke.sh`
- `scripts/publish/verify-shipped-binaries.sh` (the two above, plus the command-line probes,
  scenarios and screenshots against the shipped exe on DX12)
- `scripts/publish/package-contents.py` (file lists and their comparison)
- `scripts/publish/upgrade-matrix.py` (upgrade from each published release, uninstall, one downgrade, back to each release and forward again)

## Prerequisites

- Windows
- Git Bash (ships with Git for Windows) and Python 3
- a built release bundle from `scripts/publish/release-github.sh`
- if you want signature checks:
  - signed installer and app payload
  - a certificate chain trusted by the machine, or accept that a temporary/self-signed cert will report as present but untrusted

## Typical workflow

Build a release bundle first:

```bash
bash scripts/publish/release-github.sh --allow-dirty
```

Then run the full release smoke test:

```bash
bash scripts/publish/test-release-smoke.sh --release-dir out/releases/v0.6.7-local-20260510-152130 --expected-version 0.6.7
```

If you also want Authenticode checks:

```bash
bash scripts/publish/test-release-smoke.sh --release-dir out/releases/v0.6.7-local-20260510-152130 --expected-version 0.6.7 --check-installer-signatures
```

## Individual checks

Validate one exe's Windows version resource:

```bash
python scripts/publish/test-windows-version-info.py build/ninja-publish-msvc/Smatchet.exe --expected-version 0.6.7
```

Run just the installer smoke test:

```bash
bash scripts/publish/test-installer-smoke.sh --release-dir out/releases/v0.6.7-local-20260510-152130 --expected-version 0.6.7
```

Or point directly at an installer:

```bash
bash scripts/publish/test-installer-smoke.sh --installer-path out/releases/v0.6.7-local-20260510-152130/assets/Smatchet-v0.6.7-local-20260510-152130-windows-setup.exe --expected-version 0.6.7
```

## Important options

- `--clear-user-data-before-install`
  - deletes `%LocalAppData%\Smatchet` before the test so the run starts from a clean user-data state
- `--keep-user-data-after-test`
  - leaves `%LocalAppData%\Smatchet` behind for inspection after the run
- `--check-installer-signatures` (`--check-signatures` on `test-installer-smoke.sh`)
  - checks signatures on the installer, installed app exe, and installed uninstaller
- `--require-valid-signatures`
  - fails unless each of those signatures (and the portable exes) is valid; what a signed release uses
- `--previous-release-dir <dir> --previous-tag <tag>` (`--previous-installer-path` on `test-installer-smoke.sh`)
  - compares each package's file list with that release's
- `--launch-packages`
  - starts the portable and the light app once each
- `--skip-unreal`, `--skip-fab-bundle`, `--skip-source-zip`, `--skip-light-standalone`
  - for a bundle that was built without that package

## Package contents

v0.7.0 shipped without its Lua scripts, its third-party notices and its icon font. Nothing looked
at what was inside the packages, so nothing noticed. Now each package's file list is compared
with the same package of the previous release:

- the portable zip and the light portable zip, read straight from the zips;
- the installer, by installing the previous release, listing the files, uninstalling, then
  installing the candidate and listing again.

A file that appeared or disappeared fails the check unless
`scripts/publish/package-contents-approved.txt` lists it:

```text
baseline: v0.7.0

portable + Scripts/Automation.lua
installer - OldHelper.dll
```

`baseline:` is the release the lists are compared with. Each other line is
`<portable|light|installer> <+|-> <path>`: a file that is meant to be new (`+`) or gone (`-`)
in that package since the baseline. The rules:

- An entry that does not match a real difference fails too, so the file cannot collect stale
  approvals.
- The change to this file is the reviewed way through for an intended change: it sits in the same
  pull request as the packaging change, where a reviewer sees it.
- `release.yml` refuses to publish unless `baseline:` is the latest published release. After a
  release is published, set `baseline:` to its tag and delete the entries.

To see a package's list or run the comparison by hand:

```bash
python scripts/publish/package-contents.py list out/releases/<tag>/assets/Smatchet-<tag>-windows-portable.zip
python scripts/publish/package-contents.py fetch --repo alexandrosk0/Smatchet --tag v0.7.0 --dest out/previous
python scripts/publish/package-contents.py compare --package portable \
  --candidate out/releases/<tag>/assets/Smatchet-<tag>-windows-portable.zip \
  --previous out/previous/Smatchet-v0.7.0-windows-portable.zip --previous-tag v0.7.0
```

## Lua scripts and the uninstaller

The uninstaller leaves every `Scripts\*.lua`, edited or not, whichever release installed it. It keeps
the scripts open while it runs, so they are never moved and an interrupted uninstall loses none.
If another program holds a script so that it cannot be opened, the uninstall stops with an error
before it removes anything: close that program, or move the file to
another folder, and uninstall again. After an upgrade from 0.6.9 or
older an interactive uninstall ends with "Some elements could not be removed": those are the scripts.

## Expected results

Success returns JSON that includes:

- release directory
- portable exe version info
- installed exe version info
- plugin version
- Fab submission version
- user-data files observed after launch/uninstall

The scripts exit non-zero immediately on hard failures such as:

- missing assets
- unreadable Windows version info
- missing installed exe
- missing uninstall entry
- install directory still present after uninstall
- version mismatch between expected and packaged artifacts

## Notes

- `test-installer-smoke.sh` uses silent install and uninstall switches:
  - `/VERYSILENT`
  - `/SUPPRESSMSGBOXES`
  - `/NORESTART`
- user data is expected to remain after uninstall unless you remove it explicitly
- signature checks verify signature presence and report status; a self-signed cert will still show as untrusted
