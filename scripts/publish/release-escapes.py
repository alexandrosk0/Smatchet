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
import datetime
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
# A record is an object of texts, numbers and short lists: `tests` is a list of objects, three
# levels. Anything deeper is refused before a field is looked at.
MAX_RECORD_DEPTH = 4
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
PRIVATE_FIELDS = {"schema", "visibility", "reference", "state", "owner", "decided"}
PRIVATE_STATES = ("open", "closed")
TEST_FIELDS = {"kind", "path", "name"}

BUILD_AND_TEST = "build-and-test.yml"
SELFTESTS = "agentic-selftests.yml"
# Where each list of tests is run: (workflow file, job name, lines of the job that must be there
# word for word, indentation aside, the one `if:` the job may carry or None). A lane that stops
# running its list fails every record of the kind, which is the point: the record's test would
# no longer run anywhere. The step that holds such a line may carry no `continue-on-error` and
# no `if:` but `always()`, and the job no `continue-on-error`: a step that is skipped or whose
# failure is masked leaves the job green.
CODE_CHANGED = "${{ needs.changes.outputs.code == 'true' && needs.changes.outputs.android_only != 'true' }}"
LANE_BATS = (SELFTESTS, "Agentic self-tests (bats)", ("run: bash scripts/dev/run-selftests-parallel.sh",), None)
LANE_CTEST = (BUILD_AND_TEST, "Windows + MSVC", ("run: ctest --output-on-failure --no-tests=error",), CODE_CHANGED)
LANE_POSIX = (BUILD_AND_TEST, "Mobile — POSIX core compile gate (Linux clang)",
              ("./build/posix-core-check/tests/SmatchetCommandsTests",), CODE_CHANGED)
# The UI run step may fail without failing its job, so the line that turns a failed run into a
# failed job is pinned with it, and so is the job that fails for a test no lane ran.
LANES_UI = (
    (BUILD_AND_TEST, "Bucket-E UI tests (Mesa headless GL)", ('if [ "$status" = "fail" ]; then',), None),
    (BUILD_AND_TEST, "Every UI test runs in a lane",
     ("run: python3 scripts/ci/ui-test-coverage.py --records ui-test-records --allow tests/ui/not-run-in-ci.txt",), None),
)
STEP_IF_OK = ("always()", "${{ always() }}")
# A workflow key that skips a job or step, or hides its failure, in any spelling YAML reads as
# that key: quoted, or with blanks before the colon. Group 1 is the key, group 2 its value.
MASK_KEY = re.compile(r"^(?:-\s+)?[\"']?(if|continue-on-error)[\"']?\s*:(?:\s+(.*))?$")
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
_COMMANDS = "tests/Commands/CommandContractSnapshot.posix.test.cpp"
_REQUESTS = "tests/Commands/TrackerRequestContractSnapshot.posix.test.cpp"
_LUA = "tests/Lua/LuaApiContractSnapshot.test.cpp"
# snapshot file -> (the test file that compares it, the case that does). The case is proven
# like a doctest a record names: a snapshot whose reader is skipped pins nothing.
SNAPSHOT_READERS = {
    "commands.snap": (_COMMANDS, "contract snapshot: command names, aliases, flags and argument schemas"),
    "mcp-tools.snap": (_COMMANDS, "contract snapshot: MCP tool names, visibility and input schemas"),
    "config-keys.snap": ("tests/Commands/ConfigContractSnapshot.posix.test.cpp",
                         "contract snapshot: config keys, types and defaults"),
    "lua-api.snap": (_LUA, "contract snapshot: the Lua API is the checked-in one"),
    "lua-api-ui.snap": (_LUA, "contract snapshot: the UI-side Lua API is the checked-in one"),
    "requests-github.snap": (_REQUESTS, "contract snapshot: GitHub request shapes"),
    "requests-jira.snap": (_REQUESTS, "contract snapshot: Jira request shapes"),
    "requests-linear.snap": (_REQUESTS, "contract snapshot: Linear request shapes"),
    "requests-plane.snap": (_REQUESTS, "contract snapshot: Plane request shapes"),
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
# `skip` as a word of a line whose quoted text was taken out: any way of reaching the command.
BATS_SKIP = re.compile(r"(?<![A-Za-z0-9_.$-])skip(?![A-Za-z0-9_.=-])")
# The same on a line as it is written, where the word stands as a command. It is the second
# reading: should the first lose track of a quote, a skip is still seen here.
BATS_SKIP_RAW = re.compile(r"(?:^\s*|[;&|{()]\s*|\b(?:then|do|else)\s+)skip(?:\s|;|$)")
# A word that ends the file for bats while it is read, when it stands outside every case.
# Quoted text that opens and closes on one line, for the reading of a line as it is written.
BATS_QUOTED = re.compile(r"\"(?:[^\"\\]|\\.)*\"|'[^']*'")
BATS_LEAVES = re.compile(r"(?<![A-Za-z0-9_.$-])(?:exit|return)(?![A-Za-z0-9_.=-])")
SHELL_HEREDOC = re.compile(r"<<(-?)\s*(?:\"([^\"\n]+)\"|'([^'\n]+)'|\\?([A-Za-z0-9_][A-Za-z0-9_.-]*))")
# Where a unit of a bats file starts: a case, or a shell function. A unit runs to the next start,
# so a `}` inside a here-document does not end it early.
BATS_CASE = re.compile(r'^@test "(.*)" \{\s*$')
BATS_FUNCTION = re.compile(r"^\s*(?:function\s+([A-Za-z_][A-Za-z0-9_:.-]*)\s*(?:\(\s*\))?|([A-Za-z_][A-Za-z0-9_:.-]*)\s*\(\s*\))\s*(?:\{.*)?$")
BATS_HOOKS = ("setup", "setup_file")
# A wrapper that hands bats a filter runs some of the file's cases, and which is not read here.
# Read with continued lines joined. The long options anywhere (they may sit in an array), `-f`
# on a line that runs bats (every wrapper also has `[ -f "$BATS_FILE" ]`).
BATS_FILTERED = re.compile(r"(?:^|[\s(\"'])(?:--filter|--filter-tags|--filter-status|--negative-filter)(?:[\s=\"')]|$)",
                           re.MULTILINE)
# `-f` is bats' short filter. A wrapper may hold it in an array or a variable, so every `-f` of
# the wrapper counts unless the word before it is one of these, where it means "a file".
BATS_SHORT_FILTER = re.compile(r"(\S*)[ \t]+-f(?=[\s\"']|$)|[(=\"']-f(?=[\s\"']|$)", re.MULTILINE)
SHORT_F_IS_A_FILE = ("[", "[[", "!", "test", "rm", "cp", "mv", "ln", "readlink")
DOCTEST_DECLARATION = re.compile(
    r"(?<![A-Za-z0-9_])(SMATCHET_QUARANTINED_TEST_CASE|TEST_CASE_FIXTURE|TEST_CASE_TEMPLATE|TEST_CASE)\s*\(")
# A decorator that lets a failing case pass, with or without the namespace (`* skip()`).
DOCTEST_OFF = re.compile(r"(?:::|\*)\s*(skip|may_fail|should_fail|expected_failures)\b")
DOCTEST_SUITE = re.compile(r"(?<![A-Za-z0-9_])(?:DOCTEST_)?TEST_SUITE(?:_BEGIN)?\s*\(")
# Inside a case, a quarantined check only warns when it fails (tests/support/QuarantineTestCase.h).
DOCTEST_SOFT_CHECK = re.compile(r"\bSMATCHET_QT_[A-Z_]+\s*\(")
UI_DECLARATION = re.compile(r"(?<![A-Za-z0-9_])IM_REGISTER_TEST\s*\(")
UI_REGISTER_NAME = re.compile(r"^SmatchetRegister[A-Za-z0-9_]+\Z")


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
        with open(full, "rb") as handle:
            data = handle.read(MAX_FILE_BYTES + 1)
    except OSError as error:
        raise LedgerError("cannot read %s: %s" % (relative, error))
    if len(data) > MAX_FILE_BYTES:
        # Judged on what was read, so a file that grows meanwhile is not read past the bound.
        raise LedgerError("%s is larger than %d bytes" % (relative, MAX_FILE_BYTES))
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
            # The key is not shown: in a private record nothing but the reference is public.
            raise ValueError("a key is given twice")
        seen[key] = value
    return seen


def _say(line, file=None):
    """Print one line of the report. Text of records is in it, so it is one line that no runner
    reads as a command: no control character, `##[` broken up, and no `::` at its start."""
    line = "".join(char if char.isprintable() else " " for char in line).replace("##[", "## [")
    print(re.sub(r"^(\s*)::", r"\1: :", line), file=file)


def _shown(value):
    """Text a record's author chose (a key, a file name), safe on one line of a report."""
    return json.dumps(str(value)[:80], ensure_ascii=True)


def _decision_problems(record):
    """A decision that ends an obligation without a test the script can prove is a person's."""
    problems = []
    if not isinstance(record.get("owner"), str) or not LOGIN.match(record["owner"]):
        problems.append("\"owner\" must be the GitHub login of the person who made this decision")
    decided = record.get("decided")
    try:
        if not isinstance(decided, str) or not DATE.match(decided):
            raise ValueError
        day = datetime.date(int(decided[:4]), int(decided[5:7]), int(decided[8:]))
        # One day of grace for the time zone of whoever decided.
        if day > datetime.datetime.now(datetime.timezone.utc).date() + datetime.timedelta(days=1):
            raise ValueError
    except ValueError:
        problems.append("\"decided\" must be the date of the decision, YYYY-MM-DD, and not in the future")
    return problems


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
    extra = set(record) - PRIVATE_FIELDS
    if extra:
        # Nothing about a security escape is written here, and nothing of it is repeated in a
        # log: the record points at the report.
        problems.append("a private record holds only %s; remove the %d other key(s)"
                        % (", ".join(sorted(PRIVATE_FIELDS)), len(extra)))
    if record.get("visibility") != "private":
        problems.append("\"visibility\" must be \"private\"")
    reference = record.get("reference")
    if not isinstance(reference, str) or not PRIVATE_REFERENCE.match(reference):
        problems.append("\"reference\" must be an advisory id (GHSA-xxxx-xxxx-xxxx, CVE-YYYY-N) or "
                        "SECURITY-YYYY-MM-DD: where the private report is, and nothing about it")
    state = record.get("state")
    if state not in PRIVATE_STATES:
        problems.append("\"state\" of a private record must be one of %s" % ", ".join(PRIVATE_STATES))
    elif state == "closed":
        # The test may not be nameable in public, so a person vouches for it.
        problems.extend(_decision_problems(record))
    else:
        problems.extend("an open record has no \"%s\"" % field for field in ("owner", "decided") if field in record)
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
        if not isinstance(kind, str) or kind not in PATH_OF_KIND:
            problems.append("%s: unknown kind %s (known: %s)" % (where, _shown(kind), ", ".join(TEST_KINDS)))
            continue
        if not isinstance(path, str) or not PATH_OF_KIND[kind].match(path) or ".." in path:
            problems.append("%s: %s is not a path of a %s test" % (where, _shown(path), kind))
        if not isinstance(name, str) or not name.strip() or name != name.strip() or len(name) > 400 \
                or any(unicodedata.category(char).startswith("C") for char in name):
            problems.append("%s: \"name\" must be the test's name, on one line" % where)
        elif isinstance(path, str) and (kind, path, name) in seen:
            problems.append("%s names the same test twice" % where)
        if isinstance(path, str) and isinstance(name, str):
            seen.add((kind, path, name))
    return problems


def _public_problems(record, stem):
    problems = []
    extra = sorted(set(record) - PUBLIC_FIELDS - {"visibility"})
    if "visibility" in record:
        # The private form under a public name: its keys are not repeated either.
        return ["this is the private form: nothing of it is checked or shown under this file name"]
    if extra:
        problems.append("unknown field(s): %s" % ", ".join(_shown(key) for key in extra[:8]))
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
        problems.append("only a closed record names tests; this one is %s" % _shown(state))
    problem = _prose_problem(record.get("reason"), "reason")
    if problem:
        problems.append(problem + (": what is still missing" if state == "open" else ": why"))
    if state in ("no-test-possible", "not-an-escape"):
        problems.extend(_decision_problems(record))
    else:
        for field in ("owner", "decided"):
            if field in record:
                problems.append("an open record has no \"%s\"" % field)
    return problems


def _deeper_than(value, limit):
    """Whether lists and objects are nested more than `limit` deep. No recursion: it stops at the
    first value that is too deep, however deep the nesting goes on."""
    pending = [(value, 1)]
    while pending:
        item, depth = pending.pop()
        if isinstance(item, (dict, list)):
            if depth > limit:
                return True
            pending.extend((inner, depth + 1) for inner in (item.values() if isinstance(item, dict) else item))
    return False


def parse_record(text, file_name):
    """(record, problems) for the text of one record file. The record carries `id` and `file`."""
    stem = file_name[:-len(".json")]
    try:
        record = json.loads(text, object_pairs_hook=_no_duplicate_keys)
    except RecursionError:
        return None, ["not readable as JSON: nested too deeply"]
    except ValueError as error:
        return None, ["not readable as JSON: %s" % _shown(error)]
    if not isinstance(record, dict):
        return None, ["a record is a JSON object"]
    if _deeper_than(record, MAX_RECORD_DEPTH):
        # An interpreter that reads any depth hands such a value on; nothing below may walk it.
        return None, ["not readable as JSON: nested too deeply"]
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
            problems.append("%s/%s: not a record (records are <issue>.json or private-<n>.json, plus %s)"
                            % (ledger, _shown(name), README))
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


def _cpp_functions(masked):
    """The functions defined at file or namespace level: [(name, body start, body end)], offsets
    of the braces. A `namespace` or `extern "C"` block is looked into; any other block without
    a parameter list (a class, an initializer) is passed over whole."""
    functions = []
    index = 0
    header_from = 0
    # Preprocessor lines are no part of a declaration (`#if defined(X)` has a parameter list too).
    masked = "\n".join(" " * len(line) if line.lstrip().startswith("#") else line for line in masked.split("\n"))
    length = len(masked)
    while index < length:
        char = masked[index]
        if char in ";}":
            header_from = index + 1
        elif char == "{":
            header = masked[header_from:index]
            if "(" not in header:
                if re.search(r"\b(?:namespace|extern)\b", header):
                    header_from = index + 1  # transparent: its members are at this level
                    index += 1
                    continue
                end = _matching(masked, index, "{", "}")
            else:
                end = _matching(masked, index, "{", "}")
                name = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*\($", header[:header.index("(") + 1])
                if name and end > 0:
                    functions.append((name.group(1), index, end))
            if end < 0:
                break
            index = end
            header_from = end
            continue
        index += 1
    return functions


def _cpp_reachable(masked, functions, entries):
    """The names of the functions reached from `entries` through calls inside the file."""
    bodies = {}
    for name, start, end in functions:
        bodies[name] = bodies.get(name, "") + masked[start:end]
    called = {}
    for name, body in bodies.items():
        called[name] = set(found.group(1) for found in re.finditer(r"(?<![A-Za-z0-9_])([A-Za-z_][A-Za-z0-9_]*)\s*\(", body)
                           if found.group(1) in bodies)
    reached = set(entry for entry in entries if entry in bodies)
    queue = list(reached)
    while queue:
        for name in called[queue.pop()] - reached:
            reached.add(name)
            queue.append(name)
    return reached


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
    """The lines of the job with that `name:`, comments removed, indentation kept, or None."""
    lines = strip_hash_comments(workflow_text).split("\n")
    starts = [index for index, line in enumerate(lines) if re.match(r"^  [A-Za-z0-9_-]+:\s*$", line)]
    for position, start in enumerate(starts):
        end = starts[position + 1] if position + 1 < len(starts) else len(lines)
        body = [line.rstrip() for line in lines[start + 1:end]]
        stripped = [line.strip() for line in body]
        if "name: %s" % job_name in stripped or "name: \"%s\"" % job_name in stripped:
            return body
    return None


def _indent(line):
    return len(line) - len(line.lstrip())


def _lane_step_problems(body, evidence, job_if):
    """Why the job's lines do not show that `evidence` runs and can fail the job.

    Every line of the job that reads as an `if` or `continue-on-error` key is judged, wherever
    it stands: at the job's own indentation it is the job's, anywhere deeper it belongs to the
    step it is in. A line of a script that looks like such a key is judged as one too, which
    refuses more and never less."""
    keys = [line for line in body if line.strip() and not line.strip().startswith("-")]
    if not keys:
        return ["has no lines"]
    job_indent = min(_indent(line) for line in keys)
    steps_at = next((index for index, line in enumerate(body)
                     if line.strip() == "steps:" and _indent(line) == job_indent), None)
    if steps_at is None:
        return ["has no `steps:`"]
    problems = []
    step_indent = None
    starts = []
    steps_end = len(body)
    for index in range(steps_at + 1, len(body)):
        line = body[index]
        if not line.strip():
            continue
        if _indent(line) <= job_indent and not line.strip().startswith("-"):
            steps_end = index  # the job's next key ends its steps
            break
        if line.strip().startswith("-") and (step_indent is None or _indent(line) == step_indent):
            step_indent = _indent(line)
            starts.append(index)
    if not starts:
        return ["has no step"]
    for line in body:
        key = MASK_KEY.match(line.strip())
        if key is None or _indent(line) != job_indent:
            continue
        value = (key.group(2) or "").strip()
        if key.group(1) == "continue-on-error" and value != "false":
            problems.append("carries `%s`, so a failure does not fail it" % line.strip()[:120])
        elif key.group(1) == "if" and value != job_if:
            problems.append("carries the condition `%s`, which is not the reviewed one%s"
                            % (line.strip()[:160], " (`if: %s`)" % job_if if job_if else ""))
    for wanted in evidence:
        holders = []
        for position, start in enumerate(starts):
            end = starts[position + 1] if position + 1 < len(starts) else steps_end
            step = body[start:end]
            first = step[0].strip()[1:].strip()
            if wanted in [first] + [line.strip() for line in step[1:]]:
                holders.append([first] + [line.strip() for line in step[1:]])
        if not holders:
            problems.append("no longer has the line `%s`, so nothing shows it runs the test" % wanted)
        for step in holders:
            for line in step:
                key = MASK_KEY.match(line)
                if key is None:
                    continue
                value = (key.group(2) or "").strip()
                if (key.group(1) == "continue-on-error" and value != "false") \
                        or (key.group(1) == "if" and value not in STEP_IF_OK):
                    problems.append("runs `%s` in a step that carries `%s`: a step that is skipped or whose "
                                    "failure is masked leaves the job green" % (wanted[:80], line[:120]))
    return problems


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
        workflow, job, evidence, job_if = lane
        described = "%s, job \"%s\"" % (workflow, job)
        problems = []
        text = self.text(".github/workflows/" + workflow)
        body = _job_lines(text, job) if text is not None else None
        if body is None:
            problems.append("the lane that runs it is gone: no job \"%s\" in .github/workflows/%s" % (job, workflow))
        else:
            problems.extend("the job \"%s\" of %s %s" % (job, workflow, problem)
                            for problem in _lane_step_problems(body, evidence, job_if))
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


def shell_code(text):
    """Shell text with what is not a command taken out, line for line: comments, the inside of
    every quoted string (also one that runs over several lines) and the body of every
    here-document become blanks. A command substitution inside a string is code again, with
    quotes of its own.

    Returns (code lines, plain, lost). plain[n] says that line n begins outside every string,
    substitution and here-document. lost holds the numbers (from 1) of the lines where the
    reading was not at such a place although it must be: the start of a bats case, which bats
    takes for one wherever it stands, and the end of the text. There the reading starts afresh;
    the caller refuses the file, because what was read before such a line cannot be relied on."""
    code = []
    plain = []
    lost = []
    # Innermost last: '"' and "'" and "$'" are strings; a list is a `$(` substitution or an
    # arithmetic `((`, with the count of round brackets open inside it.
    stack = []
    pending = []     # here-documents announced and not yet read: (end word, tabs are stripped)
    lines = text.split("\n")
    for number, line in enumerate(lines, 1):
        if (stack or pending) and BATS_CASE.match(line):
            lost.append(number)
            stack = []
            pending = []
        if pending:
            plain.append(False)
            word, tabs = pending[0]
            if (line.lstrip("\t") if tabs else line) == word:
                pending.pop(0)
            code.append("")
            continue
        plain.append(not stack)
        out = []
        index = 0
        length = len(line)
        while index < length:
            char = line[index]
            top = stack[-1] if stack else None
            if top == "'":
                if char == "'":
                    stack.pop()
                out.append('"' if char == "'" else " ")
            elif top in ('"', "$'"):
                if char == "\\" and index + 1 < length:
                    out.append("  ")
                    index += 2
                    continue
                if top == '"' and line.startswith("$(", index):
                    stack.append(["arith" if line.startswith("$((", index) else "sub", 1])
                    out.append("$(")
                    index += 2
                    continue
                if char == top[-1]:
                    stack.pop()
                    out.append('"')
                else:
                    out.append(" ")
            elif char == "\\":
                out.append("  " if index + 1 < length else " ")
                index += 2
                continue
            elif line.startswith("$'", index):
                stack.append("$'")
                out.append(' "')
                index += 2
                continue
            elif char in "\"'":
                stack.append(char)
                out.append('"')
            elif char == "#" and (index == 0 or line[index - 1].isspace() or line[index - 1] in ";&|("):
                break
            elif line.startswith("$(", index):
                stack.append(["arith" if line.startswith("$((", index) else "sub", 1])
                out.append("$(")
                index += 2
                continue
            elif line.startswith("((", index):
                stack.append(["arith", 2])
                out.append("((")
                index += 2
                continue
            elif char == "(" and top is not None:
                top[1] += 1
                out.append(char)
            elif char == ")" and top is not None:
                top[1] -= 1
                if top[1] == 0:
                    stack.pop()
                out.append(char)
            elif line.startswith("<<<", index):
                out.append("   ")
                index += 3
                continue
            elif line.startswith("<<", index) and not any(isinstance(entry, list) and entry[0] == "arith" for entry in stack):
                # Inside (( )) it is a shift.
                word = SHELL_HEREDOC.match(line, index)
                if word:
                    pending.append((word.group(2) or word.group(3) or word.group(4), bool(word.group(1))))
                    out.append(" " * (word.end() - index))
                    index = word.end()
                    continue
                out.append(char)
            else:
                out.append(char)
            index += 1
        code.append("".join(out))
    if stack or pending:
        lost.append(len(lines))
    return code, plain, lost


def _bats_units(text):
    """The file cut at every case and function start: [(kind, name, body)], where kind is "case"
    or "function" and body is a list of (line as written, its code). What stands before the first
    start is left out; what follows a unit up to the next start belongs to it, so nothing that
    can skip is between two units unseen. Also returns the lines outside every unit's braces,
    and the line numbers where the reading lost its place (shell_code)."""
    lines = text.split("\n")
    code, plain, lost = shell_code(text)
    starts = []
    for index, line in enumerate(lines):
        case = BATS_CASE.match(line) if plain[index] else None
        if case:
            starts.append((index, "case", case.group(1)))
            continue
        # A function starts where the line as written says so, also inside what is read as text:
        # in a here-document that is a function of a script the test writes, which costs
        # nothing; after a quote the reading lost it is a real one, setup() perhaps.
        function = BATS_FUNCTION.match(code[index] if plain[index] else _as_written(line))
        if function:
            starts.append((index, "function", function.group(1) or function.group(2)))
    units = []
    for position, (index, kind, name) in enumerate(starts):
        end = starts[position + 1][0] if position + 1 < len(starts) else len(lines)
        units.append((kind, name, list(zip(lines[index:end], code[index:end]))))
    # Outside: before the first start, and from a closing brace in the first column (as bats
    # itself requires for a case) to the next start. A one-line function closes where it opens.
    outside = []
    inside = False
    opened = set(index for index, _, _ in starts if plain[index])
    for index, line in enumerate(code):
        if index in opened:
            # A one-line function closes where it opens and leaves things as they were: inside
            # a case it is the case's, at the top it is outside.
            if not (BATS_FUNCTION.match(line) and line.rstrip().rstrip(";").rstrip().endswith("}")):
                inside = True
        elif inside and plain[index] and line.startswith("}"):
            inside = False
            outside.append((lines[index], line[1:]))
        elif not inside:
            outside.append((lines[index], line))
    return units, outside, lost


def _as_written(raw):
    """A line by itself: without the quoted text that opens and closes on it, and without what
    follows a ` #`. It knows nothing of the lines before it, so nothing before it can mislead it."""
    return re.split(r"(?:^|\s)#", BATS_QUOTED.sub(" ", raw), maxsplit=1)[0]


def _skips(raw, code):
    if BATS_SKIP.search(code):
        return True
    return not raw.lstrip().startswith("#") and BATS_SKIP_RAW.search(raw) is not None


def _bats_skips(body, hook):
    """The lines of a unit that skip. In setup() and setup_file() the known guards are allowed."""
    found = []
    for raw, code in body:
        if _skips(raw, code) and not (hook and BATS_SETUP_SKIP_OK.match(raw.strip())):
            found.append(raw.strip())
    return found


def _code(body):
    """What a call is looked for in: the code, and every line as written as well (comment lines
    apart), so a call that a misreading blanked is still found."""
    return "\n".join(code for _, code in body) + "\n" + "\n".join(raw for raw, _ in body if not raw.lstrip().startswith("#"))


def _bats_skipping_functions(units):
    """name -> why, for every function of the file that can skip, directly or through another."""
    bodies = {}
    for position, (kind, name, body) in enumerate(units):
        if kind == "case":
            continue
        whole = list(body[1:])
        # A one-line function keeps its body on the line of its name.
        raw, code = body[0]
        whole.append((raw.split("{", 1)[1] if "{" in raw else "", code.split("{", 1)[1] if "{" in code else ""))
        # The function runs on through every start inside it: a function it defines, a line of a
        # here-document that looks like one. It ends at its own closing brace at the left margin;
        # until that was seen, what follows is still its own. Crediting it too much only refuses.
        closed = code.rstrip().rstrip(";").rstrip().endswith("}") or any(line.startswith("}") for _, line in body[1:])
        # Its braces must be even as well: a brace at the left margin that closes a group inside
        # it, or a function inside it closed by an indented brace, does not end it.
        depth = _brace_depth(body)
        for later_kind, _, later_body in units[position + 1:]:
            # An indented start never ends it: that is a function defined inside it.
            if later_kind == "case" or (closed and depth <= 0 and not later_body[0][0][:1].isspace()):
                break
            whole.extend(later_body)
            closed = closed or any(line.startswith("}") for _, line in later_body[1:])
            depth += _brace_depth(later_body)
        bodies.setdefault(name, []).extend(whole)
    skipping = {}
    for name, body in bodies.items():
        direct = _bats_skips(body, name in BATS_HOOKS)
        if direct:
            skipping[name] = "`%s`" % direct[0][:120]
    changed = True
    while changed:
        changed = False
        for name, body in bodies.items():
            if name in skipping:
                continue
            text = _code(body)
            for other in sorted(skipping):
                if other != name and _calls(text, other):
                    skipping[name] = "it calls %s, which can skip" % other
                    changed = True
                    break
    return skipping


def _brace_depth(lines):
    """Opening minus closing braces in the code of some lines (strings and comments are gone)."""
    return sum(code.count("{") - code.count("}") for _, code in lines)


def _calls(text, function):
    return re.search(r"(?<![A-Za-z0-9_:-])%s(?![A-Za-z0-9_:-])" % re.escape(function), text) is not None


def prove_bats(tree, path, name):
    text = tree.text(path)
    if text is None:
        return ["%s does not exist" % path], None
    units, outside, lost = _bats_units(text)
    if lost:
        return ["%s cannot be read as shell: at line %s a string, a substitution or a here-document is "
                "still open where a case starts or the file ends, so no case of the file is proven"
                % (path, ", ".join("%d" % number for number in lost[:5]))], None
    if sum(_brace_depth(body) for _, _, body in units) < 0:
        # A closing brace that is a word or a pattern would end a function early in the count.
        return ["%s cannot be read for sure: its cases and functions close more braces than they open "
                "(a `}` that is a word or a pattern, say), so where a function ends is a guess and no case "
                "of the file is proven" % path], None
    # A case runs to the next case: a line inside it that looks like the start of a function (in
    # a here-document, say) does not end it, so a skip after such a line is still the case's.
    cases = []
    for position, (kind, unit_name, body) in enumerate(units):
        if kind == "case" and unit_name == name:
            whole = list(body)
            for later_kind, _, later_body in units[position + 1:]:
                if later_kind == "case":
                    break
                whole.extend(later_body)
            cases.append(whole)
    if len(cases) != 1:
        return ["%s has %s case named \"%s\" (a line `@test \"%s\" {`)"
                % (path, "no" if not cases else "%d" % len(cases), name, name)], None
    problems = []
    # The two readings must agree. Where a line as written holds the word and the reading across
    # lines took it for text, either may be right (a here-document that says "skip", or a quote
    # the reading lost): which functions and cases the file has is then not known for sure.
    apart = [number for number, (raw, code) in enumerate(zip(text.split("\n"), shell_code(text)[0]), 1)
             if not raw.lstrip().startswith("#") and not BATS_SKIP.search(code)
             and (BATS_SKIP_RAW.search(raw) or BATS_SKIP.search(_as_written(raw)))]
    if apart:
        return ["%s cannot be read for sure: line %s holds the word `skip` where the reading across lines sees "
                "text (a string or a here-document). Keep the word out of such text in a file that holds a "
                "recorded case, so no case of the file is proven on a guess"
                % (path, ", ".join("%d" % number for number in apart[:5]))], None
    skipping = _bats_skipping_functions(units)
    for raw, code in outside:
        # bats runs such a line while it reads the file: the file then has no case at all.
        called = [function for function in sorted(skipping)
                  if _calls(code, function) or (not raw.lstrip().startswith("#") and _calls(raw, function))]
        if _skips(raw, code) or called or BATS_LEAVES.search(code) or BATS_LEAVES.search(_as_written(raw)):
            problems.append("%s skips or leaves outside every case (`%s`): the whole file can pass without running"
                            % (path, raw.strip()[:120]))
    body = cases[0][1:]
    for line in _bats_skips(body, False):
        problems.append("%s: the case \"%s\" can skip itself (`%s`); a skipped case passes without testing"
                        % (path, name, line[:120]))
    for function in sorted(skipping):
        if function in BATS_HOOKS:
            problems.append("%s: %s can skip every case (%s), and it is not one of the known guards "
                            "(a missing tool, the shard filter)" % (path, function, skipping[function]))
        elif _calls(_code(body), function):
            problems.append("%s: the case \"%s\" can skip itself: it calls %s (%s)"
                            % (path, name, function, skipping[function]))
    test_all = tree.text(TEST_ALL)
    denied = re.search(r"^CI_SKIP_RE='([^']*)'\s*$", test_all or "", re.MULTILINE)
    if denied is None:
        raise LedgerError("%s has no CI_SKIP_RE='...' line: the wrappers CI leaves out cannot be told" % TEST_ALL)
    try:
        denied = re.compile(denied.group(1))
    except re.error as error:
        raise LedgerError("CI_SKIP_RE in %s is not readable as a pattern: %s" % (TEST_ALL, error))
    wrappers = []
    filtered = []
    try:
        names = sorted(os.listdir(_inside(tree.root, WRAPPER_DIR)))
    except OSError as error:
        raise LedgerError("cannot list %s: %s" % (WRAPPER_DIR, error))
    needle = re.compile(r"(?<![A-Za-z0-9_./-])%s(?![A-Za-z0-9_.-])" % re.escape(path))
    for wrapper in names:
        if not (wrapper.startswith("test-") and wrapper.endswith(".sh")):
            continue
        content = tree.text("%s/%s" % (WRAPPER_DIR, wrapper))
        content = strip_hash_comments(content.replace("\\\n", " ")) if content is not None else ""
        if needle.search(content):
            short = any(found.group(1) is None or found.group(1).lstrip("\"'(") not in SHORT_F_IS_A_FILE
                        for found in BATS_SHORT_FILTER.finditer(content))
            (filtered if short or BATS_FILTERED.search(content) else wrappers).append(wrapper)
    running = [wrapper for wrapper in wrappers if not denied.fullmatch(wrapper[:-len(".sh")])]
    if not wrappers and filtered:
        problems.append("%s is run only by %s, which hands bats a filter: which cases it runs is not read here"
                        % (path, ", ".join(filtered)))
    elif not wrappers:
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
    if add_test is not None and re.search(r"\bDISABLED\b", strip_hash_comments(tree.text(cmake))):
        problems.append("%s sets DISABLED on a test: which one is not read here, so no ctest of it is proven" % cmake)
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
    for suite in DOCTEST_SUITE.finditer(masked):
        suite_close = _matching(masked, suite.end() - 1, "(", ")")
        switched = DOCTEST_OFF.search(masked[suite.end():suite_close if suite_close > 0 else len(masked)])
        if switched:
            problems.append("%s: a test suite of the file carries doctest::%s, which its cases inherit"
                            % (path, switched.group(1)))
            break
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
    at = -1
    for match in UI_DECLARATION.finditer(masked):
        close = _matching(masked, match.end() - 1, "(", ")")
        commas = _split_arguments(masked, match.end(), close - 1) if close > 0 else []
        if len(commas) != 2:
            continue
        first, _ = _literals(text, masked, commas[0] + 1, commas[1])
        second, _ = _literals(text, masked, commas[1] + 1, close - 1)
        if first == group and second == test:
            found += 1
            at = match.start()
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
    # The registration must be reached from a register function the registry calls: in that
    # function itself, or in a helper of the file it calls (one helper per variant is usual).
    functions = _cpp_functions(masked)
    holder = next((function for function in functions if function[1] < at < function[2]), None)
    entries = [function[0] for function in functions
               if UI_REGISTER_NAME.match(function[0])
               and re.search(r"^\s*%s\s*\(\s*\w+\s*\)\s*;" % re.escape(function[0]), registry, re.MULTILINE)]
    if holder is None:
        problems.append("%s: the test \"%s\" is registered outside every function of the file, so %s cannot be "
                        "shown to register it" % (path, name, UI_REGISTRY))
    elif holder[0] not in _cpp_reachable(masked, functions, entries):
        problems.append("%s: the test \"%s\" is registered in %s, which no register function that %s calls reaches "
                        "(%s), so it is never registered"
                        % (path, name, holder[0], UI_REGISTRY, ", ".join(sorted(entries)) or "it calls none of the file"))
    not_run = (tree.text(UI_NOT_RUN) or "").lstrip("\ufeff")
    for line in not_run.split("\n"):
        # As scripts/ci/ui-test-coverage.py reads the list: a name ends at the first `#`.
        if line.partition("#")[0].strip() == name:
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
    reader, case = reader
    problems = []
    if name.startswith("#"):
        problems.append("`%s` is a comment line of %s, which pins nothing" % (name, path))
    elif name not in [line.rstrip("\r") for line in text.split("\n")]:
        problems.append("%s has no line `%s`: the snapshot no longer pins it" % (path, name))
    reader_text = tree.text(reader)
    stem = file_name[:-len(".snap")]
    prefix = stem.split("-", 1)[0] + "-" if stem.startswith("requests-") else file_name
    if reader_text is None:
        problems.append("%s, which compares %s, does not exist" % (reader, path))
        return problems, None
    if '"%s' % prefix not in reader_text:
        problems.append("%s no longer names %s, so nothing compares the snapshot" % (reader, file_name))
    # The case that does the comparison is held to what a doctest a record names is held to.
    case_problems, described = prove_doctest(tree, reader, case)
    return problems + case_problems, described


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
        if before is None or found or after is None:
            continue  # unreadable before, or not valid now: `check` reports the latter itself
        if before["private"] or after["private"]:
            if before["private"] and after["private"] and before["reference"] != after["reference"]:
                problems.append("%s points at another report than before. A private record keeps its reference; "
                                "another report gets its own record" % path)
            continue
        if before["state"] == "closed" and after["state"] in ("not-an-escape", "no-test-possible"):
            problems.append("%s was closed with a test and is now \"%s\". An escape that had a test keeps one; "
                            "if the test is wrong, the record is open again" % (path, after["state"]))
        if before["state"] == "closed" and after["state"] == "closed" and len(after["tests"]) < len(before["tests"]):
            problems.append("%s names fewer tests than before (%d, was %d). A closed record does not lose a "
                            "test; replace it, or set the record to open with the reason"
                            % (path, len(after["tests"]), len(before["tests"])))
    return problems


# --------------------------------------------------------------------------- commands


def describe(record):
    """One line about a record, for the report and for the release gate."""
    if record["private"]:
        line = "%s: private (%s), %s." % (record["id"], record["reference"], record["state"])
        if record["state"] == "closed":
            line += " %s vouched for its test on %s; this script does not see it." % (record["owner"], record["decided"])
        return line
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
                     % (len(owed), ", ".join("record: %s" % record["id"] if record["private"] else "#%d" % record["issue"]
                                  for record in owed)))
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
        _say("proven  #%s  %s  %s  \"%s\"  -- %s" % (record_id, kind, path, name, lane))
    owed = [record for record in records if record["state"] == "open"]
    for record in owed:
        _say("owed    " + describe(record))
    if options.summary_file:
        _remind(options.summary_file, owed, len(problems))
    if problems:
        for problem in problems:
            _say("release-escapes: " + problem)
        _say("release-escapes: %d problem(s). A record of a release escape names a test that must stay in the "
              "tree and in a lane (tests/release-escapes/README.md)." % len(problems))
        return EXIT_FINDINGS
    _say("release-escapes: OK (%d record(s), %d test(s) proven, %d owed)" % (len(records), len(proven), len(owed)))
    return EXIT_OK


def cmd_report(options):
    records, problems = load_ledger(options.root)
    for state in STATES:
        chosen = [record for record in records if not record["private"] and record["state"] == state]
        _say("%s (%d)" % (state, len(chosen)))
        for record in chosen:
            _say("  " + describe(record))
    private = [record for record in records if record["private"]]
    _say("private (%d)" % len(private))
    for record in private:
        _say("  " + describe(record))
    for problem in problems:
        _say("release-escapes: " + problem)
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
        _say("release-escapes: cannot decide: %s" % error, file=sys.stderr)
        return EXIT_ERROR


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
