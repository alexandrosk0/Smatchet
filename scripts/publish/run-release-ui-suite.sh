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
# nothing about the build. A run in which tests ran and some failed is never retried, and
# neither is one that began a test and ended without counts.
#
# The CLI waits 10 s for the app to exit and then answers ok. This script waits on, so that a
# sanitizer can still report, and counts an app that stays as a failure.
#
# Usage: bash scripts/publish/run-release-ui-suite.sh --exe <path/to/Smatchet.exe>
# Env:   RELEASE_UI_ATTEMPTS (default 3), RELEASE_UI_ATTEMPT_SECS (1080), RELEASE_UI_DEADLINE_MS (960000),
#        RELEASE_UI_EXIT_SECS (how long the app may take to exit after the CLI returned; default 120),
#        RELEASE_UI_BUILD_LABEL (what the verdict lines call the build; default "the Release/LTO build":
#        sanitizer-nightly.yml runs the same suite on a sanitizer build and says so)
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
EXIT_SECS="${RELEASE_UI_EXIT_SECS:-120}"
if ! [[ "$EXIT_SECS" =~ ^[1-9][0-9]{0,3}$ ]]; then
    echo "run-release-ui-suite: RELEASE_UI_EXIT_SECS must be 1..9999, got '$EXIT_SECS'" >&2
    exit 2
fi
PY="${PYTHON:-python}"
BUILD_LABEL="${RELEASE_UI_BUILD_LABEL:-the Release/LTO build}"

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
# The spawn marker and the child-log path arrive on stderr, and this script reads both from the
# combined capture: a caller's UI_TEST_STDERR_FILE would send them elsewhere.
unset UI_TEST_STDERR_FILE
attempt_log="$(mktemp)" || { echo "run-release-ui-suite: mktemp failed" >&2; exit 1; }
trap 'rm -f "$attempt_log" "$attempt_log.child"' EXIT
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
    # The CLI ended an app that refused the request, so its own way out was not checked. Said, not judged.
    if printf '%s\n' "$out" | grep -a -q '^\[spawn\] WARN: app.quit was refused'; then
        echo "release-ui: the app refused app.quit in attempt $attempt and was stopped; how it exits by itself was not checked."
    fi
    exit_hung=""
    if printf '%s\n' "$out" | grep -a -q '^\[spawn\] WARN: '; then
        # The CLI left the app running. Let it finish before the kill below.
        left="$(wait_started_from_gone "$EXE" "$before" "$EXIT_SECS")" || exit_hung="$left"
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
    printf '%s\n' "$out" > "$attempt_log"
    # The child log may live in the profile that is removed next; keep what the check below reads.
    childlog_copy=""
    if [ -n "$childlog" ] && [ -f "$childlog" ]; then
        childlog_copy="$attempt_log.child"
        grep -E "^\[[0-9]+\] Test: '" "$childlog" 2>/dev/null | head -n 1 > "$childlog_copy" || true
    fi
    # A sanitizer's report in the output or the child log is a failure whatever the counts say:
    # with `abort_on_error=0` the app can report and carry on to a clean count. (No report can
    # appear on the Release/LTO build, which has no sanitizer.)
    sanitizer_lines="$( { cat "$attempt_log"; [ -z "$childlog" ] || [ ! -f "$childlog" ] || cat "$childlog"; } \
        | grep -a -E "$(sanitizer_report_pattern)" \
        | head -n 20 || true)"
    rm -rf "$home" 2>/dev/null || true
    # No counts, but the test engine had begun a test: the run died or was killed part-way.
    # That is not a collapse, and a later clean attempt must not hide it.
    started=0
    if grep -Eq "^\[[0-9]+\] Test: '" "$attempt_log" 2>/dev/null \
        || { [ -n "$childlog_copy" ] && grep -Eq "^\[[0-9]+\] Test: '" "$childlog_copy" 2>/dev/null; }; then
        started=1
    fi
    case "$parsed" in
        *[!0-9\ ]* | "" | *\ *\ *)
            passed=0
            failed=0
            status=broken
            if [ "$started" -eq 1 ]; then status=cutshort; fi
            ;;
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
        *)
            passed=0
            failed=0
            status=broken
            if [ "$started" -eq 1 ]; then status=cutshort; fi
            ;;
    esac
    if [ -n "$exit_hung" ] && [ "$status" = ok ]; then status=hung; fi
    if [ -n "$sanitizer_lines" ]; then
        echo "::error::release-ui: a sanitizer report is in the output of attempt $attempt:" >&2
        printf '%s\n' "$sanitizer_lines" >&2
        status=sanitizer
    fi
    echo "release-ui: attempt $attempt/$ATTEMPTS: status=$status passed=$passed failed=$failed exit=$rc"
    [ "$status" = broken ] || break
done

case "$status" in
    ok)
        echo "release-ui: OK, $passed test(s) passed on $BUILD_LABEL."
        exit 0
        ;;
    sanitizer)
        echo "release-ui: FAILED, a sanitizer reported an error on $BUILD_LABEL (lines above). Not retried." >&2
        exit 1
        ;;
    hung)
        echo "release-ui: FAILED, the tests passed on $BUILD_LABEL but the app (process $exit_hung) had not exited" >&2
        echo "$EXIT_SECS s after the CLI returned, or its processes could not be listed. Not retried." >&2
        exit 1
        ;;
    cutshort)
        echo "release-ui: FAILED, attempt $attempt began running tests and ended without a result (exit $rc): it crashed," >&2
        echo "hung past the bound or was killed part-way. That is not retried: a later clean attempt would hide it." >&2
        exit 1
        ;;
    fail)
        echo "release-ui: FAILED, $failed of $((passed + failed)) test(s) failed on $BUILD_LABEL (exit $rc)." >&2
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
