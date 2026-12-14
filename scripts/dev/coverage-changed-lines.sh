#!/usr/bin/env bash
# coverage-changed-lines.sh — REPORT-ONLY line coverage of the lines a PR changed.
#
# Sibling of coverage.sh (whole-repo floor, blocking), coverage-perfile-gate.sh
# (named high-risk units, blocking) and coverage-delta-gate.sh (structural test
# delta, blocking). This one never blocks: it is the evidence half of the
# test-first rule (agent-layer/docs/agent-rules/ship-loops.md § Test-first),
# which asks that the code a change touches be covered BEFORE it changes. The
# user chose characterization-first over a numeric changed-line target, so the
# number is reported in the job summary for the reviewer, not gated: a 100%
# changed-line floor would misfire on every UI / Standalone / DX12 line the
# Windows test build never compiles.
#
# INPUTS
#   * the Cobertura XML coverage.sh writes (OpenCppCoverage: one
#     <class filename="..."> per source file, one <line number= hits=> per
#     coverable line);
#   * the lines this branch ADDED or CHANGED vs the merge-base with --base
#     (git diff -U0), restricted to project.config.json coverage.test_first
#     product_globs minus exclude_globs and test_globs.
# A changed line the XML lists is "coverable" and counts; a changed line it does
# not list (comment, blank, declaration) is ignored; a changed FILE the XML does
# not contain at all is reported as "not in the coverage build" (excluded UI, a
# Standalone-only TU, a feature-gated-out unit).
#
# Usage:
#   bash scripts/dev/coverage-changed-lines.sh --xml coverage/coverage.xml [--base origin/develop]
#   bash scripts/dev/coverage-changed-lines.sh --selftest
# Writes Markdown to $GITHUB_STEP_SUMMARY when set, and always to stdout.
#
# Exit: 0 on every run that reaches the report (a missing XML, base or config
#       is a note, not a failure); 1 = --selftest failure; 2 = usage error or
#       no python interpreter. The CI step is continue-on-error regardless.
#
# selftest: asserts-failure
set -euo pipefail

# Python via the layer's resolve_py (a Windows runner's `python3` can be the
# Store stub that never runs): the mount when present, else this tree.
_ccl_layer="$(CDPATH='' cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[ -f "$_ccl_layer/agent-layer/agents/scripts/core/lib/resolve-py.sh" ] && _ccl_layer="$_ccl_layer/agent-layer"
# shellcheck source=agents/scripts/core/lib/resolve-py.sh
. "$_ccl_layer/agents/scripts/core/lib/resolve-py.sh"
PY="$(resolve_py)" || PY=""

usage() { echo "usage: coverage-changed-lines.sh --xml <coverage.xml> [--base <ref>] [--config <file>] | --selftest" >&2; }

# _report <xml> <base> <config> — every input crosses into python via argv.
_report() {
    "$PY" - "$1" "$2" "$3" <<'PY'
import fnmatch, json, os, re, subprocess, sys

xml_path, base, config = sys.argv[1:4]
out = []
def emit():
    text = "\n".join(out) + "\n"
    sys.stdout.write(text)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as fh:
            fh.write(text)

out.append("### Changed-line coverage (report-only — test-first evidence)")
out.append("")
try:
    tf = (json.load(open(config, encoding="utf-8")).get("coverage") or {}).get("test_first") or {}
except (OSError, ValueError) as e:
    out.append("_Not computed: cannot read %s (%s)._" % (config, e)); emit(); sys.exit(0)
prod = tf.get("product_globs") or []
excl = tf.get("exclude_globs") or []
tests = tf.get("test_globs") or []
if not prod:
    out.append("_Not computed: no coverage.test_first.product_globs in %s._" % config); emit(); sys.exit(0)
def is_product(p):
    m = lambda gs: any(fnmatch.fnmatchcase(p, g) for g in gs)
    return m(prod) and not m(excl) and not m(tests)

def git(*a):
    r = subprocess.run(["git", *a], capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode != 0:
        raise RuntimeError(r.stderr.strip())
    return r.stdout
try:
    mb = git("merge-base", base, "HEAD").strip()
    diff = git("diff", "-U0", "--no-renames", "--no-color", mb, "HEAD", "--", *sorted({g.split("*")[0] or "." for g in prod}))
except RuntimeError as e:
    out.append("_Not computed: git cannot diff against %s (%s)._" % (base, e)); emit(); sys.exit(0)

changed = {}
cur = None
in_hdr = False  # between `diff --git` and the file's first `@@`: only there is `+++ ` a header
for line in diff.splitlines():
    if line.startswith("diff --git "):
        in_hdr, cur = True, None
        continue
    if in_hdr and line.startswith("+++ "):
        p = line[4:]
        cur = p[2:] if p.startswith("b/") else None
        if cur is not None and not is_product(cur):
            cur = None
        continue
    m = re.match(r"@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@", line)
    if m:
        in_hdr = False
    if m and cur is not None:
        start, count = int(m.group(1)), int(m.group(2) or "1")
        changed.setdefault(cur, set()).update(range(start, start + count))
if not changed:
    out.append("No product lines changed vs `%s`." % base); emit(); sys.exit(0)

try:
    text = open(xml_path, encoding="utf-8", errors="replace").read()
except OSError:
    out.append("_Not computed: no coverage XML at %s._" % xml_path); emit(); sys.exit(0)
hits = {}  # normalised xml filename -> {line: hits}
for m in re.finditer(r"<class\b([^>]*)>(.*?)</class>", text, re.DOTALL):
    fn = re.search(r'filename="([^"]*)"', m.group(1))
    if not fn:
        continue
    key = fn.group(1).replace("\\", "/").lower()
    d = hits.setdefault(key, {})
    for lm in re.finditer(r'<line\b[^>]*\bnumber="(\d+)"[^>]*\bhits="(\d+)"', m.group(2)):
        n, h = int(lm.group(1)), int(lm.group(2))
        d[n] = max(d.get(n, 0), h)

def lookup(path):
    want = path.lower()
    for k, v in hits.items():
        if k == want or k.endswith("/" + want):
            return v
    return None

def ranges(ns):
    ns = sorted(ns); res = []; i = 0
    while i < len(ns):
        j = i
        while j + 1 < len(ns) and ns[j + 1] == ns[j] + 1:
            j += 1
        res.append(str(ns[i]) if i == j else "%d-%d" % (ns[i], ns[j])); i = j + 1
    return res

rows, absent = [], []
tot_cov = tot_all = 0
for path in sorted(changed):
    lines = lookup(path)
    if lines is None:
        absent.append(path); continue
    coverable = [n for n in changed[path] if n in lines]
    if not coverable:
        continue
    cov = [n for n in coverable if lines[n] > 0]
    miss = [n for n in coverable if lines[n] == 0]
    tot_cov += len(cov); tot_all += len(coverable)
    r = ranges(miss)
    rows.append("| `%s` | %d/%d | %s |" % (path, len(cov), len(coverable),
                ", ".join(r[:12]) + (" …" if len(r) > 12 else "") if r else "—"))
if tot_all:
    out.append("**%d/%d changed coverable lines covered (%d%%)** vs `%s`. Not a gate: the "
               "test-first rule asks for coverage before the change; see the PR body's "
               "`test-first:` line." % (tot_cov, tot_all, tot_cov * 100 // tot_all, base))
    out.append("")
    out.append("| File | Covered | Uncovered changed lines |")
    out.append("|---|---|---|")
    out.extend(rows)
else:
    out.append("No changed line is coverable in this build.")
if absent:
    out.append("")
    out.append("Not in the coverage build (excluded or not compiled into the tests): " +
               ", ".join("`%s`" % p for p in absent[:20]) + (" …" if len(absent) > 20 else ""))
emit()
PY
}

run_selftest() {
    local tmp rc=0 out
    tmp="$(mktemp -d)" || return 2
    # shellcheck disable=SC2064  # expand now: $tmp is fixed for this run
    trap "rm -rf '$tmp'" RETURN
    (
        cd "$tmp" && git init -q -b develop . && git config user.email t@t && git config user.name t
        mkdir -p src tests vendor
        printf 'a\nb\nc\nd\n' > src/f.cpp
        printf 'x\n' > src/g.cpp
        printf 'k\nm\n' > src/h.cpp
        git add -A && git commit -qm base
        git checkout -qb feat
        printf 'a\nB\nC\nd\nE\n' > src/f.cpp      # lines 2,3,5 changed/added
        printf 'k\n++ q\nm\nz\n' > src/h.cpp     # added lines 2 (reads as "+++ q" in -U0) and 4
        printf 'x\ny\n' > src/g.cpp               # line 2 added; g absent from XML
        printf 't\n' > tests/t.cpp                # test path: never counted
        git add -A && git commit -qm change
        printf '{"coverage":{"test_first":{"product_globs":["src/*"],"test_globs":["tests/*"]}}}' > cfg.json
        # f.cpp: line 2 hit, line 3 unhit, line 5 not coverable.
        printf '<coverage><packages><package><classes><class name="f" filename="C:\\w\\Src\\f.cpp"><lines><line number="2" hits="4"/><line number="3" hits="0"/><line number="4" hits="1"/></lines></class><class name="h" filename="C:\\w\\src\\h.cpp"><lines><line number="2" hits="2"/><line number="4" hits="1"/></lines></class></classes></package></packages></coverage>' > cov.xml
    ) >/dev/null 2>&1 || { echo "selftest: fixture setup failed" >&2; return 2; }
    out="$(cd "$tmp" && GITHUB_STEP_SUMMARY="$tmp/summary.md" _report cov.xml develop cfg.json)"
    case "$out" in *"3/4 changed coverable lines covered (75%)"*) ;; *) echo "selftest FAIL: totals: $out" >&2; rc=1 ;; esac
    # shellcheck disable=SC2016  # literal backticks: the Markdown the report prints
    case "$out" in *'| `src/f.cpp` | 1/2 | 3 |'*) ;; *) echo "selftest FAIL: per-file row: $out" >&2; rc=1 ;; esac
    # shellcheck disable=SC2016  # literal backticks, as above
    case "$out" in *'| `src/h.cpp` | 2/2 |'*) ;; *) echo "selftest FAIL: a '++ ' source line was read as a header: $out" >&2; rc=1 ;; esac
    # shellcheck disable=SC2016  # literal backticks, as above
    case "$out" in *'Not in the coverage build'*'`src/g.cpp`'*) ;; *) echo "selftest FAIL: absent file: $out" >&2; rc=1 ;; esac
    case "$out" in *tests/t.cpp*) echo "selftest FAIL: a test path was counted" >&2; rc=1 ;; esac
    [ -s "$tmp/summary.md" ] || { echo "selftest FAIL: no job summary written" >&2; rc=1; }
    out="$(cd "$tmp" && _report missing.xml develop cfg.json)" || { echo "selftest FAIL: missing XML exited non-zero" >&2; rc=1; }
    case "$out" in *"no coverage XML"*) ;; *) echo "selftest FAIL: missing XML note: $out" >&2; rc=1 ;; esac
    [ "$rc" -eq 0 ] && echo "coverage-changed-lines --selftest: PASS (7/7)"
    return "$rc"
}

[ -n "$PY" ] || { echo "coverage-changed-lines: python not on PATH" >&2; exit 2; }
XML="" BASE="origin/develop" CONFIG="project.config.json"
while [ $# -gt 0 ]; do
    case "$1" in
        --selftest) run_selftest; exit $? ;;
        --xml)      [ $# -ge 2 ] || { usage; exit 2; }; XML="$2"; shift 2 ;;
        --xml=*)    XML="${1#*=}"; shift ;;
        --base)     [ $# -ge 2 ] || { usage; exit 2; }; BASE="$2"; shift 2 ;;
        --base=*)   BASE="${1#*=}"; shift ;;
        --config)   [ $# -ge 2 ] || { usage; exit 2; }; CONFIG="$2"; shift 2 ;;
        --config=*) CONFIG="${1#*=}"; shift ;;
        -h|--help)  usage; exit 0 ;;
        *)          usage; exit 2 ;;
    esac
done
[ -n "$XML" ] || { usage; exit 2; }
_report "$XML" "$BASE" "$CONFIG"
