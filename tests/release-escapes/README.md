# Release escapes

A release escape is a defect that reached users in a published version. Each one has a record here,
one file per Issue, and the record names the test that now fails on that defect. Release gate R9
reads the directory:

- `scripts/publish/release-escapes.py check` runs on every pull request (case 1 and 2 of
  `tests/bats/release_escapes.bats`, lane "Agentic self-tests (bats)"). It needs no network. It
  fails when a record is malformed, when a test a closed record names is gone, renamed, skipped or
  no longer run by a lane a release reads, and when a change deletes a record or takes a test away.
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
  "fixed_by": 3350,
  "tests": [
    {"kind": "bats", "path": "tests/bats/release_package_contents.bats", "name": "the case's full name"}
  ]
}
```

| Key | Meaning |
|---|---|
| `versions` | The published versions that had the defect, `X.Y.Z`. |
| `state` | `open`, `closed`, `no-test-possible` or `not-an-escape` (next table). |
| `root_cause` | Free text, or exactly `not established`. A record with that value is listed in every release run summary. |
| `gate` | The release gate that should have caught it: `R1` to `R8`, or `none` when no gate has this in scope. |
| `gate_existed` | Whether that gate was in place when the first of `versions` was released. |
| `fixed_by` | Optional: the pull request that fixed the defect. |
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

## What proves a test

| `kind` | `name` is | Proven when | Lane named |
|---|---|---|---|
| `bats` | the case's full name | the file has that case, the case and `setup()` cannot skip, a wrapper `scripts/dev/test-*.sh` names the file and CI does not leave that wrapper out | `agentic-selftests.yml`, "Agentic self-tests (bats)" |
| `doctest` | the `TEST_CASE` name | the case is in the file outside comments, strings and `#if 0`, has no `skip`, `may_fail` or `should_fail` decorator, and the file is in the source list of `SmatchetTests`, `SmatchetLuaTests` or `SmatchetCommandsTests` | `build-and-test.yml`, "Windows + MSVC" or "Mobile — POSIX core compile gate (Linux clang)" |
| `ui` | `Group/Name` of `IM_REGISTER_TEST` | both are written as literals in the file, the file is compiled into the UI suite, its register function is called from `ui_tests_registry.cpp`, and the test is not in `tests/ui/not-run-in-ci.txt` | `build-and-test.yml`, "Bucket-E UI tests (Mesa headless GL)" and "Every UI test runs in a lane" |
| `snapshot` | one whole line of a `tests/contracts/*.snap` file | the line is there and the snapshot is one a test reads | the lane of that reader |

Each lane is proven as well: its job still has the line that runs the tests, and its workflow is
one `release-gate.json` lists as required or checked. A test that exists only in a nightly rig, a
quarantine list or a commented-out line is not proven.

The proof is by reading the sources. It does not run the test and cannot tell whether the test
would fail on the defect: that is what the review of the record's pull request is for.

## A security escape

The record of a defect that is a vulnerability holds a reference and nothing else. File name
`private-<n>.json`:

```json
{"schema": 1, "visibility": "private", "reference": "GHSA-xxxx-xxxx-xxxx"}
```

`reference` is an advisory id (`GHSA-…`), a CVE id, or `SECURITY-YYYY-MM-DD` for a report made
through [`SECURITY.md`](../../SECURITY.md). No other key is accepted: not what escaped, not the
versions, not a test name. Such a record never refuses a release and is listed in every run
summary. Its test is tracked in the private advisory.

## Changing a record

- A record is never deleted.
- A `closed` record keeps its tests. One may be replaced (a rename is a replacement); the diff of
  the record is then what the reviewer reads. If the test turns out wrong, set the record to `open`.
- A `closed` record does not become `not-an-escape`.

## Listing what is owed

```bash
python3 scripts/publish/release-gate.py escapes --repo <owner>/<name> [--tag vX.Y.Z]
```

Reads the Issues and the public releases (read-only) and prints what a release would be refused
for. Exit code 1 when something is owed.
