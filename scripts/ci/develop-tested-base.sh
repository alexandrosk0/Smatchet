#!/usr/bin/env bash
# scripts/ci/develop-tested-base.sh — the commit a develop push has to be compared with.
#
# Usage:
#   GH_TOKEN=... REPO=owner/name bash scripts/ci/develop-tested-base.sh <before>
#
# <before> is the develop tip the push moved (github.event.before). Run from inside the
# repository, with HEAD at the pushed commit and the full history present.
#
# A develop push that waits for an earlier run is cancelled when a newer push arrives, so
# <before> may never have been tested. Comparing with it would hide its changes: after an
# overtaken C++ commit, a documents-only push would skip every build, and no run would ever
# have built that C++. So this prints the newest commit, from <before> backwards, whose own
# push run of build-and-test.yml succeeded. Any other commit is passed over, a failed run
# included: when one job fails, the lanes that need it are skipped, so a failed run does not
# say which lanes ran. A lane that a successful run skipped had nothing to test since the base
# that run used, so nothing is lost from one base to the next.
#
# Prints one commit id and exits 0. Exits 1 and prints nothing on stdout when it cannot
# tell (the API does not answer, <before> is not in HEAD's history, no such commit within
# reach); the caller then runs every lane. Exits 2 on a usage error.
#
# Tests: tests/bats/develop_push_overtake.bats.
set -uo pipefail

# How far back to look: as many commits as one page of the runs listing can cover.
MAX_COMMITS=100

if [ "$#" -ne 1 ] || ! [[ "$1" =~ ^[0-9a-f]{40}$ ]] || [ -z "${REPO:-}" ]; then
    echo "usage: REPO=owner/name develop-tested-base.sh <full commit id>" >&2
    exit 2
fi
before="$1"

if ! git merge-base --is-ancestor "$before" HEAD 2>/dev/null; then
    echo "develop-tested-base: $before is not in the history of HEAD" >&2
    exit 1
fi

tested=""
for attempt in 1 2 3; do
    if tested="$(timeout 20 gh api \
        "repos/$REPO/actions/workflows/build-and-test.yml/runs?branch=develop&event=push&status=completed&per_page=$MAX_COMMITS" \
        --jq '.workflow_runs[] | select(.conclusion == "success") | .head_sha')"; then
        break
    fi
    tested=""
    echo "develop-tested-base: reading the develop runs, attempt $attempt of 3 failed" >&2
done

# First parents only: those are the commits develop itself pointed at.
while IFS= read -r sha; do
    if [ -n "$sha" ] && grep -Fxq -- "$sha" <<<"$tested"; then
        [ "$sha" = "$before" ] || echo "develop-tested-base: $before has no successful run; comparing with $sha" >&2
        printf '%s\n' "$sha"
        exit 0
    fi
done < <(git rev-list --first-parent --max-count="$MAX_COMMITS" "$before" 2>/dev/null)

echo "develop-tested-base: no successful develop run found in the last $MAX_COMMITS commits" >&2
exit 1
