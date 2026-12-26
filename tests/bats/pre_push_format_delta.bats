#!/usr/bin/env bats
# tests/bats/pre_push_format_delta.bats — the pre-push local CI delta-gate's
# clang-format step (step 3) must be DELTA-aware: pre-existing format drift in
# a touched file must not block a clean unrelated change, while a badly
# formatted NEW hunk still refuses (tooling
# 2026-07-05-pre-push-clang-format-whole-file-not-delta).
#
# Drives the real hook against a throwaway fixture repo whose base commit
# carries deliberate drift. Skips when clang-format / git-clang-format are
# absent (the hook fails open / falls back whole-file in that case).

# Empty until set: teardown deletes it, also when setup skips or fails.
FIX=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    HOOK="$REPO_ROOT/scripts/git-hooks/pre-push"
    FIX="$(mktemp -d)"
    cd "$FIX" || return 1
    git init -q -b develop
    git config user.email test@example.com
    git config user.name test
    printf 'BasedOnStyle: LLVM\n' > .clang-format
    mkdir -p Source/Core/src
    # Pre-existing drift the delta gate must grandfather.
    printf 'int  main( ){return   0;}\n' > Source/Core/src/foo.cpp
    git add -A && git commit -qm base
    git update-ref refs/remotes/origin/develop HEAD
    git checkout -qb feature
}

teardown() {
    cd / && rm -rf "$FIX"
}

require_tools() {
    command -v clang-format >/dev/null 2>&1 || skip "clang-format not on PATH"
    command -v git-clang-format >/dev/null 2>&1 || skip "git-clang-format not on PATH"
}

# Neutralise the sibling stages this suite is not testing (stage-neutraliser
# discipline, test/2026-06-24); empty stdin keeps stage A inert.
run_hook() {
    SMATCHET_ALLOW_UNLOCKED_PUSH=1 SMATCHET_ALLOW_MERGED_PR_PUSH=1 \
        SMATCHET_SKIP_REVIEW_MARKER=1 \
        bash "$HOOK" </dev/null
}

@test "clean new hunk in a file with pre-existing drift passes (delta, not whole-file)" {
    require_tools
    printf 'int  main( ){return   0;}\nint add(int a, int b) { return a + b; }\n' \
        > Source/Core/src/foo.cpp
    git add -A && git commit -qm clean-delta
    run run_hook
    [ "$status" -eq 0 ]
    [[ "$output" != *"clang-format reflow"* ]]
}

@test "badly formatted new hunk still refuses with the reflow line" {
    require_tools
    printf 'int  main( ){return   0;}\nint sub(int a,int b){return a-b ;}\n' \
        > Source/Core/src/foo.cpp
    git add -A && git commit -qm bad-delta
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"clang-format reflow"* ]]
}

# stub_tool <name> <exit code> — a stand-in under .git/ (never committed) that
# only exits.
stub_tool() {
    mkdir -p .git/stub
    printf '#!/usr/bin/env bash\nexit %s\n' "$2" > ".git/stub/$1"
    chmod +x ".git/stub/$1"
}

# The fallback only applies to a launcher that asks `env` for python3.
require_env_python3_launcher() {
    head -n 1 -- "$(command -v git-clang-format)" | grep -q 'env.*python3' \
        || skip "git-clang-format does not launch through env python3"
}

commit_bad_hunk() {
    printf 'int  main( ){return   0;}\nint sub(int a,int b){return a-b ;}\n' \
        > Source/Core/src/foo.cpp
    git add -A && git commit -qm bad-delta
}

@test "a python3 that cannot run does not turn the format gate into a silent pass" {
    # Windows ships a Microsoft Store `python3` alias that exits 49, which
    # git-clang-format's `env python3` launcher resolves to.
    require_tools
    require_env_python3_launcher
    python -c '' >/dev/null 2>&1 || py -c '' >/dev/null 2>&1 || skip "no python / py to fall back to"
    stub_tool python3 49
    commit_bad_hunk
    PATH="$PWD/.git/stub:$PATH" run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"clang-format reflow"* ]]
    [[ "$output" != *"whole-file"* ]]
}

@test "with no runnable python at all, the whole-file check still refuses" {
    require_tools
    require_env_python3_launcher
    stub_tool python3 49
    stub_tool python 49
    stub_tool py 49
    commit_bad_hunk
    PATH="$PWD/.git/stub:$PATH" run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"clang-format reflow [whole-file"* ]]
}

@test "a git-clang-format that fails to run is reported, not silent (fail-open)" {
    require_tools
    stub_tool git-clang-format 2
    commit_bad_hunk
    PATH="$PWD/.git/stub:$PATH" run run_hook
    [ "$status" -eq 0 ]
    [[ "$output" == *"clang-format check did not run (git clang-format exit 2)"* ]]
}
