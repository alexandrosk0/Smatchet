#!/usr/bin/env bash
# install-opencppcoverage.sh — install the pinned OpenCppCoverage release on a Windows runner.
#
# Downloads the installer from the upstream GitHub release, checks its SHA-256 and runs it
# silently. It does not go through Chocolatey: that community feed answering 503 failed the
# required Coverage check before any test ran, and its package only fetches this same file.
#
# To bump the version, change VERSION and SHA256 together. The hash is the x64 InstallerSha256 in
# microsoft/winget-pkgs, manifests/o/OpenCppCoverage/OpenCppCoverage/<version>/.
#
# Usage: bash scripts/dev/install-opencppcoverage.sh
# Env:   OCC_INSTALL_DIR  test seam: moves only the post-install check, not the install. The
#                         installer always uses its own default, under Program Files.
#
# Exit: 0 installed · 1 download failed or a required tool is missing · 2 checksum mismatch ·
#       3 installer failed, or it left no OpenCppCoverage.exe
# Tests: tests/bats/coverage_gate.bats

set -uo pipefail

VERSION="0.9.9.0"
SHA256="2295a733da39412c61e4f478677519dd0bb1893d88313ce56b468c9e50517888"
INSTALLER="OpenCppCoverageSetup-x64-${VERSION}.exe"
URL="https://github.com/OpenCppCoverage/OpenCppCoverage/releases/download/release-${VERSION}/${INSTALLER}"
INSTALL_DIR="${OCC_INSTALL_DIR:-/c/Program Files/OpenCppCoverage}"

fail() {
    local rc="$1"
    shift
    echo "::error title=OPENCPPCOVERAGE-INSTALL::$*" >&2
    exit "$rc"
}

command -v curl >/dev/null 2>&1 || fail 1 "curl is not on PATH"
command -v sha256sum >/dev/null 2>&1 || fail 1 "sha256sum is not on PATH"

work="$(mktemp -d)" || fail 1 "could not create a temporary directory"
trap 'rm -rf "$work"' EXIT

# Bounded retry for a transient release-host error: up to five attempts of at most 120 s each,
# and no new attempt once 300 s have passed.
curl --fail --silent --show-error --location --proto '=https' --proto-redir '=https' \
    --retry 4 --retry-delay 10 --retry-all-errors --retry-max-time 300 \
    --connect-timeout 30 --max-time 120 \
    --output "$work/$INSTALLER" "$URL" ||
    fail 1 "could not download $URL"

actual="$(sha256sum "$work/$INSTALLER" | cut -d' ' -f1)"
[ "$actual" = "$SHA256" ] ||
    fail 2 "checksum mismatch for $INSTALLER: expected $SHA256, got ${actual:-<none>}. Not running it."

chmod +x "$work/$INSTALLER"
# Inno Setup switches. Without MSYS_NO_PATHCONV, Git Bash rewrites each /SWITCH into a path.
MSYS_NO_PATHCONV=1 "$work/$INSTALLER" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /SP- ||
    fail 3 "$INSTALLER exited $?"

[ -x "$INSTALL_DIR/OpenCppCoverage.exe" ] ||
    fail 3 "$INSTALLER reported success but left no OpenCppCoverage.exe in $INSTALL_DIR"

echo "install-opencppcoverage: OpenCppCoverage $VERSION installed in $INSTALL_DIR"
