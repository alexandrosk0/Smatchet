#!/usr/bin/env bats
# plan_lock_gate_recheck.bats — scripts/dev/plan-lock-gate-recheck.sh re-runs only a red
# Plan-lock gate, and tries every PR even when one fails. `gh` is a stub that applies the
# script's own --jq program to a fixture, so the selection logic is the one that ships.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SCRIPT="$REPO_ROOT/scripts/dev/plan-lock-gate-recheck.sh"
    FX="$BATS_TEST_TMPDIR/fx"
    mkdir -p "$FX/bin"
    export FX GITHUB_REPOSITORY=o/r PATH="$FX/bin:$PATH"
    : > "$FX/posts"
    echo '[]' > "$FX/pulls-2.json"
    cat > "$FX/bin/gh" <<'GH'
#!/usr/bin/env bash
path="" jqp="." name="" page=1 post=0
shift
while [ $# -gt 0 ]; do
    case "$1" in
        -X) [ "$2" = POST ] && post=1; shift 2 ;;
        --jq) jqp="$2"; shift 2 ;;
        -f|-F) case "$2" in check_name=*) name="${2#check_name=}" ;; page=*) page="${2#page=}" ;; esac; shift 2 ;;
        *) path="$1"; shift ;;
    esac
done
if [ "$post" = 1 ]; then
    [ ! -e "$FX/refuse-$(basename "$(dirname "$path")")" ] || exit 1
    echo "$path" >> "$FX/posts"; exit 0
fi
case "$path" in
    repos/o/r/pulls) f="$FX/pulls-$page.json" ;;
    repos/o/r/commits/*) sha="${path#repos/o/r/commits/}"; f="$FX/${sha%%/*}-${name%% *}.json" ;;
esac
[ -f "$f" ] || exit 1
jq -r "$jqp" "$f"
GH
    chmod +x "$FX/bin/gh"
}

pulls() { # <number:sha>... -> page 1
    local p
    for p in "$@"; do jq -n --argjson n "${p%%:*}" --arg s "${p#*:}" '{number:$n,head:{sha:$s}}'; done | jq -s . > "$FX/pulls-1.json"
}

runs() { # <sha> <Plan-lock|All> <id:status:conclusion:completed>...
    local f="$FX/$1-$2.json" r id st co at; shift 2
    for r in "$@"; do
        IFS=: read -r id st co at <<<"$r"
        jq -n --argjson i "$id" --arg s "$st" --arg c "$co" --arg a "$at" \
            '{id:$i,status:$s,conclusion:$c,completed_at:$a,check_suite:{id:($i/10|floor)},app:{slug:"github-actions"}}'
    done | jq -s '{check_runs:.}' > "$f"
}

@test "a red gate is re-run, then the aggregate that saw it; green and pending gates are left alone" {
    pulls 1:aa 2:bb 3:cc 4:dd
    runs aa Plan-lock 10:completed:failure:2026-01-01
    runs aa All 11:completed:failure:2026-01-01
    runs bb Plan-lock 20:completed:success:2026-01-01
    runs cc Plan-lock 30:in_progress::2026-01-01
    runs dd Plan-lock
    runs bb All
    runs cc All
    runs dd All
    run bash "$SCRIPT"
    [ "$status" -eq 0 ]
    [ "$(cat "$FX/posts")" = $'repos/o/r/actions/jobs/10/rerun\nrepos/o/r/actions/jobs/11/rerun' ]
    [[ "$output" == *"4 open PR(s), 1 red gate(s) re-run"* ]]
}

@test "the newest run decides, and a green aggregate is not re-run" {
    pulls 1:aa 2:bb
    runs aa Plan-lock 11:completed:success:2026-01-02 10:completed:failure:2026-01-01
    runs aa All 12:completed:failure:2026-01-03
    runs bb Plan-lock 20:completed:success:2026-01-01 21:completed:failure:2026-01-02
    runs bb All 22:completed:success:2026-01-02
    run bash "$SCRIPT"
    [ "$status" -eq 0 ]
    [ "$(cat "$FX/posts")" = "repos/o/r/actions/jobs/21/rerun" ]
}

@test "a queued newer run is left to finish, not cancelled by re-running the older red" {
    pulls 1:aa
    runs aa Plan-lock 10:completed:failure:2026-01-01 21:queued::
    runs aa All 11:completed:failure:2026-01-01
    run bash "$SCRIPT"
    [ "$status" -eq 0 ]
    [ ! -s "$FX/posts" ]
}

@test "an aggregate still red from before the gate went green is re-run on its own" {
    pulls 1:aa
    runs aa Plan-lock 10:completed:success:2026-01-03
    runs aa All 11:completed:failure:2026-01-02
    run bash "$SCRIPT"
    [ "$status" -eq 0 ]
    [ "$(cat "$FX/posts")" = "repos/o/r/actions/jobs/11/rerun" ]
}

@test "one unreadable or refused PR is reported and does not stop the rest" {
    pulls 1:aa 2:bb 3:cc
    runs bb Plan-lock 20:completed:failure:2026-01-01
    runs bb All
    : > "$FX/refuse-20"
    runs cc Plan-lock 30:completed:failure:2026-01-01
    runs cc All
    run bash "$SCRIPT"
    [ "$status" -eq 1 ]
    [ "$(cat "$FX/posts")" = "repos/o/r/actions/jobs/30/rerun" ]
    [[ "$output" == *"#1: could not read"* ]]
    [[ "$output" == *"#2: could not re-run"* ]]
}

@test "a second page of pull requests is read" {
    pulls $(seq -f '%.0f:gg' 1 100)
    runs gg Plan-lock 1:completed:success:2026-01-01
    runs gg All
    printf '[{"number":101,"head":{"sha":"zz"}}]' > "$FX/pulls-2.json"
    runs zz Plan-lock 90:completed:failure:2026-01-01
    runs zz All
    run bash "$SCRIPT"
    [ "$status" -eq 0 ]
    [ "$(cat "$FX/posts")" = "repos/o/r/actions/jobs/90/rerun" ]
}

@test "an unreadable PR list fails, and a malformed repository is refused" {
    rm -f "$FX/pulls-1.json"
    run bash "$SCRIPT"
    [ "$status" -eq 2 ]
    GITHUB_REPOSITORY='o/r/../x' run bash "$SCRIPT"
    [ "$status" -eq 2 ]
    [ ! -s "$FX/posts" ]
}
