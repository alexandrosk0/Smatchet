#!/usr/bin/env bash
# test-ui-bulk-field-edit.sh — bucket-E driver for the grid's "Set <Field> for N rows..." bulk edit
# (tests/ui/bulk_field_edit.test.cpp, docs/plans/active/bulk-edit-rows.md P1). Generates a 12-issue Jira fixture with a
# priority catalog into the throwaway profile, runs `ui_test.run --name=BulkFieldEdit` against an ephemeral spawn
# and parses the JSON envelope.
#
# Covers through the real UI (right-click menu, popup, confirm button): the menu item's visibility rules, a pick that
# saves every row, the confirm step above 10 rows with uneditable / unchanged rows listed as skipped, the offline
# queue path, and the multi-value (labels) picker: Replace / Add / Remove, the Apply button, Enter in the tick-box
# list. Asserts the backend saw one update per row, the job summary, the summary toast and the kept selection.
#
# Spawn-warmup retry: the headless `--spawn` runner intermittently launches the ephemeral app "cold" and the whole
# queued test set fails 0-of-N (spawn_warmup_deterministic_gate.test.cpp). Retry ONLY on that wipeout signal
# (passed==0 && failed==tested), never on a partial failure.
#
# Exit codes:
#   0 — every test passed
#   1 — at least one test failed (genuine)
#   2 — binary missing OR build had SMATCHET_BUILD_UI_TESTS=OFF

set -euo pipefail

# Shared bucket-E preamble (exe staleness guard, throwaway profile, wedge-proof capture).
# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-ui-test-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"
TEST_PORT="${SMATCHET_TEST_PORT:-58760}"
FILTER="${UI_TEST_FILTER:-BulkFieldEdit}"
MAX_ATTEMPTS="${UI_TEST_WARMUP_RETRIES:-8}"
# Wall-clock budget of one --spawn run. Without --timeout the CLI derives it from the frame count (600 frames ->
# 40 s, ScenarioWaitMs in CliArgCoercion.cpp); this group outgrew that: its tests wait on bulk jobs, and under
# llvmpipe the run passed 40 s on both CI attempts. Kept small enough that one hung run cannot eat the CI job's
# 45-minute cap. UI_TEST_SPAWN_TIMEOUT_MS overrides it (the flag wins over SMATCHET_SPAWN_TIMEOUT_MS).
SPAWN_TIMEOUT_MS="${UI_TEST_SPAWN_TIMEOUT_MS:-240000}"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi

ui_test_require_fresh_exe "$EXE" || exit 2

# A loopback token requirement from the caller's shell would turn the CLI's own calls into 401s.
unset SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK

# Seeded profile: a fresh one shows the Whisper setup banner over the grid and starts read-only.
ui_test_isolate_home --seed

# Native Windows path for both python and the exe (the throwaway dir is an MSYS path under Git Bash).
HOME_NATIVE="$(cygpath -m "$UI_TEST_HOME" 2>/dev/null || echo "$UI_TEST_HOME")"
FIXTURE="$HOME_NATIVE/bulk-edit-rows.json"

# 12 issues: odd keys High (id 2), even keys Medium (id 3). The priority catalog gives the bulk edit its option list;
# summary, duedate, timeoriginalestimate and customfield_10100 are typed fields (text, date, duration, date-time): the
# bulk edit asks for them with the same input their cell editor uses.
"$PY" - "$FIXTURE" <<'PYEOF'
import json
import sys

issues = []
for n in range(1, 13):
    prio = {"name": "High", "id": "2"} if n % 2 == 1 else {"name": "Medium", "id": "3"}
    issues.append({
        "key": "SMAT-%d" % n,
        "fields": {
            "summary": "Bulk edit issue %d" % n,
            "status": {"name": "Open", "id": "1"},
            "priority": prio,
            "assignee": {"displayName": "Alice Tester"},
            # Odd keys carry "alpha", SMAT-2 carries "alpha" and "gamma": the multi-value (labels) cases read them.
            "labels": ["alpha"] if n % 2 == 1 else (["alpha", "gamma"] if n == 2 else []),
            # The typed-value cases (a date field the bulk edit takes as text): odd keys hold a date.
            "duedate": "2026-12-01" if n % 2 == 1 else None,
            # A duration (the Original Estimate id) and a date-time: the bulk edit offers the cell editors' own inputs.
            "timeoriginalestimate": 3600 if n % 2 == 1 else None,
            "customfield_10100": "2026-12-01T09:30:00.000+0000" if n % 2 == 1 else None,
            # SMAT-12 is its own type: editmeta is cached per type, so marking one issue read-only for a field must
            # not turn every other row read-only with it.
            "issuetype": {"name": "Bug" if n == 12 else "Task"},
        },
    })
fixture = {
    "name": "bulk-edit-rows",
    # A key's link (base + key): the key menu's "Copy link" has something to copy.
    "browseUrlBase": "https://tracker.test/browse/",
    "reachability": {"kind": "AuthenticatedReachable", "diagnostic": ""},
    "catalog": {
        "fields": [
            {"id": "priority", "name": "Priority", "family": "SelectSingle", "options": [
                {"id": "1", "value": "Critical"},
                {"id": "2", "value": "High"},
                {"id": "3", "value": "Medium"},
                {"id": "4", "value": "Low"},
                {"id": "5", "value": "Trivial"},
            ]},
            {"id": "status", "name": "Status", "family": "Status", "options": [
                {"id": "1", "value": "Open"},
                {"id": "11", "value": "In Progress"},
                {"id": "21", "value": "Done"},
                {"id": "31", "value": "Closed"},
            ]},
            {"id": "summary", "name": "Summary", "family": "Text", "options": []},
            # One label the tracker lists and no issue carries.
            {"id": "labels", "name": "Labels", "family": "Labels", "options": [{"id": "9", "value": "omega-team"}]},
            {"id": "duedate", "name": "Due date", "family": "Date", "type": "date", "options": []},
            {"id": "timeoriginalestimate", "name": "Original Estimate", "family": "Number", "options": []},
            {"id": "customfield_10100", "name": "Start time", "family": "DateTime", "type": "datetime", "options": []},
        ],
        "components": [],
        "issueTypeMeta": [],
        "users": [],
    },
    "fetches": [{
        "fullSyncCompleted": True,
        "warning": "",
        "fetchError": "",
        "selectedFields": ["summary", "status", "priority", "assignee", "issuetype", "labels", "duedate",
                           "timeoriginalestimate", "customfield_10100"],
        "jiraSearchPages": [{"issues": issues, "isLast": True}],
    }],
    "mutations": {"updateIssueFields": [], "createIssue": []},
}
with open(sys.argv[1], "w", encoding="utf-8") as f:
    json.dump(fixture, f, indent=2)
PYEOF

field() {
    # field <json> <key> — extract data.<key>, default "?".
    echo "$1" | "$PY" -c "import sys,json; d=json.load(sys.stdin); print(d.get('data',{}).get('$2','?'))" 2>/dev/null || echo "?"
}

# ui_test_capture (lib/ui-test-driver.sh): output goes to a FILE under `timeout -k5`, so a --spawn
# child that outlives the CLI cannot hold a `$(...)` pipe open forever (infra
# 2026-12-11-bucket-e-timeout-520-does-not-bound-spawn-child). A killed run prints no envelope and
# fails below like any other. Override the bound via UI_TEST_TIMEOUT; the default is the --timeout budget plus
# 180 s for the spawn's ready / dispatch / quit bounds and slack.
RUN_TIMEOUT="${UI_TEST_TIMEOUT:-$((SPAWN_TIMEOUT_MS / 1000 + 180))}"
PASSED="?"; FAILED="?"; TESTED="?"; LOG="?"
attempt=1
while [ "$attempt" -le "$MAX_ATTEMPTS" ]; do
    PORT=$((TEST_PORT + attempt - 1))
    echo "[test-ui-bulk-field-edit] attempt $attempt/$MAX_ATTEMPTS — launching ephemeral Smatchet (port $PORT)..."
    echo "  fixture: $FIXTURE"
    SMATCHET_TEST_JIRA_BACKEND_FIXTURE="$FIXTURE" ui_test_capture "$RUN_TIMEOUT" \
        "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes --timeout="$SPAWN_TIMEOUT_MS" \
        --mcp-port="$PORT" ${UI_TEST_OUTLOG:+--outLog="$UI_TEST_OUTLOG"}
    RAW_OUTPUT="$UI_TEST_OUTPUT"
    echo "$RAW_OUTPUT" | tail -12
    if ui_test_timed_out; then
        # A killed run is a hang, not a warmup miss: retrying it here would stack up to
        # MAX_ATTEMPTS bounds beside its live orphan. Fail; the CI loop reaps and retries.
        echo "FAIL: ui_test.run was killed at the ${RUN_TIMEOUT}s bound (hung spawn) — not retried in-driver." >&2
        echo "Passed: 0  Failed: 1"
        exit 1
    fi

    JSON_LINE="$(echo "$RAW_OUTPUT" | grep -oE '\{.*\}' | tail -1 || true)"
    if [ -z "$JSON_LINE" ]; then
        echo "  (no JSON envelope this attempt)"
        attempt=$((attempt + 1)); continue
    fi

    PASSED="$(field "$JSON_LINE" passed)"
    FAILED="$(field "$JSON_LINE" failed)"
    TESTED="$(field "$JSON_LINE" tested)"
    LOG="$(field "$JSON_LINE" log)"

    if [ "$LOG" = "build had SMATCHET_BUILD_UI_TESTS=OFF" ]; then
        echo "FAIL: build had SMATCHET_BUILD_UI_TESTS=OFF — rebuild with ninja-ui-test-msvc." >&2
        echo "Passed: 0  Failed: 0"
        exit 2
    fi

    # Whole-suite wipeout (passed==0 && failed==tested && tested>0) == cold-spawn warmup miss → retry.
    if [ "$PASSED" = "0" ] && [ "$FAILED" = "$TESTED" ] && [ "$TESTED" != "0" ] && [ "$TESTED" != "?" ]; then
        echo "  cold-spawn wipeout (0/$TESTED) — retrying warmup..."
        attempt=$((attempt + 1)); continue
    fi
    break
done

echo
echo "Result: tested=$TESTED passed=$PASSED failed=$FAILED log=$LOG"

if [ "$PASSED" = "?" ] || [ "$FAILED" = "?" ]; then
    echo "FAIL: could not extract pass/fail counts after $MAX_ATTEMPTS attempts (spawn-warmup flake)." >&2
    echo "Passed: 0  Failed: 1"
    exit 1
fi

# Both counts must be plain integers: a null / string / negative count would make the
# numeric compares below error out and fall through to exit 0 (fail-open).
ui_test_require_counts "$PASSED" "$FAILED" || exit 1

# Zero-run floor: a run that produces ZERO results must not exit green (filter typo / dropped registration).
if [ "$PASSED" = "0" ] && [ "$FAILED" = "0" ]; then
    echo "FAIL: ui_test.run matched 0 tests for filter '$FILTER' — registration or filter problem." >&2
    echo "Passed: 0  Failed: 1"
    exit 1
fi

echo "Passed: $PASSED  Failed: $FAILED"
if [ "$FAILED" != "0" ]; then
    exit 1
fi
exit 0
