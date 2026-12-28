#!/bin/bash
# update-contract-snapshots.sh — rewrite the frozen contract snapshots under tests/contracts/.
#
# WHY THIS EXISTS
#   The contract snapshot tests (release gate R6) compare a surface built from the running code with a
#   checked-in file, and never write that file in a normal run. This script is the one place that does:
#   it runs the same tests with SMATCHET_UPDATE_CONTRACT_SNAPSHOTS=1. Review the diff it prints before
#   committing — the rule is tests/contracts/README.md.
#
# USAGE
#   bash scripts/dev/update-contract-snapshots.sh              # every surface
#   bash scripts/dev/update-contract-snapshots.sh --only lua   # or: --only commands, --only=lua
#   bash scripts/dev/update-contract-snapshots.sh --only app   # the *-app.snap files, from the full application
#
#   The two test binaries must be built first, from this tree (tests/contracts/README.md § Regenerating).
#   Their paths come from SMATCHET_COMMANDS_TESTS_BIN / SMATCHET_LUA_TESTS_BIN, else the first build
#   directory below that holds one. The *-app.snap files need the UI-test build of the application
#   (SMATCHET_EXE, as for every scripts/dev/test-ui-*.sh), so "every surface" leaves them out; they hold only
#   what the application adds to the other files, so regenerate those first when both change.
#
# EXIT
#   0 — the selected surfaces were regenerated and their tests pass.
#   1 — a snapshot test failed while regenerating, or a binary wrote fewer files than it owns (stale build).
#   2 — bad usage, CI is set, or a selected test binary is not built.
#   3 — regenerated, but a snapshot staged earlier now differs from its regenerated file: a plain commit
#       would take the staged one. Stage the regenerated file (git add tests/contracts) and review it.

set -euo pipefail

usage() {
    sed -n '2,26p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

only="all"
while [ "$#" -gt 0 ]; do
    case "$1" in
        --only)
            [ "$#" -ge 2 ] || { echo "update-contract-snapshots: --only needs commands, lua or app" >&2; exit 2; }
            only="$2"
            shift 2
            ;;
        --only=*)
            only="${1#--only=}"
            shift
            ;;
        -h | --help)
            usage
            exit 0
            ;;
        *)
            echo "update-contract-snapshots: unknown argument '$1'" >&2
            exit 2
            ;;
    esac
done
case "$only" in
    all | commands | lua | app) ;;
    *)
        echo "update-contract-snapshots: --only takes commands, lua or app, not '$only'" >&2
        exit 2
        ;;
esac

if [ -n "${CI:-}" ]; then
    echo "update-contract-snapshots: CI is set; snapshots are regenerated on a developer machine and reviewed." >&2
    exit 2
fi

# A path given through the environment is relative to where the script was called from.
absolute_path() {
    case "$1" in
        "" | /* | [A-Za-z]:[\\/]*) printf '%s\n' "$1" ;;
        *) printf '%s/%s\n' "$PWD" "$1" ;;
    esac
}
commands_bin="$(absolute_path "${SMATCHET_COMMANDS_TESTS_BIN:-}")"
lua_bin="$(absolute_path "${SMATCHET_LUA_TESTS_BIN:-}")"
app_bin="$(absolute_path "${SMATCHET_EXE:-}")"

repo_root="$(git -C "$(dirname "${BASH_SOURCE[0]}")" rev-parse --show-toplevel)" || {
    echo "update-contract-snapshots: cannot resolve the repository root" >&2
    exit 2
}
cd "$repo_root"

# Prints the first existing file among its arguments.
first_existing() {
    local candidate
    for candidate in "$@"; do
        if [ -f "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done
    return 1
}

if [ -z "$commands_bin" ]; then
    commands_bin="$(first_existing build/posix-core-check/tests/SmatchetCommandsTests || true)"
fi
if [ -z "$lua_bin" ]; then
    lua_bin="$(first_existing \
        build/posix-lua-tests/tests/Lua/SmatchetLuaTests \
        build/ninja-test-msvc/tests/Lua/SmatchetLuaTests.exe \
        build/ninja-test-clang/tests/Lua/SmatchetLuaTests.exe || true)"
fi

want_commands=0
want_lua=0
if [ "$only" = "all" ] || [ "$only" = "commands" ]; then want_commands=1; fi
if [ "$only" = "all" ] || [ "$only" = "lua" ]; then want_lua=1; fi

# Both binaries are checked before either writes, so a missing one never leaves half the files regenerated.
require_built() {
    local label="$1" binary="$2"
    if [ -z "$binary" ] || [ ! -f "$binary" ]; then
        echo "update-contract-snapshots: the $label test binary is not built (see tests/contracts/README.md § Regenerating)." >&2
        exit 2
    fi
    if [ ! -x "$binary" ]; then
        echo "update-contract-snapshots: the $label test binary is not executable: $binary" >&2
        exit 2
    fi
}
if [ "$want_commands" = 1 ]; then require_built "commands" "$commands_bin"; fi
if [ "$want_lua" = 1 ]; then require_built "Lua" "$lua_bin"; fi
if [ "$only" = "app" ]; then
    app_bin="${app_bin:-build/ninja-ui-test-msvc/Smatchet.exe}"
    require_built "application (SMATCHET_EXE)" "$app_bin"
fi

# Runs one test binary's contract snapshot cases with the update switch on, and requires it to have written
# `expected` files: a binary built before a snapshot test existed would otherwise pass having written nothing.
# The binary is not rebuilt here; a stale one writes the surface of the code it was built from.
regenerate() {
    local label="$1" binary="$2" expected="$3" output wrote
    echo "== $label: $binary"
    if ! output="$(SMATCHET_UPDATE_CONTRACT_SNAPSHOTS=1 "$binary" -tc="contract snapshot*" 2>&1)"; then
        printf '%s\n' "$output"
        echo "update-contract-snapshots: the $label snapshot tests failed; nothing above is safe to commit." >&2
        exit 1
    fi
    printf '%s\n' "$output" | grep -E "contract surface '[^']+': wrote " || true
    wrote="$(printf '%s\n' "$output" | grep -cE "contract surface '[^']+': wrote " || true)"
    if [ "$wrote" != "$expected" ]; then
        echo "update-contract-snapshots: $label wrote $wrote snapshot(s), expected $expected. Rebuild the binary from this tree." >&2
        exit 1
    fi
}

if [ "$want_commands" = 1 ]; then
    regenerate "commands / MCP / config / tracker requests" "$commands_bin" 7
fi
if [ "$want_lua" = 1 ]; then
    regenerate "Lua API" "$lua_bin" 2
fi
if [ "$only" = "app" ]; then
    echo "== full application: scripts/dev/test-ui-contract-app-profile.sh"
    if ! output="$(SMATCHET_EXE="$app_bin" SMATCHET_UPDATE_CONTRACT_SNAPSHOTS=1 bash scripts/dev/test-ui-contract-app-profile.sh 2>&1)"; then
        printf '%s\n' "$output"
        echo "update-contract-snapshots: the application's snapshot tests failed; nothing above is safe to commit." >&2
        exit 1
    fi
    wrote="$(printf '%s\n' "$output" | grep -cE "contract surface '[^']+': wrote " || true)"
    if [ "$wrote" != 3 ]; then
        printf '%s\n' "$output"
        echo "update-contract-snapshots: the application wrote $wrote snapshot(s), expected 3. Rebuild it from this tree." >&2
        exit 1
    fi
fi

echo
echo "== changed snapshots (review every line; tests/contracts/README.md)"
git status --short -- tests/contracts
# Against HEAD, not the index: a snapshot that is already staged must still show its lines.
git --no-pager diff HEAD -- tests/contracts
# A snapshot git does not track is not shown in full above: a new one is absent, and one whose removal is
# staged shows only as a deletion. Print each as added, so the regenerated lines are there to read.
untracked="$(git ls-files --others --exclude-standard -- tests/contracts)"
while IFS= read -r f; do
    [ -n "$f" ] || continue
    git --no-pager diff --no-index -- /dev/null "$f" || true
done <<<"$untracked"

# A snapshot staged before this run (an edit or a removal) and regenerated differently: the output above shows
# the regenerated file, a plain commit would take the staged state. Name the files and stop, so the reviewed
# baseline is the committed one.
stale_staged=""
while IFS= read -r f; do
    [ -n "$f" ] || continue
    git diff --cached --quiet -- "$f" || stale_staged="${stale_staged}  ${f}"$'\n'
done < <(
    git diff --name-only -- tests/contracts
    printf '%s\n' "$untracked"
)
if [ -n "$stale_staged" ]; then
    echo >&2
    echo "update-contract-snapshots: staged snapshot state differs from the regenerated file(s):" >&2
    printf '%s' "$stale_staged" >&2
    echo "A commit now would take the staged state. Run: git add tests/contracts — then review git diff --cached." >&2
    exit 3
fi
