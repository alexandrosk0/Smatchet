# Release escapes

A release escape is a defect that reached users in a published version. Each one has a record here,
one file per Issue, and the record names the test that now fails on that defect. Release gate R9
reads the directory:

- `scripts/publish/release-escapes.py check` runs on every pull request (the cases "the ledger
  as committed ..." and "nothing was taken from the ledger since develop" of
  `tests/bats/release_escapes.bats`, lane "Agentic self-tests (bats)"). It needs no network. It
  fails when a record is malformed, when a test a closed record names is gone, renamed, skipped or
  no longer run by a lane a release reads, and when a change deletes a record or takes a test away.
  The job summary of that lane lists the issues whose test is owed.
- `scripts/publish/release-gate.py run` (job `prove-commit` of `release.yml`) refuses a release
  while an Issue names a published version and has no record, while a record is `open`, and when
  the check above fails on the tagged commit.

What to do with a regression report, the waiver and what the gate does not read:
[`scripts/publish/SIGNING.md`, "Release escapes"](../../scripts/publish/SIGNING.md#release-escapes).

## A record

File name: `<issue number>.json`. Unknown keys are refused.

```json
{
  "schema": 1,
  "issue": 3288,
  "versions": ["0.7.0"],
  "state": "closed",
  "what_escaped": "One or two sentences: what a user saw.",
  "root_cause": "Blameless, and only what the code or the linked Issue shows. Otherwise: not established",
  "gate": "R2",
  "gate_existed": false,
  "fixed_by": [3350],
  "tests": [
    {"kind": "bats", "path": "tests/bats/release_package_contents.bats", "name": "the case's full name"}
  ]
}
```

| Key | Meaning |
|---|---|
| `versions` | The published versions that had the defect, `X.Y.Z`. In a record that says the report is not an escape: the versions the report names. |
| `state` | `open`, `closed`, `no-test-possible` or `not-an-escape` (next table). |
| `root_cause` | Free text, or exactly `not established`. A record with that value is listed in every release run summary. |
| `gate` | The release gate that should have caught it: `R1` to `R8`, or `none` when no gate has this in scope. |
| `gate_existed` | Whether that gate was in place when the first of `versions` was released. |
| `fixed_by` | Optional: the pull requests that fixed the defect, as a list of numbers. |
| `tests` | For `closed` only: 1 to 8 tests, each `{kind, path, name}`. |
| `reason`, `owner`, `decided` | See the states. |

| State | Needs | A release |
|---|---|---|
| `open` | `reason`: what is still owed | is refused |
| `closed` | `tests` | passes while every test is proven |
| `no-test-possible` | `reason`, `owner` (a person's GitHub login), `decided` (`YYYY-MM-DD`) | passes; the record is listed in every run summary |
| `not-an-escape` | the same three | passes; the record is listed in every run summary |

`no-test-possible` and `not-an-escape` are a person's decisions. An agent does not set them: it
leaves the record `open` and says in `reason` what it found.

Bounds: a file of the ledger, and every file the proof reads, is at most 4 MiB (4,194,304
bytes); a record nests lists and objects at most four deep (the record, `tests`, one test, one
more); the ledger holds at most 5,000 files and a closed record names at most 8 tests. A file
over the size bound stops the check as undecided (exit 3); a record that is too deep is refused
before any of its fields is read.

## What proves a test

| `kind` | `name` is | Proven when | Lane named |
|---|---|---|---|
| `bats` | the case's full name | the file has that case once; neither the case, nor `setup`, `setup_file`, nor a function of the file they call can `skip` (in `setup`, the one-line guard `command -v <tool> >/dev/null 2>&1 || skip "..."`, the PyYAML guard and the shard filter are allowed, in exactly that form), and no line outside the cases and functions skips, calls a function that skips, or has `exit` or `return`; a wrapper `scripts/dev/test-*.sh` names the file without handing bats a filter, and CI does not leave that wrapper out | `agentic-selftests.yml`, "Agentic self-tests (bats)" |
| `doctest` | the `TEST_CASE` name | the case is in the file outside comments, strings and `#if 0`; neither it nor a test suite of the file has a `skip`, `may_fail`, `should_fail` or `expected_failures` decorator; it is not quarantined; and the file is in the source list of `SmatchetTests`, `SmatchetLuaTests` or `SmatchetCommandsTests` | `build-and-test.yml`, "Windows + MSVC" or "Mobile — POSIX core compile gate (Linux clang)" |
| `ui` | `Group/Name` of `IM_REGISTER_TEST` | both are written as literals in the file, the file is compiled into the UI suite, the registration is in a `SmatchetRegister...` function that `ui_tests_registry.cpp` calls, or in a helper of the file that such a function reaches, and the test is not in `tests/ui/not-run-in-ci.txt` | `build-and-test.yml`, "Bucket-E UI tests (Mesa headless GL)" and "Every UI test runs in a lane" |
| `contract-snapshot` | one whole line of a `tests/contracts/*.snap` file (not a comment line) | the line is there, and the case that compares that snapshot is proven like a `doctest` | the lane of that case |

Each lane is proven as well: its job still has the line that runs the tests, in a step without
`continue-on-error` and without an `if:` other than `always()` (also with the key quoted or with blanks before its colon); the job has no
`continue-on-error` and no condition but the reviewed one; and its workflow is one
`release-gate.json` lists as required or checked. A test that exists only in a nightly rig, a
quarantine list or a commented-out line is not proven.

### What the proof does not show

The proof is by reading the sources. It does not run the test.

- **That the test fails on the defect.** That is what the review of the record's pull request is
  for. A test may pin the product (a case on the installer script) or the gate that catches the
  defect (a case on the upgrade matrix); a record that names only the second kind says so in
  `what_escaped` or `root_cause`.
- **A test emptied from the inside**: a body that returns at once, or holds no assertion.
- **Code left out by the build**: `#if false`, `#if 1 ... #else`, another preprocessor condition,
  a CMake `if()` or a CMake bracket comment around the source line. Only `#if 0` is read.
- **A lane step whose script no longer reaches the line**: an `exit 0` above it, or the line
  inside a branch that is never taken. The lines of the release workflow itself are pinned by
  `release-workflow-lint.py`; the lanes' scripts are not.
- **A lane step that swallows the failure in its script**: `set +e` above the line, `|| true`
  after it, a `shell:` that does.
- **A workflow key in a form YAML allows and nobody writes**: a `?` key, an escaped or tagged
  key, a merge key (`<<:`).
- **A case or a registration under a condition**: an `if` around a bats case, a UI helper
  called only `if (...)`, a ctest with `WILL_FAIL` or `SKIP_RETURN_CODE`. A call counts as made
  wherever it stands.
- **Shell the reader loses its place in.** Strings, here-documents and `$(...)` are followed
  across lines; some shell is not read right (`"${x%'"'}"`, a `case` pattern inside `$(...)`).
  Three things stand against a wrong reading. Every line is read a second time as written, and
  a file in which that reading finds the word `skip` where the first sees text is refused whole,
  so a bats file with a recorded case cannot say "skip" in a here-document or in a string that
  runs over lines. A file in which a string or here-document is still open where a case starts
  is refused whole. A call of a helper that skips is looked for in the lines as written too.
  A function starts where a line as written says so, whatever the first reading takes the line
  for, and what follows such a line inside another function counts for that function too. What is left: a stub inside a hook closed by an indented brace, where a `}` that is a word ends the hook early in the count and a spare `{` elsewhere in the file evens the count out (a file that closes more braces than it opens is refused whole); a second function on the line of another, and an `exit` or a call of a
  skipping helper at the top of a file behind a quote the reading lost.
- **A skip that is built at run time** (`eval`, a variable that holds the word), and **a skip
  from another file**: a helper that a bats file loads or sources, and a UI test that
  ends early with its own "SKIP:" line (the job "Every UI test runs in a lane" fails for that).

The bounds above limit size, not time: a test file made of one very long line can take the
check minutes. Such a file slows its own pull request's lane; in the release job it ends in a
timeout, which refuses. The release gate reads the closed Issues page by page, once at the start
and once more after a wait; an Issue that leaves that list between two pages can hide the one
that moves up into its place until the next of these readings, or the next run.

## A security escape

The record of a defect that is a vulnerability says nothing about the defect. File name
`private-<n>.json`:

```json
{"schema": 1, "visibility": "private", "reference": "GHSA-xxxx-xxxx-xxxx", "state": "open"}
```

```json
{"schema": 1, "visibility": "private", "reference": "GHSA-xxxx-xxxx-xxxx", "state": "closed",
 "owner": "a-login", "decided": "2026-12-30"}
```

- `reference` is an advisory id (`GHSA-...`), a CVE id, or `SECURITY-YYYY-MM-DD` for a report
  made through [`SECURITY.md`](../../SECURITY.md).
- `state` is `open` or `closed`. An open private record refuses a release like any other. A
  closed one needs `owner` and `decided`: the test may not be nameable in public, so **its proof
  is that person's word, not this script's**. The script checks the form and nothing else.
- No other key is accepted: not what escaped, not the versions, not a test name, not the number
  of a public issue. The checker does not repeat the name of a key it refuses.
- Every private record is listed in every release run summary, by file name and reference.

When to add it: with the fix, or when the advisory is published. A private record added before
the fix is out tells everyone that published versions have an unfixed vulnerability.

If the vulnerability was reported in a public issue that names a version, the gate asks for a
record of that issue. Do not write one. Move the report to a private advisory
([`SECURITY.md`](../../SECURITY.md)), close the public issue as "not planned" (the gate then
names it by number only), and add the private record when the fix is out.

## Changing a record

- A record is never deleted.
- A `closed` record keeps its tests. One may be replaced (a rename is a replacement); the diff of
  the record is then what the reviewer reads. If the test turns out wrong, set the record to `open`.
- A `closed` record does not become `not-an-escape` or `no-test-possible`.
- A record is not made private: that would delete the public one. The private form is for a
  defect that was never described here.

## Listing what is owed

```bash
python3 scripts/publish/release-gate.py escapes --repo <owner>/<name> [--tag vX.Y.Z]
```

Reads the Issues and the public releases (read-only) and prints what a release would be refused
for. Exit code 1 when something is owed.
