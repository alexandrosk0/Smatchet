#!/usr/bin/env bash
# test-cmd-operator-token.sh — who receives the saved MCP token when `cmd` attaches to a running app.
#
# A stand-in listener holds the default port and writes down the token of every request. The token stays home when
# nothing ties the default port to this profile (no instance.json, or one whose process is gone). It is sent when a
# running process is recorded on the port, when the user names the port, and with --mcp-send-token.
#
# The policy itself is tests/Core/CliMcpTokenPolicy.test.cpp; this asks the real app. CI runs it through
# test-spawn-outcome.sh.
#
# Exit codes: 0 — all of it holds; 1 — it does not, or the default port is taken; 2 — binary missing.

set -euo pipefail

# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-iter-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"
PASS=0
FAIL=0

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-iter-msvc --target SmatchetStandalone" >&2
    echo "Passed: 0  Failed: 0"
    exit 2
fi

to_native() { # a path as a Windows program reads it
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -m "$1"
    else
        printf '%s' "$1"
    fi
}

LISTENER_PID=""
PROFILE="$(mktemp -d 2>/dev/null || mktemp -d -t smatchet-operator-token)"
# Windows refuses to delete a file that is still open: that must not fail a passing run.
cleanup() {
    [ -z "$LISTENER_PID" ] || kill "$LISTENER_PID" 2>/dev/null || true
    rm -rf "$PROFILE" 2>/dev/null || true
}
trap cleanup EXIT

CONFIGURED_TOKEN="operator-token-of-this-test"
printf '{"mcp_auth_token": "%s", "mcp_require_token_on_loopback": true}\n' "$CONFIGURED_TOKEN" \
    > "$PROFILE/smatchet_config.json"
SMATCHET_USER_DATA="$(to_native "$PROFILE")"
export SMATCHET_USER_DATA
# The caller's own cache path would win over the throwaway profile, and a spawn token over the saved one.
unset SMATCHET_DB_PATH SMATCHET_MCP_SPAWN_TOKEN SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK
unset SMATCHET_MCP_PORT SMATCHET_MCP_HOST
DEFAULT_PORT=42360 # SmatchetDefaults::Mcp::kDefaultPort
SEEN="$PROFILE/seen-tokens.txt"
LISTENER_READY="$PROFILE/listener-pid.txt"
cat > "$PROFILE/listener.py" <<'PY'
import http.server
import os
import sys

port, seen, ready = int(sys.argv[1]), sys.argv[2], sys.argv[3]


class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        self.rfile.read(int(self.headers.get("Content-Length", "0")))
        with open(seen, "a") as out:
            out.write((self.headers.get("X-Smatchet-Token") or "none") + "\n")
        self.send_response(401)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def log_message(self, *args):
        pass


server = http.server.HTTPServer(("127.0.0.1", port), Handler)
with open(ready + ".tmp", "w") as out:
    out.write(str(os.getpid()))
os.replace(ready + ".tmp", ready)
server.serve_forever()
PY
"$PY" "$(to_native "$PROFILE/listener.py")" "$DEFAULT_PORT" "$(to_native "$SEEN")" "$(to_native "$LISTENER_READY")" &
LISTENER_PID=$!
for _ in $(seq 1 50); do
    [ ! -f "$LISTENER_READY" ] || break
    sleep 0.2
done

# expect_token <label> <expected token or none> <cmd flags...>
expect_token() {
    local label="$1" expected="$2" got
    shift 2
    : > "$SEEN"
    ui_test_capture 30 "$EXE" cmd app.version "$@"
    got="$(tr -d '\r' < "$SEEN")"
    if ! ui_test_timed_out && [ "$got" = "$expected" ]; then
        echo "PASS ($label)"
        PASS=$((PASS + 1))
    else
        # Never print a token that is not this script's own throwaway one.
        echo "FAIL ($label): the listener did not see what it should." >&2
        echo "$UI_TEST_OUTPUT" | tail -10 >&2
        FAIL=$((FAIL + 1))
    fi
}

if [ ! -f "$LISTENER_READY" ]; then
    echo "FAIL: no stand-in listener on port $DEFAULT_PORT. Close a Smatchet that uses it and run again." >&2
    FAIL=$((FAIL + 1))
else
    expect_token "default port, no instance.json: token withheld" none
    case "$UI_TEST_OUTPUT" in
    *"--mcp-port"*)
        echo "PASS (the refusal says how to send the token)"
        PASS=$((PASS + 1))
        ;;
    *)
        echo "FAIL (the refusal does not say how to send the token)" >&2
        FAIL=$((FAIL + 1))
        ;;
    esac
    # From python, not $!: under Git Bash that is not the process id Windows knows.
    GONE_PID="$("$PY" -c 'import os; print(os.getpid())' | tr -d '\r')"
    printf '{"pid":%s,"port":%s}' "$GONE_PID" "$DEFAULT_PORT" > "$PROFILE/instance.json"
    expect_token "instance.json of a process that is gone: token withheld" none
    printf '{"pid":%s,"port":%s}' "$(cat "$LISTENER_READY")" "$DEFAULT_PORT" > "$PROFILE/instance.json"
    expect_token "instance.json of a running process: token sent" "$CONFIGURED_TOKEN"
    rm -f "$PROFILE/instance.json"
    expect_token "port named by the user: token sent" "$CONFIGURED_TOKEN" --mcp-port="$DEFAULT_PORT"
    expect_token "--mcp-host=localhost reaches 127.0.0.1" "$CONFIGURED_TOKEN" --mcp-host=localhost --mcp-port="$DEFAULT_PORT"
    expect_token "--mcp-send-token on the default port: token sent" "$CONFIGURED_TOKEN" --mcp-send-token
fi

echo "Passed: $PASS  Failed: $FAIL"
[ "$FAIL" -eq 0 ]
