#!/usr/bin/env bats
# layer_answers.bats — `worktree.sh rm` refuses to delete a worktree that holds the only copy
# of a merge-snapshot row, and pre-ship refuses an ack for a review that skipped its criteria. Both
# read an answer the agent-layer gives, so a stub layer stands in here for each answer, and for a
# pin too old to know the question.

# Empty until set: teardown deletes it, also when setup skips or fails.
D=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    D="$(mktemp -d)"
    HOST="$D/host"
    git init -q -b develop "$HOST"
    git -C "$HOST" config user.email t@local
    git -C "$HOST" config user.name t
    mkdir -p "$HOST/scripts/dev"
    cp "$REPO_ROOT/scripts/dev/worktree.sh" "$HOST/scripts/dev/"
    git -C "$HOST" add -A
    git -C "$HOST" commit -qm seed
    git -C "$HOST" worktree add -q -b feat/x "$D/wt"
    CORE="$HOST/agents/scripts/core"
    unset SMATCHET_DROP_STRANDED_ROWS
}
teardown() { rm -rf "$D"; }

# stub_layer <exit-code> — a merge-snapshot-holes.sh whose --stranded mode answers <exit-code>.
stub_layer() {
    mkdir -p "$CORE"
    printf '%s\n' '#!/usr/bin/env bash' 'case "$1" in' '    --stranded) echo "PR #2 row in $2" ;;' 'esac' \
        "exit $1" > "$CORE/merge-snapshot-holes.sh"
}

rm_wt() { run bash "$HOST/scripts/dev/worktree.sh" rm "$D/wt" "$@"; }

@test "rm refuses a worktree with a stranded row, --force included, until told to drop it" {
    stub_layer 3
    rm_wt
    [ "$status" -ne 0 ]
    [[ "$output" == *"PR #2 row in $D/wt"*"only copy"* ]]
    rm_wt --force
    [ "$status" -ne 0 ]
    [ -d "$D/wt" ]
    SMATCHET_DROP_STRANDED_ROWS=1 rm_wt --force
    [ "$status" -eq 0 ]
    [ ! -d "$D/wt" ]
}

@test "rm goes ahead when nothing is stranded" {
    stub_layer 0
    rm_wt
    [ "$status" -eq 0 ]
    [ ! -d "$D/wt" ]
}

@test "rm refuses when the check could not tell, --force included" {
    stub_layer 4
    rm_wt --force
    [ "$status" -ne 0 ]
    [[ "$output" == *"could not tell"* ]]
    [ -d "$D/wt" ]
    SMATCHET_DROP_STRANDED_ROWS=1 rm_wt
    [ "$status" -eq 0 ]
}

@test "the mounted layer's real check: a half-written row stops rm --force, a clean worktree goes" {
    real="$REPO_ROOT/agent-layer/agents/scripts/core/merge-snapshot-holes.sh"
    grep -q -- '--stranded)' "$real" 2>/dev/null || skip "the pinned layer has no --stranded yet"
    mkdir -p "$CORE"
    cp "$real" "$CORE/"
    ledger=docs/self-improvement/merge-snapshots.jsonl
    mkdir -p "$HOST/docs/self-improvement"
    echo '{"pr":1,"mergeCommit":"aaa1"}' > "$HOST/$ledger"
    git -C "$HOST" add -A
    git -C "$HOST" commit -qm ledger
    git -C "$HOST" update-ref refs/remotes/origin/develop HEAD
    git -C "$D/wt" merge -q --ff-only develop
    echo '{"pr":2,"mer' >> "$D/wt/$ledger"
    rm_wt --force
    [ "$status" -ne 0 ]
    git -C "$D/wt" checkout -q -- "$ledger"
    rm_wt
    [ "$status" -eq 0 ]
}

@test "rm is unchanged on a layer pin without the check" {
    mkdir -p "$CORE"
    printf '#!/usr/bin/env bash\nexit 3\n' > "$CORE/merge-snapshot-holes.sh"
    rm_wt
    [ "$status" -eq 0 ]
    [ ! -d "$D/wt" ]
}

@test "pre-ship --review-fingerprint warns when it covers nothing" {
    cd "$REPO_ROOT"
    run bash scripts/dev/pre-ship.sh --review-fingerprint HEAD
    [ "$status" -eq 0 ]
    if [ -z "$(git status --porcelain -- Source tests scripts agent-layer)" ]; then
        [[ "$output" == *"attests to nothing"* ]]
    fi
}

# criteria <reader-body or empty> — run pre-ship's own check against a stubbed layer reader.
criteria() {
    run bash -c '
        eval "$(sed -n "/^preship_require_full_criteria() {/,/^}/p" "$1")"
        if [ -n "$2" ]; then eval "ra_findings_criteria_skipped() { $2; }"; fi
        preship_require_full_criteria' _ "$REPO_ROOT/scripts/dev/pre-ship.sh" "$1"
}

@test "pre-ship refuses a review that skipped criteria and passes a full one" {
    criteria 'echo "leaf AGENTS.md"'
    [ "$status" -eq 1 ]
    [[ "$output" == *"skipped criteria"*"- leaf AGENTS.md"* ]]
    criteria ':'
    [ "$status" -eq 0 ]
    [ -z "$output" ]
}

@test "pre-ship warns on an artifact without the list, and is silent on an older layer pin" {
    criteria 'return 1'
    [ "$status" -eq 0 ]
    [[ "$output" == *WARN* ]]
    criteria ''
    [ "$status" -eq 0 ]
    [ -z "$output" ]
    # The check is wired into the gate, not just defined.
    [ "$(grep -c 'preship_require_full_criteria' "$REPO_ROOT/scripts/dev/pre-ship.sh")" -ge 3 ]
}
