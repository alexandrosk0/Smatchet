#!/usr/bin/env bash
# verify-shipped-binaries.sh — test the packages a release is about to publish, as they are.
#
# The ordinary CI lanes test `build/ninja-iter-msvc/Smatchet.exe` on OpenGL. A user gets another
# file: the LTO publish build, signed, zipped or wrapped in the installer, running on DX12. This
# script points the existing checks at THAT file and never builds anything:
#
#   1. every asset matches SHA256SUMS.txt (when the file is there);
#   2. each package's file list against the previous release (test-release-smoke.sh; an intended
#      change is listed in package-contents-approved.txt), the portable and light apps start, the
#      installer installs, upgrades, launches and uninstalls;
#   3. the command-line probes, the PR-fast scenarios and the screenshot scenarios run against the
#      exe unpacked from the portable zip, with SMATCHET_RENDERER=dx12 (WARP on a hosted runner).
#
# Scenarios and screenshots prove that the shipped exe RUNS them: timings are not compared with a
# baseline and screenshots are not compared with goldens (both belong to the OpenGL CI build).
#
# Used by release.yml (job verify-shipped, before a draft release becomes public) and by the
# "Windows x64 installer smoke" lane of build-and-test.yml on every develop commit.
#
# Exit codes: 0 every check passed · 1 a check failed · 2 bad usage or a missing tool.

set -Eeuo pipefail
# A command that fails without a message of its own must still say where: without this, a
# `set -e` exit leaves a red job and nothing to act on.
trap 'echo "verify-shipped-binaries: unexpected failure at line $LINENO (exit $?): $BASH_COMMAND" >&2' ERR

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

RELEASE_DIR=""
EXPECTED_VERSION=""
REPO=""
CANDIDATE_TAG=""
APPROVED_CHANGES="$SCRIPT_DIR/package-contents-approved.txt"
PREVIOUS_RELEASE_DIR=""
EXPECT_LATEST=0
REQUIRE_VALID_SIGNATURES=0
SKIP_LIGHT=0
SKIP_SOURCE_ZIP=0
SKIP_PROBES=0
PROBE_TIMEOUT_SECS="${VERIFY_SHIPPED_PROBE_TIMEOUT_SECS:-900}"
SCENARIO_TIMEOUT_SECS="${VERIFY_SHIPPED_SCENARIO_TIMEOUT_SECS:-300}"

usage() {
    cat <<'USAGE'
Usage: bash scripts/publish/verify-shipped-binaries.sh --release-dir <dir> --repo <owner/name> [options]

  --release-dir <dir>          Folder holding assets/ (what release-github.sh --out-dir wrote)
  --repo <owner/name>          Repository the previous release is downloaded from
  --expected-version <v>       Version every package must report (the tag without the leading v)
  --candidate-tag <tag>        Tag being released; with --expect-latest it is left out of "latest"
  --expect-latest              Refuse unless the approved-changes baseline is the latest published
                               release (release.yml only; a develop lane compares with the baseline)
  --previous-release-dir <dir> Use these already-downloaded assets of the baseline release
  --approved-changes <file>    Default scripts/publish/package-contents-approved.txt
  --require-valid-signatures   Every exe and the installer must carry a valid signature
  --skip-light-standalone      The bundle has no light portable zip
  --skip-source-zip            The bundle has no source zip
  --skip-probes                Packages only: no command-line probes, scenarios or screenshots
USAGE
}

die() {
    echo "verify-shipped-binaries: $*" >&2
    exit 1
}

need_value() {
    [ "$1" -ge 2 ] || {
        echo "verify-shipped-binaries: $2 needs a value" >&2
        exit 2
    }
}

while [ $# -gt 0 ]; do
    case "$1" in
        --release-dir)          need_value $# "$1"; RELEASE_DIR="$2"; shift 2 ;;
        --repo)                 need_value $# "$1"; REPO="$2"; shift 2 ;;
        --expected-version)     need_value $# "$1"; EXPECTED_VERSION="$2"; shift 2 ;;
        --candidate-tag)        need_value $# "$1"; CANDIDATE_TAG="$2"; shift 2 ;;
        --previous-release-dir) need_value $# "$1"; PREVIOUS_RELEASE_DIR="$2"; shift 2 ;;
        --approved-changes)     need_value $# "$1"; APPROVED_CHANGES="$2"; shift 2 ;;
        --expect-latest)            EXPECT_LATEST=1; shift ;;
        --require-valid-signatures) REQUIRE_VALID_SIGNATURES=1; shift ;;
        --skip-light-standalone)    SKIP_LIGHT=1; shift ;;
        --skip-source-zip)          SKIP_SOURCE_ZIP=1; shift ;;
        --skip-probes)              SKIP_PROBES=1; shift ;;
        -h | --help) usage; exit 0 ;;
        *)
            echo "verify-shipped-binaries: unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

[ -n "$RELEASE_DIR" ] || { usage >&2; exit 2; }
[ -d "$RELEASE_DIR/assets" ] || die "no assets/ folder under $RELEASE_DIR: there is nothing to test."
RELEASE_DIR="$(cd "$RELEASE_DIR" && pwd)"
ASSETS_DIR="$RELEASE_DIR/assets"
PY="${PYTHON:-python}"
command -v "$PY" >/dev/null 2>&1 || { echo "verify-shipped-binaries: $PY not found" >&2; exit 2; }
command -v timeout >/dev/null 2>&1 || { echo "verify-shipped-binaries: timeout not found" >&2; exit 2; }

# The shipped default. A caller's SMATCHET_RENDERER=gl would test what no user runs.
export SMATCHET_RENDERER=dx12
export SMATCHET_SPAWN_READY_MS="${SMATCHET_SPAWN_READY_MS:-30000}"
export SMATCHET_UPDATE_CHECK=0

echo "== 1/3 checksums"
if [ -f "$ASSETS_DIR/SHA256SUMS.txt" ]; then
    (cd "$ASSETS_DIR" && sha256sum --check --strict SHA256SUMS.txt) \
        || die "an asset does not match SHA256SUMS.txt: the files under test are not the files that were built."
else
    echo "no SHA256SUMS.txt in $ASSETS_DIR (a bundle built outside release.yml): skipped."
fi

echo "== 2/3 packages"
BASELINE_TAG="$("$PY" "$SCRIPT_DIR/package-contents.py" baseline --approved "$APPROVED_CHANGES")" \
    || die "cannot read the baseline release from $APPROVED_CHANGES."
if [ -z "$PREVIOUS_RELEASE_DIR" ]; then
    [ -n "$REPO" ] || { echo "verify-shipped-binaries: --repo or --previous-release-dir is required" >&2; exit 2; }
    PREVIOUS_RELEASE_DIR="$RELEASE_DIR/previous-$BASELINE_TAG"
    fetch_args=(fetch --repo "$REPO" --tag "$BASELINE_TAG" --dest "$PREVIOUS_RELEASE_DIR")
    [ "$SKIP_LIGHT" -eq 0 ] || fetch_args+=(--skip light)
    if [ "$EXPECT_LATEST" -eq 1 ]; then
        fetch_args+=(--expect-latest --candidate-tag "$CANDIDATE_TAG")
    fi
    "$PY" "$SCRIPT_DIR/package-contents.py" "${fetch_args[@]}" \
        || die "could not get the previous release ($BASELINE_TAG) to compare the packages with."
fi

smoke_args=(--release-dir "$RELEASE_DIR" --skip-unreal --skip-fab-bundle --launch-packages
    --previous-release-dir "$PREVIOUS_RELEASE_DIR" --previous-tag "$BASELINE_TAG"
    --approved-changes "$APPROVED_CHANGES")
[ -z "$EXPECTED_VERSION" ] || smoke_args+=(--expected-version "$EXPECTED_VERSION")
[ "$SKIP_LIGHT" -eq 0 ] || smoke_args+=(--skip-light-standalone)
[ "$SKIP_SOURCE_ZIP" -eq 0 ] || smoke_args+=(--skip-source-zip)
[ "$REQUIRE_VALID_SIGNATURES" -eq 0 ] || smoke_args+=(--require-valid-signatures)
bash "$SCRIPT_DIR/test-release-smoke.sh" "${smoke_args[@]}" || die "the package checks failed (see above)."

if [ "$SKIP_PROBES" -eq 1 ]; then
    echo "== 3/3 probes: skipped (--skip-probes)"
    echo "verify-shipped-binaries: OK (packages only)"
    exit 0
fi

echo "== 3/3 probes against the shipped exe (SMATCHET_RENDERER=$SMATCHET_RENDERER)"
# test-release-smoke.sh unpacked the portable zip here; nothing else writes to it.
PACKAGE_DIR="$RELEASE_DIR/smoke-portable"
SHIPPED_EXE="$PACKAGE_DIR/Smatchet.exe"
[ -f "$SHIPPED_EXE" ] || die "no Smatchet.exe under $PACKAGE_DIR: the portable zip was not unpacked."
# perf-run.sh rebuilds the developer exe when this marker exists; a rebuild here would mean the
# probes below silently tested something else.
[ ! -e "$REPO_ROOT/.claude/.tree-dirty" ] \
    || die ".claude/.tree-dirty exists: remove it (perf-run.sh would start a build instead of testing the shipped exe)."

export SMATCHET_EXE="$SHIPPED_EXE"
export FIRST_RUN_PACKAGE_DIR="$PACKAGE_DIR"
export GUI_LAUNCH_RENDERER=dx12
export CI="${CI:-true}" # the exe's mtime says nothing about a source tree it was not built in

FAILED=()
cd "$REPO_ROOT"

# probe <name> <command...> — a script that ends with `Passed: N  Failed: M`. It passes only on
# exit 0 with N >= 1 and M == 0: an exit-2 "could not run" or an empty run is a failure here.
probe() {
    local name="$1" out rc passed failed
    shift
    echo "--- $name"
    out="$(timeout -k 10 "$PROBE_TIMEOUT_SECS" "$@" 2>&1)" && rc=0 || rc=$?
    printf '%s\n' "$out" | tail -n 40
    passed="$(printf '%s\n' "$out" | sed -n 's/.*Passed: *\([0-9][0-9]*\).*/\1/p' | tail -n 1)"
    failed="$(printf '%s\n' "$out" | sed -n 's/.*Failed: *\([0-9][0-9]*\).*/\1/p' | tail -n 1)"
    if [ "$rc" -ne 0 ] || [ -z "$passed" ] || [ "$passed" -lt 1 ] || [ "${failed:-1}" -ne 0 ]; then
        echo "FAIL: $name (exit $rc, passed=${passed:-none}, failed=${failed:-none})" >&2
        FAILED+=("$name")
    fi
}

probe "MCP default-auth spawn" bash scripts/dev/test-spawn-mcp-default-auth.sh
probe "who receives the saved MCP token" bash scripts/dev/test-cmd-operator-token.sh
probe "Lua error logging" bash scripts/dev/test-lua-error-log.sh
probe "first run on a fresh profile" bash scripts/dev/test-first-run-fresh-profile.sh
probe "window launch with a user-data override" bash scripts/dev/test-gui-user-data-override.sh

echo "--- scenarios"
SCENARIO_OUT="$RELEASE_DIR/scenario-runs"
mkdir -p "$SCENARIO_OUT"
scenarios="$("$PY" -c "import json,sys; print(' '.join(json.load(open(sys.argv[1]))['scenarios']))" \
    scripts/dev/perf-pr-fast-set.json)" || die "cannot read scripts/dev/perf-pr-fast-set.json."
[ -n "$scenarios" ] || die "scripts/dev/perf-pr-fast-set.json lists no scenarios."
for scenario in $scenarios; do
    result="$SCENARIO_OUT/$scenario.json"
    rm -f "$result"
    if timeout -k 10 "$SCENARIO_TIMEOUT_SECS" bash scripts/dev/perf-run.sh "$scenario" \
        --exe="$SHIPPED_EXE" --out="$result" >"$SCENARIO_OUT/$scenario.log" 2>&1 && [ -s "$result" ]; then
        echo "ok: scenario $scenario"
    else
        tail -n 20 "$SCENARIO_OUT/$scenario.log" >&2 || true
        echo "FAIL: scenario $scenario did not run to a result on the shipped exe." >&2
        FAILED+=("scenario $scenario")
    fi
done

echo "--- screenshots"
# --bootstrap writes what the exe drew into a scratch folder; tests/golden is never touched.
SHOTS="$RELEASE_DIR/screenshots"
rm -rf "$SHOTS"
mkdir -p "$SHOTS"
if SMATCHET_GOLDEN_DIR="$SHOTS" timeout -k 10 "$PROBE_TIMEOUT_SECS" \
    bash scripts/dev/test-screenshot-diff.sh --bootstrap >"$RELEASE_DIR/screenshots.log" 2>&1; then
    shot_count="$(find "$SHOTS" -maxdepth 1 -type f -name '*.png' -size +0 | wc -l)"
    if [ "$shot_count" -ge 1 ]; then
        echo "ok: $shot_count screenshot(s) drawn by the shipped exe"
    else
        echo "FAIL: the screenshot run wrote no image." >&2
        FAILED+=("screenshots")
    fi
else
    tail -n 30 "$RELEASE_DIR/screenshots.log" >&2 || true
    echo "FAIL: the screenshot scenarios did not run on the shipped exe." >&2
    FAILED+=("screenshots")
fi

if [ "${#FAILED[@]}" -gt 0 ]; then
    echo "verify-shipped-binaries: FAILED: ${FAILED[*]}" >&2
    echo "The packages under $ASSETS_DIR are not fit to publish. Fix the cause, tag a new commit, and" >&2
    echo "leave any draft release as a draft (scripts/publish/SIGNING.md, 'When a release run fails')." >&2
    exit 1
fi
echo "verify-shipped-binaries: OK"
