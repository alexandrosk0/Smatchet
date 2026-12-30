#!/usr/bin/env python3
"""release-escapes.py -- the ledger of release escapes and the proof of its tests (gate R9).

A release escape is a defect that shipped in a published release. Each one has a record,
tests/release-escapes/<issue>.json, that names the release gate which should have caught it
and the test that fails on it now. This script reads the records and proves, from the files
of the tree alone (no network), that every test a closed record names

  * is declared in the file the record names,
  * is in the list its runner is built from, and the lane that runs that list is in a
    workflow the release gate reads (scripts/publish/release-gate.json),
  * is not switched off by a mechanism this script knows (TEST_KINDS below).

A record whose test was deleted, renamed, skipped or dropped from its list fails `check`, and
`check` runs on every pull request (tests/bats/release_escapes.bats): that is what makes the
test permanent. The release gate (release-gate.py) loads this file for the same proof and for
the list of records that are still owed.

What it does not prove: that the test fails on the escaped behaviour (review decides that),
that a preprocessor or CMake condition leaves the test compiled in, or that a UI test does
not end early with its own "SKIP:" line (the job "Every UI test runs in a lane" does).

Commands:
  check   [--root R] [--base REF] [--summary-file F]
                                   every record is well formed and every closed record's
                                   tests are proven. With --base: no record that exists at
                                   the merge base with REF was deleted, turned from closed
                                   into not-an-escape, or left closed with fewer tests.
                                   With --summary-file: the reminder, the numbers of the
                                   issues whose test is owed, appended to F (a job summary).
  report  [--root R]               one line per record, by state.

Exit codes:
  0  clean
  1  findings (one per line)
  2  usage error
  3  an input could not be read (a refusal too)

Tests: tests/bats/release_escapes.bats.
selftest: asserts-failure
"""

import argparse
import json
import os
import re
import subprocess
import sys
import unicodedata

EXIT_OK = 0
EXIT_FINDINGS = 1
EXIT_USAGE = 2
EXIT_ERROR = 3

SCHEMA = 1
LEDGER_DIR = "tests/release-escapes"
MANIFEST = "scripts/publish/release-gate.json"
README = "README.md"
# One record is a few hundred bytes; the largest file read is build-and-test.yml (about 200 KB).
MAX_FILE_BYTES = 4 * 1024 * 1024
MAX_RECORDS = 5000
MAX_TESTS = 8
GIT_SECONDS = 60

STATES = ("open", "closed", "no-test-possible", "not-an-escape")
GATES = ("R1", "R2", "R3", "R4", "R5", "R6", "R7", "R8", "none")
NOT_ESTABLISHED = "not established"
TEXT_MIN = 15
TEXT_MAX = 2000
RECORD_NAME = re.compile(r"^(?:[1-9][0-9]{0,8}|private-[1-9][0-9]{0,5})\.json\Z")
VERSION = re.compile(r"^[0-9]+\.[0-9]+\.[0-9]+\Z")
LOGIN = re.compile(r"^[A-Za-z0-9](?:[A-Za-z0-9-]{0,38})\Z")
DATE = re.compile(r"^[0-9]{4}-[0-9]{2}-[0-9]{2}\Z")
# A private record says where the report is, in a form that cannot hold a description.
PRIVATE_REFERENCE = re.compile(
    r"^(?:GHSA(?:-[0-9a-z]{4}){3}|CVE-[0-9]{4}-[0-9]{4,7}|SECURITY-[0-9]{4}-[0-9]{2}-[0-9]{2}(?:-[0-9]{1,3})?)\Z")

PUBLIC_FIELDS = {
    "schema", "issue", "versions", "state", "what_escaped", "root_cause", "gate", "gate_existed",
    "tests", "reason", "owner", "decided", "fixed_by",
}
PRIVATE_FIELDS = {"schema", "visibility", "reference"}
TEST_FIELDS = {"kind", "path", "name"}

BUILD_AND_TEST = "build-and-test.yml"
SELFTESTS = "agentic-selftests.yml"
# Where each list of tests is run: (workflow file, job name, lines of the job that must be there
# word for word, indentation aside). A lane that stops running its list fails every record of
# the kind, which is the point: the record's test would no longer run anywhere.
LANE_BATS = (SELFTESTS, "Agentic self-tests (bats)", ("run: bash scripts/dev/run-selftests-parallel.sh",))
LANE_CTEST = (BUILD_AND_TEST, "Windows + MSVC", ("run: ctest --output-on-failure --no-tests=error",))
LANE_POSIX = (BUILD_AND_TEST, "Mobile — POSIX core compile gate (Linux clang)",
              ("./build/posix-core-check/tests/SmatchetCommandsTests",))
# The UI run step may fail without failing its job, so the line that turns a failed run into a
# failed job is pinned with it, and so is the job that fails for a test no lane ran.
LANES_UI = (
    (BUILD_AND_TEST, "Bucket-E UI tests (Mesa headless GL)", ('if [ "$status" = "fail" ]; then',)),
    (BUILD_AND_TEST, "Every UI test runs in a lane",
     ("run: python3 scripts/ci/ui-test-coverage.py --records ui-test-records --allow tests/ui/not-run-in-ci.txt",)),
)
# CMake target -> (the file that lists its sources, the directory its paths are relative to,
# the line that hands it to ctest or None, its lane).
DOCTEST_TARGETS = {
    "SmatchetTests": ("tests/CMakeLists.txt", "tests", "add_test(NAME smatchet_tests COMMAND SmatchetTests)", LANE_CTEST),
    "SmatchetLuaTests": ("tests/Lua/CMakeLists.txt", "tests/Lua",
                         "add_test(NAME smatchet_lua_tests COMMAND SmatchetLuaTests)", LANE_CTEST),
    "SmatchetCommandsTests": ("tests/CMakeLists.txt", "tests", None, LANE_POSIX),
}
UI_CMAKE = "tests/ui/CMakeLists.txt"
UI_SOURCES_VARIABLE = "_SMATCHET_UI_TEST_SOURCES"
UI_REGISTRY = "tests/ui/ui_tests_registry.cpp"
UI_NOT_RUN = "tests/ui/not-run-in-ci.txt"
TEST_ALL = "scripts/dev/test-all.sh"
WRAPPER_DIR = "scripts/dev"
# The test that compares each snapshot with what the code registers. A snapshot of the app
# profile (`*-app.snap`) is read by a UI test: such a record names that UI test.
SNAPSHOT_READERS = {
    "commands.snap": "tests/Commands/CommandContractSnapshot.posix.test.cpp",
    "mcp-tools.snap": "tests/Commands/CommandContractSnapshot.posix.test.cpp",
    "config-keys.snap": "tests/Commands/ConfigContractSnapshot.posix.test.cpp",
    "lua-api.snap": "tests/Lua/LuaApiContractSnapshot.test.cpp",
    "lua-api-ui.snap": "tests/Lua/LuaApiContractSnapshot.test.cpp",
    "requests-github.snap": "tests/Commands/TrackerRequestContractSnapshot.posix.test.cpp",
    "requests-jira.snap": "tests/Commands/TrackerRequestContractSnapshot.posix.test.cpp",
    "requests-linear.snap": "tests/Commands/TrackerRequestContractSnapshot.posix.test.cpp",
    "requests-plane.snap": "tests/Commands/TrackerRequestContractSnapshot.posix.test.cpp",
}
PATH_OF_KIND = {
    "bats": re.compile(r"^tests/bats/[A-Za-z0-9_.-]+\.bats\Z"),
    "doctest": re.compile(r"^tests/(?:[A-Za-z0-9_-]+/)+[A-Za-z0-9_.-]+\.test\.cpp\Z"),
    "ui": re.compile(r"^tests/ui/[A-Za-z0-9_.-]+\.cpp\Z"),
    "contract-snapshot": re.compile(r"^tests/contracts/[a-z0-9-]+\.snap\Z"),
}
TEST_KINDS = tuple(sorted(PATH_OF_KIND))
# A `skip` that a bats setup() may hold: a tool the machine lacks, and the shard filter whose
# wrapper counts the cases of all shards. Any other skip there, and any skip in the case itself,
# can switch the case off while the suite stays green.
BATS_SETUP_SKIP_OK = re.compile(
    r"^(?:command -v [A-Za-z0-9_.-]+ >/dev/null 2>&1 \|\| skip \"[^\"]*\""
    r"|python3 -c 'import yaml' 2>/dev/null \|\| skip \"[^\"]*\""
    r"|\[ \$\(\( BATS_TEST_NUMBER % \$\{[A-Z_]+_SHARD#\*/\} \)\) -eq \"\$\{[A-Z_]+_SHARD%/\*\}\" \] \|\| skip \"runs in another shard\")\Z")
BATS_SKIP = re.compile(r"(?:^|[;&|{(]\s*|\b(?:then|do|else)\s+)skip(?:\s|;|$)")
DOCTEST_DECLARATION = re.compile(
    r"(?<![A-Za-z0-9_])(SMATCHET_QUARANTINED_TEST_CASE|TEST_CASE_FIXTURE|TEST_CASE_TEMPLATE|TEST_CASE)\s*\(")
DOCTEST_OFF = re.compile(r"doctest\s*::\s*(skip|may_fail|should_fail|expected_failures)\b")
# Inside a case, a quarantined check only warns when it fails (tests/support/QuarantineTestCase.h).
DOCTEST_SOFT_CHECK = re.compile(r"\bSMATCHET_QT_[A-Z_]+\s*\(")
UI_DECLARATION = re.compile(r"(?<![A-Za-z0-9_])IM_REGISTER_TEST\s*\(")
UI_REGISTER_FUNCTION = re.compile(r"\bvoid\s+(SmatchetRegister[A-Za-z0-9_]+)\s*\(\s*ImGuiTestEngine\b[^)]*\)\s*\{")


class LedgerError(Exception):
    """An input could not be read or is not what it must be. Always a refusal."""


# --------------------------------------------------------------------------- files


def _inside(root, relative):
    """The absolute path of a repository-relative path, refused when it leaves the root."""
    if not isinstance(relative, str) or not relative or relative.startswith("/") or "\\" in relative \
            or any(part in ("", ".", "..") for part in relative.split("/")):
        raise LedgerError("not a path inside the repository: %r" % (relative,))
    full = os.path.realpath(os.path.join(root, relative))
    base = os.path.realpath(root)
    if full != base and not full.startswith(base + os.sep):
        raise LedgerError("%s leads outside the repository" % relative)
    return full


def read_text(root, relative):
    """The text of one file of the tree, or None when there is no such file."""
    full = _inside(root, relative)
    if not os.path.isfile(full):
        return None
    try:
        if os.path.getsize(full) > MAX_FILE_BYTES:
            raise LedgerError("%s is larger than %d bytes" % (relative, MAX_FILE_BYTES))
        with open(full, "rb") as handle:
            data = handle.read(MAX_FILE_BYTES + 1)
    except OSError as error:
        raise LedgerError("cannot read %s: %s" % (relative, error))
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise LedgerError("%s is not UTF-8" % relative)


def _require_text(root, relative, why):
    text = read_text(root, relative)
    if text is None:
        raise LedgerError("%s is missing (%s)" % (relative, why))
    return text


# --------------------------------------------------------------------------- records


def _no_duplicate_keys(pairs):
    seen = {}
    for key, value in pairs:
        if key in seen:
            raise ValueError("the key %r is given twice" % key)
        seen[key] = value
    return seen


def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _prose_problem(value, field):
    """Why a text field is not one paragraph of plain text, or None."""
    if not isinstance(value, str):
        return "\"%s\" must be text" % field
    if not TEXT_MIN <= len(value) <= TEXT_MAX:
        return "\"%s\" must be %d to %d characters" % (field, TEXT_MIN, TEXT_MAX)
    if value != value.strip() or any(unicodedata.category(char).startswith("C") for char in value):
        return "\"%s\" must be one paragraph without line breaks or control characters" % field
    return None


def _private_problems(record):
    problems = []
    extra = sorted(set(record) - PRIVATE_FIELDS)
    if extra:
        # Nothing about a security escape is written here: the record points at the report.
        problems.append("a private record holds only %s; remove %s"
                        % (", ".join(sorted(PRIVATE_FIELDS)), ", ".join(extra)))
    if record.get("visibility") != "private":
        problems.append("\"visibility\" must be \"private\"")
    reference = record.get("reference")
    if not isinstance(reference, str) or not PRIVATE_REFERENCE.match(reference):
        problems.append("\"reference\" must be an advisory id (GHSA-xxxx-xxxx-xxxx, CVE-YYYY-N) or "
                        "SECURITY-YYYY-MM-DD: where the private report is, and nothing about it")
    return problems


def _tests_problems(tests):
    if not isinstance(tests, list) or not 1 <= len(tests) <= MAX_TESTS:
        return ["a closed record names 1 to %d tests under \"tests\"" % MAX_TESTS]
    problems = []
    seen = set()
    for index, test in enumerate(tests):
        where = "tests[%d]" % index
        if not isinstance(test, dict) or set(test) != TEST_FIELDS:
            problems.append("%s must hold exactly kind, path and name" % where)
            continue
        kind, path, name = test["kind"], test["path"], test["name"]
        if kind not in PATH_OF_KIND:
            problems.append("%s: unknown kind %r (known: %s)" % (where, kind, ", ".join(TEST_KINDS)))
            continue
        if not isinstance(path, str) or not PATH_OF_KIND[kind].match(path) or ".." in path:
            problems.append("%s: %r is not a path of a %s test" % (where, path, kind))
        if not isinstance(name, str) or not name.strip() or name != name.strip() or len(name) > 400 \
                or any(unicodedata.category(char).startswith("C") for char in name):
            problems.append("%s: \"name\" must be the test's name, on one line" % where)
        elif (kind, path, name) in seen:
            problems.append("%s names the same test twice" % where)
        if isinstance(path, str) and isinstance(name, str):
            seen.add((kind, path, name))
    return problems


def _public_problems(record, stem):
    problems = []
    extra = sorted(set(record) - PUBLIC_FIELDS)
    if extra:
        problems.append("unknown field(s): %s" % ", ".join(extra))
    if not _is_int(record.get("issue")) or str(record["issue"]) != stem:
        problems.append("\"issue\" must be the issue number, and the file is named after it (%s.json)" % stem)
    versions = record.get("versions")
    if not isinstance(versions, list) or not versions or len(set(map(str, versions))) != len(versions) \
            or not all(isinstance(version, str) and VERSION.match(version) for version in versions):
        problems.append("\"versions\" must list the published versions the defect shipped in, as \"1.2.3\"")
    state = record.get("state")
    if state not in STATES:
        problems.append("\"state\" must be one of %s" % ", ".join(STATES))
    problem = _prose_problem(record.get("what_escaped"), "what_escaped")
    if problem:
        problems.append(problem)
    if record.get("root_cause") != NOT_ESTABLISHED:
        problem = _prose_problem(record.get("root_cause"), "root_cause")
        if problem:
            problems.append(problem + ", or exactly \"%s\"" % NOT_ESTABLISHED)
    if record.get("gate") not in GATES:
        problems.append("\"gate\" must be the release gate that should have caught it: %s" % ", ".join(GATES))
    if not isinstance(record.get("gate_existed"), bool):
        problems.append("\"gate_existed\" must be true or false: whether that gate existed when the version was published")
    fixed_by = record.get("fixed_by", [])
    if not isinstance(fixed_by, list) or not all(_is_int(number) and number > 0 for number in fixed_by):
        problems.append("\"fixed_by\" must be a list of pull request numbers")
    if state == "closed":
        problems.extend(_tests_problems(record.get("tests")))
        for field in ("reason", "owner", "decided"):
            if field in record:
                problems.append("a closed record has no \"%s\"" % field)
        return problems
    if record.get("tests"):
        problems.append("only a closed record names tests; this one is %s" % state)
    problem = _prose_problem(record.get("reason"), "reason")
    if problem:
        problems.append(problem + (": what is still missing" if state == "open" else ": why"))
    if state in ("no-test-possible", "not-an-escape"):
        # A decision that ends the obligation without a test is a person's, by name and date.
        if not isinstance(record.get("owner"), str) or not LOGIN.match(record["owner"]):
            problems.append("\"owner\" must be the GitHub login of the person who made this decision")
        if not isinstance(record.get("decided"), str) or not DATE.match(record["decided"]):
            problems.append("\"decided\" must be the date of the decision, YYYY-MM-DD")
    else:
        for field in ("owner", "decided"):
            if field in record:
                problems.append("an open record has no \"%s\"" % field)
    return problems


def parse_record(text, file_name):
    """(record, problems) for the text of one record file. The record carries `id` and `file`."""
    stem = file_name[:-len(".json")]
    try:
        record = json.loads(text, object_pairs_hook=_no_duplicate_keys)
    except ValueError as error:
        return None, ["not readable as JSON: %s" % error]
    if not isinstance(record, dict):
        return None, ["a record is a JSON object"]
    problems = []
    if record.get("schema") != SCHEMA or isinstance(record.get("schema"), bool):
        problems.append("\"schema\" must be %d" % SCHEMA)
    private = stem.startswith("private-")
    if private != ("visibility" in record):
        problems.append("a private record is named private-<n>.json and holds \"visibility\"; any other "
                        "record is named after its issue and holds neither")
    problems.extend(_private_problems(record) if private else _public_problems(record, stem))
    record = dict(record, id=stem, file=file_name, private=private)
    return record, problems


def load_ledger(root, ledger=LEDGER_DIR):
    """(records, problems): every record under the ledger directory, sorted, and what is wrong
    with them as "<file>: <sentence>" lines. A directory that is missing is an error: a tree
    without its ledger must not read as a tree without escapes."""
    directory = _inside(root, ledger)
    if not os.path.isdir(directory):
        raise LedgerError("the ledger directory %s is missing" % ledger)
    try:
        names = sorted(os.listdir(directory))
    except OSError as error:
        raise LedgerError("cannot list %s: %s" % (ledger, error))
    if len(names) > MAX_RECORDS:
        raise LedgerError("%s holds more than %d files" % (ledger, MAX_RECORDS))
    records = []
    problems = []
    for name in names:
        relative = "%s/%s" % (ledger, name)
        if name == README:
            continue
        if not RECORD_NAME.match(name) or not os.path.isfile(os.path.join(directory, name)):
            problems.append("%s: not a record (records are <issue>.json or private-<n>.json, plus %s)"
                            % (relative, README))
            continue
        record, found = parse_record(read_text(root, relative), name)
        problems.extend("%s: %s" % (relative, problem) for problem in found)
        if record is not None and not found:
            records.append(record)
    return records, problems


# --------------------------------------------------------------------------- source text


def mask_cpp(text):
    """`text` with every comment, string and character literal replaced by blanks of the same
    length (line breaks kept), and with `#if 0` blocks blanked too. Offsets into the result are
    offsets into `text`, so a name is read from `text` where the result shows a literal began."""
    out = list(text)
    index = 0
    length = len(text)

    def blank(start, end):
        for position in range(start, min(end, length)):
            if out[position] != "\n":
                out[position] = " "

    while index < length:
        char = text[index]
        if text.startswith("//", index):
            end = text.find("\n", index)
            end = length if end < 0 else end
            blank(index, end)
            index = end
        elif text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = length if end < 0 else end + 2
            blank(index, end)
            index = end
        elif char == "R" and text.startswith('R"', index) and (index == 0 or not (text[index - 1].isalnum() or text[index - 1] == "_")):
            open_paren = text.find("(", index + 2)
            if open_paren < 0 or open_paren - index > 18:
                index += 1
                continue
            closing = ")" + text[index + 2:open_paren] + '"'
            end = text.find(closing, open_paren + 1)
            end = length if end < 0 else end + len(closing)
            blank(index + 1, end - 1)
            out[index + 1] = '"'
            if end - 1 < length:
                out[end - 1] = '"'
            index = end
        elif char in "\"'":
            end = index + 1
            while end < length and text[end] != char and text[end] != "\n":
                end += 2 if text[end] == "\\" else 1
            end = min(end + 1, length)
            # A digit separator (1'000) is not a literal.
            if char == "'" and index > 0 and text[index - 1].isalnum():
                index += 1
                continue
            blank(index + 1, end - 1)
            index = end
        else:
            index += 1
    masked = "".join(out)
    return _blank_if_zero(masked)


def _blank_if_zero(masked):
    lines = masked.split("\n")
    depth = 0  # nesting inside an `#if 0` block; 0 outside
    for number, line in enumerate(lines):
        directive = re.match(r"\s*#\s*(if|ifdef|ifndef|else|elif|endif)\b\s*(.*)", line)
        if depth:
            if directive and directive.group(1) in ("if", "ifdef", "ifndef"):
                depth += 1
            elif directive and directive.group(1) == "endif":
                depth -= 1
            elif directive and directive.group(1) in ("else", "elif") and depth == 1:
                depth = 0
            lines[number] = " " * len(line)
        elif directive and directive.group(1) == "if" and directive.group(2).strip() == "0":
            depth = 1
            lines[number] = " " * len(line)
    return "\n".join(lines)


def _matching(masked, start, opening, closing):
    """The offset just past the bracket that closes the one at `start`, or -1."""
    depth = 0
    for index in range(start, len(masked)):
        if masked[index] == opening:
            depth += 1
        elif masked[index] == closing:
            depth -= 1
            if depth == 0:
                return index + 1
    return -1


def _literals(text, masked, start, end):
    """The value of the adjacent string literals in [start, end), which must hold nothing else:
    ("joined value", offset after the last one) or (None, start)."""
    value = []
    index = start
    while index < end:
        if masked[index].isspace():
            index += 1
            continue
        if masked[index] != '"':
            break
        close = masked.find('"', index + 1)
        if close < 0 or close >= end:
            return None, start
        value.append(re.sub(r"\\(.)", r"\1", text[index + 1:close]))
        index = close + 1
    if not value:
        return None, start
    return "".join(value), index


def _split_arguments(masked, start, end):
    """Offsets of the top-level commas between `start` and `end`."""
    commas = []
    depth = 0
    for index in range(start, end):
        char = masked[index]
        if char in "(<[{":
            depth += 1
        elif char in ")>]}":
            depth -= 1
        elif char == "," and depth == 0:
            commas.append(index)
    return commas


def strip_hash_comments(text):
    """Shell, CMake or YAML text without its comments (a `#` inside quotes stays)."""
    lines = []
    for line in text.split("\n"):
        quote = None
        for index, char in enumerate(line):
            if quote:
                if char == quote:
                    quote = None
            elif char in "\"'":
                quote = char
            elif char == "#" and (index == 0 or line[index - 1].isspace()):
                line = line[:index]
                break
        lines.append(line)
    return "\n".join(lines)


def cmake_arguments(text, command, first):
    """The arguments of every `command(first ...)` call in a CMake file, comments removed."""
    code = strip_hash_comments(text)
    found = []
    for match in re.finditer(r"(?<![A-Za-z0-9_])%s\s*\(\s*%s(?=[\s)])" % (re.escape(command), re.escape(first)), code):
        end = _matching(code, code.find("(", match.start()), "(", ")")
        if end < 0:
            raise LedgerError("an unclosed %s(%s in a CMake file" % (command, first))
        found.extend(argument.strip('"') for argument in code[match.end():end - 1].split())
    return found


# --------------------------------------------------------------------------- lanes


def _load_manifest(root):
    try:
        manifest = json.loads(_require_text(root, MANIFEST, "it says which workflows a release reads"))
    except ValueError as error:
        raise LedgerError("%s is not JSON: %s" % (MANIFEST, error))
    workflows = manifest.get("workflows") if isinstance(manifest, dict) else None
    if not isinstance(workflows, dict) or not all(isinstance(workflows.get(cls), dict) for cls in ("required", "checked")):
        raise LedgerError("%s has no workflows.required and workflows.checked" % MANIFEST)
    return manifest


def _job_lines(workflow_text, job_name):
    """The lines of the job with that `name:`, comments removed and stripped, or None."""
    lines = strip_hash_comments(workflow_text).split("\n")
    starts = [index for index, line in enumerate(lines) if re.match(r"^  [A-Za-z0-9_-]+:\s*$", line)]
    for position, start in enumerate(starts):
        end = starts[position + 1] if position + 1 < len(starts) else len(lines)
        body = [line.strip() for line in lines[start + 1:end]]
        if "name: %s" % job_name in body or "name: \"%s\"" % job_name in body:
            return body
    return None


class Tree:
    """The files of one tree, read once each, and the lanes proven so far."""

    def __init__(self, root):
        self.root = root
        self._texts = {}
        self._lanes = {}
        self.manifest = _load_manifest(root)

    def text(self, relative):
        if relative not in self._texts:
            self._texts[relative] = read_text(self.root, relative)
        return self._texts[relative]

    def lane(self, lane):
        """(description, problems) of a lane: its job and lines exist, and a release reads it."""
        if lane in self._lanes:
            return self._lanes[lane]
        workflow, job, evidence = lane
        described = "%s, job \"%s\"" % (workflow, job)
        problems = []
        text = self.text(".github/workflows/" + workflow)
        body = _job_lines(text, job) if text is not None else None
        if body is None:
            problems.append("the lane that runs it is gone: no job \"%s\" in .github/workflows/%s" % (job, workflow))
        else:
            for line in evidence:
                if line not in body:
                    problems.append("the job \"%s\" of %s no longer has the line `%s`, so nothing shows it runs the test"
                                    % (job, workflow, line))
        workflows = self.manifest["workflows"]
        if workflow in workflows["required"]:
            if job not in (workflows["required"][workflow].get("required_jobs") or []):
                problems.append("the job \"%s\" is not among the required jobs of %s in %s, so a release does not "
                                "wait for it" % (job, workflow, MANIFEST))
        elif workflow not in workflows["checked"]:
            problems.append("%s is not a workflow the release gate reads (%s lists it neither as required nor as "
                            "checked)" % (workflow, MANIFEST))
        self._lanes[lane] = (described, problems)
        return self._lanes[lane]


# --------------------------------------------------------------------------- the proof, per kind


def _bats_block(lines, header):
    """The body lines of the block that starts with the line `header`, or None."""
    if header not in lines:
        return None
    start = lines.index(header)
    for end in range(start + 1, len(lines)):
        if lines[end] == "}":
            return lines[start + 1:end]
    return None


def prove_bats(tree, path, name):
    text = tree.text(path)
    if text is None:
        return ["%s does not exist" % path], None
    lines = text.split("\n")
    header = "@test \"%s\" {" % name
    count = lines.count(header)
    if count != 1:
        return ["%s has %s case named \"%s\" (a line `%s`)" % (path, "no" if count == 0 else "%d" % count, name, header)], None
    problems = []
    body = _bats_block(lines, header)
    if body is None:
        return ["%s: the case \"%s\" has no closing `}` line" % (path, name)], None
    for line in strip_hash_comments("\n".join(body)).split("\n"):
        if BATS_SKIP.search(line.strip()):
            problems.append("%s: the case \"%s\" can skip itself (`%s`); a skipped case passes without testing"
                            % (path, name, line.strip()[:120]))
    for header_line in ("setup() {", "setup_file() {"):
        for line in strip_hash_comments("\n".join(_bats_block(lines, header_line) or [])).split("\n"):
            if BATS_SKIP.search(line.strip()) and not BATS_SETUP_SKIP_OK.match(line.strip()):
                problems.append("%s: %s can skip every case (`%s`), and it is not one of the known guards "
                                "(a missing tool, the shard filter)" % (path, header_line[:-2], line.strip()[:120]))
    test_all = tree.text(TEST_ALL)
    denied = re.search(r"^CI_SKIP_RE='([^']*)'\s*$", test_all or "", re.MULTILINE)
    if denied is None:
        raise LedgerError("%s has no CI_SKIP_RE='...' line: the wrappers CI leaves out cannot be told" % TEST_ALL)
    try:
        denied = re.compile(denied.group(1))
    except re.error as error:
        raise LedgerError("CI_SKIP_RE in %s is not readable as a pattern: %s" % (TEST_ALL, error))
    wrappers = []
    try:
        names = sorted(os.listdir(_inside(tree.root, WRAPPER_DIR)))
    except OSError as error:
        raise LedgerError("cannot list %s: %s" % (WRAPPER_DIR, error))
    needle = re.compile(r"(?<![A-Za-z0-9_./-])%s(?![A-Za-z0-9_.-])" % re.escape(path))
    for wrapper in names:
        if not (wrapper.startswith("test-") and wrapper.endswith(".sh")):
            continue
        content = tree.text("%s/%s" % (WRAPPER_DIR, wrapper))
        if content is not None and needle.search(strip_hash_comments(content)):
            wrappers.append(wrapper)
    running = [wrapper for wrapper in wrappers if not denied.fullmatch(wrapper[:-len(".sh")])]
    if not wrappers:
        problems.append("%s is run by no wrapper: no %s/test-*.sh names it, so no lane runs it" % (path, WRAPPER_DIR))
    elif not running:
        problems.append("%s is run only by %s, which CI leaves out (CI_SKIP_RE in %s)"
                        % (path, ", ".join(wrappers), TEST_ALL))
    described, lane_problems = tree.lane(LANE_BATS)
    return problems + lane_problems, described


def _doctest_cases(text):
    """Every doctest case of a file: (macro, name or None, offset of the name's end, masked text)."""
    masked = mask_cpp(text)
    cases = []
    for match in DOCTEST_DECLARATION.finditer(masked):
        open_paren = match.end() - 1
        close = _matching(masked, open_paren, "(", ")")
        if close < 0:
            continue
        commas = _split_arguments(masked, open_paren + 1, close - 1)
        macro = match.group(1)
        start = open_paren + 1
        if macro == "TEST_CASE_FIXTURE":
            if not commas:
                continue
            start = commas[0] + 1
        later = [comma for comma in commas if comma >= start]
        name, _ = _literals(text, masked, start, later[0] if later else close - 1)
        cases.append((macro, name, close, masked))
    return cases


def _doctest_registration(tree, path):
    """(target, lane description, problems) for a doctest file."""
    listed = []
    for target, (cmake, base, _, _) in sorted(DOCTEST_TARGETS.items()):
        cmake_text = tree.text(cmake)
        if cmake_text is None or not path.startswith(base + "/"):
            continue
        relative = path[len(base) + 1:]
        arguments = cmake_arguments(cmake_text, "add_executable", target) \
            + cmake_arguments(cmake_text, "target_sources", target)
        accepted = (relative, "${CMAKE_CURRENT_SOURCE_DIR}/" + relative, "${CMAKE_CURRENT_LIST_DIR}/" + relative)
        if any(argument in accepted for argument in arguments):
            listed.append(target)
    if not listed:
        return None, None, ["%s is in the source list of no test program (%s), so it is not compiled and its cases "
                            "never run" % (path, ", ".join(sorted(DOCTEST_TARGETS)))]
    target = listed[0]
    cmake, _, add_test, lane = DOCTEST_TARGETS[target]
    problems = []
    if add_test is not None and add_test not in [line.strip() for line in strip_hash_comments(tree.text(cmake)).split("\n")]:
        problems.append("%s no longer has the line `%s`, so ctest does not run %s" % (cmake, add_test, target))
    described, lane_problems = tree.lane(lane)
    return target, "%s (program %s)" % (described, target), problems + lane_problems


def prove_doctest(tree, path, name):
    text = tree.text(path)
    if text is None:
        return ["%s does not exist" % path], None
    cases = [case for case in _doctest_cases(text) if case[1] == name]
    if len(cases) != 1:
        return ["%s has %s case named \"%s\" (TEST_CASE, TEST_CASE_FIXTURE or TEST_CASE_TEMPLATE; a case inside "
                "a comment or `#if 0` does not count)" % (path, "no" if not cases else "%d" % len(cases), name)], None
    macro, _, close, masked = cases[0]
    problems = []
    if macro == "SMATCHET_QUARANTINED_TEST_CASE":
        problems.append("%s: the case \"%s\" is quarantined: its failures only warn" % (path, name))
    brace = masked.find("{", close)
    decorators = masked[close:brace if brace >= 0 else len(masked)]
    # doctest takes its decorators inside the parentheses (`"name" * doctest::skip()`); what
    # stands between the closing parenthesis and the body is read too.
    switched = DOCTEST_OFF.search(masked[masked.rfind(macro, 0, close):close] + decorators)
    if switched:
        problems.append("%s: the case \"%s\" carries doctest::%s, so it does not fail the run" % (path, name, switched.group(1)))
    body_end = _matching(masked, brace, "{", "}") if brace >= 0 else -1
    if body_end < 0:
        problems.append("%s: the case \"%s\" has no body" % (path, name))
    elif DOCTEST_SOFT_CHECK.search(masked[brace:body_end]):
        problems.append("%s: the case \"%s\" uses a quarantined check (SMATCHET_QT_...), which only warns when it fails"
                        % (path, name))
    _, described, registration = _doctest_registration(tree, path)
    return problems + registration, described


def prove_ui(tree, path, name):
    text = tree.text(path)
    if text is None:
        return ["%s does not exist" % path], None
    group, separator, test = name.partition("/")
    if not separator or not group or not test or "/" in test:
        return ["a UI test is named Group/Name, as in IM_REGISTER_TEST(engine, \"Group\", \"Name\"): %r" % name], None
    masked = mask_cpp(text)
    found = 0
    for match in UI_DECLARATION.finditer(masked):
        close = _matching(masked, match.end() - 1, "(", ")")
        commas = _split_arguments(masked, match.end(), close - 1) if close > 0 else []
        if len(commas) != 2:
            continue
        first, _ = _literals(text, masked, commas[0] + 1, commas[1])
        second, _ = _literals(text, masked, commas[1] + 1, close - 1)
        if first == group and second == test:
            found += 1
    if found != 1:
        return ["%s registers %s test \"%s\" with both names written out (IM_REGISTER_TEST(engine, \"%s\", \"%s\")); "
                "a test whose name is built at run time cannot be named by a record"
                % (path, "no" if found == 0 else "%d" % found, name, group, test)], None
    problems = []
    cmake = _require_text(tree.root, UI_CMAKE, "it lists the UI test sources")
    file_name = path.rsplit("/", 1)[1]
    sources = cmake_arguments(cmake, "set", UI_SOURCES_VARIABLE)
    if not any(source in (file_name, "${CMAKE_CURRENT_SOURCE_DIR}/" + file_name, "${CMAKE_CURRENT_LIST_DIR}/" + file_name)
               for source in sources):
        problems.append("%s is not in %s of %s, so it is not compiled" % (path, UI_SOURCES_VARIABLE, UI_CMAKE))
    registry = mask_cpp(_require_text(tree.root, UI_REGISTRY, "it registers the UI tests"))
    functions = UI_REGISTER_FUNCTION.findall(masked)
    called = [function for function in functions
              if re.search(r"^\s*%s\s*\(\s*\w+\s*\)\s*;" % re.escape(function), registry, re.MULTILINE)]
    if not called:
        problems.append("%s: %s calls none of the file's register functions (%s), so its tests are never registered"
                        % (path, UI_REGISTRY, ", ".join(functions) or "it defines none"))
    not_run = tree.text(UI_NOT_RUN) or ""
    for line in strip_hash_comments(not_run).split("\n"):
        if line.split()[:1] == [name]:
            problems.append("%s lists %s: no CI lane runs it" % (UI_NOT_RUN, name))
    described = []
    for lane in LANES_UI:
        lane_described, lane_problems = tree.lane(lane)
        described.append(lane_described)
        problems.extend(lane_problems)
    return problems, "; ".join(described)


def prove_snapshot(tree, path, name):
    text = tree.text(path)
    if text is None:
        return ["%s does not exist" % path], None
    file_name = path.rsplit("/", 1)[1]
    if file_name.endswith("-app.snap"):
        return ["%s is compared by a UI test: name that test (kind \"ui\") in place of the snapshot" % path], None
    reader = SNAPSHOT_READERS.get(file_name)
    if reader is None:
        return ["%s has no known reader: add the test that compares it to SNAPSHOT_READERS in release-escapes.py"
                % path], None
    problems = []
    if name not in [line.rstrip("\r") for line in text.split("\n")]:
        problems.append("%s has no line `%s`: the snapshot no longer pins it" % (path, name))
    reader_text = tree.text(reader)
    stem = file_name[:-len(".snap")]
    prefix = stem.split("-", 1)[0] + "-" if stem.startswith("requests-") else file_name
    if reader_text is None:
        problems.append("%s, which compares %s, does not exist" % (reader, path))
        return problems, None
    if '"%s' % prefix not in reader_text:
        problems.append("%s no longer names %s, so nothing compares the snapshot" % (reader, file_name))
    _, described, registration = _doctest_registration(tree, reader)
    return problems + registration, described


PROVERS = {"bats": prove_bats, "doctest": prove_doctest, "ui": prove_ui, "contract-snapshot": prove_snapshot}


def check_tests(root, records):
    """(problems, proven): what is wrong with the tests of the closed records, as lines, and for
    each proven test (record id, kind, path, name, lane)."""
    tree = None
    problems = []
    proven = []
    for record in records:
        if record["private"] or record["state"] != "closed":
            continue
        # Read only when a test has to be proven: a ledger without closed records needs no tree.
        tree = tree or Tree(root)
        for test in record["tests"]:
            found, lane = PROVERS[test["kind"]](tree, test["path"], test["name"])
            problems.extend("%s/%s: %s" % (LEDGER_DIR, record["file"], problem) for problem in found)
            if not found:
                proven.append((record["id"], test["kind"], test["path"], test["name"], lane))
    return problems, proven


# --------------------------------------------------------------------------- history


def _git(root, arguments):
    try:
        result = subprocess.run(["git", "-C", root] + arguments, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                check=False, timeout=GIT_SECONDS)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise LedgerError("cannot run git %s: %s" % (arguments[0], error))
    if result.returncode != 0:
        raise LedgerError("git %s failed: %s" % (" ".join(arguments[:2]),
                                                 result.stderr.decode("utf-8", "replace").strip()[:300]))
    if len(result.stdout) > 4 * MAX_FILE_BYTES:
        raise LedgerError("git %s printed more than expected" % arguments[0])
    return result.stdout.decode("utf-8", "replace")


def check_history(root, base, records, ledger=LEDGER_DIR):
    """What a change took away from the ledger, compared with the merge base of HEAD and `base`.

    A record is never deleted, a record that named a test is never turned into "not an escape",
    and a closed record does not lose a test while it stays closed. A test may be replaced (a
    rename is one): the record's diff is then what the reviewer reads."""
    merge_base = _git(root, ["merge-base", "HEAD", base]).strip()
    if not re.match(r"^[0-9a-f]{40,64}\Z", merge_base):
        raise LedgerError("no merge base between HEAD and %s" % base)
    now = {record["file"]: record for record in records}
    problems = []
    listing = _git(root, ["ls-tree", "-r", "--name-only", merge_base, "--", ledger + "/"])
    for path in sorted(line for line in listing.split("\n") if line):
        name = path.rsplit("/", 1)[1]
        if not RECORD_NAME.match(name):
            continue
        if not os.path.isfile(os.path.join(_inside(root, ledger), name)):
            problems.append("%s was deleted. A record of a release escape is never removed: it is what keeps "
                            "the escape's test in the tree" % path)
            continue
        before, found = parse_record(_git(root, ["show", "%s:%s" % (merge_base, path)]), name)
        after = now.get(name)
        if before is None or found or after is None or before["private"] or after["private"]:
            continue  # unreadable before, or not valid now: `check` reports the latter itself
        if before["state"] == "closed" and after["state"] == "not-an-escape":
            problems.append("%s was closed with a test and is now \"not-an-escape\". An escape that had a test "
                            "stays one; if the test is wrong, the record is open again" % path)
        if before["state"] == "closed" and after["state"] == "closed" and len(after["tests"]) < len(before["tests"]):
            problems.append("%s names fewer tests than before (%d, was %d). A closed record does not lose a "
                            "test; replace it, or set the record to open with the reason"
                            % (path, len(after["tests"]), len(before["tests"])))
    return problems


# --------------------------------------------------------------------------- commands


def describe(record):
    """One line about a record, for the report and for the release gate."""
    if record["private"]:
        return "%s: private (%s). Its test is not named here and not checked by this script." % (record["id"], record["reference"])
    line = "#%d (%s): %s" % (record["issue"], ", ".join(record["versions"]), record["state"])
    if record["state"] == "closed":
        line += ", %d test(s)." % len(record["tests"])
    else:
        line += ". %s" % record["reason"]
    if record["state"] in ("no-test-possible", "not-an-escape"):
        line += " Decided by %s on %s." % (record["owner"], record["decided"])
    if record["root_cause"] == NOT_ESTABLISHED:
        line += " Root cause: not established."
    return line


def _remind(path, owed, problem_count):
    """Appends the reminder to a job summary: numbers and counts only, no text from a record."""
    lines = ["### Release escapes (release gate R9)", ""]
    if owed:
        lines.append("**%d owed.** The next release is refused until each has its test named in its record: %s."
                     % (len(owed), ", ".join("#%d" % record["issue"] for record in owed)))
    else:
        lines.append("No release escape is owed.")
    if problem_count:
        lines.append("")
        lines.append("%d problem(s) in the ledger; the log of this job has them." % problem_count)
    lines += ["", "Records: `%s/`. What to do: `scripts/publish/SIGNING.md`, \"Release escapes\"." % LEDGER_DIR, ""]
    try:
        with open(path, "a", encoding="utf-8") as handle:
            handle.write("\n".join(lines) + "\n")
    except OSError as error:
        raise LedgerError("cannot write the summary file: %s" % error)


def cmd_check(options):
    records, problems = load_ledger(options.root)
    test_problems, proven = check_tests(options.root, records)
    problems.extend(test_problems)
    if options.base:
        problems.extend(check_history(options.root, options.base, records))
    for record_id, kind, path, name, lane in proven:
        print("proven  #%s  %s  %s  \"%s\"  -- %s" % (record_id, kind, path, name, lane))
    owed = [record for record in records if not record["private"] and record["state"] == "open"]
    for record in owed:
        print("owed    " + describe(record))
    if options.summary_file:
        _remind(options.summary_file, owed, len(problems))
    if problems:
        for problem in problems:
            print("release-escapes: " + problem)
        print("release-escapes: %d problem(s). A record of a release escape names a test that must stay in the "
              "tree and in a lane (tests/release-escapes/README.md)." % len(problems))
        return EXIT_FINDINGS
    print("release-escapes: OK (%d record(s), %d test(s) proven, %d owed)" % (len(records), len(proven), len(owed)))
    return EXIT_OK


def cmd_report(options):
    records, problems = load_ledger(options.root)
    for state in STATES:
        chosen = [record for record in records if not record["private"] and record["state"] == state]
        print("%s (%d)" % (state, len(chosen)))
        for record in chosen:
            print("  " + describe(record))
    private = [record for record in records if record["private"]]
    print("private (%d)" % len(private))
    for record in private:
        print("  " + describe(record))
    for problem in problems:
        print("release-escapes: " + problem)
    return EXIT_FINDINGS if problems else EXIT_OK


def main(argv):
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(description="Release gate R9: the ledger of release escapes.")
    commands = parser.add_subparsers(dest="command")
    commands.required = True
    for name, handler, text in (("check", cmd_check, "prove every record and its tests"),
                                ("report", cmd_report, "list the records by state")):
        sub = commands.add_parser(name, help=text)
        sub.add_argument("--root", default=os.path.dirname(os.path.dirname(here)), help="the repository root")
        sub.set_defaults(handler=handler)
        if name == "check":
            sub.add_argument("--base", default=None, metavar="REF",
                             help="also refuse what was taken from the ledger since the merge base with REF")
            sub.add_argument("--summary-file", default=None, metavar="FILE",
                             help="append the list of owed issues to FILE (a job summary)")
    options = parser.parse_args(argv)
    if options.command == "check" and options.base is not None \
            and not re.match(r"^[A-Za-z0-9][A-Za-z0-9._/-]{0,200}\Z", options.base):
        parser.error("--base must be a branch, tag or commit id")
    try:
        return options.handler(options)
    except LedgerError as error:
        print("release-escapes: cannot decide: %s" % error, file=sys.stderr)
        return EXIT_ERROR


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
