#!/usr/bin/env bash
# plan-lock-gate-recheck.sh — re-run a red `Plan-lock gate` on every open PR.
#
# The gate's verdict depends on the live refs/locks/* table, but it runs only on a
# push. A red whose lock has since been released or has aged out stays red until
# someone re-runs it, and #2213 merged under an override label instead. This re-runs
# the red gate job; the gate decides again. It never changes a verdict itself.
#
# `All checks green` is evaluated again by itself when the gate's new run ends. Only a
# head from before that carries it as a job, which keeps the red it saw: when red, that
# job is re-run after the gate.
#
# Env: GH_TOKEN (actions: write), GITHUB_REPOSITORY (owner/repo), PLAN_LOCK_RECHECK_BASE
#      (base branch, default develop).
# Exit codes: 0 done; 1 a PR could not be read or re-run (the others were still tried);
#             2 usage error, no gh, or the PR list could not be read.

set -uo pipefail

repo="${GITHUB_REPOSITORY:-}"
base="${PLAN_LOCK_RECHECK_BASE:-develop}"
if ! [[ "$repo" =~ ^[A-Za-z0-9._-]+/[A-Za-z0-9._-]+$ ]]; then
    echo "plan-lock-gate-recheck: GITHUB_REPOSITORY must be owner/repo" >&2
    exit 2
fi
if ! command -v gh >/dev/null 2>&1; then
    echo "plan-lock-gate-recheck: gh is not on PATH" >&2
    exit 2
fi

# newest_run <sha> <check name> — "<job id> <red|green|other> <completed_at>" for the
# newest run of that check, empty when it never ran. rc 1 = the checks could not be read.
# Newest is by suite and run id: a queued run has no started_at yet.
newest_run() {
    gh api -X GET "repos/$repo/commits/$1/check-runs" -f check_name="$2" -f filter=latest -F per_page=100 \
        --jq '[.check_runs[] | select(.app.slug == "github-actions")] | sort_by([.check_suite.id, .id]) | last
              | if . == null then empty else
                  (if .status != "completed" then "other"
                   elif .conclusion == "success" then "green"
                   elif (.conclusion | IN("failure", "timed_out", "cancelled")) then "red"
                   else "other" end) as $state
                  | "\(.id) \($state) \(.completed_at // "-")" end'
}

rerun_job() { # <job id>
    [[ "$1" =~ ^[0-9]+$ ]] && gh api -X POST "repos/$repo/actions/jobs/$1/rerun" >/dev/null
}

prs=""
page=1
while :; do
    if ! rows="$(gh api -X GET "repos/$repo/pulls" -f state=open -f base="$base" -F per_page=100 -F page="$page" \
        --jq '.[] | "\(.number) \(.head.sha)"')"; then
        echo "plan-lock-gate-recheck: could not list the open pull requests" >&2
        exit 2
    fi
    [ -n "$rows" ] || break
    prs+="$rows"$'\n'
    [ "$(grep -c . <<<"$rows")" -eq 100 ] || break
    page=$((page + 1))
done

rc=0 seen=0 rerun=0
while read -r pr sha; do
    [ -n "$pr" ] || continue
    seen=$((seen + 1))
    if ! gate="$(newest_run "$sha" "Plan-lock gate")" ||
        ! all="$(newest_run "$sha" "All checks green (block-on-any-red)")"; then
        echo "::warning::#$pr: could not read its checks" >&2
        rc=1
        continue
    fi
    read -r gate_id gate_state gate_done <<<"$gate"
    read -r all_id all_state all_done <<<"$all"
    case "$gate_state" in
        red)
            if ! rerun_job "$gate_id"; then
                # GitHub refuses a re-run once the original is 30 days old.
                echo "::warning::#$pr: could not re-run Plan-lock gate job $gate_id; push to the PR to run it again" >&2
                rc=1
                continue
            fi
            rerun=$((rerun + 1))
            echo "#$pr: re-ran the red Plan-lock gate (job $gate_id)"
            ;;
        green)
            # Red since before the gate went green: it kept a verdict that is out of date
            # (the gate was re-run by hand, or this job's second re-run failed last time).
            [[ "$all_done" < "$gate_done" ]] || continue
            ;;
        *) continue ;;
    esac
    if [ "$all_state" = red ] && ! rerun_job "$all_id"; then
        echo "::warning::#$pr: could not re-run All checks green job $all_id" >&2
        rc=1
    fi
done <<<"$prs"

echo "plan-lock-gate-recheck: $seen open PR(s), $rerun red gate(s) re-run"
exit "$rc"
