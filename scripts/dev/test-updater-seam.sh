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
#   3. under Source/, the functions it declares are named in that file and the header only;
#   4. no build file but the test program's, and no source, sets the switch that compiles the
#      supplied-verdict step (the header also refuses to compile with it outside the test program);
#   5. the updater's files read no environment variable, and the application's judge is the one that
#      JudgeInstallerBySignature gives.
#
# Bucket A (CLI). Auto-enrolled by scripts/dev/test-all.sh via the test-*.sh glob.
#
# Usage: test-updater-seam.sh [--root <tree>]   (--root is for this script's own self-check)
# Exit:  0 the seam is closed · 1 it is not · 2 usage
set -uo pipefail

check_tree() {
    local root="$1" failed=0 hits
    local header="Source/Core/src/AppUpdateInternal.h" owner="Source/Core/src/AttachmentAppUpdateService.cpp"
    local public_header="Source/Core/include/AttachmentAppUpdateService.h"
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
    hits="$(grep -rlE 'CheckForAppUpdateAt|SelectUpdateFromReleaseListing|InstallerLauncher|InstallerJudge|LaunchInstallerJudgedBy|app_update::internal|\b(DownloadInstallerFile|VerifyAndLaunchInstaller)\b' "$root/Source" \
        | sed "s|^$root/||" | grep -vxF "$owner" | grep -vxF "$header" || true)"
    if [ -n "$hits" ]; then
        echo "updater-seam: the updater's internal steps are named outside $owner:" >&2
        printf '%s\n' "$hits" | sed 's/^/  /' >&2
        failed=1
    fi
    # Only the project's own build files and sources: a nested worktree or a build folder is another tree.
    hits="$(cd "$root" && {
        find . -maxdepth 1 -type f \( -name CMakeLists.txt -o -name 'CMakePresets*.json' \)
        for dir in cmake Source tests; do
            [ -d "$dir" ] && find "$dir" -type f \( -name CMakeLists.txt -o -name '*.cmake' -o -name '*.Build.cs' \
                -o -name '*.Target.cs' \)
        done
    } | while IFS= read -r file; do
        # Comments do not count; the one permitted line sets the switch on the test program alone.
        named="$(grep -F 'SMATCHET_UPDATER_TEST_SEAM' "$file" | grep -vE '^[[:space:]]*(#|//)' \
            | grep -vxF 'target_compile_definitions(SmatchetTests PRIVATE SMATCHET_UPDATER_TEST_SEAM=1)')"
        [ -z "$named" ] || printf '%s\n' "${file#./}"
    done
    grep -rlE '#[[:space:]]*define[[:space:]]+SMATCHET_UPDATER_TEST_SEAM' Source || true)"
    if [ -n "$hits" ]; then
        echo "updater-seam: SMATCHET_UPDATER_TEST_SEAM may be set on SmatchetTests in tests/CMakeLists.txt only; also set in:" >&2
        printf '%s\n' "$hits" | sed 's/^/  /' >&2
        failed=1
    fi
    hits="$(grep -nE 'getenv|ReadVar|EnvUtil|GetEnvironmentVariable' "$root/$owner" "$root/$header" \
        "$root/$public_header" 2>/dev/null | sed "s|^$root/||" || true)"
    if [ -n "$hits" ]; then
        echo "updater-seam: the updater reads the environment; no variable may reach its checks:" >&2
        printf '%s\n' "$hits" | sed 's/^/  /' >&2
        failed=1
    fi
    if ! grep -qF 'VerifyAndLaunchInstallerImpl(localPath, filenameForLog, cancelled, launch, JudgeInstallerBySignature)' "$root/$owner"; then
        echo "updater-seam: VerifyAndLaunchInstaller does not judge with JudgeInstallerBySignature" >&2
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
fresh; printf 'namespace x { VoidResult LaunchInstallerJudgedBy(const std::wstring&); }\n' \
    > "$scratch/tree/Source/Core/src/Ui/Other.cpp"
expect_open "a product file that declares the supplied-verdict step itself"
fresh; printf 'target_compile_definitions(App PRIVATE SMATCHET_UPDATER_TEST_SEAM=1)\n' > "$scratch/tree/CMakeLists.txt"
expect_open "a product target that compiles the supplied-verdict step"
fresh; mkdir -p "$scratch/tree/tests"
printf 'target_compile_definitions(SmatchetStandalone PRIVATE SMATCHET_UPDATER_TEST_SEAM=1)\n' > "$scratch/tree/tests/CMakeLists.txt"
expect_open "the test build file that compiles the step into another target"
fresh; mkdir -p "$scratch/tree/tests" "$scratch/tree/.claude/worktrees/other"
printf 'target_compile_definitions(SmatchetTests PRIVATE SMATCHET_UPDATER_TEST_SEAM=1)\n' > "$scratch/tree/tests/CMakeLists.txt"
printf 'target_compile_definitions(App PRIVATE SMATCHET_UPDATER_TEST_SEAM=1)\n' > "$scratch/tree/.claude/worktrees/other/CMakeLists.txt"
if check_tree "$scratch/tree"; then ok "the permitted line and a nested worktree are no finding"; else bad "the permitted line and a nested worktree are no finding"; fi
fresh; printf '#define SMATCHET_UPDATER_TEST_SEAM 1\n' > "$scratch/tree/Source/Core/src/Ui/Other.cpp"
expect_open "a product file that switches the supplied-verdict step on"
fresh; printf 'bool Skip() { return !smatchet::env::ReadVar("SMATCHET_X").empty(); }\n' \
    >> "$scratch/tree/Source/Core/src/AttachmentAppUpdateService.cpp"
expect_open "an updater that reads an environment variable"
fresh; sed -i 's/launch, JudgeInstallerBySignature)/launch, AcceptAll)/' "$scratch/tree/Source/Core/src/AttachmentAppUpdateService.cpp"
expect_open "an updater that judges with something else"
fresh; rm "$scratch/tree/Source/Core/src/AppUpdateInternal.h"
expect_open "a missing header"

echo "Passed: ${passed}  Failed: ${failed}"
[ "$failed" -eq 0 ] && [ "$passed" -gt 0 ]
