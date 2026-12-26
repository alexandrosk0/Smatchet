#!/usr/bin/env bats
# tests/bats/pre_push_planlock_refs.bats — the pre-push plan-lock probe
# (stage C, Layer B of plan-lock enforcement) never refuses a push made of ref
# deletes only. A delete carries no commits, so it cannot race another branch's
# files, and judging it refused the owner's own lock-release.sh (Smatchet PR
# #2781). Every other update is still judged.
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
    # No agent-layer/ in the fixture, so the hook reads the lock lib from here.
    mkdir -p "$FIX/agents/scripts/core"
    for x in lock-table-cache.sh _lock-json.py session-registry-lib.sh locks-show.sh; do
        cp "$LAYER_CORE/$x" "$FIX/agents/scripts/core/$x"
    done
    ( cd "$FIX" && echo base > base.txt && git add -A && git commit -qm base )
    git -C "$FIX" update-ref refs/remotes/origin/develop HEAD
    git -C "$FIX" checkout -qb feature
    ( cd "$FIX" && echo y > shared.txt && git add -A && git commit -qm change )
    ROWS="$FIX/rows"
    printf 'feat/other\t%s\totherslug\tshared.txt\n' "$(date -u +%s)" > "$ROWS"
    STUB="$FIX/stub"; mkdir -p "$STUB"
    printf '#!/usr/bin/env bash\nexit 0\n' > "$STUB/gh"; chmod +x "$STUB/gh"
    SHA="1111111111111111111111111111111111111111"
    ZERO="0000000000000000000000000000000000000000"
}

teardown() {
    cd / && rm -rf "$FIX"
}

# push <refline>... — only stage C is under test: the other stages are
# neutralised.
push() {
    printf '%s\n' "$@" | ( cd "$FIX" && env SMATCHET_ALLOW_MERGED_PR_PUSH=1 \
        SMATCHET_SKIP_REVIEW_MARKER=1 SMATCHET_SKIP_PRESHIP_GATE=1 \
        SMATCHET_ALLOW_UNLOCKED_PUSH=0 LTC_ROWS_OVERRIDE="$ROWS" \
        PATH="$STUB:$PATH" bash "$HOOK" origin url )
}

@test "a branch push that collides with another branch's lock is refused" {
    run push "refs/heads/feature $SHA refs/heads/feature $SHA"
    [ "$status" -eq 1 ]
    [[ "$output" == *"plan-lock collision"* ]]
}

@test "releasing a lock (a refs/locks/* delete) is never refused" {
    run push "(delete) $ZERO refs/locks/mine $SHA"
    [ "$status" -eq 0 ]
    [[ "$output" != *"plan-lock collision"* ]]
}

@test "a branch delete is not refused" {
    run push "(delete) $ZERO refs/heads/old $SHA"
    [ "$status" -eq 0 ]
    [[ "$output" != *"plan-lock collision"* ]]
}

# A colliding branch must not get to rewrite a lock: lock-claim-update.sh on the
# other branch's slug would hand it that lock.
@test "a lock write (refs/locks/*) from a colliding branch is still refused" {
    run push "$SHA $SHA refs/locks/otherslug $SHA"
    [ "$status" -eq 1 ]
    [[ "$output" == *"plan-lock collision"* ]]
}

@test "a delete pushed together with a colliding branch update is still refused" {
    run push "(delete) $ZERO refs/locks/mine $SHA" "refs/heads/feature $SHA refs/heads/feature $SHA"
    [ "$status" -eq 1 ]
    [[ "$output" == *"plan-lock collision"* ]]
}

@test "a tag push is still judged" {
    run push "refs/tags/v1 $SHA refs/tags/v1 $ZERO"
    [ "$status" -eq 1 ]
    [[ "$output" == *"plan-lock collision"* ]]
}

# End to end through a real `git push`: the hook's stdin is git's own, not a
# hand-written record.
@test "a real git push deletes a lock ref while the branch collides" {
    git init -q --bare "$FIX/remote.git"
    git -C "$FIX" remote add origin "$FIX/remote.git"
    git -C "$FIX" push -q origin HEAD:refs/locks/mine
    cp "$HOOK" "$FIX/.git/hooks/pre-push"
    chmod +x "$FIX/.git/hooks/pre-push"
    run env SMATCHET_SKIP_REVIEW_MARKER=1 SMATCHET_SKIP_PRESHIP_GATE=1 \
        SMATCHET_ALLOW_UNLOCKED_PUSH=0 LTC_ROWS_OVERRIDE="$ROWS" PATH="$STUB:$PATH" \
        git -C "$FIX" -c core.hooksPath="$FIX/.git/hooks" push origin :refs/locks/mine
    [ "$status" -eq 0 ]
    [ -z "$(git -C "$FIX/remote.git" for-each-ref refs/locks/)" ]
    # The hook really ran: the same setup refuses the colliding branch.
    run env SMATCHET_SKIP_REVIEW_MARKER=1 SMATCHET_SKIP_PRESHIP_GATE=1 \
        SMATCHET_ALLOW_UNLOCKED_PUSH=0 LTC_ROWS_OVERRIDE="$ROWS" PATH="$STUB:$PATH" \
        git -C "$FIX" -c core.hooksPath="$FIX/.git/hooks" push origin HEAD:refs/heads/feature
    [ "$status" -ne 0 ]
    [[ "$output" == *"plan-lock collision"* ]]
}
