#!/usr/bin/env bash
# scripts/dev/worktree.sh — isolated-session worktree lifecycle for concurrent
# Claude Code sessions.
#
# Bash port of the retired worktree.ps1.
#
# Each concurrent session should live in its OWN git worktree (own HEAD / index /
# working tree) so a branch switch, pull, or reset in one session cannot corrupt
# another. The main clone (C:/Dev/Smatchet) is the stable INTEGRATION tree —
# pinned to develop, used for pull/merge/review, never for feature work.
#
# See agent-layer/docs/agent-rules/process-rules.md § Concurrent interactive sessions.
#
# Subcommands:
#   new <slug>     Create a worktree at <trees-root>/<slug> on feat/<slug> off
#                  origin/develop, wire its .claude/ adapter, print the launch line.
#   resync         Re-baseline every session entry rooted in THIS tree to current
#                  HEAD — the recovery path after a HEAD-drift block (accept
#                  "I'm on this branch now" without switching the shared HEAD).
#   list           Show all worktrees + branch / dirty / live-session count.
#   rm <slug>      Remove the worktree (and optionally its branch).
#   prune          git worktree prune + report worktrees already merged to develop.
#
# The trees root defaults to C:/Dev/trees (override: SMATCHET_TREES_ROOT).
#
# Examples:
#   bash scripts/dev/worktree.sh new vsync-toggle
#   bash scripts/dev/worktree.sh list
#   bash scripts/dev/worktree.sh rm vsync-toggle --delete-branch

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
# scripts/dev/worktree.sh -> repo root is two levels up. When run from a worktree
# this is that worktree (its .git points at the shared object store, so
# `worktree add` still registers globally).
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

# layer_of <tree> — the tree holding agents/ for <tree>: its agent-layer/ mount
# once that holds the layer's project-config.sh (plan agent-surface-extraction-repo,
# row 12), or once agent-layer is registered as a submodule even before it is
# checked out (so a remedy names where the script will be), else the tree itself.
# setup-harness.sh and the session-registry lib are agent-layer content.
layer_of() {
    if [ -f "$1/agent-layer/scripts/dev/project-config.sh" ] \
            || [ "$(git -C "$1" ls-files -s -- agent-layer 2>/dev/null | cut -c1-6)" = 160000 ]; then
        printf '%s/agent-layer\n' "$1"
    else
        printf '%s\n' "$1"
    fi
}
TREES_ROOT="${SMATCHET_TREES_ROOT:-C:/Dev/trees}"

die() { echo "worktree: $*" >&2; exit 1; }

usage() {
    cat <<'EOF'
Usage: bash scripts/dev/worktree.sh <command> [<slug>] [options]

Commands:
  new <slug>      Create a worktree on feat/<slug> off origin/develop and wire .claude/
  resync [--all]  Re-baseline this tree's session entries to the current HEAD
                  (own entry only by default; --all includes siblings)
  sync [<slug>]   Refresh a worktree's submodules, then re-wire its .claude/
                  (no slug: the tree this script runs from)
  list            List worktrees with branch / dirty / live-session count
  rm <slug>       Remove a worktree
  prune           Prune stale admin entries; report merged worktrees

Options:
  --base <ref>      Base branch for `new` (default: develop)
  --branch <name>   Branch name override (default: feat/<slug>)
  --force           Force `rm` (and use `git branch -D`)
  --delete-branch   Also delete the branch on `rm`
  -h, --help        Show this help
EOF
}

COMMAND=""
SLUG=""
BASE="develop"
BRANCH=""
FORCE=0
DELETE_BRANCH=0
RESYNC_ALL=0

# `shift 2` fails WITHOUT shifting when the option value is missing, which
# would spin this loop forever (no `set -e` here). Reject that up front.
need_value() {
    [ "$1" -ge 2 ] || { echo "worktree: $2 requires a value" >&2; exit 2; }
}

while [ $# -gt 0 ]; do
    case "$1" in
        --base)          need_value $# "$1"; BASE="$2"; shift 2 ;;
        --base=*)        BASE="${1#*=}"; shift ;;
        --branch)        need_value $# "$1"; BRANCH="$2"; shift 2 ;;
        --branch=*)      BRANCH="${1#*=}"; shift ;;
        --force)         FORCE=1; shift ;;
        --delete-branch) DELETE_BRANCH=1; shift ;;
        --all)           RESYNC_ALL=1; shift ;;
        -h|--help)       usage; exit 0 ;;
        -*)              echo "worktree: unknown option: $1" >&2; usage >&2; exit 2 ;;
        *)
            if [ -z "$COMMAND" ]; then COMMAND="$1"
            elif [ -z "$SLUG" ]; then SLUG="$1"
            else echo "worktree: unexpected argument: $1" >&2; exit 2
            fi
            shift
            ;;
    esac
done

[ -n "$COMMAND" ] || { usage >&2; exit 2; }

# Guard against path traversal / shell-odd slugs before they reach paths +
# branch names: letters, digits, dot, underscore, hyphen only.
assert_safe_slug() {
    case "$1" in
        .|..) die "Invalid slug '$1' — use only letters, digits, dot, underscore, hyphen." ;;
    esac
    grep -Eq '^[A-Za-z0-9._-]+$' <<<"$1" \
        || die "Invalid slug '$1' — use only letters, digits, dot, underscore, hyphen (no spaces or path separators)."
}

git_out() { git "$@" 2>/dev/null | tr -d '\r'; }

has_ref() { git -C "$REPO_ROOT" rev-parse --verify --quiet "$1" >/dev/null 2>&1; }

# --- Per-tree session registry (same format the bash hooks write) ------------
registry_dir() { printf '%s/.claude/.active-sessions' "$1"; }

# Liveness comes from the hooks' own primitives so `list` agrees with what the
# HEAD-drift guards see. That matters on Windows: the registry stores Win32 pids,
# which `kill -0` in git-bash can never probe (the fallback loop below would call
# a long-idle-but-open session dead while the guards still count it live).
SESSION_REGISTRY_LIB="$(layer_of "$REPO_ROOT")/agents/scripts/core/session-registry-lib.sh"
if [ -f "$SESSION_REGISTRY_LIB" ]; then
    # shellcheck source=/dev/null
    . "$SESSION_REGISTRY_LIB"
fi

# Fallback (lib absent): fresh heartbeat (<30 min) or a pid `kill -0` can see.
live_session_count() {
    local dir entry ts pid now live=0
    dir="$(registry_dir "$1")"
    [ -d "$dir" ] || { printf '0'; return; }
    now="$(date +%s)"
    if command -v sr_count_live_siblings >/dev/null 2>&1; then
        sr_count_live_siblings "$dir" "" "$now"
        return
    fi
    for entry in "$dir"/*; do
        [ -f "$entry" ] || continue
        ts="$(sed -n 's/^ts=\([0-9][0-9]*\).*/\1/p' "$entry" | head -1 || true)"
        pid="$(sed -n 's/^ppid=\([0-9][0-9]*\).*/\1/p' "$entry" | head -1 || true)"
        if [ -n "${ts:-}" ] && [ "$((now - ts))" -lt 1800 ]; then
            live=$((live + 1))
            continue
        fi
        if [ -n "${pid:-}" ] && [ "$pid" -gt 0 ] && kill -0 "$pid" 2>/dev/null; then
            live=$((live + 1))
        fi
    done
    printf '%s' "$live"
}

cmd_new() {
    [ -n "$SLUG" ] || die "new requires a <slug>: worktree.sh new <slug>"
    assert_safe_slug "$SLUG"
    # Windows MAX_PATH. git nests a worktree's submodule checkout at
    # <main>/.git/worktrees/<slug>/modules/<name>/ — one level deeper than the
    # ordinary .git/modules/<name>/ — so the slug is spent twice against the same
    # 260-character budget and a long one fails the clone with "Filename too
    # long". Capped on `new` only: `rm` must stay able to remove a worktree whose
    # slug predates this rule.
    if [ "${#SLUG}" -gt 40 ]; then
        die "Slug '$SLUG' is ${#SLUG} characters; keep it to 40 or fewer (Windows MAX_PATH — see the comment in cmd_new)."
    fi
    local branch_name path
    branch_name="${BRANCH:-feat/$SLUG}"
    path="$TREES_ROOT/$SLUG"
    [ -e "$path" ] && die "Path already exists: $path"
    mkdir -p "$TREES_ROOT" || die "cannot create trees root: $TREES_ROOT"

    # First-run bootstrap: close the #913 fresh-clone hole. The HEAD-drift guard
    # lives in the gitignored .claude/, wired only by setup-harness. If THIS tree
    # (the integration clone the launcher runs from) has never been provisioned,
    # its guard is INACTIVE — so a concurrent session in the main clone is
    # unprotected until someone remembers to run setup-harness. Provision it now,
    # before spinning the worktree. Idempotent; non-fatal.
    # A clone made without --recurse-submodules has the agent-layer gitlink but
    # an empty mount, so setup-harness.sh is not there yet: initialize the
    # submodule first. Only an unpopulated mount: a checked-out one may sit at a
    # WIP pin that an update would move.
    # See agent-layer/docs/harness/SETUP.md § Concurrent-session HEAD-drift guard.
    if [ ! -f "$REPO_ROOT/.claude/hooks/guard-head-drift.sh" ]; then
        echo "First run: provisioning .claude/ in the integration tree ($REPO_ROOT) so its HEAD-drift guard is active ..."
        if [ ! -f "$REPO_ROOT/agent-layer/scripts/dev/project-config.sh" ] \
            && git -C "$REPO_ROOT" ls-files --error-unmatch -- agent-layer >/dev/null 2>&1; then
            git -C "$REPO_ROOT" submodule update --init --recursive -- agent-layer \
                || echo "  WARNING: submodule update failed in $REPO_ROOT — the agent layer may be missing there." >&2
        fi
        bash "$(layer_of "$REPO_ROOT")/agents/scripts/core/setup-harness.sh" claude-code \
            || echo "  WARNING: could not provision the integration tree's .claude/ — run 'git -C \"$REPO_ROOT\" submodule update --init --recursive && bash \"$(layer_of "$REPO_ROOT")/agents/scripts/core/setup-harness.sh\" claude-code' there manually." >&2
    fi

    echo "Fetching origin/$BASE ..."
    git -C "$REPO_ROOT" fetch --quiet origin "$BASE" || echo "  (fetch failed — using local $BASE)" >&2

    local base_ref="$BASE"
    has_ref "origin/$BASE" && base_ref="origin/$BASE"

    if has_ref "refs/heads/$branch_name"; then
        echo "Branch $branch_name exists — attaching worktree."
        git -C "$REPO_ROOT" worktree add "$path" "$branch_name" || die "worktree add failed"
    else
        git -C "$REPO_ROOT" worktree add -b "$branch_name" "$path" "$base_ref" || die "worktree add failed"
    fi

    # Bring the worktree's submodules up before anything reads from them. This
    # must precede the setup-harness call below: once the agent surface lives in
    # a submodule, that script only exists after this line has run, and getting
    # the order wrong leaves the worktree with no hooks behind a warning that is
    # easy to miss. git gives each worktree its own non-object-sharing submodule
    # checkout, so this is a genuine clone rather than a link.
    git -C "$path" submodule update --init --recursive         || echo "  WARNING: submodule update failed in $path — agent definitions may be missing there." >&2

    # Wire the worktree's OWN .claude/ adapter (hooks incl. the drift guard) by
    # running the worktree's copy of setup-harness — it resolves its root from
    # its own location, so this provisions $path, not the main clone.
    echo "Wiring .claude/ adapter in the new worktree ..."
    local wired=1
    bash "$(layer_of "$path")/agents/scripts/core/setup-harness.sh" claude-code || wired=0

    echo ""
    if [ "$wired" -eq 1 ] && [ -f "$path/.claude/settings.json" ]; then
        echo "Worktree ready: $path  (branch $branch_name)"
        echo "Launch a session there:"
        echo "  cd \"$path\" && claude"
    else
        echo "WARNING: worktree created at $path (branch $branch_name) but .claude/ is NOT wired —" >&2
        echo "         the HEAD-drift guard is INACTIVE there. Finish setup before relying on isolation:" >&2
        echo "         git -C \"$path\" submodule update --init --recursive && bash \"$(layer_of "$path")/agents/scripts/core/setup-harness.sh\" claude-code" >&2
    fi
}

# resync_self_sid — the caller's own registry entry name. Registry entries are
# named for the session id (session-heartbeat.sh writes
# .active-sessions/$SESSION_ID), so the basename IS the identity to match.
# Same resolution order as git-janitor.sh:103 on purpose — two different answers
# to "which session am I" is how the self-exclusion in one drifts from the other.
resync_self_sid() { printf '%s' "${SMATCHET_JANITOR_SELF_SESSION:-${CLAUDE_SESSION_ID:-}}"; }

# resync_entry_is_live <entry> <now> — prefer the shared lib so this agrees with
# what the HEAD-drift guards see (Win32 pids that `kill -0` cannot probe); fall
# back to the same fresh-heartbeat-or-live-pid rule live_session_count() uses.
resync_entry_is_live() {
    local _e="$1" _now="$2" _ts _pid
    if command -v sr_entry_is_live >/dev/null 2>&1; then
        sr_entry_is_live "$_e" "$_now"; return $?
    fi
    _ts="$(sed -n 's/^ts=\([0-9][0-9]*\).*/\1/p' "$_e" | head -1 || true)"
    [ -n "${_ts:-}" ] && [ "$((_now - _ts))" -lt 1800 ] && return 0
    _pid="$(sed -n 's/^ppid=\([0-9][0-9]*\).*/\1/p' "$_e" | head -1 || true)"
    [ -n "${_pid:-}" ] && [ "$_pid" -gt 0 ] && kill -0 "$_pid" 2>/dev/null
}

# cmd_resync [--all]
#
# Re-baselines session-registry entries to the current HEAD. It used to rewrite
# EVERY entry unconditionally, which in the shared integration tree silently
# re-baselined other LIVE sessions: guard-head-drift.sh then stopped denying for
# them, erasing drift that had already happened under those siblings — the guard
# was blinded by a command run in a different session (finding #1958).
# git-janitor.sh already self-excludes via CLAUDE_SESSION_ID; resync never did.
#
#   own sid known           -> re-baseline ONLY the caller's own entry
#   --all                   -> every entry, naming each one it overwrites
#   own sid unknown, no --all -> re-baseline only entries that are NOT live, and
#                              name the live ones it skipped
#
# The last case is deliberate. A hard refusal would dead-end a human running
# `worktree.sh resync` from an ordinary shell (no CLAUDE_SESSION_ID) on a
# command that worked yesterday — aimed at exactly the person least likely to be
# racing siblings. Skipping only the LIVE entries keeps the safety property (a
# live sibling is never clobbered) without taking the capability away.
cmd_resync() {
    local tree cur_branch cur_sha dir now entry pid count=0 skipped=0 sid base
    local all="$RESYNC_ALL"   # global flag — the dispatcher calls cmd_resync with
                              # no args, and the script parses every option up
                              # front (an unknown `-*` exits 2 there), so reading
                              # $1 here would make `--all` unreachable.
    tree="$(git_out -C "$REPO_ROOT" rev-parse --show-toplevel)"
    [ -n "$tree" ] || tree="$REPO_ROOT"
    cur_branch="$(git_out -C "$tree" symbolic-ref --short HEAD)"
    cur_sha="$(git_out -C "$tree" rev-parse HEAD)"
    { [ -n "$cur_branch" ] && [ -n "$cur_sha" ]; } \
        || die "Cannot resolve current HEAD (detached or mid-rebase?) in $tree"

    dir="$(registry_dir "$tree")"
    [ -d "$dir" ] || { echo "No session registry in this tree — nothing to resync."; return 0; }
    now="$(date +%s)"
    sid="$(resync_self_sid)"
    for entry in "$dir"/*; do
        [ -f "$entry" ] || continue
        base="$(basename "$entry")"
        if [ "$all" -eq 0 ]; then
            if [ -n "$sid" ]; then
                [ "$base" = "$sid" ] || continue          # not mine — leave it alone
            elif resync_entry_is_live "$entry" "$now"; then
                echo "  skipped (live sibling, and this shell has no session id): $base"
                skipped=$((skipped + 1))
                continue
            fi
        elif [ -n "$sid" ] && [ "$base" != "$sid" ]; then
            echo "  overwriting sibling entry (--all): $base"
        fi
        pid="$(sed -n 's/^ppid=\([0-9][0-9]*\).*/\1/p' "$entry" | head -1 || true)"
        printf 'branch=%s\nsha=%s\nppid=%s\nts=%s\n' \
            "$cur_branch" "$cur_sha" "${pid:-0}" "$now" > "$entry"
        count=$((count + 1))
    done
    echo "Re-baselined $count session entry(ies) in $tree to $cur_branch@${cur_sha:0:8}."
    if [ "$skipped" -gt 0 ]; then
        echo "Skipped $skipped live sibling entry(ies). Re-run with --all to include them."
    fi
}

# cmd_sync [<slug>]
#
# Refresh a worktree that already exists. A long-lived worktree only ever gets
# `git pull`, which never advances a submodule, so once the agent surface lives
# in one an established session keeps running yesterday's agent definitions with
# nothing to catch the interim state. Order is submodule-then-harness and never
# the reverse: on Windows the adapter is provisioned with hardlinks, which share
# an inode, and `git submodule update` checks out NEW files — so an existing
# .claude/agents/*.md link keeps the OLD content until setup-harness re-links it.
#
# With no slug this refreshes the tree the script runs from; with a slug it
# refreshes $TREES_ROOT/<slug>.
cmd_sync() {
    local path
    if [ -n "$SLUG" ]; then
        assert_safe_slug "$SLUG"
        path="$TREES_ROOT/$SLUG"
        [ -d "$path" ] || die "No worktree at $path"
    else
        path="$REPO_ROOT"
    fi

    echo "Refreshing submodules in $path ..."
    git -C "$path" submodule update --init --recursive         || die "submodule update failed in $path"

    echo "Re-wiring .claude/ adapter in $path ..."
    bash "$(layer_of "$path")/agents/scripts/core/setup-harness.sh" claude-code         || die "setup-harness failed in $path — the adapter may still hold stale agent definitions."

    echo "Synced: $path"
}

# Walk `git worktree list --porcelain`, calling back with path + branch label.
# Emits "<path>\t<branch-or-(detached)>" lines.
worktree_pairs() {
    local wt="" line
    while IFS= read -r line; do
        line="${line%$'\r'}"
        case "$line" in
            worktree\ *) wt="${line#worktree }" ;;
            branch\ *)
                [ -n "$wt" ] && printf '%s\t%s\n' "$wt" "${line#branch refs/heads/}"
                wt=""
                ;;
            detached)
                [ -n "$wt" ] && printf '%s\t%s\n' "$wt" "(detached)"
                wt=""
                ;;
        esac
    done < <(git -C "$REPO_ROOT" worktree list --porcelain 2>/dev/null)
}

cmd_list() {
    local any=0 path branch dirty live
    printf '%-44s %-26s %-6s %s\n' "PATH" "BRANCH" "DIRTY" "LIVE"
    while IFS=$'\t' read -r path branch; do
        any=1
        if [ "$branch" = "(detached)" ]; then
            dirty="-"
        elif [ -z "$(git_out -C "$path" status --short)" ]; then
            dirty="clean"
        else
            dirty="DIRTY"
        fi
        live="$(live_session_count "$path")"
        printf '%-44s %-26s %-6s %s\n' "$path" "$branch" "$dirty" "$live"
    done < <(worktree_pairs)
    [ "$any" -eq 1 ] || echo "No worktrees."
}

# refuse_stranded_rows <worktree> — die when it holds merge-snapshot rows develop lacks, or when that
# cannot be told (a half-written row, no jq, no readable ledger on develop). They
# record a merge's gate state at the time and cannot be rebuilt, and --force would drop them.
refuse_stranded_rows() {
    local script rows rc=0
    script="$(layer_of "$REPO_ROOT")/agents/scripts/core/merge-snapshot-holes.sh"
    # A layer pin older than the check has no such mode.
    { [ -d "$1" ] && grep -q -- '--stranded)' "$script" 2>/dev/null; } || return 0
    [ "${SMATCHET_DROP_STRANDED_ROWS:-0}" != 1 ] || return 0
    rows="$(bash "$script" --stranded "$1")" || rc=$?
    case "$rc" in
        0) ;;
        3) printf '%s\n' "$rows" >&2
           die "$1 holds the only copy of these merge-snapshot rows. Commit them to develop's ledger first, or set SMATCHET_DROP_STRANDED_ROWS=1 to lose them." ;;
        *) die "could not tell whether $1 holds unsaved merge-snapshot rows (exit $rc; reason above). Look at its docs/self-improvement/merge-snapshots.jsonl, then set SMATCHET_DROP_STRANDED_ROWS=1 to remove it anyway." ;;
    esac
}

cmd_rm() {
    [ -n "$SLUG" ] || die "rm requires a <slug>: worktree.sh rm <slug>"
    local path branch_name flag
    if [ -d "$SLUG" ]; then
        path="$SLUG"
    else
        assert_safe_slug "$SLUG"
        path="$TREES_ROOT/$SLUG"
    fi
    refuse_stranded_rows "$path"
    if [ "$FORCE" -eq 1 ]; then
        git -C "$REPO_ROOT" worktree remove --force "$path" || die "worktree remove failed"
    else
        git -C "$REPO_ROOT" worktree remove "$path" || die "worktree remove failed"
    fi
    echo "Removed worktree: $path"

    if [ "$DELETE_BRANCH" -eq 1 ]; then
        branch_name="${BRANCH:-feat/$SLUG}"
        flag="-d"
        [ "$FORCE" -eq 1 ] && flag="-D"
        if git -C "$REPO_ROOT" branch "$flag" "$branch_name"; then
            echo "Deleted branch: $branch_name"
        else
            echo "  branch $branch_name not deleted (unmerged? use --force)" >&2
        fi
    fi
}

cmd_prune() {
    local path branch
    git -C "$REPO_ROOT" worktree prune || die "worktree prune failed"
    echo "Pruned stale worktree admin entries."
    while IFS=$'\t' read -r path branch; do
        case "$branch" in develop|main|"(detached)") continue ;; esac
        if git -C "$REPO_ROOT" merge-base --is-ancestor "$branch" origin/develop >/dev/null 2>&1; then
            echo "  MERGED -> safe to remove: $path ($branch)"
        fi
    done < <(worktree_pairs)
}

case "$COMMAND" in
    new)    cmd_new ;;
    resync) cmd_resync ;;
    sync)   cmd_sync ;;
    list)   cmd_list ;;
    rm)     cmd_rm ;;
    prune)  cmd_prune ;;
    *)      echo "worktree: unknown command: $COMMAND" >&2; usage >&2; exit 2 ;;
esac
