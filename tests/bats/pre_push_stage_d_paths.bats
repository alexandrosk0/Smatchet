#!/usr/bin/env bats
# tests/bats/pre_push_stage_d_paths.bats — the pre-push local CI delta-gate
# (stage D) must see changed paths byte for byte. Read from plain `git diff
# --name-only`, a name holding a non-ASCII byte came out C-quoted
# ("Source/\303\251.cpp"): it starts and ends with '"', so the C++ / doc / shell
# triggers (`\.cpp$`, `^docs/`, `\.sh$`) and the clang-format file list all
# missed it and its checks were skipped; a name holding a newline split in two.
# Stage C (the plan-lock probe) was fixed the same way in #2759.
#
# Also covers which ref updates stage D judges: a push made of ref deletes and
# refs/locks/* writes only (lock claim / update / release) is never refused.
#
# Drives the real hook against a throwaway fixture repo. The fixture has no
# agent-layer/, so the hook reads the gate scripts from the fixture itself:
# each is planted as a stub that exits 1 (a violation), so a refused push names
# exactly which check the changed file triggered.

# Empty until set: teardown deletes it, also when setup skips or fails.
FIX=""

setup() {
    # A hook or linked worktree exports these; left set, every `git -C "$FIX"`
    # below would act on the caller's repository instead of the fixture.
    unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    HOOK="$REPO_ROOT/scripts/git-hooks/pre-push"
    FIX="$(mktemp -d)"
    git -C "$FIX" init -q -b develop
    git -C "$FIX" config user.email test@example.com
    git -C "$FIX" config user.name test
    # quotePath on (git's default): the hook must not depend on the reader's config.
    git -C "$FIX" config core.quotePath true
    mkdir -p "$FIX/agents/scripts/core" "$FIX/agents/scripts/project"
    for s in project/test-lint-rules core/test-doc-anchors core/test-lint-bash; do
        printf '#!/usr/bin/env bash\nexit 1\n' > "$FIX/agents/scripts/$s.sh"
    done
    ( cd "$FIX" && echo base > base.txt && git add -A && git commit -qm base )
    git -C "$FIX" update-ref refs/remotes/origin/develop HEAD
    git -C "$FIX" checkout -qb feature
    STUB="$FIX/stub"; mkdir -p "$STUB"
    printf '#!/usr/bin/env bash\nexit 0\n' > "$STUB/gh"
    # git-clang-format stub: record each file argument (NUL-terminated, after
    # the `--`), then report a violation. A clang-format stub keeps the hook on
    # its delta path whatever the host has installed.
    ARGS="$FIX/gcf-args"
    cat > "$STUB/git-clang-format" <<STUBEOF
#!/usr/bin/env bash
seen=0
for a in "\$@"; do
    if [ "\$seen" = 1 ]; then printf '%s\\0' "\$a" >> "$ARGS"; fi
    [ "\$a" = "--" ] && seen=1
done
exit 1
STUBEOF
    printf '#!/usr/bin/env bash\nexit 0\n' > "$STUB/clang-format"
    printf '#!/usr/bin/env bash\nexit 0\n' > "$STUB/shellcheck"
    chmod +x "$STUB"/*
    # Keep the harness's own files out of commit_file's `git add -A`, so a
    # test commit changes only the path under test.
    printf 'stub/\ngcf-args\n' >> "$FIX/.git/info/exclude"
}

teardown() {
    cd / && rm -rf "$FIX"
}

# last_commit_names — the paths the last commit changed, '|'-terminated.
last_commit_names() {
    git -C "$FIX" diff -z --name-only HEAD~1 HEAD | tr '\0' '|'
}

# require_exact_name <path> — skip when this filesystem cannot hold the name
# byte for byte. NTFS stores no control character or invalid UTF-8, so Git Bash
# swaps in a look-alike and the case would test a different name.
require_exact_name() {
    [ "$(last_commit_names)" = "$1|" ] \
        || skip "filesystem cannot store this file name byte for byte"
}

# commit_file <path> — add and commit one changed file on the feature branch.
commit_file() {
    ( cd "$FIX" && mkdir -p "$(dirname -- "$1")" && echo y > "$1" && git add -A && git commit -qm change )
}

# Only stage D is under test: stages B, C and E are neutralised, and empty
# stdin keeps stage A inert.
run_hook() {
    ( cd "$FIX" && env SMATCHET_ALLOW_MERGED_PR_PUSH=1 SMATCHET_SKIP_REVIEW_MARKER=1 \
        SMATCHET_ALLOW_UNLOCKED_PUSH=1 SMATCHET_SKIP_PRESHIP_GATE=0 \
        PATH="$STUB:$PATH" bash "$HOOK" origin url </dev/null )
}

@test "require_exact_name compares only the path under test (it must not skip everywhere)" {
    commit_file 'Source/plain.cpp'
    [ "$(last_commit_names)" = 'Source/plain.cpp|' ]
}

@test "a non-ASCII C++ path triggers the lint gate and reaches clang-format by its exact name" {
    # The lint gate runs only under `timeout` (stock macOS lacks it: rc-124 skip).
    command -v timeout >/dev/null 2>&1 || skip "timeout not on PATH"
    commit_file $'Source/Core/src/\303\251.cpp'
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"Comment-noise + high-integrity gate"* ]]
    [[ "$output" == *"clang-format reflow"* ]]
    [ "$(tr '\0' '\n' < "$ARGS")" = $'Source/Core/src/\303\251.cpp' ]
}

@test "a C++ path holding a newline reaches clang-format as ONE exact argument" {
    # Argument delivery only: the real git-clang-format cannot format such a
    # file (git always C-quotes a newline in patch headers), an upstream limit.
    commit_file $'Source/Core/src/a\nb.cpp'
    require_exact_name $'Source/Core/src/a\nb.cpp'
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"clang-format reflow"* ]]
    # Exactly one NUL-terminated argument, holding the newline.
    [ "$(tr -cd '\0' < "$ARGS" | wc -c)" -eq 1 ]
    [ "$(tr '\0' '|' < "$ARGS")" = $'Source/Core/src/a\nb.cpp|' ]
}

@test "the REAL git-clang-format flags a misformatted non-ASCII C++ file (no silent pass)" {
    # git-clang-format parses its own `git diff-tree` patch headers; with
    # core.quotePath on they arrive C-quoted, it finds "no modified files" and
    # exits 0 — the stub above cannot see that, so this case runs the real tool.
    command -v git-clang-format >/dev/null 2>&1 || skip "git-clang-format not installed"
    command -v clang-format >/dev/null 2>&1 || skip "clang-format not installed"
    rm -f "$STUB/git-clang-format" "$STUB/clang-format"
    printf '#!/usr/bin/env bash\nexit 0\n' > "$FIX/agents/scripts/project/test-lint-rules.sh"
    ( cd "$FIX" && printf 'BasedOnStyle: LLVM\n' > .clang-format && git add -A && git commit -qm style )
    git -C "$FIX" update-ref refs/remotes/origin/develop HEAD
    ( cd "$FIX" && mkdir -p Source && printf 'int  x ;\n' > $'Source/\303\251.cpp' && git add -A && git commit -qm bad )
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"clang-format reflow"* ]]
}

@test "a C++ name that is not valid UTF-8 still reaches clang-format in a UTF-8 locale" {
    # Only meaningful where C.UTF-8 exists and its regex rejects the byte; an
    # unknown locale falls back to C and the test would pass vacuously.
    LC_ALL=C.UTF-8 bash -c '[[ $'"'"'\351'"'"' =~ ^.$ ]]' 2>/dev/null \
        && skip "C.UTF-8 missing or byte-lenient: nothing to test"
    commit_file $'Source/\351.cpp'
    require_exact_name $'Source/\351.cpp'
    run env LC_ALL=C.UTF-8 bash -c "$(declare -f run_hook); FIX='$FIX' STUB='$STUB' HOOK='$HOOK' run_hook"
    [ "$status" -eq 1 ]
    [ "$(tr '\0' '|' < "$ARGS")" = $'Source/\351.cpp|' ]
}

@test "a non-ASCII doc path triggers the doc checks" {
    commit_file $'docs/\303\251.md'
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"test-doc-anchors"* ]]
}

@test "a non-ASCII shell path triggers shell lint" {
    commit_file $'scripts/\303\251.sh'
    run run_hook
    [ "$status" -eq 1 ]
    [[ "$output" == *"Shell lint (shellcheck)"* ]]
}

@test "a change no stage D check covers still pushes (exit 0)" {
    commit_file $'assets/\303\251.png'
    run run_hook
    [ "$status" -eq 0 ]
    [[ "$output" != *"REFUSING"* ]]
}

# --- a push made of ref DELETES only is not judged (same scope as stage C) ----

ZERO="0000000000000000000000000000000000000000"
SHA="1111111111111111111111111111111111111111"

# push_records <refline>... — stage D with git-style update records on stdin.
push_records() {
    printf '%s\n' "$@" | ( cd "$FIX" && env SMATCHET_ALLOW_MERGED_PR_PUSH=1 \
        SMATCHET_SKIP_REVIEW_MARKER=1 SMATCHET_ALLOW_UNLOCKED_PUSH=1 \
        SMATCHET_SKIP_PRESHIP_GATE=0 PATH="$STUB:$PATH" bash "$HOOK" origin url )
}

@test "a delete-only push is not judged (lock release, old branch)" {
    commit_file docs/x.md
    run push_records "(delete) $ZERO refs/locks/mine $SHA" "(delete) $ZERO refs/heads/old $SHA"
    [ "$status" -eq 0 ]
    [[ "$output" != *"REFUSING"* ]]
}

@test "a delete pushed together with a branch update is still judged" {
    commit_file docs/x.md
    run push_records "(delete) $ZERO refs/locks/mine $SHA" "refs/heads/feature $SHA refs/heads/feature $ZERO"
    [ "$status" -eq 1 ]
    [[ "$output" == *"local CI delta-gate"* ]]
}

# End to end through a real `git push`: the hook's stdin is git's own.
@test "a real git push deletes a lock ref while the branch has a failing doc check" {
    commit_file docs/x.md
    git init -q --bare "$FIX/remote.git"
    git -C "$FIX" remote add origin "$FIX/remote.git"
    git -C "$FIX" push -q origin HEAD:refs/locks/mine
    cp "$HOOK" "$FIX/.git/hooks/pre-push"
    chmod +x "$FIX/.git/hooks/pre-push"
    real_push() {
        env SMATCHET_SKIP_REVIEW_MARKER=1 SMATCHET_ALLOW_UNLOCKED_PUSH=1 \
            SMATCHET_SKIP_PRESHIP_GATE=0 PATH="$STUB:$PATH" \
            git -C "$FIX" -c core.hooksPath="$FIX/.git/hooks" push origin "$@"
    }
    run real_push :refs/locks/mine
    [ "$status" -eq 0 ]
    [ -z "$(git -C "$FIX/remote.git" for-each-ref refs/locks/)" ]
    # The hook really ran: the same setup refuses the branch push.
    run real_push HEAD:refs/heads/feature
    [ "$status" -ne 0 ]
    [[ "$output" == *"local CI delta-gate"* ]]
}

# --- a lock-ref write is not judged either --------------------------------
# lock-claim.sh and lock-claim-update.sh push a claim commit to refs/locks/*
# with a plain `git push`. It touches no branch, so the gate's findings on the
# checked-out branch are not in it. Stage C still judges these writes
# (pre_push_planlock_refs.bats).

@test "a lock-ref claim or update is not judged" {
    commit_file docs/x.md
    run push_records "$SHA $SHA refs/locks/new $ZERO" "$SHA $SHA refs/locks/mine $SHA"
    [ "$status" -eq 0 ]
    [[ "$output" != *"REFUSING"* ]]
}

@test "a lock write pushed together with a delete is not judged" {
    commit_file docs/x.md
    run push_records "$SHA $SHA refs/locks/mine $SHA" "(delete) $ZERO refs/heads/old $SHA"
    [ "$status" -eq 0 ]
    [[ "$output" != *"REFUSING"* ]]
}

@test "a lock write pushed together with a branch update is still judged" {
    commit_file docs/x.md
    run push_records "$SHA $SHA refs/locks/mine $SHA" "refs/heads/feature $SHA refs/heads/feature $ZERO"
    [ "$status" -eq 1 ]
    [[ "$output" == *"local CI delta-gate"* ]]
}

@test "a tag push is still judged" {
    commit_file docs/x.md
    run push_records "refs/tags/v1 $SHA refs/tags/v1 $ZERO"
    [ "$status" -eq 1 ]
    [[ "$output" == *"local CI delta-gate"* ]]
}

# End to end through the real lock scripts, so the records are the ones their
# own `git push` produces. The bare remote is named smatchet.git so it passes
# the scripts' repo check without a bypass.
@test "the real lock-claim.sh and lock-claim-update.sh push while the branch has a failing doc check" {
    core="$REPO_ROOT/agent-layer/agents/scripts/core"
    [ -f "$core/lock-claim.sh" ] || skip "agent-layer/ not checked out"
    commit_file docs/x.md
    git init -q --bare "$FIX/smatchet.git"
    git -C "$FIX" remote add origin "$FIX/smatchet.git"
    cp "$HOOK" "$FIX/.git/hooks/pre-push"
    chmod +x "$FIX/.git/hooks/pre-push"
    git -C "$FIX" config core.hooksPath "$FIX/.git/hooks"
    printf 'docs/x.md\n' > "$FIX/stub/write-set"
    lock() {
        ( cd "$FIX" && env SMATCHET_SKIP_REVIEW_MARKER=1 SMATCHET_ALLOW_UNLOCKED_PUSH=1 \
            SMATCHET_SKIP_PRESHIP_GATE=0 SMATCHET_LOCK_BACKEND=git-ref LOCK_REMOTE=origin \
            LOCK_RETRY_MAX=1 LOCK_EXPECT_SHA= PATH="$STUB:$PATH" \
            bash "$core/$1" mine "$FIX/stub/write-set" )
    }
    run lock lock-claim.sh
    [ "$status" -eq 0 ]
    claimed="$(git -C "$FIX/smatchet.git" rev-parse refs/locks/mine)"
    run lock lock-claim-update.sh
    [ "$status" -eq 0 ]
    [ "$(git -C "$FIX/smatchet.git" rev-parse refs/locks/mine)" != "$claimed" ]
    # The hook really ran: the same setup refuses the branch push.
    run env SMATCHET_SKIP_REVIEW_MARKER=1 SMATCHET_ALLOW_UNLOCKED_PUSH=1 \
        SMATCHET_SKIP_PRESHIP_GATE=0 PATH="$STUB:$PATH" \
        git -C "$FIX" push origin HEAD:refs/heads/feature
    [ "$status" -ne 0 ]
    [[ "$output" == *"local CI delta-gate"* ]]
}

# The preship-skip ledger (autonomy mode) records a skipped gate. A push (D)
# does not judge has nothing to skip, so it logs no grant.
@test "the skip override logs a grant for a branch push and none for a lock-only push" {
    GRANTS="$FIX/grants"
    printf '#!/usr/bin/env bash\nif [ "$1" = status ]; then echo on; else echo "$*" >> "%s"; fi\n' \
        "$GRANTS" > "$FIX/agents/scripts/core/autonomy-mode.sh"
    skip_push() {
        printf '%s\n' "$@" | ( cd "$FIX" && env SMATCHET_ALLOW_MERGED_PR_PUSH=1 \
            SMATCHET_SKIP_REVIEW_MARKER=1 SMATCHET_ALLOW_UNLOCKED_PUSH=1 \
            SMATCHET_SKIP_PRESHIP_GATE=1 PATH="$STUB:$PATH" bash "$HOOK" origin url )
    }
    run skip_push "$SHA $SHA refs/locks/mine $SHA"
    [ "$status" -eq 0 ]
    [ ! -e "$GRANTS" ]
    run skip_push "refs/heads/feature $SHA refs/heads/feature $ZERO"
    [ "$status" -eq 0 ]
    [ "$(grep -c 'grant preship-skip' "$GRANTS")" -eq 1 ]
}
