#!/usr/bin/env bats
# tests/bats/pre_push_planlock_paths.bats — the pre-push plan-lock probe
# (stage C, Layer B of plan-lock enforcement) must match a changed path byte for
# byte. Read from plain `git diff --name-only`, a name holding a non-ASCII byte
# came out C-quoted ("docs/\303\251.md") and matched no lock, so the push went
# through; a name holding a newline split into two lines. Layer C (the CI gate)
# was fixed the same way in agent-layer PR #40. It must also see both names of a
# move: rename detection lists only the new one, hiding a move out of a lock.
#
# Drives the real hook against a throwaway fixture repo with a synthetic lock
# table (LTC_ROWS_OVERRIDE) held by another branch.

# Empty until set: teardown deletes it, also when setup skips.
FIX=""

setup() {
    # A hook or linked worktree exports these; left set, every `git -C "$FIX"`
    # below would act on the caller's repository instead of the fixture.
    unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    HOOK="$REPO_ROOT/scripts/git-hooks/pre-push"
    LAYER_CORE="$REPO_ROOT/agent-layer/agents/scripts/core"
    [ -f "$LAYER_CORE/lock-table-cache.sh" ] || skip "agent-layer/ not checked out"
    FIX="$(mktemp -d)"
    git -C "$FIX" init -q -b develop
    git -C "$FIX" config user.email test@example.com
    git -C "$FIX" config user.name test
    # quotePath on (git's default): the hook must not depend on the reader's config.
    git -C "$FIX" config core.quotePath true
    # No agent-layer/ in the fixture, so the hook reads the lock lib from here.
    mkdir -p "$FIX/agents/scripts/core"
    for x in lock-table-cache.sh _lock-json.py session-registry-lib.sh locks-show.sh; do
        cp "$LAYER_CORE/$x" "$FIX/agents/scripts/core/$x"
    done
    ( cd "$FIX" && echo base > base.txt && git add -A && git commit -qm base )
    git -C "$FIX" update-ref refs/remotes/origin/develop HEAD
    git -C "$FIX" checkout -qb feature
    ROWS="$FIX/rows"
    STUB="$FIX/stub"; mkdir -p "$STUB"
    printf '#!/usr/bin/env bash\nexit 0\n' > "$STUB/gh"; chmod +x "$STUB/gh"
}

teardown() {
    cd / && rm -rf "$FIX"
}

# lock <slug> <path> — a fresh lock held by another branch.
lock() {
    printf 'feat/other\t%s\t%s\t%s\n' "$(date -u +%s)" "$1" "$2" >> "$ROWS"
}

# commit_file <path> — add and commit one changed file on the feature branch.
commit_file() {
    ( cd "$FIX" && mkdir -p "$(dirname -- "$1")" && echo y > "$1" && git add -A && git commit -qm change )
}

# Only stage C is under test: the sibling stages are neutralised, and empty
# stdin keeps stage A inert.
run_hook() {
    ( cd "$FIX" && env SMATCHET_ALLOW_MERGED_PR_PUSH=1 SMATCHET_SKIP_REVIEW_MARKER=1 \
        SMATCHET_SKIP_PRESHIP_GATE=1 SMATCHET_ALLOW_UNLOCKED_PUSH=0 \
        LTC_ROWS_OVERRIDE="$ROWS" PATH="$STUB:$PATH" "$@" bash "$HOOK" origin url </dev/null )
}

@test "a non-ASCII path under another branch's lock refuses the push" {
    lock accent-lock $'docs/\303\251.md'
    commit_file $'docs/\303\251.md'
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"plan-lock collision"* ]]
    [[ "$output" == *"accent-lock"* ]]
}

@test "a path holding a space under another branch's lock refuses the push" {
    lock space-lock "docs/with space.md"
    commit_file "docs/with space.md"
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"space-lock"* ]]
}

@test "a path holding a newline under another branch's lock refuses the push" {
    lock nl-lock "docs/nl/"
    commit_file $'docs/nl/a\nb.md'
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"nl-lock"* ]]
}

@test "an unlocked non-ASCII path still pushes (no false refusal)" {
    lock other-lock "src/"
    commit_file $'docs/\303\251.md'
    run run_hook
    [ "$status" -eq 0 ]
    [[ "$output" != *"plan-lock collision"* ]]
}

@test "fail-open: an unresolvable origin/develop allows the push (the probe is advisory)" {
    lock accent-lock $'docs/\303\251.md'
    commit_file $'docs/\303\251.md'
    git -C "$FIX" update-ref -d refs/remotes/origin/develop
    run run_hook
    [ "$status" -eq 0 ]
    [[ "$output" != *"plan-lock collision"* ]]
}

# rename_out <from> <to> — <from> exists on origin/develop; the feature branch
# moves it, unchanged, so git's rename detection pairs the two names.
rename_out() {
    git -C "$FIX" checkout -q develop
    commit_file "$1"
    git -C "$FIX" update-ref refs/remotes/origin/develop HEAD
    git -C "$FIX" checkout -q -B feature
    # Renames on (git's default): the hook must not depend on the reader's config.
    git -C "$FIX" config diff.renames true
    ( cd "$FIX" && mkdir -p "$(dirname -- "$2")" && git mv -- "$1" "$2" && git commit -qm move )
}

@test "a file moved OUT of another branch's locked path refuses the push, naming the old path" {
    lock src-lock "docs/locked/"
    rename_out docs/locked/a.md docs/free/a.md
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"plan-lock collision"* ]]
    [[ "$output" == *"docs/locked/a.md"* ]]
    [[ "$output" == *"src-lock"* ]]
}

@test "a file moved INTO another branch's locked path refuses the push" {
    lock dst-lock "docs/locked/"
    rename_out docs/free/a.md docs/locked/a.md
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"dst-lock"* ]]
}

@test "a move between two unlocked paths still pushes (no false refusal)" {
    lock other-lock "docs/locked/"
    rename_out docs/free/a.md docs/also-free/a.md
    run run_hook
    [ "$status" -eq 0 ]
    [[ "$output" != *"plan-lock collision"* ]]
}
