#!/usr/bin/env bash
# ui-fixture-suite.sh — run the UI tests that need a fixture on a sanitizer build, and judge it.
#
# A UI test that needs a tracker fixture skips in `ui_test.run --all`, and a skip counts as
# passed. So the sanitizer nightly's whole-suite run says nothing about those tests. This script
# runs the drivers that build-and-test.yml's "Bucket-E Jira fixture-backend" job runs, on the
# app it is given. tests/bats/ui_fixture_suite.bats holds DRIVERS to that job's list.
#
# A driver passes when it exits 0 and no app it started printed a sanitizer report. A driver that
# fails is tried once more, for the same reason as in that job (software GL can lose its first
# frame); a report is never tried again, because a clean second run would hide it.
#
# Usage: bash scripts/ci/ui-fixture-suite.sh --exe <path/to/Smatchet.exe>
# Env:   UI_FIXTURE_DRIVER_DIR (tests only: where the drivers are; default scripts/dev)
# Exit:  0 every driver passed · 1 one failed, reported or left no app log · 2 bad usage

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

# shellcheck source=scripts/publish/lib/own-processes.sh
. "$REPO_ROOT/scripts/publish/lib/own-processes.sh"

to_native() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi; }

work="$(mktemp -d)" || { echo "ui-fixture-suite: mktemp -d failed" >&2; exit 1; }
trap 'rm -rf "$work" 2>/dev/null || true' EXIT

# run_driver <attempt dir> <driver> <fixture> <filter>
# The app writes its log to the temp folder, so each attempt gets one of its own.
run_driver() {
    local tmp
    tmp="$(to_native "$1")"
    (
        export TMP="$tmp" TEMP="$tmp" TMPDIR="$tmp" SMATCHET_EXE="$EXE"
        unset SMATCHET_TEST_JIRA_BACKEND_FIXTURE UI_TEST_FILTER SMATCHET_UI_TEST_HOME UI_TEST_STDERR_FILE
        if [ -n "$3" ]; then export SMATCHET_TEST_JIRA_BACKEND_FIXTURE="$FIXTURE_DIR/$3"; fi
        if [ -n "$4" ]; then export UI_TEST_FILTER="$4"; fi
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
        mkdir -p "$dir" || exit 1
        echo "ui-fixture: $name: attempt $attempt/$ATTEMPTS"
        before="$(pids_started_from "$EXE")"
        rc=0
        run_driver "$dir" "$driver" "${fixture:-}" "${filter:-}" || rc=$?
        # An app that outlived its driver must not answer the next one.
        kill_started_from "$EXE" "$before"
        logs=("$dir"/Smatchet-spawn-*.log)
        # With `abort_on_error=0` an app can report and still end with a clean count.
        reports="$(cat "$dir/driver.out" "${logs[@]}" 2>/dev/null \
            | grep -a -A 30 -E 'ERROR: AddressSanitizer|SUMMARY: (Address|UndefinedBehavior)Sanitizer|:[0-9]+:[0-9]+: runtime error: ' \
            | head -n 80 || true)"
        if [ -n "$reports" ]; then
            echo "::error::ui-fixture: $name: a sanitizer report:" >&2
            printf '%s\n' "$reports" >&2
            status=sanitizer
            break
        fi
        if [ ! -f "${logs[0]}" ]; then
            echo "::error::ui-fixture: $name: no app log in its temp folder, so a report could go unseen." >&2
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
