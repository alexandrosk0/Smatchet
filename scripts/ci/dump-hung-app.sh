#!/usr/bin/env bash
# dump-hung-app.sh — take a minidump of every app started from one exe that still runs, and print its stacks.
#
# A UI-test driver ends such an app itself, so the evidence has to be taken before it does: ui_test_capture
# (scripts/dev/lib/ui-test-driver.sh) runs this when UI_TEST_HANG_SCRIPT names it. scripts/ci/ui-fixture-suite.sh
# sets that. It ends no process and gives no verdict: it exits 0 whatever it could capture, and says what that was.
#
# Env: UI_TEST_HANG_EXE (the exe), UI_TEST_HANG_KNOWN (process ids that ran before: not this run's),
#      HANG_DUMP_DIR and the other HANG_DUMP_* of scripts/ci/lib/hang-dump.sh.

set -uo pipefail

CI_DIR="$(cd "$(dirname "$0")" && pwd)"
HANG_DUMP_EXE="${UI_TEST_HANG_EXE:?}"
HANG_DUMP_DIR="${HANG_DUMP_DIR:?}"
HANG_DUMP_TAG=dump-hung-app
# shellcheck source=scripts/publish/lib/own-processes.sh
. "$CI_DIR/../publish/lib/own-processes.sh"
# shellcheck source=scripts/ci/lib/hang-dump.sh
. "$CI_DIR/lib/hang-dump.sh"

listed=0
left="$(wait_started_from_gone "$HANG_DUMP_EXE" "${UI_TEST_HANG_KNOWN:-}" 0)" || listed=$?
case "$listed" in
    0) echo "$HANG_DUMP_TAG: no app of this run is still running." ;;
    1)
        echo "$HANG_DUMP_TAG: the app (pid $left) is still running."
        capture_hang_dump "$left"
        echo "$HANG_DUMP_TAG: $dump_note"
        ;;
    *) echo "$HANG_DUMP_TAG: no dump: the processes started from this exe could not be listed." ;;
esac
exit 0
