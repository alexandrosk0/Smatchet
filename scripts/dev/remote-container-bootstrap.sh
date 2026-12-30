#!/usr/bin/env bash
# remote-container-bootstrap.sh — provision a Claude Code remote container so
# the posix-core-check lane configures without rediscovering the egress
# workaround (infra 2026-07-05-remote-container-fetchcontent-403).
#
# The container's network policy allows `git clone` but returns 403 for GitHub
# release-asset / codeload tarball downloads, so the FetchContent downloads of the
# pinned curl and nlohmann/json release archives fail at configure; glfw's configure additionally needs
# xorg-dev + libgl1-mesa-dev (glfw never *builds* in this preset, but its
# find_package(X11 REQUIRED) runs). Steps (validated in the 2026-07-05 session):
#   1. shallow git clones of curl and json at the pinned versions' tags (SMATCHET_CURL_VERSION and
#      SMATCHET_JSON_VERSION in cmake/SmatchetThirdParty.cmake) into .fetchcontent-src/<name>-manual
#   2. apt-get install xorg-dev libgl1-mesa-dev
#   3. cmake --preset posix-core-check -DFETCHCONTENT_SOURCE_DIR_CURL=<clone> -DFETCHCONTENT_SOURCE_DIR_JSON=<clone>
#
# Another preset needs the json clone too, and with the app on the curl clone: pass the same options.
#
# Idempotent: a clone is skipped when present, apt is skipped when both
# packages are installed. --no-configure runs steps 1+2 only.
#
# Exit: 0 provisioned (+ configured) · 1 a step failed · 2 usage / tool missing.
set -uo pipefail

ROOT="$(git rev-parse --show-toplevel 2>/dev/null)" || {
    echo "remote-container-bootstrap: not inside a git repo" >&2; exit 2; }
cd "$ROOT" || exit 2

if ! command -v cmake >/dev/null 2>&1; then
    echo "remote-container-bootstrap: cmake not on PATH" >&2; exit 2
fi

CONFIGURE=1
case "${1:-}" in
    "") ;;
    --no-configure) CONFIGURE=0 ;;
    *) echo "usage: remote-container-bootstrap.sh [--no-configure]" >&2; exit 2 ;;
esac

# clone_pinned <name> <CMake variable with the version> <repository> <tag prefix> <version separator>
# A version comes from the one place it is pinned, so the clone cannot fall behind it.
clone_pinned() {
    local name="$1" variable="$2" repo="$3" version tag src="$ROOT/.fetchcontent-src/$1-manual"
    version="$(sed -n "s/^set($variable \"\([0-9][0-9.]*\)\")\$/\1/p" cmake/SmatchetThirdParty.cmake)"
    if [ -z "$version" ]; then
        echo "remote-container-bootstrap: $variable not found in cmake/SmatchetThirdParty.cmake" >&2; exit 1
    fi
    tag="$4${version//./$5}"
    if [ -d "$src/.git" ] && [ "$(git -C "$src" describe --tags --exact-match 2>/dev/null)" = "$tag" ]; then
        echo "remote-container-bootstrap: $name-manual clone present at $tag — skipping ($src)"
        return
    fi
    # A clone left at an earlier pin is replaced: configuring against it would build the old version.
    rm -rf "$src"
    echo "remote-container-bootstrap: cloning $name $tag ..."
    git clone --depth 1 --branch "$tag" "$repo" "$src" || {
        echo "remote-container-bootstrap: $name-manual clone failed" >&2; exit 1; }
}
clone_pinned "curl" SMATCHET_CURL_VERSION https://github.com/curl/curl.git curl- _
clone_pinned "json" SMATCHET_JSON_VERSION https://github.com/nlohmann/json.git v .

if dpkg -s xorg-dev libgl1-mesa-dev >/dev/null 2>&1; then
    echo "remote-container-bootstrap: xorg-dev + libgl1-mesa-dev present — skipping apt"
else
    APT="apt-get"
    if [ "$(id -u)" -ne 0 ]; then APT="sudo apt-get"; fi
    echo "remote-container-bootstrap: installing xorg-dev + libgl1-mesa-dev ..."
    if ! { $APT update -qq && $APT install -y -qq xorg-dev libgl1-mesa-dev; }; then
        echo "remote-container-bootstrap: apt install failed" >&2; exit 1
    fi
fi

if [ "$CONFIGURE" -eq 0 ]; then
    echo "remote-container-bootstrap: provisioned (configure skipped — --no-configure)"
    exit 0
fi

cmake --preset posix-core-check "-DFETCHCONTENT_SOURCE_DIR_CURL=$ROOT/.fetchcontent-src/curl-manual" \
    "-DFETCHCONTENT_SOURCE_DIR_JSON=$ROOT/.fetchcontent-src/json-manual" || {
    echo "remote-container-bootstrap: posix-core-check configure failed" >&2; exit 1; }
echo "remote-container-bootstrap: done — build with: cmake --build --preset posix-core-check"
