#!/usr/bin/env bash
# bot-pr-exempt.sh — decide whether a PR is a WORKFLOW-GENERATED bot PR that the
# PR-body lints (`Intent section`, `Test-first (characterization)` in
# doc-validation.yml) may skip.
#
# Why these PRs are exempt at all: a workflow opens them through a fine-grained
# PAT, so GitHub records the PAT's human owner as the author (no login allow-list
# can see them), and the workflow force-pushes and re-opens them on a schedule, so
# any hand-written body line is transient (#1942 sat permanently red).
#
# Why the old rule was not enough: it exempted ANY same-repo head branch named
# `bot/*`. Anyone with push access could name a branch `bot/x`, put product code
# on it and skip both lints. Now a PR is exempt only when BOTH hold:
#   1. its head branch is one a known workflow creates, by exact name or exact
#      pattern (not just the `bot/` prefix), from this repository (not a fork);
#   2. every file it changes is a path that workflow writes, and nothing else.
# A human can still pick one of those branch names, but then the exemption covers
# only what the bot itself would have changed: no product code, no CI change.
#
# Known generators (keep in sync with the workflows that push them):
#   bot/plan-locks-sync                      locks-render.yml   -> docs/plans/active/_plan-locks.generated.md
#   bot/agent-layer-bump                     agent-layer auto-bump.yml -> the agent-layer gitlink,
#                                            plus each docs/mirrored-paths.txt entry it carries
#   bot/perf-baseline-bump-<run id>          perf-full.yml      -> docs/perf/baselines/*.ci-windows-latest.json
#   bot/perf-baseline-recapture-<run id>     perf-full.yml      -> docs/perf/baselines/*.ci-windows-latest.json
#
# Usage:
#   bot-pr-exempt.sh <head-ref> <head-repo> <base-repo> <changed-files-file> [<mirrored-paths-file>]
#   bot-pr-exempt.sh --selftest
# <changed-files-file>: one repo-relative path per line (renames: list both the
# old and the new path, so a rename out of a bot path still counts).
# <mirrored-paths-file>: the mirrored copies the layer bump may carry besides
# the gitlink (`#` comments and blank lines ignored); absent = gitlink only. The
# CALLER vouches for it: doc-validation.yml lists only BASE docs/mirrored-paths.txt
# entries whose head blob equals the new pin's copy, so a carried file is the
# reviewed layer file, never a hand edit.
#
# Exit: 0 = exempt; 1 = not exempt (run the lints); 2 = usage error.
#
# selftest: asserts-failure
set -euo pipefail

# _generator <head-ref> — the known workflow that owns <head-ref>, or nothing.
# _path_ok <generator> <path> — does that workflow write <path>?
_generator() {
    case "$1" in
        bot/plan-locks-sync) echo plan-locks ;;
        bot/agent-layer-bump) echo agent-layer-bump ;;
        bot/perf-baseline-bump-*|bot/perf-baseline-recapture-*)
            # Exactly `<prefix><run id>`: a run id is all digits.
            if [[ "$1" =~ ^bot/perf-baseline-(bump|recapture)-[0-9]+$ ]]; then echo perf-baselines; fi ;;
    esac
}

_mirrored() {  # <path> — is <path> an exact entry of $MIRRORED (if set)?
    [ -n "${MIRRORED:-}" ] || return 1
    [ -n "$(grep -vE '^[[:space:]]*(#|$)' "$MIRRORED" | grep -xF -- "$1")" ]
}

_path_ok() {  # <generator> <path>
    case "$1" in
        plan-locks)       [ "$2" = "docs/plans/active/_plan-locks.generated.md" ] ;;
        agent-layer-bump) [ "$2" = "agent-layer" ] || _mirrored "$2" ;;
        perf-baselines)   [[ "$2" =~ ^docs/perf/baselines/[A-Za-z0-9._-]+\.ci-windows-latest\.json$ ]] ;;
        *) return 1 ;;
    esac
}

decide() {  # <head-ref> <head-repo> <base-repo> <files-file> [<mirrored-file>]
    local ref="$1" head_repo="$2" base_repo="$3" files="$4" gen path n=0
    MIRRORED="${5:-}"
    [ -r "$files" ] || { echo "bot-pr-exempt: cannot read $files" >&2; return 2; }
    if [ -n "$MIRRORED" ] && [ ! -r "$MIRRORED" ]; then
        echo "bot-pr-exempt: cannot read $MIRRORED" >&2; return 2
    fi
    if [ -z "$head_repo" ] || [ "$head_repo" != "$base_repo" ]; then
        echo "bot-pr-exempt: not exempt — head is not from this repository."
        return 1
    fi
    gen="$(_generator "$ref")"
    if [ -z "$gen" ]; then
        echo "bot-pr-exempt: not exempt — '$ref' is not a known workflow-generated branch."
        return 1
    fi
    while IFS= read -r path || [ -n "$path" ]; do
        [ -n "$path" ] || continue
        n=$((n + 1))
        if ! _path_ok "$gen" "$path"; then
            echo "bot-pr-exempt: not exempt — '$ref' ($gen) changes '$path', which that workflow never writes."
            return 1
        fi
    done < "$files"
    if [ "$n" -eq 0 ]; then
        echo "bot-pr-exempt: not exempt — empty changed-file list."
        return 1
    fi
    echo "bot-pr-exempt: exempt — '$ref' is the $gen workflow's branch and changes only its own $n path(s)."
    return 0
}

run_selftest() {
    local tmp rc=0
    tmp="$(mktemp -d)" || return 2
    # shellcheck disable=SC2064  # expand now: $tmp is fixed for this run
    trap "rm -rf '$tmp'" RETURN
    printf '# comment\n\nscripts/dev/test-all.sh\n' > "$tmp/m"
    expect() {  # <want-rc> <label> <ref> <head-repo> <files...>
        local want="$1" label="$2" ref="$3" hr="$4" st; shift 4
        printf '%s\n' "$@" > "$tmp/f"
        decide "$ref" "$hr" "o/r" "$tmp/f" "$tmp/m" >/dev/null && st=0 || st=$?
        [ "$st" -eq "$want" ] || { echo "selftest FAIL: $label — want $want, got $st" >&2; rc=1; }
    }
    expect 0 "plan-locks sync, own file" bot/plan-locks-sync o/r docs/plans/active/_plan-locks.generated.md
    expect 0 "layer bump, gitlink only" bot/agent-layer-bump o/r agent-layer
    expect 0 "perf bump, baselines only" bot/perf-baseline-bump-123 o/r docs/perf/baselines/grid.ci-windows-latest.json
    expect 0 "perf recapture, baselines only" bot/perf-baseline-recapture-9 o/r docs/perf/baselines/a.ci-windows-latest.json docs/perf/baselines/b.ci-windows-latest.json
    expect 1 "arbitrary bot/ name" bot/fix-grid o/r Source/Core/src/Grid.cpp
    expect 1 "known name, product file" bot/plan-locks-sync o/r Source/Core/src/Grid.cpp
    expect 1 "known name, own file + product file" bot/agent-layer-bump o/r agent-layer Source/Core/src/Grid.cpp
    expect 1 "known name, CI change" bot/plan-locks-sync o/r .github/workflows/doc-validation.yml
    expect 1 "fork head" bot/plan-locks-sync fork/r docs/plans/active/_plan-locks.generated.md
    expect 1 "perf branch without a numeric run id" bot/perf-baseline-bump-x o/r docs/perf/baselines/a.ci-windows-latest.json
    expect 1 "perf baseline for another host" bot/perf-baseline-bump-1 o/r docs/perf/baselines/a.dev-box.json
    expect 1 "empty file list" bot/agent-layer-bump o/r
    expect 1 "non-bot branch" claude/x o/r docs/plans/active/_plan-locks.generated.md
    expect 0 "layer bump carrying a mirrored path" bot/agent-layer-bump o/r agent-layer scripts/dev/test-all.sh
    expect 1 "layer bump, unlisted script" bot/agent-layer-bump o/r agent-layer scripts/dev/test-docs.sh
    expect 1 "mirrored path is the layer bump's only" bot/plan-locks-sync o/r scripts/dev/test-all.sh
    expect 1 "comment line is not a path" bot/agent-layer-bump o/r agent-layer "# comment"
    expect 1 "perf name with extra segment" bot/perf-baseline-bump-x-1 o/r docs/perf/baselines/a.ci-windows-latest.json
    [ "$rc" -eq 0 ] && echo "bot-pr-exempt --selftest: PASS (18/18)"
    return "$rc"
}

case "${1:-}" in
    --selftest) run_selftest; exit $? ;;
    -h|--help)  sed -n '2,/^# Exit:/p' "$0"; exit 0 ;;
esac
[ $# -eq 4 ] || [ $# -eq 5 ] || { echo "usage: bot-pr-exempt.sh <head-ref> <head-repo> <base-repo> <changed-files-file> [<mirrored-paths-file>] | --selftest" >&2; exit 2; }
decide "$@"
