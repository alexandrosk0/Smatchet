#!/usr/bin/env bash
# test-updater-seam.sh — the in-app updater's test seam stays out of reach of the shipped application.
#
# Source/Core/src/AppUpdateInternal.h declares the updater's steps with parameters (the listing
# address, a lower size cap, the launch step) so tests can run them against stand-ins. A product
# file that included it could fetch from another address or start a file another way. This check
# holds that only the updater's own source file does (release gate R8):
#
#   1. the header exists and sits beside the source, not under an include directory;
#   2. under Source/, only AttachmentAppUpdateService.cpp includes it;
#   3. under Source/, the functions it declares are named in that file and the header only.
#
# Bucket A (CLI). Auto-enrolled by scripts/dev/test-all.sh via the test-*.sh glob.
#
# Usage: test-updater-seam.sh [--root <tree>]   (--root is for this script's own self-check)
# Exit:  0 the seam is closed · 1 it is not · 2 usage
set -uo pipefail

check_tree() {
    local root="$1" failed=0 hits
    local header="Source/Core/src/AppUpdateInternal.h" owner="Source/Core/src/AttachmentAppUpdateService.cpp"
    if [ ! -f "$root/$header" ] || [ ! -f "$root/$owner" ]; then
        echo "updater-seam: $header or $owner is missing under $root" >&2
        return 1
    fi
    if [ -n "$(find "$root/Source" -path '*/include/*' -name 'AppUpdateInternal.h')" ]; then
        echo "updater-seam: AppUpdateInternal.h is under an include directory; it must stay beside its source file" >&2
        failed=1
    fi
    hits="$(grep -rlE '#[[:space:]]*include[[:space:]]*["<][^">]*AppUpdateInternal\.h[">]' "$root/Source" \
        | sed "s|^$root/||" | grep -vxF "$owner" || true)"
    if [ -n "$hits" ]; then
        echo "updater-seam: only $owner may include AppUpdateInternal.h; also included by:" >&2
        printf '%s\n' "$hits" | sed 's/^/  /' >&2
        failed=1
    fi
    hits="$(grep -rlE 'CheckForAppUpdateAt|SelectUpdateFromReleaseListing|InstallerLauncher|app_update::internal|\b(DownloadInstallerFile|VerifyAndLaunchInstaller)\b' "$root/Source" \
        | sed "s|^$root/||" | grep -vxF "$owner" | grep -vxF "$header" || true)"
    if [ -n "$hits" ]; then
        echo "updater-seam: the updater's internal steps are named outside $owner:" >&2
        printf '%s\n' "$hits" | sed 's/^/  /' >&2
        failed=1
    fi
    return "$failed"
}

REPO_ROOT="$(git rev-parse --show-toplevel)" || exit 2
if [ "${1:-}" = "--root" ]; then
    [ -n "${2:-}" ] || { echo "usage: test-updater-seam.sh [--root <tree>]" >&2; exit 2; }
    check_tree "$2"
    exit $?
fi
[ "$#" -eq 0 ] || { echo "usage: test-updater-seam.sh [--root <tree>]" >&2; exit 2; }

passed=0 failed=0
ok() { passed=$((passed + 1)); echo "ok - $1"; }
bad() { failed=$((failed + 1)); echo "not ok - $1"; }

if check_tree "$REPO_ROOT"; then ok "the tree as committed keeps the seam closed"; else bad "the tree as committed keeps the seam closed"; fi

# Self-check: each way of opening the seam must be reported, or a green run above means nothing.
scratch="$(mktemp -d)" || exit 2
trap 'rm -rf "$scratch"' EXIT
fresh() {
    rm -rf "$scratch/tree"
    mkdir -p "$scratch/tree/Source/Core/src/Ui" "$scratch/tree/Source/Core/include"
    cp "$REPO_ROOT/Source/Core/src/AppUpdateInternal.h" "$REPO_ROOT/Source/Core/src/AttachmentAppUpdateService.cpp" \
        "$scratch/tree/Source/Core/src/"
}
expect_open() {
    if check_tree "$scratch/tree" 2>/dev/null; then bad "$1 is reported"; else ok "$1 is reported"; fi
}
fresh
if check_tree "$scratch/tree"; then ok "a copy of the two files alone is closed"; else bad "a copy of the two files alone is closed"; fi
fresh; printf '#include "../AppUpdateInternal.h"\n' > "$scratch/tree/Source/Core/src/Ui/Other.cpp"
expect_open "a second product file that includes the header"
fresh; printf '#  include <AppUpdateInternal.h>\n' > "$scratch/tree/Source/Core/src/Ui/Other.cpp"
expect_open "an include in another spelling"
fresh; cp "$scratch/tree/Source/Core/src/AppUpdateInternal.h" "$scratch/tree/Source/Core/include/"
expect_open "the header moved to an include directory"
fresh; printf 'AppUpdateInfo CheckForAppUpdateAt(const std::string&, const std::string&, const std::string&, bool);\n' \
    > "$scratch/tree/Source/Core/src/Ui/Other.cpp"
expect_open "a product file that declares an internal step itself"
fresh; printf 'namespace x { VoidResult VerifyAndLaunchInstaller(const std::wstring&); }\n' \
    > "$scratch/tree/Source/Core/src/Ui/Other.cpp"
expect_open "a product file that declares the launch step itself"
fresh; rm "$scratch/tree/Source/Core/src/AppUpdateInternal.h"
expect_open "a missing header"

echo "Passed: ${passed}  Failed: ${failed}"
[ "$failed" -eq 0 ] && [ "$passed" -gt 0 ]
