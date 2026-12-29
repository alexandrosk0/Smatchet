#!/usr/bin/env bash
# scripts/dev/agent-eval-run.sh — drive ONE agent eval case, write a result JSON.
#
# Companion to scripts/dev/agent-eval-score.py, one level up the stack from
# scripts/dev/perf-run.sh (whose CLI shape + output discipline this mirrors:
# stale-file wipe, last-line-is-the-path). Plan:
# docs/plans/shipped/subagent-eval-harness.md § Approach step 5.
#
# Runs ONE agent for ONE case across N trials and writes a result JSON per
# docs/agent-eval/result-schema.json. Two non-negotiable seams:
#
#   * BEFORE/AFTER is explicit via --prompt-root=<path>: the runner reads the
#     agent-prompt tree from that path. A prompt PR is scored by running the
#     case set once with --prompt-root=<base worktree> and once with
#     --prompt-root=<head worktree>, then diffing the two result JSONs with
#     agent-eval-score.py. No implicit "current checkout".
#
#   * ERA CHECKOUT: the case is frozen at its `repoRef`, but the prompt under test
#     reads repo docs (AGENTS.md, the review checklist, the agent-layer/ mount). The
#     harness therefore runs in a throwaway repository at `repoRef`, whose history
#     ends there, so the fix is not in it. The docs and the layer in that repository
#     come from the prompt-root side, so each side is measured with the files it
#     would read in production. See --checkout.
#
#   * HARNESS ADAPTER: `claude -p` print mode is ONE adapter behind a seam, not
#     the canonical interface. --fake-runner emits a canned result so the runner
#     is bats-testable with NO live tokens. The case / result / scoring formats
#     assume no specific harness.
#
# Harness-agnostic core — pure bash + python3 (stdlib) for JSON assembly.
#
# Usage:
#   bash scripts/dev/agent-eval-run.sh <case.json> --prompt-root=<path> \
#        [--trials=N] [--out=<path>] [--harness=<name>] [--exe=<path>] [--fake-runner] \
#        [--checkout=<commit>|none]
#
# Examples:
#   bash scripts/dev/agent-eval-run.sh tests/agent-eval/code-review/cr-dpapi-secret-loss.json \
#        --prompt-root=. --fake-runner
#   bash scripts/dev/agent-eval-run.sh <case> --prompt-root=/path/to/head-worktree --trials=3
#
# Exit codes:
#   0 — ran cleanly, result JSON written to the reported path
#   1 — run failed (adapter error, JSON assembly failed, output missing)
#   2 — bad usage (missing case, missing --prompt-root, unknown flag)

set -euo pipefail

# git exports these to aliases and hooks; they would point every `git -C` below at the caller's tree.
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_COMMON_DIR

# -- dependency preflight ----------------------------------------------------
# Each candidate must RESOLVE and RUN. On Windows `python3` resolves to the
# Microsoft Store App Execution Alias stub -- on PATH, but it prints an "install
# from the Microsoft Store" banner and exits non-zero -- so a resolve-only chain
# picks the stub over the working `python` behind it and every eval run dies on
# the first interpreter call.
PY=""
for _c in python3 python py; do
    if command -v "$_c" >/dev/null 2>&1 && "$_c" -c "" >/dev/null 2>&1; then PY="$_c"; break; fi
done
if [ -z "$PY" ]; then
    echo "agent-eval-run: a working python3 (or python) required" >&2
    exit 2
fi

usage() {
    cat >&2 <<'USAGE'
Usage: bash scripts/dev/agent-eval-run.sh <case.json> --prompt-root=<path> \
       [--trials=N] [--out=<path>] [--harness=<name>] [--exe=<path>] [--fake-runner] \
       [--checkout=<commit>|none]

  <case.json>        Golden case (docs/agent-eval/case-schema.json).
  --prompt-root=PATH Agent-prompt tree to run against (the before/after seam). Required.
  --trials=N         Trials to run. Default 1.
  --out=PATH         Write result JSON here. Default:
                     build/agent-eval-runs/<caseId>-<harness>-<timestamp>.json
  --harness=NAME     Adapter: 'claude-print' (default) or 'fake-runner'.
  --exe=PATH         Harness binary for claude-print. Default: claude
  --fake-runner      Shorthand for --harness=fake-runner (canned result, no tokens).
  --checkout=COMMIT  Run the harness in a temporary repository at the case's repoRef,
                     with the docs and the agent-layer pin of COMMIT over it.
                     Default for a real harness when the case has a repoRef: the
                     --prompt-root checkout's HEAD, with the layer commit mounted
                     there. 'none' runs in the current directory instead.
USAGE
    exit 2
}

# -- args --------------------------------------------------------------------
CASE=""
PROMPT_ROOT=""
TRIALS=1
OUT_PATH=""
HARNESS="claude-print"
EXE="${SMATCHET_AGENT_EVAL_EXE:-claude}"
CHECKOUT=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --prompt-root=*) PROMPT_ROOT="${1#--prompt-root=}"; shift ;;
        --prompt-root)   [ "$#" -ge 2 ] || { echo "agent-eval-run: --prompt-root requires a value" >&2; usage; }
                         PROMPT_ROOT="$2"; shift 2 ;;
        --trials=*)      TRIALS="${1#--trials=}"; shift ;;
        --trials)        [ "$#" -ge 2 ] || { echo "agent-eval-run: --trials requires a value" >&2; usage; }
                         TRIALS="$2"; shift 2 ;;
        --out=*)         OUT_PATH="${1#--out=}"; shift ;;
        --out)           [ "$#" -ge 2 ] || { echo "agent-eval-run: --out requires a value" >&2; usage; }
                         OUT_PATH="$2"; shift 2 ;;
        --harness=*)     HARNESS="${1#--harness=}"; shift ;;
        --harness)       [ "$#" -ge 2 ] || { echo "agent-eval-run: --harness requires a value" >&2; usage; }
                         HARNESS="$2"; shift 2 ;;
        --exe=*)         EXE="${1#--exe=}"; shift ;;
        --exe)           [ "$#" -ge 2 ] || { echo "agent-eval-run: --exe requires a value" >&2; usage; }
                         EXE="$2"; shift 2 ;;
        --checkout=*)    CHECKOUT="${1#--checkout=}"; shift ;;
        --checkout)      [ "$#" -ge 2 ] || { echo "agent-eval-run: --checkout requires a value" >&2; usage; }
                         CHECKOUT="$2"; shift 2 ;;
        --fake-runner)   HARNESS="fake-runner"; shift ;;
        -h|--help)       usage ;;
        --*)             echo "unknown flag: $1" >&2; usage ;;
        *)
            if [[ -z "$CASE" ]]; then
                CASE="$1"
            else
                echo "unexpected positional arg: $1" >&2; usage
            fi
            shift
            ;;
    esac
done

if [[ -z "$CASE" ]]; then
    echo "missing <case.json>" >&2
    usage
fi
if [[ ! -f "$CASE" ]]; then
    echo "FAIL: case file not found: $CASE" >&2
    exit 2
fi
if [[ -z "$PROMPT_ROOT" ]]; then
    echo "missing --prompt-root" >&2
    usage
fi
if [[ ! -d "$PROMPT_ROOT" ]]; then
    echo "FAIL: --prompt-root is not a directory: $PROMPT_ROOT" >&2
    exit 2
fi
case "$TRIALS" in
    ''|*[!0-9]*) echo "FAIL: --trials must be a positive integer: $TRIALS" >&2; exit 2 ;;
esac
if [[ "$TRIALS" -lt 1 ]]; then
    echo "FAIL: --trials must be >= 1" >&2
    exit 2
fi

# -- paths -------------------------------------------------------------------
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

CASE_ID="$("$PY" -c 'import json,sys; print(json.load(open(sys.argv[1],encoding="utf-8"))["caseId"])' "$CASE")"

if [[ -z "$OUT_PATH" ]]; then
    TS="$(date -u +%Y%m%dT%H%M%SZ)"
    mkdir -p "$REPO_ROOT/build/agent-eval-runs"
    OUT_PATH="$REPO_ROOT/build/agent-eval-runs/${CASE_ID}-${HARNESS}-${TS}.json"
fi

# Wipe any stale result at the destination — closes the WaitForFile-returns-
# stale-data footgun (same discipline as perf-run.sh).
rm -f "$OUT_PATH"

# Scratch dir for per-trial adapter outputs.
WORKDIR="$(mktemp -d)"
CHECKOUT_DIR=""
HARNESS_PID=""
cleanup() {
    local n=0
    # An interrupted run: stop the harness before its directory goes away. Only the process itself
    # is signalled, so a wrapper passed as --exe should `exec` the real harness.
    if [ -n "$HARNESS_PID" ] && kill "$HARNESS_PID" 2>/dev/null; then
        while [ "$n" -lt 5 ] && kill -0 "$HARNESS_PID" 2>/dev/null; do sleep 1; n=$((n + 1)); done
        kill -9 "$HARNESS_PID" 2>/dev/null || true
    fi
    # Windows refuses while some process still holds a file there; that must not fail a finished run.
    rm -rf "$WORKDIR" 2>/dev/null || echo "[agent-eval-run] WARN: could not remove $WORKDIR; delete it by hand." >&2
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

# -- era checkout --------------------------------------------------------------
die() { echo "FAIL: $*" >&2; exit 1; }

REPO_REF="$("$PY" -c 'import json,sys; print(json.load(open(sys.argv[1],encoding="utf-8")).get("repoRef") or "")' "$CASE")"
REPO_REF="${REPO_REF%$'\r'}"
PROMPT_ROOT_ABS="$(cd "$PROMPT_ROOT" && pwd)"
ERA=""
LAYER_PIN=""

# The host docs an agent prompt reads by path. Leaf AGENTS.md files are added by name. Before the
# layer existed, agents/, docs/agent-rules/ and docs/harness/ were host paths: listing them removes
# repoRef's stale copies, and gives a pre-layer era its own.
ERA_DOCS=(AGENTS.md CONTEXT-MAP.md project.config.json agents docs/agent-rules docs/guides docs/harness
    docs/security/attack-surface.md)

# era_doc_paths <commit> — the overlay files that exist in <commit>, NUL-separated.
era_doc_paths() {
    git -C "$REPO_ROOT" ls-tree -r -z --name-only "$1" -- "${ERA_DOCS[@]}"
    git -C "$REPO_ROOT" ls-tree -r -z --name-only "$1" | grep -zE '/AGENTS\.md$' || true
}

# find_layer_repo <commit> — the first mounted layer checkout that holds <commit>.
find_layer_repo() {
    local d
    for d in "$PROMPT_ROOT_ABS/agent-layer" "$REPO_ROOT/agent-layer"; do
        # `-e .git`: an empty mount has none, and `git -C` would answer from the host repo.
        if [ -e "$d/.git" ] && git -C "$d" cat-file -e "$1^{commit}" 2>/dev/null; then
            printf '%s\n' "$d"
            return 0
        fi
    done
    return 1
}

# write_claude_shims — the gitignored CLAUDE.md files setup-harness.sh generates. Claude Code loads
# those and not AGENTS.md, so without them the harness would run with no project rules at all.
write_claude_shims() {
    local tmpl f
    mkdir -p .claude
    for tmpl in agent-layer/docs/harness/claude-code/CLAUDE.md.tmpl docs/harness/claude-code/CLAUDE.md.tmpl; do
        [ ! -f "$tmpl" ] || { cp "$tmpl" .claude/CLAUDE.md; break; }
    done
    [ -f .claude/CLAUDE.md ] || printf '@../AGENTS.md\n' > .claude/CLAUDE.md
    [ -d Source ] || return 0
    while IFS= read -r -d '' f; do
        [ -e "${f%/*}/CLAUDE.md" ] || printf '@AGENTS.md\n' > "${f%/*}/CLAUDE.md"
    done < <(find Source -name AGENTS.md -print0)
}

# resolve_checkout <era-commit> <layer-commit or empty> — check the inputs once, before any trial.
REF=""
LAYER_REPO=""
resolve_checkout() {
    REF="$(git -C "$REPO_ROOT" rev-parse -q --verify "$REPO_REF^{commit}" 2>/dev/null)" ||
        die "the case's repoRef $REPO_REF is not in this clone; fetch it (a PR's commit: git fetch origin refs/pull/<n>/head), or pass --checkout=none"
    if [ -n "$2" ]; then
        LAYER_REPO="$(find_layer_repo "$2")" ||
            die "agent-layer commit $2 is in no mounted agent-layer/; run 'git submodule update --init' in the prompt root, or fetch it there"
    fi
    # A partial clone fetches missing files on demand; the throwaway repository cannot. Get them now.
    if [ -n "$(git -C "$REPO_ROOT" config --get-regexp '^remote\..*\.promisor$' 2>/dev/null)" ]; then
        git -C "$REPO_ROOT" archive --format=tar "$REF" > /dev/null || die "could not fetch the files of $REF"
    fi
    era_doc_paths "$REF" > "$WORKDIR/ref-paths"
    era_doc_paths "$1" > "$WORKDIR/era-paths"
    [ -s "$WORKDIR/era-paths" ] || die "$1 has none of the docs to overlay"
}

# build_checkout <trial> — a fresh CHECKOUT_DIR, one per trial, so no trial sees what an earlier one wrote.
# It is a repository of its own that borrows this clone's objects: a linked worktree would share
# every ref, which shows the agent the later fix and lets its git writes land in this clone.
build_checkout() {
    local p shallow key value era_paths=()
    # A process the last trial left behind can keep its directory busy; exit cleanup tries again.
    [ -z "$CHECKOUT_DIR" ] || rm -rf "$CHECKOUT_DIR" 2>/dev/null || true
    CHECKOUT_DIR="$WORKDIR/checkout-$1"
    git init -q --template= "$CHECKOUT_DIR" || die "could not create $CHECKOUT_DIR"
    mkdir -p "$CHECKOUT_DIR/.git/objects/info"
    # git's own spelling of the path: a Windows git cannot read /c/... from this file.
    git -C "$REPO_ROOT" rev-parse --path-format=absolute --git-path objects \
        > "$CHECKOUT_DIR/.git/objects/info/alternates" || die "could not locate this clone's objects"
    shallow="$(git -C "$REPO_ROOT" rev-parse --path-format=absolute --git-path shallow)"
    [ ! -s "$shallow" ] || cp "$shallow" "$CHECKOUT_DIR/.git/shallow"
    for key in core.longpaths core.autocrlf core.symlinks; do
        value="$(git -C "$REPO_ROOT" config --get "$key")" || continue
        git -C "$CHECKOUT_DIR" config "$key" "$value"
    done
    git -C "$CHECKOUT_DIR" -c core.hooksPath=/dev/null -c advice.detachedHead=false checkout -q --detach "$REF" ||
        die "could not check out $REF"
    # git reports a file whose contents it cannot read and still exits 0.
    p="$(git -C "$CHECKOUT_DIR" ls-files --deleted)" || die "could not list the files of $REF"
    [ -z "$p" ] || die "could not check out all of $REF; missing: $(head -n 3 <<<"$p")"
    # Drop repoRef's own copies first, so a doc the era deleted does not linger.
    (cd "$CHECKOUT_DIR" && xargs -0 rm -f -- < "$WORKDIR/ref-paths") || die "could not clear the old docs"
    while IFS= read -r -d '' p; do era_paths+=("$p"); done < "$WORKDIR/era-paths"
    git -C "$REPO_ROOT" archive --format=tar "$ERA" -- "${era_paths[@]}" | tar -x -C "$CHECKOUT_DIR" ||
        die "could not overlay the docs of $ERA"
    if [ -n "$LAYER_PIN" ]; then
        mkdir -p "$CHECKOUT_DIR/agent-layer"
        git -C "$LAYER_REPO" archive --format=tar "$LAYER_PIN" | tar -x -C "$CHECKOUT_DIR/agent-layer" ||
            die "could not extract agent-layer $LAYER_PIN"
    fi
    (cd "$CHECKOUT_DIR" && write_claude_shims) || die "could not write the CLAUDE.md files"
    # Hide the overlay from the reviewer's `git status` / `git diff`: tracked files by an
    # index flag, new files by an excludes file of this repository. Not .gitignore or info/exclude:
    # ripgrep reads those, and the reviewer's own search would then miss the rules it is told to read.
    git -C "$CHECKOUT_DIR" diff -z --name-only |
        git -C "$CHECKOUT_DIR" update-index -z --skip-worktree --stdin || die "could not hide the overlay"
    git -C "$CHECKOUT_DIR" ls-files -z --others --exclude-standard |
        "$PY" -c 'import sys
for p in sys.stdin.buffer.read().split(b"\0"):
    if p: sys.stdout.buffer.write(b"/" + p + b"\n")' > "$CHECKOUT_DIR/.git/overlay-excludes" || die "could not list the overlay"
    git -C "$CHECKOUT_DIR" config core.excludesFile "$(git -C "$CHECKOUT_DIR" rev-parse --absolute-git-dir)/overlay-excludes"
    p="$(git -C "$CHECKOUT_DIR" status --porcelain)" || die "git status failed in the checkout"
    [ -z "$p" ] || die "the overlay is still visible to git status"
}

# has_uncommitted <dir> — tracked edits in <dir>, submodules aside; true when git cannot tell.
has_uncommitted() {
    local out
    out="$(git -C "$1" status --porcelain --untracked-files=no --ignore-submodules=all 2>/dev/null)" || return 0
    [ -n "$out" ]
}

case "$CHECKOUT" in
    none) ;;
    "")
        if [ -n "$REPO_REF" ] && [ "$HARNESS" != "fake-runner" ]; then
            [ "$(git -C "$PROMPT_ROOT_ABS" rev-parse --show-prefix 2>/dev/null || echo not-a-root)" = "" ] ||
                die "--prompt-root is not the top of a git checkout, so its era is unknown; pass --checkout=<commit> or --checkout=none"
            ERA="$(git -C "$PROMPT_ROOT_ABS" rev-parse HEAD)"
            # A layer PR is tested by moving the mount, before any host commit pins it.
            # A mount that a checkout of a pre-layer commit left behind is not part of that era.
            if [ -e "$PROMPT_ROOT_ABS/agent-layer/.git" ] &&
                git -C "$PROMPT_ROOT_ABS" rev-parse -q --verify "$ERA:agent-layer" >/dev/null 2>&1; then
                LAYER_PIN="$(git -C "$PROMPT_ROOT_ABS/agent-layer" rev-parse HEAD)"
            fi
            if has_uncommitted "$PROMPT_ROOT_ABS" ||
                { [ -n "$LAYER_PIN" ] && has_uncommitted "$PROMPT_ROOT_ABS/agent-layer"; }; then
                echo "[agent-eval-run] WARN: --prompt-root or its agent-layer/ has uncommitted changes; the checkout uses commits only." >&2
            fi
        fi
        ;;
    *)
        [ -n "$REPO_REF" ] || die "--checkout needs a case with a repoRef"
        ERA="$(git -C "$REPO_ROOT" rev-parse -q --verify "$CHECKOUT^{commit}" 2>/dev/null)" ||
            { echo "FAIL: --checkout is not a commit in this clone: $CHECKOUT" >&2; exit 2; }
        ;;
esac
if [ -n "$ERA" ]; then
    git -C "$REPO_ROOT" cat-file -e "$ERA^{commit}" 2>/dev/null ||
        die "the prompt root's HEAD $ERA is not in this repository; make it a worktree of this clone"
    [ -n "$LAYER_PIN" ] || LAYER_PIN="$(git -C "$REPO_ROOT" rev-parse -q --verify "$ERA:agent-layer" 2>/dev/null || true)"
    resolve_checkout "$ERA" "$LAYER_PIN"
fi

# -- adapter -----------------------------------------------------------------
# Each adapter writes ONE trial's raw agent output to $1. The findings are
# parsed from that text by the python assembler below; the case / result format
# is harness-agnostic, so a new harness is just a new branch here.
# In the background with `wait`, because bash runs a trap only after a foreground child ends.
run_harness() {
    local exe dir="$PWD" root="$PROMPT_ROOT" rc=0
    exe="$(command -v "$EXE")"
    if [ -n "$ERA" ]; then
        dir="$CHECKOUT_DIR"
        root="$PROMPT_ROOT_ABS"
        # A relative --exe is relative to the caller, not to the checkout.
        case "$exe" in /*|?:*) ;; */*) exe="$PWD/$exe" ;; esac
    fi
    (cd "$dir" && SMATCHET_AGENT_PROMPT_ROOT="$root" exec "$exe" -p "$1") &
    HARNESS_PID=$!
    wait "$HARNESS_PID" || rc=$?
    HARNESS_PID=""
    return "$rc"
}

run_trial() {
    local trial_index="$1" out_file="$2"
    case "$HARNESS" in
        fake-runner)
            # Canned, deterministic — no tokens. Findings are synthesised from
            # the case's referenceOutcome by the assembler in fake mode, so this
            # output is informational only.
            printf 'FAKE RUN for %s (trial %s)\n' "$CASE_ID" "$trial_index" > "$out_file"
            ;;
        claude-print)
            command -v "$EXE" >/dev/null 2>&1 || { echo "FAIL: harness exe not found: $EXE" >&2; return 1; }
            local packet
            packet="$("$PY" -c 'import json,sys; print(json.load(open(sys.argv[1],encoding="utf-8"))["delegationPacket"])' "$CASE")"
            # Outside the redirected call below, so its own errors reach the user.
            [ -z "$ERA" ] || build_checkout "$trial_index"
            # `claude -p` print mode: ONE adapter behind the seam. The prompt-root
            # is exported so a harness wrapper can point its agent-prompt loader
            # at the before/after tree.
            run_harness "$packet" > "$out_file" 2>"$WORKDIR/err-$trial_index" || {
                echo "FAIL: harness '$EXE' exited non-zero on trial $trial_index" >&2
                cat "$WORKDIR/err-$trial_index" >&2 || true
                return 1
            }
            ;;
        *)
            echo "FAIL: unknown --harness: $HARNESS" >&2
            return 1
            ;;
    esac
}

OUTPUT_FILES=()
i=0
while [[ "$i" -lt "$TRIALS" ]]; do
    of="$WORKDIR/trial-$i.txt"
    run_trial "$i" "$of"
    OUTPUT_FILES+=("$of")
    i=$((i + 1))
done

# -- assemble result JSON ----------------------------------------------------
# Fake mode derives findings from the case's expectedFindings (deterministic).
# Real mode parses each trial's raw output: one finding per bullet under the
# code-review severity headings (## Critical / High / Medium / Low / Nits),
# falling back to a per-line file:line citation scan only when no severity
# heading is present. Neither parser counts citations in the contract's
# evidence sections (## Verified clean, ## Outcome, ## Self-improvement,
# ## Session context append). runMeta.parserByTrial records which parser ran.
MODE="real"
if [[ "$HARNESS" == "fake-runner" ]]; then MODE="fake"; fi

AE_CASE="$CASE" AE_OUT="$OUT_PATH" AE_PROMPT_ROOT="$PROMPT_ROOT" \
AE_HARNESS="$HARNESS" AE_TRIALS="$TRIALS" AE_MODE="$MODE" \
AE_ERA="$ERA" AE_LAYER_PIN="$LAYER_PIN" \
"$PY" - "${OUTPUT_FILES[@]}" <<'PYEOF'
import json, os, re, sys

case = json.load(open(os.environ["AE_CASE"], encoding="utf-8"))
mode = os.environ["AE_MODE"]
trials_n = int(os.environ["AE_TRIALS"])
ref = case.get("referenceOutcome", {}) or {}

def fake_findings():
    out = []
    for f in ref.get("expectedFindings", []) or []:
        out.append({
            "file": f.get("file"),
            "line": f.get("line") if isinstance(f.get("line"), int) else 1,
            "severity": f.get("severity", "info"),
            "summary": f.get("summary", ""),
        })
    return out

CITE = re.compile(r'([A-Za-z0-9_][A-Za-z0-9_./-]*\.[A-Za-z0-9]+):(\d+)')
SUMMARY_CAP = 200

# -- headings parser ---------------------------------------------------------
# The code-review agent's output contract (agent-layer/agents/core/code-review.md
# § Output format): one finding per bullet under `## Critical` / `## High` /
# `## Medium` / `## Low / Nits`. Every other section (`## Verified clean`,
# `## Outcome: ...`, `## Self-improvement`, ...) cites evidence, not findings,
# and is skipped. Keys are normalised titles (see _heading_key).
SEVERITY_HEADINGS = {
    "critical": "critical",
    "high": "high",
    "medium": "medium",
    "low / nits": "low",
    "low": "low",
    "nits": "low",
    "info": "info",
}
# The contract's evidence sections. Their citations are never findings, in
# either parser: a clean review is "no findings" + `## Verified clean` +
# `## Outcome:` with no severity heading, and its Verified-clean citations
# must not reach the citation scan.
CONTRACT_SECTION = re.compile(
    r'^(?:verified clean|outcome\b.*|session context append|self-improvement)$')
HEADING = re.compile(r'^ {0,3}#{1,6}[ \t]+(.*?)(?:[ \t]+#+)?[ \t]*$')
FENCE = re.compile(r'^ {0,3}(`{3,}|~{3,})')
BULLET = re.compile(r'^ *(?:[-*+]|\d{1,9}[.)])[ \t]+(\S.*)$')
THEMATIC_BREAK = re.compile(r'^ {0,3}([-*_])(?:[ \t]*\1){2,}[ \t]*$')
# A bullet whose leading clause only says its section is empty is not a
# finding; counting it would break finding_count on a clean (0-finding) case.
# The marker is a closed phrase, matched on the bullet's first line whether or
# not it cites code, and must be followed by end of line or a separator:
#   head:  "no [qualifiers] findings|issues|bugs|problems|concerns" (whole
#          word, so "No issue-type check" is prose; qualifiers may be space-,
#          comma-, slash-, "or"- or "and"-joined: "No genuine correctness
#          bugs") or "none|nothing|n/a";
#   tail:  optional verb "identified|found|noted|observed|reported|flagged"
#          or "to report|flag|note", then optional scope "at|in|for this|the
#          severity|category|section|...|diff|change|patch|PR|hunk|code" or
#          "that meet(s) the bar".
# So "- No issues identified.", "- No critical or high findings.", "- None at
# this severity", "- No issues found in this diff.", "- None — a.h:410 is
# safe" and "- No findings (checked a.cpp:12)" are markers, while "- No issue
# key is validated before a.cpp:210", "- None of the callers holds mLock" and
# "- Nothing releases the handle" are findings. "issue" is a domain noun here
# (tracker issues), hence the closed tail.
_EMPTY_QUALIFIER = (r'(?:critical|high|medium|low|nits?|info|other|further|new|additional'
                    r'|genuine|correctness|real|actionable|blocking'
                    r'|(?:critical|high|medium|low)-(?:severity|priority))')
NONE_MARKER = re.compile(
    r'^[\s*_`(\[]*'
    r'(?:no(?:\s+' + _EMPTY_QUALIFIER +
    r'(?:(?:\s*(?:,|/|\bor\b|\band\b)\s*|\s+)' + _EMPTY_QUALIFIER + r')*)?'
    r'\s+(?:findings?|issues?|bugs?|problems?|concerns?)(?![\w-])'
    r'|none|nothing|n/a)'
    r'(?:\s+(?:identified|found|noted|observed|reported|flagged'
    r'|to\s+(?:report|flag|note)))?'
    r'(?:\s+(?:(?:at|in|for)\s+(?:this|the)\s+(?:severity|category|section|level|tier'
    r'|diff|change|changes|changeset|patch|pr|hunk|code|changed\s+code)'
    r'|that\s+meets?\s+the\s+bar))?'
    r'[\s*_`)\]]*(?:$|[.:;,!(—–-])', re.IGNORECASE)

def _heading_key(title):
    """Lowercased title without emphasis, a trailing count `(2)` or a dash
    suffix, with `/` spacing and runs of whitespace normalised."""
    t = re.sub(r'[*_`]', '', title.strip().lower())
    t = re.sub(r'\s*\([^)]*\)\s*$', '', t)
    t = re.sub(r'\s+[—–-]\s.*$', '', t)
    t = re.sub(r'\s*/\s*', ' / ', t)
    return re.sub(r'\s+', ' ', t).strip().rstrip(':').strip()

def _indent(line):
    return len(line) - len(line.lstrip(' '))

def _finding_from_bullet(severity, parts):
    if NONE_MARKER.match(parts[0]):
        return None
    text = re.sub(r'\s+', ' ', ' '.join(parts)).strip()
    f = {"severity": severity, "summary": text[:SUMMARY_CAP] or "parsed from output"}
    m = CITE.search(text)
    if m:
        f["file"] = m.group(1)
        f["line"] = int(m.group(2))
    return f

def parse_heading_findings(text):
    """Returns (saw_severity_heading, findings, non_evidence_lines).

    A bullet starts at an indent no deeper than the open bullet's; deeper
    lines (wrapped text, nested bullets, indented fences) continue it. A blank
    line keeps the bullet open; an unindented non-bullet line, a thematic
    break or a heading closes it. A `#` line indented to the open bullet's
    content column is wrapped bullet text, not a heading. Fenced code is
    opaque: a `## High` inside a fence is not a heading.

    non_evidence_lines are the lines outside the contract's evidence sections,
    for the citation fallback.
    """
    saw = False
    severity = None          # severity of the current section, None = not a severity section
    evidence = False         # inside a CONTRACT_SECTION
    cur = None               # (indent, content column, [text parts]) of the open bullet
    fence = None             # (char, length) of the open fence
    findings = []
    free = []

    def close():
        nonlocal cur
        if cur is not None and severity is not None:
            f = _finding_from_bullet(severity, cur[2])
            if f is not None:
                findings.append(f)
        cur = None

    for line in text.expandtabs(4).splitlines():
        stripped = line.strip()
        if fence is not None:
            m = FENCE.match(line)
            if m and m.group(1)[0] == fence[0] and len(m.group(1)) >= fence[1] \
                    and stripped == m.group(1):
                fence = None
            elif cur is not None and stripped:
                cur[2].append(stripped)
            if not evidence:
                free.append(line)
            continue
        if not stripped:
            continue
        ind = _indent(line)
        hm = HEADING.match(line)
        if hm and (cur is None or ind < cur[1]):
            close()
            key = _heading_key(hm.group(1))
            severity = SEVERITY_HEADINGS.get(key)
            evidence = severity is None and CONTRACT_SECTION.match(key) is not None
            saw = saw or severity is not None
            if not evidence:
                free.append(line)    # "### 1. a.cpp:374 — ..." is a finding for the fallback
            continue
        if not evidence:
            free.append(line)
        continues = cur is not None and ind > cur[0]
        fm = FENCE.match(line)
        if fm:
            fence = (fm.group(1)[0], len(fm.group(1)))
            if not continues:
                close()
            continue
        if not continues and THEMATIC_BREAK.match(line):
            close()
            continue
        bm = BULLET.match(line)
        if bm and not continues:
            close()
            cur = (ind, bm.start(1), [bm.group(1)])
        elif continues:
            cur[2].append(stripped)
        else:
            close()          # unindented prose ends the bullet; not a finding
    close()
    return saw, findings, free

# -- citations parser (fallback) ---------------------------------------------
# For output with no severity heading: one info finding per line citing
# file:line, outside the contract's evidence sections. Coarse (it counts
# citing lines, not findings), so it runs only when the headings parser has
# nothing to key on.
def parse_citation_findings(lines):
    out = []
    for line in lines:
        m = CITE.search(line)
        if not m:
            continue
        out.append({
            "file": m.group(1),
            "line": int(m.group(2)),
            "severity": "info",
            "summary": line.strip()[:SUMMARY_CAP] or "parsed from output",
        })
    return out

def parse_findings(text):
    """Returns (parser_name, findings)."""
    saw, findings, free = parse_heading_findings(text)
    if saw:
        return "headings", findings
    return "citations", parse_citation_findings(free)

trials = []
parsers = []
if mode == "fake":
    ff = fake_findings()
    for i in range(trials_n):
        trials.append({
            "index": i,
            "output": "FAKE RUN for %s (trial %d)" % (case["caseId"], i),
            "findings": ff,
        })
        parsers.append("reference")
else:
    for i, path in enumerate(sys.argv[1:]):
        text = open(path, encoding="utf-8").read()
        parser, findings = parse_findings(text)
        trials.append({"index": i, "output": text, "findings": findings})
        parsers.append(parser)

result = {
    "schemaVersion": 1,
    "caseId": case["caseId"],
    "agent": case["agent"],
    "promptRoot": os.environ["AE_PROMPT_ROOT"],
    "harness": os.environ["AE_HARNESS"],
    # parserByTrial[i] names how trials[i].findings were produced: "headings"
    # (code-review severity sections), "citations" (fallback scan) or
    # "reference" (fake mode, from the case's expectedFindings).
    "runMeta": dict(
        {"trialsRequested": trials_n, "parserByTrial": parsers},
        **({"eraCommit": os.environ["AE_ERA"], "layerPin": os.environ["AE_LAYER_PIN"]}
           if os.environ["AE_ERA"] else {})),
    "case": case,
    "trials": trials,
}
with open(os.environ["AE_OUT"], "w", encoding="utf-8") as f:
    json.dump(result, f, indent=2)
PYEOF

if [[ ! -f "$OUT_PATH" ]]; then
    echo "FAIL: result assembly reported success but $OUT_PATH does not exist." >&2
    exit 1
fi

echo "[agent-eval-run] case=$CASE_ID harness=$HARNESS trials=$TRIALS prompt-root=$PROMPT_ROOT"
echo "[agent-eval-run] done. result: $OUT_PATH"
# Print ONLY the path on the last line so callers can RESULT=$(agent-eval-run.sh ...).
echo "$OUT_PATH"
