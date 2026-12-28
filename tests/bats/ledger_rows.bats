#!/usr/bin/env bats
# The append-only JSONL ledgers merge with `merge=union` (.gitattributes): both
# sides' rows stay, without a conflict. This is the check that such a merge, or a
# hand edit, left no broken and no doubled row, and that a merge has one snapshot: a
# union merge keeps the old version of a corrected row beside the new one.

LEDGERS=(docs/self-improvement/autonomy-grants.jsonl docs/self-improvement/merge-snapshots.jsonl)

setup() {
    REPO_ROOT="$(git -C "$BATS_TEST_DIRNAME" rev-parse --show-toplevel)"
}

# Prints what is wrong with ledger $1; no output means it is fine.
bad_rows() {
    python3 - "$1" <<'PY'
import json, sys
# Two merges that were recorded twice before this check (#2721, #2790).
KNOWN_TWICE = ("9fa086252de439d4fb940dcd9b488e3b6235ff11", "0f26022943fc6de651aeb58bdafa4357ee2bc18e")
text = open(sys.argv[1], encoding="utf-8", newline="").read()
if text and not text.endswith("\n"):
    print("no newline after the last row: the next append would garble it")
seen = {}
for n, row in enumerate(text.split("\n")[:-1] if text.endswith("\n") else text.split("\n"), 1):
    try:
        obj = json.loads(row)
    except ValueError:
        obj = None
    if not isinstance(obj, dict):
        print(f"line {n}: not one JSON object")
        continue
    commit = str(obj.get("mergeCommit") or "")
    key = (obj.get("pr"), commit) if commit else row
    if key in seen and not commit.startswith(KNOWN_TWICE):
        print(f"line {n}: same {'pr and mergeCommit' if commit else 'row'} as line {seen[key]}")
    seen.setdefault(key, n)
PY
}

@test "ledgers: every row is one JSON object and none is there twice" {
    for f in "${LEDGERS[@]}"; do
        run bad_rows "$REPO_ROOT/$f"
        echo "$f: $output"
        [ "$status" -eq 0 ]
        [ -z "$output" ]
    done
}

@test "ledgers: the check sees a garbled, a doubled, an empty and an unfinished row" {
    f="$BATS_TEST_TMPDIR/l.jsonl"
    printf '{"a":1}\n{"a":2}\n' > "$f"; [ -z "$(bad_rows "$f")" ]
    printf '{"a":1}{"a":2}\n' > "$f"; [[ "$(bad_rows "$f")" == "line 1: not one JSON object" ]]
    printf '{"a":1}\n<<<<<<< HEAD\n' > "$f"; [[ "$(bad_rows "$f")" == "line 2: not one"* ]]
    printf '{"a":1}\n\n{"a":2}\n' > "$f"; [[ "$(bad_rows "$f")" == "line 2: not one"* ]]
    printf '{"a":1}\n{"a":2}\n{"a":1}\n' > "$f"; [[ "$(bad_rows "$f")" == "line 3: same row as line 1" ]]
    printf '{"pr":1,"mergeCommit":"x","redChecks":[]}\n{"pr":2,"mergeCommit":"y"}\n{"pr":1,"mergeCommit":"x","redChecks":["CI"]}\n' > "$f"
    [[ "$(bad_rows "$f")" == "line 3: same pr and mergeCommit as line 1" ]]
    printf '{"a":1}\n{"a":2}' > "$f"; [[ "$(bad_rows "$f")" == "no newline after"* ]]
}

@test "ledgers: two branches that each append a row merge locally with both rows" {
    r="$BATS_TEST_TMPDIR/r"
    git init -q -b main "$r"
    git -C "$r" config user.name t; git -C "$r" config user.email t@example.invalid
    git -C "$r" config commit.gpgsign false
    cp "$REPO_ROOT/.gitattributes" "$r/"
    mkdir -p "$r/docs/self-improvement"
    for f in "${LEDGERS[@]}"; do echo '{"n":0}' > "$r/$f"; done
    git -C "$r" add -A; git -C "$r" commit -qm base
    git -C "$r" switch -qc other
    for f in "${LEDGERS[@]}"; do echo '{"n":1}' >> "$r/$f"; done
    git -C "$r" commit -qam other
    git -C "$r" switch -q main
    for f in "${LEDGERS[@]}"; do echo '{"n":2}' >> "$r/$f"; done
    git -C "$r" commit -qam main
    git -C "$r" merge -q --no-edit other
    for f in "${LEDGERS[@]}"; do
        [ "$(sort "$r/$f")" = $'{"n":0}\n{"n":1}\n{"n":2}' ]
        [ -z "$(bad_rows "$r/$f")" ]
    done
}
