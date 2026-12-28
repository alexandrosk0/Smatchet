#!/usr/bin/env bash
# nightly-issue.sh — open the tracking issue for a scheduled lane's failure, or add to it.
#
# One open issue per title: a recurrence becomes a comment on it. The release gate reads these
# issues (scripts/publish/release-gate.json § finding_issues): while one is open, a release is
# refused, so the title must begin with one of the prefixes listed there
# (release-workflow-lint.py checks every title a required workflow passes in).
#
# Filing is best effort by design: the lane has already failed and its red check is the
# verdict. A failure here is printed as a warning and does not change the exit code.
#
# Usage: bash scripts/ci/nightly-issue.sh --title <title> --label <label> --body <text>
# Env:   GH_TOKEN (required by gh), RUN_URL (required: named in the recurrence comment)
# Exit:  0 always, except 2 on bad usage

set -uo pipefail

usage() { echo "nightly-issue: $1" >&2; exit 2; }

title=""
label=""
body=""
while [ $# -gt 0 ]; do
    [ $# -ge 2 ] || usage "$1 needs a value"
    case "$1" in
        --title) title="$2" ;;
        --label) label="$2" ;;
        --body) body="$2" ;;
        *) usage "unknown argument: $1" ;;
    esac
    shift 2
done
[ -n "$title" ] && [ -n "$label" ] && [ -n "$body" ] || usage "--title, --label and --body are all required"
[ -n "${RUN_URL:-}" ] || usage "RUN_URL is not set"

warn() { echo "::warning::nightly-issue: $1 The lane's own failure stands; file or update the issue by hand: $title"; }

# The search is a fuzzy match, so the exact title is compared here.
if ! listed="$(gh issue list --state open --label "$label" --search "\"$title\" in:title" --limit 50 \
                 --json number,title 2>&1)"; then
    warn "could not list open issues (${listed:0:200})."
    exit 0
fi
existing="$(printf '%s' "$listed" | TITLE="$title" jq -r '[.[] | select(.title == env.TITLE) | .number][0] // empty' 2>/dev/null)" || existing=""
if [[ "$existing" =~ ^[0-9]+$ ]]; then
    if gh issue comment "$existing" --body "Recurred: ${RUN_URL}" >/dev/null; then
        echo "nightly-issue: recurrence noted on #$existing"
    else
        warn "could not comment on #$existing."
    fi
elif gh issue create --title "$title" --label "$label" --body "$body" >/dev/null; then
    echo "nightly-issue: opened \"$title\""
else
    warn "could not create the issue."
fi
exit 0
