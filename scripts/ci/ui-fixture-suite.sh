#!/usr/bin/env bash
# ui-fixture-suite.sh — run the UI tests that need a fixture on a sanitizer build, and judge it.
#
# A UI test that needs a tracker fixture skips in `ui_test.run --all`, and a skip counts as
# passed. So the sanitizer nightly's whole-suite run says nothing about those tests. This script
# runs the drivers that build-and-test.yml's "Bucket-E Jira fixture-backend" job runs, on the
# app it is given. tests/bats/ui_fixture_suite.bats holds DRIVERS to that job's list.
#
# A driver passes when it exits 0, neither the apps it started nor the CLI printed a sanitizer
# report, and every app ended by itself. A failed driver is tried once more, for the same reason
# as in that job (software GL can lose its first frame). A report, a crash and an app that hangs
# in a test or does not exit are never tried again, because a clean second run would hide them.
# An app that did not come up in time is: a slow runner does that too.
#
# Usage: bash scripts/ci/ui-fixture-suite.sh --exe <path/to/Smatchet.exe>
# Env:   UI_FIXTURE_DRIVER_DIR (tests only: where the drivers are; default scripts/dev)
#        UI_TEST_EXIT_SECS (how long an app may take to shut down; default 120)
# Exit:  0 every driver passed · 1 at least one did not · 2 bad usage

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
cd "$REPO_ROOT" || exit 2

# <driver>[|<fixture>|<filter>]. A driver without a fixture sets its own.
DRIVERS=(
    "test-ui-jira-deterministic-backend|basic-grid.json|JiraDeterministic"
    "test-ui-jira-deterministic-backend|parent-hierarchy-grid.json|GridParentHierarchyDeepChain"
    test-ui-grid-search-apply
    test-ui-grid-pane-windows
    test-ui-left-view-history
    test-ui-bulk-field-edit
    test-ui-grid-spreadsheet
    test-ui-data-dependent-windows
    test-ui-jira-link-gesture
    test-ui-offline-conflict-modal
    test-ui-window-relaunch
    test-ui-startup-config-toast
    test-ui-contract-app-profile
    test-ui-lua-run-limits
    test-ui-description-composer
    test-ui-linear-deterministic-backend
    test-ui-attachment-draft-row
    test-ui-attachment-comments
    test-ui-attachment-end-to-end
    test-ui-offline-first
)

EXE=""
while [ $# -gt 0 ]; do
    case "$1" in
        --exe)
            [ $# -ge 2 ] || { echo "ui-fixture-suite: --exe needs a value" >&2; exit 2; }
            EXE="$2"
            shift 2
            ;;
        *)
            echo "ui-fixture-suite: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done
[ -n "$EXE" ] || { echo "Usage: ui-fixture-suite.sh --exe <path/to/Smatchet.exe>" >&2; exit 2; }
[ -f "$EXE" ] || { echo "ui-fixture-suite: $EXE not found" >&2; exit 2; }
EXE="$(cd "$(dirname "$EXE")" && pwd)/$(basename "$EXE")"

DRIVER_DIR="${UI_FIXTURE_DRIVER_DIR:-scripts/dev}"
FIXTURE_DIR=tests/fixtures/jira_backend
ATTEMPTS=2
# The drivers' own limits fit the normal build. Run 52505953764 (MSVC ASan, on a slow runner) needed
# more than the 120 s of test-ui-offline-first, twice. The outer limit is longer than the CLI's, so the
# CLI ends a run that is too slow and says so.
SPAWN_LIMIT_MS=360000
OUTER_LIMIT_SECS=480

# shellcheck source=scripts/publish/lib/own-processes.sh
. "$REPO_ROOT/scripts/publish/lib/own-processes.sh"

to_native() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi; }

work="$(mktemp -d)" || { echo "ui-fixture-suite: mktemp -d failed" >&2; exit 1; }
trap 'rm -rf "$work" 2>/dev/null || true' EXIT
SANITIZER_REPORT='ERROR: AddressSanitizer|SUMMARY: (Address|UndefinedBehavior)Sanitizer|:[0-9]+:[0-9]+: runtime error: '
# What the CLI (CliDispatch.cpp) says when an app that had come up gives no result.
NO_RESULT='scenario did not finish within expected time|no answer within [0-9]+ s|command dispatch failed after launch'

# run_driver <attempt dir> <driver> <fixture> <filter>
# The app writes its log to the temp folder, so each attempt gets one of its own.
run_driver() {
    local tmp
    tmp="$(to_native "$1")"
    (
        export TMP="$tmp" TEMP="$tmp" TMPDIR="$tmp" SMATCHET_EXE="$EXE" UI_TEST_CAPTURE_DIR="$1/captures"
        unset SMATCHET_TEST_JIRA_BACKEND_FIXTURE UI_TEST_FILTER SMATCHET_UI_TEST_HOME UI_TEST_STDERR_FILE
        if [ -n "$3" ]; then export SMATCHET_TEST_JIRA_BACKEND_FIXTURE="$FIXTURE_DIR/$3"; fi
        if [ -n "$4" ]; then export UI_TEST_FILTER="$4"; fi
        # Each driver reads one of the first three.
        export SMATCHET_SPAWN_TIMEOUT_MS="$SPAWN_LIMIT_MS" UI_TEST_SPAWN_TIMEOUT_MS="$SPAWN_LIMIT_MS"
        export UI_TEST_CLI_TIMEOUT_MS="$SPAWN_LIMIT_MS" UI_TEST_TIMEOUT="$OUTER_LIMIT_SECS"
        bash "$DRIVER_DIR/$2.sh"
    ) 2>&1 | tee "$1/driver.out"
    return "${PIPESTATUS[0]}"
}

passed=0
bad=()
for entry in "${DRIVERS[@]}"; do
    IFS='|' read -r driver fixture filter <<<"$entry"
    name="$driver${filter:+ ($filter)}"
    status=fail
    for ((attempt = 1; attempt <= ATTEMPTS; ++attempt)); do
        dir="$work/$driver-$filter-$attempt"
        mkdir -p "$dir/captures" || exit 1
        echo "ui-fixture: $name: attempt $attempt/$ATTEMPTS"
        before="$(pids_started_from "$EXE")"
        rc=0
        run_driver "$dir" "$driver" "${fixture:-}" "${filter:-}" || rc=$?
        # An app that outlived its driver must not answer the next one.
        kill_started_from "$EXE" "$before"
        # A driver prints only the tail of what the CLI said; the captures have all of it.
        cat "$dir"/captures/capture-* >"$dir/cli.out" 2>/dev/null || true
        logs=("$dir"/Smatchet-spawn-*.log)
        launches="$(grep -ac '^\[spawn\] launching ephemeral instance on port ' "$dir/cli.out")"
        # With `abort_on_error=0` an app can report and still end with a clean count.
        reports="$(cat "$dir/driver.out" "$dir/cli.out" "${logs[@]}" 2>/dev/null \
            | grep -a -A 30 -E "$SANITIZER_REPORT" | head -n 80 || true)"
        if [ -n "$reports" ]; then
            echo "::error::ui-fixture: $name: a sanitizer report:" >&2
            printf '%s\n' "$reports" >&2
            status=sanitizer
            break
        fi
        if grep -aqE '"code" *: *"child-died"' "$dir/cli.out"; then
            echo "::error::ui-fixture: $name: an app died (exit $rc); the end of what the CLI said and of the app's log:" >&2
            tail -q -n 40 "$dir/cli.out" "${logs[@]}" >&2 || true
            status=crash
            break
        fi
        if grep -aq '^\[ui-test\] the app had not exited' "$dir/cli.out"; then
            echo "::error::ui-fixture: $name: $(grep -a '^\[ui-test\] the app had not exited' "$dir/cli.out" | head -n 1)" >&2
            status=hung
            break
        fi
        # The app came up and then did not answer or finish, or the outer limit ended the CLI.
        if grep -aqE "$NO_RESULT" "$dir/cli.out" \
            || grep -aqE 'WARN: hard timeout — .* was killed' "$dir/driver.out"; then
            echo "::error::ui-fixture: $name: a run gave no result; the end of the app's log:" >&2
            tail -q -n 40 "${logs[@]}" >&2 || true
            status="timeout"
            break
        fi
        if [ ! -f "${logs[0]}" ] || [ "${#logs[@]}" -ne "$launches" ]; then
            echo "::error::ui-fixture: $name: $launches app launches, and their logs are not all in its temp folder: a report could go unseen." >&2
            status=nolog
            break
        fi
        if [ "$rc" -eq 0 ]; then
            status=ok
            break
        fi
        echo "ui-fixture: $name: failed (exit $rc); the end of the app's log:"
        tail -q -n 40 "${logs[@]}" || true
        # Exit 2 is a missing exe, feature or fixture; a second try cannot change it.
        [ "$rc" -ne 2 ] || break
    done
    echo "ui-fixture: $name: status=$status"
    if [ "$status" = ok ]; then passed=$((passed + 1)); else bad+=("$name [$status]"); fi
done

echo "ui-fixture: $passed of ${#DRIVERS[@]} driver runs passed on the sanitizer build."
if [ "${#bad[@]}" -gt 0 ]; then
    printf 'ui-fixture: FAILED: %s\n' "${bad[@]}" >&2
    exit 1
fi
exit 0
