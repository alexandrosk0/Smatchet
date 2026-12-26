#!/usr/bin/env bash
# run-release-ui-suite.sh — run the whole UI test suite on a Release/LTO build and judge it.
#
# The UI test engine is not compiled into the exe that ships, so the suite cannot run on it.
# release.yml (job verify-release-tests) builds a sibling with the same Release/LTO settings and
# the test code enabled (preset ninja-publish-ui-test-msvc), and this script runs the suite there.
#
# Same mechanics as the "Bucket-E UI tests" lane of build-and-test.yml: `ui_test.run --all
# --spawn`, each attempt in a fresh profile and under a hard time bound, counts read by
# scripts/ci/bucket-e-parse-counts.py. One difference: nothing is masked. The run passes only
# when at least one test ran and none failed.
#
# A collapse (no test ran: the software GL context did not come up) is retried, because it says
# nothing about the build. A run in which tests ran and some failed is never retried.
#
# Usage: bash scripts/publish/run-release-ui-suite.sh --exe <path/to/Smatchet.exe>
# Env:   RELEASE_UI_ATTEMPTS (default 3), RELEASE_UI_ATTEMPT_SECS (1080), RELEASE_UI_DEADLINE_MS (960000)
# Exit:  0 passed · 1 failed or never ran · 2 bad usage

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

EXE=""
while [ $# -gt 0 ]; do
    case "$1" in
        --exe)
            [ $# -ge 2 ] || { echo "run-release-ui-suite: --exe needs a value" >&2; exit 2; }
            EXE="$2"
            shift 2
            ;;
        *)
            echo "run-release-ui-suite: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done
[ -n "$EXE" ] || { echo "Usage: run-release-ui-suite.sh --exe <path/to/Smatchet.exe>" >&2; exit 2; }
if [ ! -f "$EXE" ]; then
    echo "run-release-ui-suite: $EXE not found. Build it: cmake --build --preset ninja-publish-ui-test-msvc" >&2
    exit 1
fi
EXE="$(cd "$(dirname "$EXE")" && pwd)/$(basename "$EXE")"

ATTEMPTS="${RELEASE_UI_ATTEMPTS:-3}"
ATTEMPT_SECS="${RELEASE_UI_ATTEMPT_SECS:-1080}"
DEADLINE_MS="${RELEASE_UI_DEADLINE_MS:-960000}"
PY="${PYTHON:-python}"

# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$REPO_ROOT/scripts/dev/lib/ui-test-driver.sh"
# shellcheck source=scripts/publish/lib/own-processes.sh
. "$REPO_ROOT/scripts/publish/lib/own-processes.sh"
export UI_TEST_TAG=release-ui

to_native() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi; }

status=broken
passed=0
failed=0
attempt=0
# An endpoint inherited from the caller's shell would point the CLI at their instance.
unset SMATCHET_MCP_HOST SMATCHET_MCP_PORT
attempt_log="$(mktemp)" || { echo "run-release-ui-suite: mktemp failed" >&2; exit 1; }
trap 'rm -f "$attempt_log"' EXIT
while [ "$attempt" -lt "$ATTEMPTS" ]; do
    attempt=$((attempt + 1))
    home="$(mktemp -d)" || { echo "run-release-ui-suite: mktemp -d failed" >&2; exit 1; }
    home_native="$(to_native "$home")"
    before="$(pids_started_from "$EXE")"
    echo "release-ui: attempt $attempt/$ATTEMPTS: ui_test.run --all --timeout=$DEADLINE_MS --spawn --yes"
    SMATCHET_USER_DATA="$home_native" SMATCHET_DB_PATH="$home_native/Smatchet_LocalCache.sqlite" \
        ui_test_capture "$ATTEMPT_SECS" "$EXE" cmd ui_test.run --all --frames=5400 --timeout="$DEADLINE_MS" --spawn --yes
    rc="$UI_TEST_RC"
    out="$UI_TEST_OUTPUT"
    if ui_test_timed_out; then
        echo "release-ui: attempt $attempt hit the ${ATTEMPT_SECS}s bound; its process tree was killed."
    fi
    # The --spawn child detaches, so the bound above does not reach it. End what this attempt
    # started from this exe and nothing else.
    kill_started_from "$EXE" "$before"
    printf '%s\n' "$out" | tail -n 60
    # The CLI prints an arrow after "stderr"; which arrow is not this script's business.
    childlog="$(printf '%s\n' "$out" | sed -n 's/.*\[spawn\] child stdout\/stderr[^A-Za-z/]*//p' | tail -n 1 | tr -d '\r')"
    if [ -n "$childlog" ] && [ -f "$childlog" ]; then
        echo "--- last lines of the child log ($childlog)"
        tail -n 40 "$childlog" || true
    fi
    parsed="$(printf '%s' "$out" | "$PY" "$REPO_ROOT/scripts/ci/bucket-e-parse-counts.py" --childlog "$childlog" || true)"
    parsed="${parsed//$'\r'/}"
    rm -rf "$home" 2>/dev/null || true
    printf '%s\n' "$out" > "$attempt_log"
    case "$parsed" in
        *[!0-9\ ]* | "" | *\ *\ *) passed=0; failed=0; status=broken ;;
        *\ *)
            passed="${parsed%% *}"
            failed="${parsed##* }"
            # --spawn uses an instance that is already listening when there is one. Its counts
            # are not this build's, so they are no result, and trying again would ask it again.
            if ! spawned_own_instance "$attempt_log"; then
                echo "::error::release-ui: counts came back, but the CLI did not start its own instance: a Smatchet that was already running answered. Close it and run again." >&2
                exit 1
            fi
            # A counted failure is a result, never a reason to try again: only an
            # attempt that ran no test at all is broken.
            if [ "$failed" -ne 0 ]; then
                status=fail
            elif [ "$passed" -eq 0 ]; then
                status=broken
            elif [ "$rc" -ne 0 ]; then
                status=fail
            else
                status=ok
            fi
            ;;
        *) passed=0; failed=0; status=broken ;;
    esac
    echo "release-ui: attempt $attempt/$ATTEMPTS: status=$status passed=$passed failed=$failed exit=$rc"
    [ "$status" = broken ] || break
done

case "$status" in
    ok)
        echo "release-ui: OK, $passed test(s) passed on the Release/LTO build."
        exit 0
        ;;
    fail)
        echo "release-ui: FAILED, $failed of $((passed + failed)) test(s) failed on the Release/LTO build (exit $rc)." >&2
        echo "A test that passes in CI and fails here differs by optimisation or LTO: reproduce with" >&2
        echo "cmake --preset ninja-publish-ui-test-msvc, fix it on develop, and tag a new commit." >&2
        exit 1
        ;;
    *)
        echo "release-ui: the suite never ran in $ATTEMPTS attempt(s) (no test count). The exe did not start or" >&2
        echo "no GL context came up; this is not a pass. Read the child log above, then re-run the job." >&2
        exit 1
        ;;
esac
