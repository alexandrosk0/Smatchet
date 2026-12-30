#!/usr/bin/env bats
#
# dependency_downloads.bats — a configure step gives up on a dead download, and the bill of
# materials still names every dependency that is pinned as an archive.
#
# System under test: cmake/SmatchetThirdParty.cmake (smatchet_limit_stalled_git_transfers and the
# archive pins), its call in the root CMakeLists.txt, and scripts/dev/gen-sbom.py.
#
# selftest: asserts-failure — the silent-server case asserts the clone fails, and the SBOM cases
# assert a non-zero exit when a pin value is missing.
#
# Bucket A (CLI). Requires: bash, bats, cmake, git, python3. No network: the server is local.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    MODULE="$REPO_ROOT/cmake/SmatchetThirdParty.cmake"
    W="$BATS_TEST_TMPDIR"
    unset GIT_HTTP_LOW_SPEED_LIMIT GIT_HTTP_LOW_SPEED_TIME
    # The local server must be reached directly.
    unset http_proxy https_proxy HTTP_PROXY HTTPS_PROXY ALL_PROXY all_proxy
    SERVER_PID=""
}

teardown() {
    [ -z "$SERVER_PID" ] || kill "$SERVER_PID" 2>/dev/null || true
}

# _limits — print the two variables as a child process of a configure sees them.
_limits() {
    cat > "$W/limits.cmake" <<CMAKE
include("$MODULE")
smatchet_limit_stalled_git_transfers()
execute_process(COMMAND "\${CMAKE_COMMAND}" -E environment OUTPUT_VARIABLE _env)
string(REGEX MATCHALL "GIT_HTTP_LOW_SPEED_[A-Z]+=[0-9]+" _found "\${_env}")
list(SORT _found)
message(STATUS "limits: \${_found} end")
CMAKE
    cmake -P "$W/limits.cmake"
}

# _silent_server — accept every connection, count it, never answer. Sets PORT.
_silent_server() {
    python3 - "$W/port" "$W/connections" <<'PY' 3>&- &
import socket, sys
server = socket.socket()
server.bind(("127.0.0.1", 0))
server.listen(16)
with open(sys.argv[1] + ".new", "w") as f:
    f.write(str(server.getsockname()[1]))
import os
os.replace(sys.argv[1] + ".new", sys.argv[1])
held = []
while True:
    held.append(server.accept()[0])
    with open(sys.argv[2], "a") as f:
        f.write("connection\n")
PY
    SERVER_PID=$!
    local i
    for i in $(seq 1 100); do [ -s "$W/port" ] && break; sleep 0.1; done
    PORT="$(cat "$W/port")"
}

@test "a git clone of the configure gives up after a minute without data" {
    run _limits
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"limits: GIT_HTTP_LOW_SPEED_LIMIT=1;GIT_HTTP_LOW_SPEED_TIME=60 end"* ]] || { echo "$output"; false; }
}

@test "limits set by the caller are kept" {
    GIT_HTTP_LOW_SPEED_LIMIT=500 GIT_HTTP_LOW_SPEED_TIME=7 run _limits
    [[ "$output" == *"limits: GIT_HTTP_LOW_SPEED_LIMIT=500;GIT_HTTP_LOW_SPEED_TIME=7 end"* ]] || { echo "$output"; false; }
    # Only one of the two set: the other still gets its default, or git applies no limit at all.
    GIT_HTTP_LOW_SPEED_TIME=7 run _limits
    [[ "$output" == *"limits: GIT_HTTP_LOW_SPEED_LIMIT=1;GIT_HTTP_LOW_SPEED_TIME=7 end"* ]] || { echo "$output"; false; }
}

@test "a FetchContent clone from a server that goes silent fails, after three tries" {
    _silent_server
    mkdir "$W/project"
    cat > "$W/project/CMakeLists.txt" <<CMAKE
cmake_minimum_required(VERSION 3.20)
project(silent NONE)
include("$MODULE")
smatchet_limit_stalled_git_transfers()
include(FetchContent)
FetchContent_Declare(dead GIT_REPOSITORY http://127.0.0.1:$PORT/dead.git GIT_TAG 0123456789012345678901234567890123456789)
FetchContent_MakeAvailable(dead)
CMAKE
    # One second instead of sixty; the call above must leave it alone. 124 = it hung.
    GIT_HTTP_LOW_SPEED_LIMIT=1 GIT_HTTP_LOW_SPEED_TIME=1 run timeout 90 cmake -S "$W/project" -B "$W/build"
    [ "$status" -ne 0 ] && [ "$status" -ne 124 ] || { echo "status $status"; echo "$output"; false; }
    [ "$(wc -l < "$W/connections")" -ge 3 ] || { cat "$W/connections"; echo "$output"; false; }
}

@test "both archives are checked against their pinned hash and have time limits" {
    cat > "$W/archives.cmake" <<CMAKE
include("$MODULE")
function(FetchContent_Declare name)
    message(STATUS "declared \${name}: \${ARGN} end")
endfunction()
smatchet_declare_json()
smatchet_declare_curl()
CMAKE
    run cmake -P "$W/archives.cmake"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    local name
    for name in json curl; do
        hash="$(sed -n "s/^set(SMATCHET_${name^^}_SHA256 \"\([0-9a-f]\{64\}\)\")\$/\1/p" "$MODULE")"
        [ -n "$hash" ]
        grep -Eq "declared $name: URL;https://github.com/[^;]+\.tar\.xz;URL_HASH;SHA256=$hash;INACTIVITY_TIMEOUT;60;TIMEOUT;120;" <<< "$output" \
            || { echo "$name"; echo "$output"; false; }
    done
}

@test "the root CMakeLists sets the limit before the first dependency is fetched" {
    limit="$(grep -nE '^smatchet_limit_stalled_git_transfers\(\)' "$REPO_ROOT/CMakeLists.txt" | cut -d: -f1)"
    [ -n "$limit" ]
    first="$(grep -nE '^[[:space:]]*(FetchContent_(MakeAvailable|Populate)|add_subdirectory|smatchet_declare_)' "$REPO_ROOT/CMakeLists.txt" | sed -n 1p | cut -d: -f1)"
    [ "$limit" -lt "$first" ] || { echo "limit on line $limit, first fetch on line $first"; false; }
}

@test "each dependency is announced before it is fetched, and CI shows it" {
    # The announcement stands between two declarations, so a log that stops names the right one.
    run python3 - "$REPO_ROOT" <<'PY'
import re, sys
bad = []
for rel in ("CMakeLists.txt", "cmake/ImGuiTestEngine.cmake", "tests/CMakeLists.txt"):
    announced = False
    for n, line in enumerate(open(f"{sys.argv[1]}/{rel}", encoding="utf-8"), 1):
        if re.match(r"\s*smatchet_fetch_status\(", line):
            announced = True
        # curl is announced with cpr, which it is fetched for.
        elif re.match(r"\s*(FetchContent_Declare\(|smatchet_declare_json)", line):
            if not announced:
                bad.append(f"{rel}:{n}: {line.strip()[:80]}")
            announced = False
print("\n".join(bad))
sys.exit(bool(bad))
PY
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    grep -A1 -E '^if\(DEFINED ENV\{CI\}\)' "$REPO_ROOT/CMakeLists.txt" | grep -q 'set(_smatchet_fetch_verbose_default ON)'
}

# _sbom_of <root> — the json and curl entries as "name version commit sha256".
_sbom_of() {
    python3 "$REPO_ROOT/scripts/dev/gen-sbom.py" --repo-root "$1" --output "$W/sbom.json" || return
    python3 - "$W/sbom.json" <<'PY'
import json, sys
for c in json.load(open(sys.argv[1]))["components"]:
    if c["name"] in ("json", "curl"):
        commit = [p["value"] for p in c["properties"] if p["name"] == "smatchet:git-commit"]
        print(c["name"], c["version"], len(commit[0]), c["purl"].split("@")[0], len(c["hashes"][0]["content"]))
PY
}

@test "the bill of materials names both archive pins, with the commit the vulnerability scan needs" {
    run _sbom_of "$REPO_ROOT"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    grep -Eq '^json v[0-9.]+ 40 pkg:github/nlohmann/json 64$' <<< "$output" || { echo "$output"; false; }
    grep -Eq '^curl [0-9.]+ 40 pkg:github/curl/curl 64$' <<< "$output" || { echo "$output"; false; }
}

@test "a missing pin value fails the bill of materials instead of dropping the dependency" {
    local value
    for value in JSON_VERSION JSON_SHA256 JSON_GIT_COMMIT CURL_SHA256; do
        rm -rf "$W/root"
        mkdir -p "$W/root/cmake" "$W/root/tests"
        cp "$REPO_ROOT/CMakeLists.txt" "$W/root/"
        cp "$REPO_ROOT"/cmake/*.cmake "$W/root/cmake/"
        cp "$REPO_ROOT/tests/CMakeLists.txt" "$W/root/tests/"
        sed -i.bak "/^set(SMATCHET_$value /d" "$W/root/cmake/SmatchetThirdParty.cmake"
        run _sbom_of "$W/root"
        [ "$status" -eq 2 ] || { echo "$value: status $status"; echo "$output"; false; }
        [[ "$output" == *"SMATCHET_${value%%_*}_VERSION / _SHA256 / _GIT_COMMIT not all present"* ]] || { echo "$output"; false; }
    done
}
