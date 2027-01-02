"""differential.py -- the comparing half of release gate R5 (scripts/publish/differential-run.py).

Two builds were driven with the same steps and each left a RECORD: what it listed as its
surface, what it answered, what it sent to the tracker stand-in, what its cache database and
settings files hold, and the screenshots it drew. This module compares two records and
applies the approved-changes file. It starts no process and touches no build, so every rule
in it is tested on hand-written records (tests/bats/release_differential.bats).

A DIFFERENCE is {"where": [segment, ...], "keyed": [bool, ...], "from": value, "to": value};
an image difference carries "region" and "count" in place of the two values. `where[0]` is
the stream. A segment that is a row key or a list position is "keyed": those, and only
those, may be written as "*" in an approved-changes entry.

Nothing here hides a difference unless a NORMALISATION RULE below says so. There are fifteen,
each a function with its own tests, including a case it must not hide:

  run-clock          a date-time or epoch number inside the record's own run window -> <now ...>
  build-version      the version the build was installed as -> <version>
  secret-setting     the value under a key that names a credential -> <encrypted>, <secret> or
                     <not encrypted>; whether the key is there and whether it is empty stay
  volatile-column    claimed_by / claimed_at / attempts of the queue tables are not compared
                     (a replay tick is timing); of last_error the text is compared when both
                     builds have one, and whether there is one always
  row-identity       rows are matched by primary key without backend_key (still compared as a
                     value), unless that would make two rows of one build the same row
  spawn-chatter      the port and the log path in two `[spawn]` lines of a `cmd --spawn` run's
                     stderr; every line stays
  build-identity     the commit (40 hex digits), the short form of that same commit and the
                     build time (the compiler's format) that the build's own `app.version`
                     reports -> <build ...>, wherever those exact values stand; of the compiler
                     and CMake versions it reports, major.minor stays and the rest -> <patch>
                     (the runner image moves between a draft and the tag; both printed); anything else
                     it reports there ("unknown", a cut commit) stays and differs; the branch
                     it reports -> <build branch>, only as the whole value of a member named
                     `branch` (a draft build says its branch, the release build its tag), and
                     the report prints both; two builds that report one commit fail the run
  run-identity-name  a process id, a clock time or a memory address inside a NAME (a file the
                     build wrote, a key of the Lua surface): Smatchet-<pid>.log,
                     perf-snapshot-<time>.json, sol.gc@<address>; how many there were stays
                     in the name (`x15`)
  run-port           the three ports a run picked (the record's `meta.ports`: the tracker stand-in,
                     the build's endpoint, the command-line client's) after the loopback address ->
                     `127.0.0.1:<tracker port>`, `<endpoint port>`, `<cli port>`, in a value, in a key
                     and in a row's identity, also in libcurl's `127.0.0.1 port <n>` form: the numbers
                     say which run it was; any other port stays (a build that uses a wrong one differs),
                     and so does a port after another host
  audit-writers      the lines of smatchet_backend_audit.jsonl are compared one `source` after the
                     other: two threads write it, and which was first is timing; the order of one
                     source's lines, and every line, stay; a change in order between two sources is
                     not seen, for any tracker
  prefetch-row       the saved-permissions rows of GitHub (lookup_cache, no project in the key:
                     `|task`) and the one of Plane and Linear for a created issue (`<project>|task`; the
                     issues they list have no type) are not compared, contents included: the build makes
                     one if it draws an issue it has just created before the next sync; every other one
                     stays
  catalog-read       the GitHub sessions after the first: whether the assignees, labels and milestones of
                     the repository are read again is not compared (a build that finds them stored reads
                     them at start or not), unless one build sends it more than READ_COUNT_MIN_EXTRA
                     times; the first session's reads, and every other tracker's, stay
  connect-time       how long libcurl says a connection took to fail (`Failed to connect to <host> after 3 ms`)
                     -> `<n> ms`; the rest of the text stays
  key-hash           the hash of the run's API key, as the build's own settings name it
                     (`linear_accounts[].key_hash`) -> `<api key hash>`, wherever that exact value stands, in a
                     key and in a row's identity too: the key is a new one in every run. Only a value that begins
                     the key's SHA-256 is replaced: a build that computes it another way has lost the user's
                     accounts, and differs
  unnamed-catalog    the field catalog stored under that hash (`#k<api key hash>`) is not compared: the build
                     files the catalog there when it arrives before the tracker has said whose key it is, and
                     again under the account; the one under the account stays

Four limits are declared, counted in every report, and are not rules: read requests are
compared as a set of distinct requests per session (how often one is sent is a difference only
beyond READ_COUNT_RATIO), `shape` steps compare keys and JSON types only, a step may name the
members of its answer that are measured durations, or say whether one met its target (compared by type; the rest stays exact), and
a `listing` step is not compared as an answer because the surface stream compares the same list
entry by entry.

Standard library only.
"""

import calendar
import json
import os
import re
import struct
import time
import zlib

ABSENT = "<absent>"
ENCRYPTED = "<encrypted>"
ORDER = "<order>"
STREAMS = ("surface", "answers", "requests", "database", "files", "images")
RECORD_FILE = "record.json"
RECORD_SCHEMA = 1
MAX_RECORD_BYTES = 64 * 1024 * 1024
MAX_APPROVED_BYTES = 4 * 1024 * 1024
MAX_PNG_BYTES = 64 * 1024 * 1024
MAX_IMAGE_PIXELS = 8192 * 8192
READ_METHODS = ("GET", "HEAD", "OPTIONS")

# Images: two builds on one runner. A channel may differ by this much (what
# scripts/dev/test-screenshot-diff.sh allows against a golden), and a build may disagree with
# its own second capture on at most this share of the pixels.
IMAGE_TOLERANCE = 4
IMAGE_NOISE_CAP = 0.005
# An approved image region may be this much larger than the box of the pixels that differ, per side.
IMAGE_REGION_MARGIN = 16
# The report groups the pixels that differ into places: cells of this many pixels, joined where they touch. It names
# this many places of an image, the largest first.
IMAGE_PLACE_CELL = 16
IMAGE_PLACES_SHOWN = 4
# The same read request sent this many times more often by one build (and at least this many more
# times) is a difference. Below that it is timing: a poll that fired once more.
READ_COUNT_RATIO = 3
READ_COUNT_MIN_EXTRA = 5
# What a step's answer may be when no envelope came back. A candidate step that ends this way fails the run.
NO_ANSWER_KEY = "no_answer"

# volatile-column: table -> columns. `last_error` is handled apart (compared when both have one).
VOLATILE_COLUMNS = {table: ("claimed_by", "claimed_at", "attempts") for table in (
    "pending_creates", "pending_creates_dead", "pending_field_edits", "pending_field_edits_dead",
    "pending_actions", "pending_actions_dead")}
TEXT_WHEN_BOTH_COLUMNS = {table: ("last_error",) for table in VOLATILE_COLUMNS}
# row-identity: a current build files every row under a site-qualified key, an older one under the
# tracker kind. The column is compared as a value; it is not what makes two rows the same row.
NOT_ROW_IDENTITY = ("backend_key",)


class RecordError(Exception):
    """A record or the approved-changes file cannot be used. The run fails; nothing is compared around it."""


# --------------------------------------------------------------------------- reading


_GRAPHQL_READ = re.compile(r"^\s*(query\b|\{)")


def is_read(request):
    """Whether a recorded request can change nothing: by its method, or a GraphQL document that holds a query and
    no mutation. Any other POST counts as a write."""
    if request.get("method") in READ_METHODS:
        return True
    body = request.get("body")
    document = body.get("query") if isinstance(body, dict) else None
    return (request.get("method") == "POST" and str(request.get("path")).endswith("/graphql") and isinstance(document, str)
            and _GRAPHQL_READ.match(document) is not None and re.search(r"\bmutation\b", document) is None)


# The first GitHub session starts without a stored field catalog and always reads it.
_GITHUB_CATALOG = re.compile(r"^/repos/[^/]+/[^/]+/(assignees|labels|milestones)$")


def _is_repeated_catalog_read(session, request):
    """A GitHub session that finds a stored field catalog reads it again at start or not: a race of the build with
    itself. The first session is compared, so a build that stops reading the catalog, or reads another one, shows."""
    return (session.startswith("github-") and session != "github-reads" and request.get("method") == "GET"
            and _GITHUB_CATALOG.match(str(request.get("path"))) is not None)


def read_bounded(path, limit):
    """The bytes of a file a build or a person wrote, refused above `limit`."""
    try:
        size = os.path.getsize(path)
        if size > limit:
            raise RecordError("%s is %d bytes; at most %d are read" % (path, size, limit))
        with open(path, "rb") as handle:
            data = handle.read(limit + 1)
    except OSError as error:
        raise RecordError("cannot read %s: %s" % (path, error))
    if len(data) > limit:
        raise RecordError("%s grew past %d bytes while it was read" % (path, limit))
    return data


def _no_duplicate_keys(pairs):
    seen = {}
    for key, value in pairs:
        if key in seen:
            raise ValueError("duplicate key %r" % key)
        seen[key] = value
    return seen


def read_json_file(path, limit):
    try:
        return json.loads(read_bounded(path, limit).decode("utf-8"), object_pairs_hook=_no_duplicate_keys)
    except (ValueError, UnicodeDecodeError, RecursionError) as error:
        raise RecordError("%s is not readable JSON: %s" % (path, error))


def load_record(directory):
    record = read_json_file(os.path.join(directory, RECORD_FILE), MAX_RECORD_BYTES)
    if not isinstance(record, dict) or record.get("schema") != RECORD_SCHEMA:
        raise RecordError("%s is not a differential record (schema %d)" % (directory, RECORD_SCHEMA))
    meta = record.get("meta")
    window = meta.get("window") if isinstance(meta, dict) else None
    if (not isinstance(meta, dict) or not isinstance(meta.get("tag"), str) or not isinstance(meta.get("version"), str)
            or not isinstance(window, list) or len(window) != 2
            or not all(isinstance(edge, (int, float)) and not isinstance(edge, bool) for edge in window)
            or window[0] > window[1]):
        raise RecordError("%s: meta must hold tag, version and window [start, end]" % directory)
    for name, kind in (("surface", dict), ("steps", list), ("requests", dict), ("database", dict), ("files", dict),
                       ("images", dict)):
        if not isinstance(record.get(name), kind):
            raise RecordError("%s: %r is missing or of the wrong type" % (directory, name))
    record["_directory"] = directory
    return record


# --------------------------------------------------------------------------- normalisation rules

_DATE_TIME = re.compile(
    r"(?<![0-9])(\d{4})([-/])(\d{2})\2(\d{2})([T ])(\d{2}):(\d{2})(?::(\d{2})(\.\d+)?)?(Z|[+-]\d{2}:?\d{2})?(?![0-9])")
_EPOCH_IN_TEXT = re.compile(r"(?<![0-9.])(\d{10}|\d{13})(?![0-9.])")
CLOCK_SLACK_S = 2.0


class Context:
    """What the rules need to know about one record: its run window and the version it was installed as."""

    def __init__(self, record):
        meta = record["meta"]
        self.start = float(meta["window"][0]) - CLOCK_SLACK_S
        self.end = float(meta["window"][1]) + CLOCK_SLACK_S
        self.version = meta["version"].lstrip("v")
        self._version = (re.compile(r"(?<![0-9.])" + re.escape(self.version) + r"(?![0-9.])")
                         if re.match(r"^\d+(\.\d+)+$", self.version) else None)
        self.identity = build_identity(record)
        self.branch = build_branch(record)
        self.ports = run_ports(meta.get("ports"))
        self.key_hashes = run_key_hashes(record)

    def in_window(self, epoch_seconds):
        return self.start <= epoch_seconds <= self.end


def _date_time_epochs(match):
    """The moments a matched date-time can mean: one with a zone; UTC and this machine's local time without."""
    year, _, month, day, _, hour, minute, second, fraction, zone = match.groups()
    try:
        fields = (int(year), int(month), int(day), int(hour), int(minute), int(second or 0))
        utc = calendar.timegm(fields + (0, 0, 0))
    except (ValueError, OverflowError):
        return []
    utc += float(fraction) if fraction else 0.0
    if zone in (None, ""):
        try:
            local = time.mktime(fields + (0, 0, -1)) + (float(fraction) if fraction else 0.0)
        except (ValueError, OverflowError):
            return [utc]
        return [utc, local]
    if zone == "Z":
        return [utc]
    sign = 1 if zone[0] == "+" else -1
    digits = zone[1:].replace(":", "")
    return [utc - sign * (int(digits[:2]) * 3600 + int(digits[2:]) * 60)]


def run_clock_text(text, context):
    """run-clock, for text: a date-time or a 10/13-digit epoch inside the run window keeps its format and
    loses its digits. Anything outside the window is left as it is: it did not come from this run's clock."""
    def date_time(match):
        # Without seconds the text names a whole minute: the run may have begun anywhere inside it.
        width = 0.0 if match.group(8) else 60.0
        if any(context.start - width <= moment <= context.end for moment in _date_time_epochs(match)):
            return "<now %s>" % re.sub(r"\d", "d", match.group(0))
        return match.group(0)

    def epoch(match):
        digits = match.group(1)
        moment = int(digits) / (1000.0 if len(digits) == 13 else 1.0)
        return ("<now epoch-%s>" % ("ms" if len(digits) == 13 else "s")) if context.in_window(moment) else digits

    return _EPOCH_IN_TEXT.sub(epoch, _DATE_TIME.sub(date_time, text))


def run_clock_number(number, context):
    """run-clock, for a number: epoch seconds or milliseconds inside the run window."""
    if isinstance(number, bool) or not isinstance(number, (int, float)):
        return number
    if context.in_window(number):
        return "<now epoch-s>"
    if context.in_window(number / 1000.0):
        return "<now epoch-ms>"
    return number


_FULL_COMMIT = re.compile(r"^[0-9a-f]{40}$")
_SHORT_COMMIT = re.compile(r"^[0-9a-f]{7,39}$")
_BUILD_TIME = re.compile(r"^[A-Z][a-z]{2} [ 0-9]\d \d{4} \d{2}:\d{2}:\d{2}$")  # the compiler's __DATE__ __TIME__


def build_identity(record):
    """build-identity, what to replace: what this build's own `app.version` answer gives as its commit (40 hex
    digits), the short form of that same commit, and its build time in the compiler's own format. Anything
    else it reports there ("unknown", a cut commit, a short form of another commit, other text) is left as it
    is and shows as a difference. Longest first, so the short commit never eats the start of the long one."""
    for data in _version_answers(record):
        git = data.get("git") if isinstance(data.get("git"), dict) else {}
        build = data.get("build") if isinstance(data.get("build"), dict) else {}
        found = []
        commit = git.get("sha")
        if isinstance(commit, str) and _FULL_COMMIT.match(commit):
            found.append((commit, "<build commit>"))
            short = git.get("shaShort")
            if isinstance(short, str) and _SHORT_COMMIT.match(short) and commit.startswith(short):
                found.append((short, "<build commit, short>"))
        stamp = build.get("dateTime")
        if isinstance(stamp, str) and _BUILD_TIME.match(stamp):
            found.append((stamp, "<build time>"))
        return sorted(found, key=lambda item: -len(item[0]))
    return []


def _version_answers(record):
    for step in record.get("steps") or []:
        answer = step.get("answer") if isinstance(step, dict) else None
        data = answer.get("data") if isinstance(answer, dict) and step.get("command") == "app.version" else None
        if isinstance(data, dict):
            yield data


# The compiler and CMake of the runner image: the hosted image moves by patch between a draft run on develop
# and the tag build, so an entry for `19.44.35222 -> 19.44.35230` would meet `...35231`. Major and minor
# are compared; the rest is printed.
TOOLCHAIN_PARENT = "build"
TOOLCHAIN_KEYS = ("compilerVersion", "cmakeVersion")
_TOOLCHAIN = re.compile(r"^(\d+\.\d+)\.\d[0-9A-Za-z.-]*$")  # also `3.31.6-msvc6`, the CMake that ships with Visual Studio


def toolchain(record):
    """What a build's own `app.version` gives as its compiler and CMake versions: printed in the report."""
    for data in _version_answers(record):
        build = data.get(TOOLCHAIN_PARENT) if isinstance(data.get(TOOLCHAIN_PARENT), dict) else {}
        return {key: build.get(key) for key in TOOLCHAIN_KEYS if isinstance(build.get(key), str)}
    return {}


BRANCH_KEY = "branch"
BRANCH_PARENT = "git"
BUILD_BRANCH = "<build branch>"
NOT_A_BRANCH = ("unknown", "(detached)")


def build_branch(record):
    """build-identity, the branch: what this build's own `app.version` gives as `git.branch`. It is replaced
    only as the whole value of the member `branch` of a member `git`, and printed in the report, never compared: a draft
    run's candidate is stamped with the branch it was built from and the release build of the same commit
    with its tag, so an entry approved for one could never match the other."""
    for data in _version_answers(record):
        git = data.get("git") if isinstance(data.get("git"), dict) else {}
        branch = git.get(BRANCH_KEY)
        # What the build writes when it could not ask git is not a ref: it stays and differs.
        return branch if isinstance(branch, str) and branch and branch not in NOT_A_BRANCH else None
    return None


def same_build(old_context, new_context):
    """Two builds that report one commit are one build: there is nothing to compare."""
    commits = [dict((name, value) for value, name in context.identity).get("<build commit>")
               for context in (old_context, new_context)]
    return commits[0] is not None and commits[0] == commits[1]


def build_identity_text(text, context):
    """build-identity, for text: each of the build's own values, wherever it stands."""
    for value, name in context.identity:
        text = text.replace(value, name)
    return text


_PID_LOG = re.compile(r"^((?:.*/)?Smatchet-)\d+(\.log)$")
_SNAPSHOT = re.compile(r"^((?:.*/)?perf-snapshot-)\d{8}-\d{6}(\.json)$")
_ADDRESS_KEY = re.compile(r"^(sol\.gc@)(?:0x[0-9a-fA-F]+|\d+)$")  # sol2's finaliser entries, keyed by address
# (pattern, replacement, whether the number of names that become one is compared)
FILE_NAME_PATTERNS = ((_PID_LOG, r"\1<pid>\2", False), (_SNAPSHOT, r"\1<time>\2", True))
LUA_KEY_PATTERNS = ((_ADDRESS_KEY, r"\1<address>", True),)


def run_identity_names(mapping, patterns):
    """run-identity-name: the same mapping with the process id, the clock time or the memory address in a
    name replaced, and nothing else of the name. Names that become one keep how many there were
    (`perf-snapshot-<time>.json x3`), so one more or one fewer differs. The per-process logs are the
    exception: Windows may give two of a build's processes the same id, which makes one log of two, so
    their number is printed in the report and only "there is such a log" is compared."""
    if not isinstance(mapping, dict):
        return mapping
    out, merged, uncounted = {}, {}, set()
    for key in sorted(mapping):
        name = key
        for pattern, replacement, counted in patterns:
            renamed = pattern.sub(replacement, name)
            if renamed != name and not counted:
                uncounted.add(renamed)
            name = renamed
        if name == key:
            out[key] = mapping[key]
        else:
            merged.setdefault(name, []).append(mapping[key])
    for name, values in merged.items():
        # One value when they all agree; every one, sorted, when they do not (a finaliser that became a function).
        value = values[0] if all(same(value, values[0]) for value in values) else sorted(values, key=canonical)
        out[name if len(values) == 1 or name in uncounted else "%s x%d" % (name, len(values))] = value
    return out


def log_files(record):
    """How many per-process logs each session of a record left: printed, not compared."""
    counts = {}
    for session, parts in sorted((record.get("files") or {}).items()):
        names = parts.get("names") if isinstance(parts, dict) else None
        if isinstance(names, dict):
            counts[session] = sum(1 for name in names if _PID_LOG.match(name))
    return counts


def build_version_text(text, context):
    """build-version: the exact version this build was installed as, where it stands alone."""
    return context._version.sub("<version>", text) if context._version is not None else text


LOOPBACK = "127.0.0.1"
PORT_ROLES = ("tracker", "endpoint", "cli")


def run_ports(recorded):
    """The (pattern, replacement) pairs of a record's own ports; none for a record that names no ports."""
    if recorded is None:
        return ()
    if not isinstance(recorded, dict) or set(recorded) - set(PORT_ROLES):
        raise RecordError("meta.ports must name only %s" % ", ".join(PORT_ROLES))
    pairs = []
    for role in PORT_ROLES:
        port = recorded.get(role)
        if port is None:
            continue
        if isinstance(port, bool) or not isinstance(port, int) or not 0 < port < 65536:
            raise RecordError("meta.ports.%s must be a port number" % role)
        # Both spellings: `host:port`, and libcurl's "Failed to connect to 127.0.0.1 port 56394".
        pairs.append((re.compile(r"(?<![0-9.])(%s(?::| port ))%d(?!\d)" % (re.escape(LOOPBACK), port)),
                      r"\1<%s port>" % role))
    if len({pattern.pattern for pattern, _ in pairs}) != len(pairs):
        raise RecordError("meta.ports names one port for two roles")
    return tuple(pairs)


def run_port_text(text, context):
    """run-port: the loopback address keeps its place and one of the run's own ports becomes its role."""
    if context.ports and LOOPBACK in text:
        for pattern, replacement in context.ports:
            text = pattern.sub(replacement, text)
    return text


CONFIG_FILE = "smatchet_config.json"
CATALOG_FILE = "smatchet_field_catalog_cache.json"
API_KEY_HASH = "<api key hash>"
_KEY_HASH = re.compile(r"^[0-9a-f]{12,64}$")


def run_key_hashes(record):
    """key-hash, what to replace: patterns for the hashes of the run's key the build's settings name after any session."""
    found = set()
    digest = record["meta"].get("api_key_sha256") if isinstance(record.get("meta"), dict) else None
    if not isinstance(digest, str) or not re.match(r"^[0-9a-f]{64}$", digest):
        return ()
    files = record.get("files")
    for parts in files.values() if isinstance(files, dict) else ():
        read = parts.get("json") if isinstance(parts, dict) else None
        settings = read.get(CONFIG_FILE) if isinstance(read, dict) else None
        accounts = settings.get("linear_accounts") if isinstance(settings, dict) else None
        for account in accounts if isinstance(accounts, list) else ():
            value = account.get("key_hash") if isinstance(account, dict) else None
            if isinstance(value, str) and _KEY_HASH.match(value) and digest.startswith(value):
                found.add(value)
    return tuple(re.compile(r"(?<![0-9a-f])%s(?![0-9a-f])" % value) for value in sorted(found))


_CONNECT_TIME = re.compile(r"(Failed to connect to \S+(?: port \d+)? after )\d+(?= ms\b)")


def connect_time_text(text):
    """connect-time: the measured part of libcurl's message for a refused connection."""
    return _CONNECT_TIME.sub(r"\1<n>", text) if "Failed to connect" in text else text


def run_place_text(text, context):
    """run-port and key-hash: the two that are part of a site's name, so they are applied to keys as well."""
    text = run_port_text(text, context)
    for pattern in context.key_hashes:
        text = pattern.sub(API_KEY_HASH, text)
    return text


def _named_catalogs(catalog):
    """unnamed-catalog: the stored field catalogs without the ones under the run's API key hash."""
    unnamed = lambda text: isinstance(text, str) and "#k" + API_KEY_HASH in text  # noqa: E731
    if not isinstance(catalog, dict):
        return catalog
    kept = {key: item for key, item in catalog.items() if not unnamed(key)}
    if isinstance(kept.get("entries"), list):
        kept["entries"] = [item for item in kept["entries"] if not (isinstance(item, dict) and unnamed(item.get("cacheKey")))]
    return kept


def normalise(value, context, parent=None):
    """Applies build-identity, run-clock, build-version, run-port, key-hash and connect-time to every string and
    number of a JSON value. Only run-port and key-hash are applied to keys (a cache keyed by site carries them in the key)."""
    if isinstance(value, dict):
        out = {}
        for key, item in value.items():
            if parent == BRANCH_PARENT and key == BRANCH_KEY and item == context.branch and item is not None:
                out[key] = BUILD_BRANCH
            elif parent == TOOLCHAIN_PARENT and key in TOOLCHAIN_KEYS and isinstance(item, str) and _TOOLCHAIN.match(item):
                out[key] = _TOOLCHAIN.sub(r"\1.<patch>", item)
            else:
                out[key] = normalise(item, context, key)
        # Each stands for one value of the run, so two keys cannot become one; the check is for a key that already reads so.
        for key in [key for key in out if isinstance(key, str) and LOOPBACK in key]:
            renamed = run_place_text(key, context)
            if renamed != key and renamed not in out:
                out[renamed] = out.pop(key)
        return out
    if isinstance(value, list):
        return [normalise(item, context) for item in value]
    if isinstance(value, str):
        text = connect_time_text(run_clock_text(build_identity_text(value, context), context))
        return run_place_text(build_version_text(text, context), context)
    return run_clock_number(value, context)


SECRET_KEY = re.compile(r"(token|api_?key|pat|secret|password)(_enc)?$", re.IGNORECASE)
DPAPI_BASE64 = "AQAAANCMnd8"  # how every DPAPI blob starts once it is base64: the provider's fixed header
SECRET = "<secret>"
NOT_ENCRYPTED = "<not encrypted>"
NOT_COMPARED = "<not compared>"


def secret_settings(value):
    """secret-setting: the value under a key that names a credential (`token`, `*_api_key`, `*_pat`, ... and
    their `_enc` forms), at any depth. The key stays, and so does whether the value is empty. An `_enc` value
    that is not a DPAPI blob reads <not encrypted>, so a secret that starts to be stored in clear is a
    difference. The driver applies this to the settings files and the answers before it keeps them, and it is
    applied again when records are compared. It goes by the key's name: a credential inside a text cell of
    the database or a request body is kept as it is (the run's only credential is the fixture's)."""
    if isinstance(value, dict):
        out = {}
        for key, item in value.items():
            if SECRET_KEY.search(key) and isinstance(item, str) and item != "":
                if item in (ENCRYPTED, SECRET, NOT_ENCRYPTED):
                    out[key] = item
                elif key.lower().endswith("_enc"):
                    out[key] = ENCRYPTED if item.startswith(DPAPI_BASE64) else NOT_ENCRYPTED
                else:
                    out[key] = SECRET
            else:
                out[key] = secret_settings(item)
        return out
    if isinstance(value, list):
        return [secret_settings(item) for item in value]
    return value


def volatile_columns(table, row):
    """volatile-column: the three columns of a queue table that move with each replay tick (how often a row
    was tried, and who holds it since when). Whether a tick fell before the build quit is timing, so the
    values are not compared at all; that the columns exist is (the schema)."""
    columns = VOLATILE_COLUMNS.get(table, ())
    return {column: (NOT_COMPARED if column in columns else value) for column, value in row.items()}


SPAWN_PORT = re.compile(r"^(\s*\[spawn\] launching ephemeral instance on port )\d+( \.\.\.\s*)$")
SPAWN_LOG = re.compile(r"^(\s*\[spawn\] child stdout/stderr \S+ ).*?(\s*)$")


def spawn_chatter(text):
    """spawn-chatter: in a command-line run's stderr, the port in the line `[spawn] launching ephemeral
    instance on port N ...` and the path in the line `[spawn] child stdout/stderr -> <path>` are replaced;
    they are the run's own. Every line stays, a `[spawn] WARN` line included, with the rest of its text."""
    if not isinstance(text, str):
        return text
    lines = []
    for line in text.splitlines(True):
        line = SPAWN_PORT.sub(r"\g<1><port>\g<2>", line)
        lines.append(SPAWN_LOG.sub(r"\g<1><log file>\g<2>", line))
    return "".join(lines)


def shape_of(value):
    """A value reduced to its keys and JSON types (the `shape` class of step)."""
    if isinstance(value, dict):
        return {key: shape_of(item) for key, item in value.items()}
    if isinstance(value, list):
        shapes = []
        for item in value:
            shape = shape_of(item)
            if shape not in shapes:
                shapes.append(shape)
        return {"<list of>": sorted(shapes, key=canonical)}
    if value is None:
        return "<null>"
    if isinstance(value, bool):
        return "<bool>"
    if isinstance(value, (int, float)):
        return "<number>"
    return "<string>"


# --------------------------------------------------------------------------- comparing two values


def canonical(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def same(left, right):
    """Equal as JSON: 1, 1.0 and true are three different values."""
    return canonical(left) == canonical(right)


def _segment(key):
    text = str(key)
    return "\\*" if text == "*" else text


def _binding_key(item):
    """A key binding's identity, as the product has it: its command and the arguments it is bound with."""
    if not (isinstance(item, dict) and isinstance(item.get("command_id"), str) and item["command_id"]
            and isinstance(item.get("args_json", "{}"), str)):
        return None
    arguments = item.get("args_json", "{}").strip()
    return item["command_id"] if arguments in ("", "{}") else "%s %s" % (item["command_id"], arguments)


def _event_key(item):
    """An audit line's kind: its action and, when it has one, its phase (a write is recorded when it begins and
    again with its result, under one action)."""
    if not (isinstance(item, dict) and isinstance(item.get("action"), str) and item["action"]):
        return None
    return "%s.%s" % (item["action"], item["phase"]) if isinstance(item.get("phase"), str) and item["phase"] else item["action"]


def _list_keys(items):
    """How the elements of a list are told apart: by themselves (distinct strings), by an id-like member
    every element has with a distinct value, as key bindings by command and arguments, as events by their kind,
    or else by position. Returns the keys, or None for position.

    A list of events (every element has an `action`, as a line of the audit file has) is keyed "<kind>#<n>": the
    n-th event of its kind. A build that records an event of a kind the other never records differs in that event
    alone, and the order of the events both builds recorded is still compared. An event more in the middle of
    its own kind still moves the later ones of that kind."""
    if not items:
        return []
    if all(isinstance(item, str) for item in items):
        return list(items) if len(set(items)) == len(items) else None
    for name in ("id", "name", "key"):
        if all(isinstance(item, dict) and isinstance(item.get(name), (str, int)) and not isinstance(item.get(name), bool)
               for item in items):
            keys = [str(item[name]) for item in items]
            if len(set(keys)) == len(keys):
                return keys
    keys = [_binding_key(item) for item in items]
    if None not in keys and len(set(keys)) == len(keys):
        return keys
    kinds = [_event_key(item) for item in items]
    if None not in kinds:
        seen, keys = {}, []
        for kind in kinds:
            seen[kind] = seen.get(kind, 0) + 1
            keys.append("%s#%d" % (kind, seen[kind]))
        return keys
    return None


def diff_values(old, new, where, keyed, out):
    """Appends every difference between two JSON values. A member, row or element only one side has is ONE
    difference, with the whole value on the side that has it."""
    if isinstance(old, dict) and isinstance(new, dict):
        for key in sorted(set(old) | set(new)):
            path, flags = where + [_segment(key)], keyed + [False]
            if key not in old:
                out.append({"where": path, "keyed": flags, "from": ABSENT, "to": new[key]})
            elif key not in new:
                out.append({"where": path, "keyed": flags, "from": old[key], "to": ABSENT})
            else:
                diff_values(old[key], new[key], path, flags, out)
        return
    if isinstance(old, list) and isinstance(new, list):
        old_keys, new_keys = _list_keys(old), _list_keys(new)
        positional = old_keys is None or new_keys is None
        if positional:
            old_keys, new_keys = [str(i) for i in range(len(old))], [str(i) for i in range(len(new))]
        else:
            # Elements are found by key below, so their order is compared here: the order of the ones both
            # sides hold. An added or removed element is its own difference and does not hide a reorder.
            common_old = [key for key in old_keys if key in set(new_keys)]
            common_new = [key for key in new_keys if key in set(old_keys)]
            if common_old != common_new:
                out.append({"where": where + [ORDER], "keyed": keyed + [False], "from": common_old, "to": common_new})
        by_old, by_new = dict(zip(old_keys, old)), dict(zip(new_keys, new))
        # Text that stands for itself as its key has nothing left to compare; text found by position has
        # (a list with a repeated element is told apart by position).
        strings = not positional and all(isinstance(item, str) for item in old + new)
        for key in old_keys + [key for key in new_keys if key not in by_old]:
            path, flags = where + [_segment(key)], keyed + [True]
            if key not in by_old:
                out.append({"where": path, "keyed": flags, "from": ABSENT, "to": by_new[key]})
            elif key not in by_new:
                out.append({"where": path, "keyed": flags, "from": by_old[key], "to": ABSENT})
            elif not strings:
                diff_values(by_old[key], by_new[key], path, flags, out)
        return
    if not same(old, new):
        out.append({"where": where, "keyed": keyed, "from": old, "to": new})


# --------------------------------------------------------------------------- the streams


def _surface(record):
    surface = dict(record["surface"])
    for part in ("lua_main", "lua_core"):
        surface[part] = run_identity_names(surface.get(part), LUA_KEY_PATTERNS)
    return surface


def _compare_surface(old, new, out):
    diff_values(_surface(old), _surface(new), ["surface"], [False], out)


def _answer(step, context):
    answer = step.get("answer")
    if isinstance(answer, dict) and "stderr" in answer:
        answer = dict(answer, stderr=spawn_chatter(answer["stderr"]))
    if step.get("layout") and isinstance(answer, dict) and isinstance(answer.get("stdout"), str):
        answer = dict(answer, stdout=layout_of(answer["stdout"]))
    answer = secret_settings(answer)
    # Shape first: after the rules a number inside the run's window reads as text.
    if step.get("class") == "shape" or step.get("shape") is True:
        return shape_of(answer)
    return normalise(_timings_by_type(answer, step.get("timings") or (), step.get("timed_flags") or ()), context)


_LAYOUT_LINE = re.compile(r'''^(\s*)("(?:[^"\\]|\\.)*": )?(?:("(?:[^"\\]|\\.)*")|(true|false)|(null)|(-?\d[0-9.eE+-]*))(,?)$''')


def layout_of(text):
    """How a pretty-printed JSON answer is laid out, without its values: every line as printed, with a text,
    number, flag or null replaced by its type. The values are compared, member by member, by the step that
    prints the same answer on one line; this one is about the indentation, the line breaks and the order of
    the names. Text that is not JSON is kept as it is."""
    try:
        json.loads(text)
    except ValueError:
        return text
    lines = []
    for line in text.split("\n"):  # not splitlines(): a final newline counts, and U+2028 inside a text does not
        match = _LAYOUT_LINE.match(line)
        if match is None:
            lines.append(line)
            continue
        kind = "<text>" if match.group(3) else "<flag>" if match.group(4) else "<null>" if match.group(5) else "<number>"
        lines.append("%s%s%s%s" % (match.group(1), match.group(2) or "", kind, match.group(7)))
    return "\n".join(lines)


def layout_problems(record):
    """The values of a layout step are compared nowhere else, so they must be the ones its one-line twin
    printed in the same build (the step's `layout` names the twin): one message for each that are not."""
    by_id = {(step.get("session"), step.get("id")): step for step in record.get("steps") or [] if isinstance(step, dict)}
    context, problems = Context(record), []
    plain = lambda value: normalise(secret_settings(value), context)  # noqa: E731  (a clock value differs between two runs)
    for (session, name), step in sorted(by_id.items(), key=lambda item: canonical(list(item[0]))):
        twin_id = step.get("layout")
        if not twin_id:
            continue
        twin = by_id.get((session, twin_id))
        answer, other = step.get("answer"), (twin or {}).get("answer")
        printed = answer.get("stdout") if isinstance(answer, dict) else None
        try:
            values = json.loads(printed) if isinstance(printed, str) else None
        except ValueError:
            continue  # not JSON: compared as text, nothing is left out
        if not isinstance(twin_id, str) or not isinstance(other, dict) or not same(plain(values), plain(other.get("stdout"))):
            problems.append("%s: step %s prints other values than step %s, whose values stand for both"
                            % (record["meta"]["tag"], name, twin_id))
    return problems


def _timings_by_type(value, names, flags=()):
    """The members a step declares as measured durations (`names`, numbers) or as whether one met its target (`flags`,
    booleans), by type only; every other member stays exact."""
    if not names and not flags:
        return value
    if isinstance(value, dict):
        return {key: (shape_of(item) if (key in flags if isinstance(item, bool)
                                         else key in names and isinstance(item, (int, float)))
                      else _timings_by_type(item, names, flags)) for key, item in value.items()}
    if isinstance(value, list):
        return [_timings_by_type(item, names, flags) for item in value]
    return value


def outcome_of(answer):
    """What a step came to: "ok", the error code of a refused call, "exit <n>" of a command-line run, or
    "no-answer" when no envelope came back (a timeout, a closed connection, a build that had ended)."""
    if not isinstance(answer, dict) or NO_ANSWER_KEY in answer:
        return "no-answer"
    if "exit_code" in answer:
        return "exit %s" % answer["exit_code"]
    if answer.get("ok") is True:
        return "ok"
    error = answer.get("error")
    if isinstance(error, dict) and isinstance(error.get("code"), str):
        return error["code"]
    if "jsonrpc" in answer:  # the JSON-RPC envelope: a result, or an error with a numeric code
        if isinstance(error, dict):
            return "rpc-error %s" % error.get("code")
        return "ok" if "result" in answer else "error"
    return "error"


def script_problems(record):
    """Steps of a record that did not come to what the script says they must. Two builds that fail a step
    in the same way would otherwise compare equal while the command under test never ran."""
    problems = []
    for step in record["steps"]:
        expect = step.get("expect")
        if not isinstance(expect, str) or not expect:
            raise RecordError("step %r names no expected outcome" % step.get("id"))
        outcome = outcome_of(step.get("answer"))
        refusal = step.get("refusal")
        if refusal is not None and (not isinstance(refusal, str) or not refusal or expect == "ok"):
            raise RecordError("step %r names a refusal it cannot be held to" % step.get("id"))
        if outcome == expect and refusal:
            error = step["answer"].get("error") if isinstance(step.get("answer"), dict) else None
            message = error.get("message") if isinstance(error, dict) else None
            if not isinstance(message, str) or refusal not in message:
                problems.append("step %s of session %s was refused in %s, but not with %r: another refusal says nothing "
                                "about the one the script drives. It answered %s"
                                % (step.get("id"), step.get("session"), record["meta"]["tag"], refusal,
                                   short(secret_settings(step.get("answer")), 400)))
        if outcome != expect:
            problems.append("step %s of session %s came to %r in %s, and the script expects %r: fix the step or the "
                            "stand-in, or the build is broken. It answered %s"
                            % (step.get("id"), step.get("session"), outcome, record["meta"]["tag"], expect,
                               short(secret_settings(step.get("answer")), 400)))
    return problems


NOT_SENT_NOT_DESTRUCTIVE = "not sent: this build does not list the command as destructive"


def old_build_problems(record):
    """(failures, notes) for the OLD build's steps. Its outcomes are not held to the script's expectations
    (the script is written for the candidate), but a step that got no answer, or a session that did not end
    with the exit code the driver expected, means the old build was not driven: that is a failure of the
    run, not a difference somebody could approve."""
    failures, notes = [], []
    for step in record["steps"]:
        answer, outcome = step.get("answer"), outcome_of(step.get("answer"))
        label = "step %s of session %s in %s" % (step.get("id"), step.get("session"), record["meta"]["tag"])
        # The one unanswered step that is not a failure: a command this build does not list as destructive
        # is not sent without confirmation (it would run).
        not_sent = isinstance(answer, dict) and str(answer.get(NO_ANSWER_KEY, "")) == NOT_SENT_NOT_DESTRUCTIVE
        if outcome == "no-answer" and not not_sent:
            failures.append("%s got no answer (%s): the old build was not driven" % (label, short(answer, 200)))
        elif step.get("id") == "exit" and outcome != step.get("expect"):
            failures.append("%s: the old build ended with %r, not %r" % (label, outcome, step.get("expect")))
        elif outcome != step.get("expect"):
            notes.append("%s came to %r where the script expects %r of the candidate" % (label, outcome, step.get("expect")))
    return failures, notes


def floor_problems(record, scenarios, captures):
    """What a record must hold before two of them are worth comparing. Two builds that both drew nothing,
    stored nothing or sent nothing would otherwise compare equal. `scenarios`: None for a run without pictures."""
    tag, problems = record["meta"]["tag"], []
    surface = record["surface"]
    for state in ("lua_main", "lua_core"):
        names = surface.get(state)
        if not isinstance(names, dict) or not names or any(name.startswith("<") for name in names):
            problems.append("%s: the Lua state %s could not be walked, so its bindings were not compared" % (tag, state))
    listed = surface.get("scenarios") if isinstance(surface.get("scenarios"), dict) else {}
    drawn = [name for name in scenarios or () if name in listed]
    if scenarios is not None and not drawn:
        problems.append("%s lists none of the screenshot scenarios (%s): no image was compared" % (tag, ", ".join(scenarios)))
    for name in drawn:
        if len((record.get("images") or {}).get(name) or []) != captures:
            problems.append("%s: scenario %s was not drawn %d times" % (tag, name, captures))
    for session in ("reads", "github-reads", "plane-reads", "linear-reads"):
        database = (record.get("database") or {}).get(session)
        tables = database.get("tables") if isinstance(database, dict) else None
        if not isinstance(tables, dict) or not any(isinstance(table, dict) and table.get("rows")
                                                   for name, table in tables.items() if name.startswith("tickets")):
            problems.append("%s: no cache database with stored tickets was found after the session `%s`" % (tag, session))
    for session in ("writes", "replay", "github-writes", "github-replay", "plane-writes", "plane-replay",
                    "linear-writes", "linear-replay"):
        requests = (record.get("requests") or {}).get(session)
        if not isinstance(requests, list) or not any(
                isinstance(request, dict) and not is_read(request) for request in requests):
            problems.append("%s sent the tracker no write in the session `%s`" % (tag, session))
    version = [step for step in record["steps"] if step.get("session") == "cli" and step.get("id") == "cli version"]
    answer = version[0].get("answer") if version else None
    if (not isinstance(answer, dict) or answer.get("exit_code") != 0 or not isinstance(answer.get("stdout"), dict)
            or answer["stdout"].get("ok") is not True):
        problems.append("%s: `cmd app.version --spawn` did not exit with 0 and print an ok envelope; the command-line "
                        "client was not driven" % tag)
    return problems


def _compare_answers(old, new, contexts, out, notes):
    old_steps, new_steps = old["steps"], new["steps"]
    identity = lambda step: canonical([step.get("id"), step.get("session"), step.get("command"), step.get("class"),  # noqa: E731
                                       step.get("arguments")])
    if [identity(step) for step in old_steps] != [identity(step) for step in new_steps]:
        raise RecordError("the two builds were not sent the same steps in the same order; nothing can be compared")
    ids = [(step.get("session"), step.get("id")) for step in new_steps]
    if len(set(ids)) != len(ids) or not all(isinstance(part, str) and part for pair in ids for part in pair):
        raise RecordError("step ids must be non-empty text, and distinct within a session")
    old_commands = old["surface"].get("commands")
    old_commands = old_commands if isinstance(old_commands, dict) else {}
    for old_step, new_step in zip(old_steps, new_steps):
        command = new_step.get("command")
        if isinstance(command, str) and command not in old_commands:
            # The surface stream holds the one difference: the command is new. There is no old answer.
            notes["not_compared_new_command"].append(new_step["id"])
            continue
        if new_step.get("class") == "listing":
            notes["listing_steps"].append(new_step["id"])
            continue
        if new_step.get("class") == "shape" or new_step.get("shape") is True:
            notes["shape_only_steps"].append(new_step["id"])
        elif any(side.get(name) for side in (new_step, old_step) for name in ("timings", "timed_flags")):
            notes["timing_steps"].append(new_step["id"])
        if new_step.get("layout"):
            notes["layout_steps"].append(new_step["id"])
        answer = _answer(new_step, contexts[1])
        notes["candidate_answers"].setdefault(str(new_step.get("session")), {})[new_step["id"]] = answer
        diff_values(_answer(old_step, contexts[0]), answer,
                    ["answers", str(new_step.get("session")), new_step["id"]], [False, False, False], out)


def _request(entry, context):
    if not isinstance(entry, dict):
        raise RecordError("a recorded request is not an object")
    return normalise({"method": entry.get("method"), "path": entry.get("path"), "query": entry.get("query"),
                      "headers": entry.get("headers"), "body": entry.get("body"), "status": entry.get("status")},
                     context)


def _compare_requests(old, new, contexts, out, notes):
    for session in sorted(set(old["requests"]) | set(new["requests"])):
        sides = []
        for record, context in ((old, contexts[0]), (new, contexts[1])):
            entries = record["requests"].get(session)
            if entries is None:
                sides.append(None)
                continue
            if not isinstance(entries, list):
                raise RecordError("requests of session %r are not a list" % session)
            requests = [_request(entry, context) for entry in entries]
            writes = [request for request in requests if not is_read(request)]
            reads = {}
            for request in requests:
                if is_read(request):
                    reads.setdefault(canonical(request), 0)
                    reads[canonical(request)] += 1
            sides.append((writes, reads, {canonical(request) for request in requests
                                          if _is_repeated_catalog_read(session, request)}))
        if sides[0] is None or sides[1] is None:
            out.append({"where": ["requests", session], "keyed": [False, False],
                        "from": ABSENT if sides[0] is None else "<recorded>",
                        "to": ABSENT if sides[1] is None else "<recorded>"})
            continue
        diff_values(sides[0][0], sides[1][0], ["requests", session, "writes"], [False, False, False], out)
        for key in sorted(set(sides[0][1]) | set(sides[1][1])):
            in_old, in_new = key in sides[0][1], key in sides[1][1]
            if in_old != in_new and key in sides[0][2] | sides[1][2] and (
                    sides[0][1].get(key, 0) + sides[1][1].get(key, 0) <= READ_COUNT_MIN_EXTRA):
                notes["read_requests_counted_differently"] += 1
            elif in_old != in_new:
                # Not keyed: `*` cannot stand for a request, so an entry always names the one it approves.
                out.append({"where": ["requests", session, "reads", key], "keyed": [False, False, False, False],
                            "from": "<sent>" if in_old else ABSENT, "to": "<sent>" if in_new else ABSENT})
            elif sides[0][1][key] != sides[1][1][key]:
                few, many = sorted((sides[0][1][key], sides[1][1][key]))
                if many >= few * READ_COUNT_RATIO and many - few >= READ_COUNT_MIN_EXTRA:
                    out.append({"where": ["requests", session, "read-counts", key],
                                "keyed": [False, False, False, False], "from": sides[0][1][key], "to": sides[1][1][key]})
                else:
                    notes["read_requests_counted_differently"] += 1  # the declared limit: said, not compared


def _cell(value):
    """A text cell that holds a JSON object or array is compared as JSON: one changed member is one difference."""
    if isinstance(value, str) and value[:1] in ("{", "["):
        try:
            return json.loads(value)
        except ValueError:
            return value
    return value


def _is_prefetch_row(table, row):
    backend, key = str(row.get("backend_key")), str(row.get("cache_key"))
    return (table == "lookup_cache" and row.get("kind") == "editmeta_project_type"
            and ((backend.startswith("GitHub") and key.startswith("|"))
                 or (backend.startswith(("Plane", "Linear")) and key.endswith("|task"))))


def _rows(table, description, context):
    if not isinstance(description, dict) or not isinstance(description.get("rows"), list):
        raise RecordError("table %r of a record has no row list" % table)
    if not all(isinstance(row, dict) for row in description["rows"]):
        raise RecordError("a row of table %r is not an object" % table)
    kept = [row for row in description["rows"] if not _is_prefetch_row(table, row)]
    full_key = [column for column in description.get("key") or [] if isinstance(column, str)]

    def keys_by(columns):
        return ["|".join(str(row.get(column)) for column in columns) for row in kept]

    # row-identity. Without backend_key two rows of one build may become the same row (a ticket filed
    # under two keys, a table keyed by backend_key alone): then the whole key is used, and a re-keyed
    # row shows as one row gone and one added. A table with no usable key is matched by whole rows.
    keys = keys_by([column for column in full_key if column not in NOT_ROW_IDENTITY])
    if not full_key or len(set(keys)) != len(keys) or keys[:1] == [""]:
        keys = keys_by(full_key) if full_key else []
    if not full_key or len(set(keys)) != len(keys):
        keys = [canonical(row) for row in kept]
    # The run's ports and key hash leave the identity only now, with the kind of key decided on the stored values; two rows
    # that become one identity by it are numbered like any other pair, so neither is lost.
    keys = [run_place_text(key, context) for key in keys]
    rows, seen = {}, {}
    for key, row in zip(keys, kept):
        seen[key] = seen.get(key, 0) + 1
        if seen[key] > 1:
            key = "%s#%d" % (key, seen[key])
        row = volatile_columns(table, secret_settings(row))
        rows[key] = normalise({column: _cell(value) for column, value in row.items()}, context)
    return rows


def _compare_database(old, new, contexts, out):
    for session in sorted(set(old["database"]) | set(new["database"])):
        before, after = old["database"].get(session), new["database"].get(session)
        if not isinstance(before, dict) or not isinstance(after, dict):
            out.append({"where": ["database", session], "keyed": [False, False],
                        "from": "<recorded>" if isinstance(before, dict) else ABSENT,
                        "to": "<recorded>" if isinstance(after, dict) else ABSENT})
            continue
        head = ["database", session]
        for name in ("location", "user_version", "schema"):
            diff_values(before.get(name), after.get(name), head + [name], [False, False, False], out)
        old_tables, new_tables = before.get("tables") or {}, after.get("tables") or {}
        # A table only one build has is one schema difference above. Its rows have nothing to stand against,
        # so how many there were is said: a renamed table that lost its rows must not read as a rename.
        for table in sorted(set(old_tables) ^ set(new_tables)):
            only = old_tables.get(table) or new_tables.get(table)
            count = len(_rows(table, only, contexts[0 if table in old_tables else 1]))
            out.append({"where": head + ["row-count", table], "keyed": [False, False, False, False],
                        "from": count if table in old_tables else ABSENT, "to": count if table in new_tables else ABSENT})
        for table in sorted(set(old_tables) & set(new_tables)):
            old_rows, new_rows = _rows(table, old_tables[table], contexts[0]), _rows(table, new_tables[table], contexts[1])
            for key in sorted(set(old_rows) | set(new_rows)):
                path, flags = head + ["rows", table, _segment(key)], [False, False, False, False, True]
                if key not in old_rows:
                    out.append({"where": path, "keyed": flags, "from": ABSENT, "to": new_rows[key]})
                    continue
                if key not in new_rows:
                    out.append({"where": path, "keyed": flags, "from": old_rows[key], "to": ABSENT})
                    continue
                left, right = dict(old_rows[key]), dict(new_rows[key])
                for column in TEXT_WHEN_BOTH_COLUMNS.get(table, ()):
                    # Whether there is an error is always compared; its text only when both have one.
                    if column in left and column in right and (left[column] in (None, "")) != (right[column] in (None, "")):
                        left[column] = "<none>" if left[column] in (None, "") else "<an error>"
                        right[column] = "<none>" if right[column] in (None, "") else "<an error>"
                diff_values(left, right, path, flags, out)


AUDIT_LOG = "smatchet_backend_audit.jsonl"


def _by_writer(lines):
    """The audit log, one writer after the other. The user's actions and the tracker client write to it from two
    threads, so which of two lines came first says nothing; the order of one writer's own lines does."""
    if not isinstance(lines, list) or not all(isinstance(line, dict) for line in lines):
        return lines
    return sorted(lines, key=lambda line: str(line.get("source")))  # stable


def _files(record, context):
    files = normalise(secret_settings(record["files"]), context)
    for session, parts in files.items():
        if isinstance(parts, dict) and "names" in parts:
            files[session] = dict(parts, names=run_identity_names(parts["names"], FILE_NAME_PATTERNS))
        read = parts.get("json") if isinstance(parts, dict) else None
        if isinstance(read, dict):
            for name, rule in ((AUDIT_LOG, _by_writer), (CATALOG_FILE, _named_catalogs)):
                if name in read:
                    read[name] = rule(read[name])
    return files


def _compare_files(old, new, contexts, out):
    diff_values(_files(old, contexts[0]), _files(new, contexts[1]), ["files"], [False], out)


# --------------------------------------------------------------------------- images


def decode_png(path):
    """(width, height, RGBA bytes) of an 8-bit RGB or RGBA PNG that is not interlaced: what the builds write.
    Anything else is refused: an image that cannot be read exactly cannot be compared."""
    data = read_bounded(path, MAX_PNG_BYTES)
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise RecordError("%s is not a PNG" % path)
    position, header, packed = 8, None, []
    while position + 12 <= len(data):
        length, kind = struct.unpack(">I4s", data[position:position + 8])
        body = data[position + 8:position + 8 + length]
        if len(body) != length or position + 12 + length > len(data):
            raise RecordError("%s is cut short" % path)
        if zlib.crc32(kind + body) & 0xFFFFFFFF != struct.unpack(">I", data[position + 8 + length:position + 12 + length])[0]:
            raise RecordError("%s has a damaged %s chunk" % (path, kind.decode("ascii", "replace")))
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            packed.append(body)
        elif kind == b"IEND":
            break
        position += 12 + length
    if header is None:
        raise RecordError("%s has no header" % path)
    width, height, depth, colour, _, _, interlace = header
    if depth != 8 or colour not in (2, 6) or interlace != 0:
        raise RecordError("%s: only 8-bit RGB or RGBA, not interlaced, is compared (depth %d, colour type %d, "
                          "interlace %d)" % (path, depth, colour, interlace))
    if width < 1 or height < 1 or width * height > MAX_IMAGE_PIXELS:
        raise RecordError("%s: %dx%d is not a size that is compared" % (path, width, height))
    channels = 3 if colour == 2 else 4
    stride = width * channels
    unpacker = zlib.decompressobj()
    try:
        raw = unpacker.decompress(b"".join(packed), (stride + 1) * height + 1)
    except zlib.error as error:
        raise RecordError("%s: %s" % (path, error))
    if len(raw) != (stride + 1) * height:
        raise RecordError("%s: the pixel data is not %dx%d" % (path, width, height))
    rows, previous = [], bytes(stride)
    for y in range(height):
        start = y * (stride + 1)
        line = _unfilter(raw[start], raw[start + 1:start + 1 + stride], previous, channels, path)
        rows.append(line)
        previous = line
    pixels = b"".join(rows)
    if channels == 3:
        rgba = bytearray(width * height * 4)
        rgba[0::4], rgba[1::4], rgba[2::4] = pixels[0::3], pixels[1::3], pixels[2::3]
        rgba[3::4] = b"\xff" * (width * height)
        pixels = bytes(rgba)
    return width, height, pixels


def _unfilter(kind, line, previous, channels, path):
    if kind == 0:
        return bytes(line)
    if kind == 2:
        return bytes((value + above) & 0xFF for value, above in zip(line, previous))
    out = bytearray(line)
    if kind == 1:
        for index in range(channels, len(out)):
            out[index] = (out[index] + out[index - channels]) & 0xFF
    elif kind == 3:
        for index in range(len(out)):
            left = out[index - channels] if index >= channels else 0
            out[index] = (out[index] + ((left + previous[index]) >> 1)) & 0xFF
    elif kind == 4:
        for index in range(len(out)):
            left = out[index - channels] if index >= channels else 0
            above = previous[index]
            corner = previous[index - channels] if index >= channels else 0
            estimate = left + above - corner
            near_left, near_above, near_corner = abs(estimate - left), abs(estimate - above), abs(estimate - corner)
            if near_left <= near_above and near_left <= near_corner:
                predicted = left
            elif near_above <= near_corner:
                predicted = above
            else:
                predicted = corner
            out[index] = (out[index] + predicted) & 0xFF
    else:
        raise RecordError("%s uses PNG filter %d, which does not exist" % (path, kind))
    return bytes(out)


def encode_png(width, height, rgba):
    """An RGBA image as PNG bytes (for the picture of where two captures differ)."""
    stride = width * 4
    lines = b"".join(b"\x00" + rgba[y * stride:(y + 1) * stride] for y in range(height))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(lines, 6)) + chunk(b"IEND", b""))


def differing_pixels(left, right, tolerance):
    """The indices of the pixels where any channel of two equal-sized RGBA images differs by more than `tolerance`."""
    found = set()
    if left == right:
        return found
    block = 4096 * 4  # equal blocks are skipped as bytes; only a block that differs is walked
    for start in range(0, len(left), block):
        a, b = left[start:start + block], right[start:start + block]
        if a == b:
            continue
        for offset in range(len(a)):
            if abs(a[offset] - b[offset]) > tolerance:
                found.add((start + offset) >> 2)
    return found


def pixel_places(pixels, width):
    """Where the differing pixels are: one {"region", "count"} per group of touching cells, the largest first."""
    cells = {}
    for index in pixels:
        x, y = index % width, index // width
        cell = (x // IMAGE_PLACE_CELL, y // IMAGE_PLACE_CELL)
        box = cells.get(cell)
        cells[cell] = [x, y, x, y, 1] if box is None else [min(box[0], x), min(box[1], y), max(box[2], x), max(box[3], y), box[4] + 1]
    places = []
    while cells:
        start = next(iter(cells))
        waiting, left, top, right, bottom, count = [(start, cells.pop(start))], width, float("inf"), 0, 0, 0
        while waiting:
            (column, row), box = waiting.pop()
            left, top, right, bottom = min(left, box[0]), min(top, box[1]), max(right, box[2]), max(bottom, box[3])
            count += box[4]
            for near in [(column + dx, row + dy) for dx in (-1, 0, 1) for dy in (-1, 0, 1)]:
                if near in cells:
                    waiting.append((near, cells.pop(near)))
        places.append({"region": [left, top, right, bottom], "count": count})
    return sorted(places, key=lambda place: (-place["count"], place["region"][1], place["region"][0]))


def captures_agree(first_path, second_path):
    """Whether two captures of one build are the same picture, up to the noise two runs may show."""
    first, second = decode_png(first_path), decode_png(second_path)
    if first[:2] != second[:2]:
        return False
    return len(differing_pixels(first[2], second[2], IMAGE_TOLERANCE)) <= IMAGE_NOISE_CAP * first[0] * first[1]


def compare_scenario(old_paths, new_paths):
    """Compares one scenario, captured at least twice by each build. Returns (differences without `where`,
    picture or None, facts). A build whose own captures disagree beyond the cap makes the scenario unstable,
    which is an error and never a pass."""
    if len(old_paths) < 2 or len(new_paths) < 2:
        raise RecordError("a scenario needs two captures from each build to tell noise from a change")
    old = [decode_png(path) for path in old_paths]
    new = [decode_png(path) for path in new_paths]
    for side, name in ((old, "old"), (new, "new")):
        if len(set(image[:2] for image in side)) != 1:
            raise RecordError("the %s build drew the scenario in two sizes: %s"
                              % (name, sorted(set(image[:2] for image in side))))
    facts = {"old_size": list(old[0][:2]), "new_size": list(new[0][:2])}
    if old[0][:2] != new[0][:2]:
        return [{"what": "size", "from": facts["old_size"], "to": facts["new_size"]}], None, facts
    width, height = old[0][:2]
    own_noise = {}
    for side, name in ((old, "old"), (new, "new")):
        own = set()
        for image in side[1:]:
            own |= differing_pixels(side[0][2], image[2], IMAGE_TOLERANCE)
        facts["%s_noise_pixels" % name] = len(own)
        if len(own) > IMAGE_NOISE_CAP * width * height:
            xs, ys = [pixel % width for pixel in own], [pixel // width for pixel in own]
            raise RecordError("unstable: the %s build's own captures differ in %d of %d pixels (more than %.1f%%), inside "
                              "%s of a %dx%d picture; the scenario cannot be compared"
                              % (name, len(own), width * height, IMAGE_NOISE_CAP * 100,
                                 [min(xs), min(ys), max(xs), max(ys)], width, height))
        own_noise[name] = own
    # Only what flickers in the OLD build is left out. A pixel that flickers in the candidate alone is a
    # change in behaviour, whether or not the two first captures happen to agree there.
    noise = own_noise["old"]
    changed = (differing_pixels(old[0][2], new[0][2], IMAGE_TOLERANCE) | own_noise["new"]) - noise
    facts["masked_noise_pixels"] = len(noise)
    if not changed:
        return [], None, facts
    xs, ys = [index % width for index in changed], [index // width for index in changed]
    region = [min(xs), min(ys), max(xs), max(ys)]
    picture = bytearray(b"\xff" * (width * height * 4))
    for index in noise:
        picture[index * 4:index * 4 + 3] = b"\xb0\xb0\xb0"
    for index in changed:
        picture[index * 4:index * 4 + 3] = b"\xd0\x00\x00"
    found = {"what": "pixels", "region": region, "count": len(changed), "places": pixel_places(changed, width)}
    return [found], encode_png(width, height, bytes(picture)), facts


def _compare_images(old, new, out, notes, picture_dir):
    for scenario in sorted(set(old["images"]) | set(new["images"])):
        where, flags = ["images", scenario], [False, False]
        if scenario not in old["images"] or scenario not in new["images"]:
            out.append({"where": where, "keyed": flags, "from": "<drawn>" if scenario in old["images"] else ABSENT,
                        "to": "<drawn>" if scenario in new["images"] else ABSENT})
            continue
        paths = []
        for record in (old, new):
            names = record["images"][scenario]
            if not isinstance(names, list) or not all(isinstance(name, str) and os.path.basename(name) == name
                                                      for name in names):
                raise RecordError("images of %r must be a list of file names" % scenario)
            paths.append([os.path.join(record["_directory"], "images", name) for name in names])
        try:
            found, picture, facts = compare_scenario(paths[0], paths[1])
        except RecordError as error:
            # One scenario that cannot be compared fails the run and hides none of the others.
            notes["failures"].append("screenshot %s: %s" % (scenario, error))
            continue
        notes["images"][scenario] = facts
        for entry in found:
            if entry["what"] == "size":
                out.append({"where": where + ["size"], "keyed": flags + [False], "from": entry["from"], "to": entry["to"]})
            else:
                out.append({"where": where + ["pixels"], "keyed": flags + [False], "region": entry["region"],
                            "count": entry["count"], "places": entry["places"]})
        if picture is not None and picture_dir:
            os.makedirs(picture_dir, exist_ok=True)
            with open(os.path.join(picture_dir, "%s-difference.png" % re.sub(r"[^A-Za-z0-9._-]+", "-", scenario)), "wb") as handle:
                handle.write(picture)


def compare(old, new, picture_dir=None):
    """Every difference between two loaded records, in stream order, and the notes a report must carry."""
    contexts = (Context(old), Context(new))
    notes = {"not_compared_new_command": [], "shape_only_steps": [], "listing_steps": [], "timing_steps": [],
             "layout_steps": [], "candidate_answers": {}, "read_requests_counted_differently": 0, "images": {}, "failures": [],
             "branches": [contexts[0].branch, contexts[1].branch], "toolchains": [toolchain(old), toolchain(new)], "log_files": [log_files(old), log_files(new)]}
    out = []
    if same_build(*contexts):
        notes["failures"].append("both builds report the commit %s: the candidate is the old build, and comparing a "
                                 "build with itself proves nothing" % contexts[0].identity[0][0])
    notes["failures"].extend(layout_problems(old) + layout_problems(new))
    _compare_surface(old, new, out)
    _compare_answers(old, new, contexts, out, notes)
    _compare_requests(old, new, contexts, out, notes)
    _compare_database(old, new, contexts, out)
    _compare_files(old, new, contexts, out)
    _compare_images(old, new, out, notes, picture_dir)
    order = []
    for step in new["steps"]:
        if step.get("session") not in order:
            order.append(step.get("session"))
    return once_per_run(out, order), notes


def _persists(where):
    """Whether a difference at `where` is in state that carries over from session to session: the database,
    the files, and the set of read requests a build sends at every start."""
    return where[0] in ("database", "files") or (where[0] == "requests" and len(where) > 2 and where[2] in ("reads", "read-counts"))


def once_per_run(differences, session_order):
    """One changed setting is in the files after every session. It is ONE difference: listed at the first
    session that shows it, with the others named in `also_in`. Only an identical difference (the same place
    below the session, the same two values) is folded; nothing is dropped."""
    rank = {name: index for index, name in enumerate(session_order)}
    groups, result = {}, []
    for difference in differences:
        where = difference["where"]
        if len(where) < 2 or not _persists(where) or "region" in difference:
            result.append(difference)
            continue
        key = canonical([where[0], where[2:], difference["from"], difference["to"]])
        if key not in groups:
            groups[key] = []
            result.append(groups[key])
        groups[key].append(difference)
    folded = []
    for item in result:
        if isinstance(item, list):
            item.sort(key=lambda difference: (rank.get(difference["where"][1], len(rank)), str(difference["where"][1])))
            first = dict(item[0])
            if len(item) > 1:
                first["also_in"] = [difference["where"][1] for difference in item[1:]]
            item = first
        folded.append(item)
    return folded


# --------------------------------------------------------------------------- approved changes

ENTRY_KEYS = frozenset(("where", "from", "to", "kind", "why", "ref"))
COUNT_KEY = "count"  # required with `*`, refused without: how many differences the entry approves, exactly
IMAGE_ENTRY_KEYS = frozenset(("where", "region", "pixels", "kind", "why", "ref"))
# Only for an image entry whose OLD build draws the scenario in more than one way from run to run (the report's
# notes say so): the other measured differences the same change shows, each a region and a pixel count.
OTHER_DRAWS_KEY = "other_draws"
# On one of those: nobody has opened the pictures of that draw, only its numbers are known. The report says so
# whenever it is the measurement that matched.
NOT_SEEN_KEY = "not_seen"
ALSO_KEY = "also_in"  # the later sessions that show the same difference; required when there are any
# An image entry says how many pixels differ. Two runs of one pair of builds differ by a few antialiased
# pixels, so the number found may be off by a quarter, or by this many when that is more.
IMAGE_PIXELS_SLACK = 8
IMAGE_PIXELS_SLACK_MAX = 200  # and never by more than this, however large the approved change
# intended: the candidate changes something on purpose. regression: a known defect of a candidate that is
# already published. old-build-defect: the OLD build does not behave the same from run to run; accepted in
# a release run, only with `sometimes`, and only in the answers. In a run where it matches nothing the
# candidate must hold the entry's `to` there (the old build behaved), so "both builds have the defect" does
# not pass as "neither has". Between two published releases the candidate may have the same defect: then
# the file holds the reverse entry as a `regression` with `sometimes`, and the candidate may hold either value.
KINDS = ("intended", "regression", "old-build-defect")
OLD_DEFECT = "old-build-defect"
# Why the difference shows in some runs only. It lifts one check, "an entry that matches nothing fails",
# and nothing else: the entry still names one place and one from/to. Never on an intended change.
SOMETIMES_KEY = "sometimes"
REFERENCE = re.compile(r"^#[1-9]\d*$")
RELEASE_TAG = re.compile(r"^v\d+\.\d+\.\d+$")
MIN_WHY = 10


def load_approved(path):
    """The approved-changes file, checked whole before any entry is used. Returns (baseline tag, entries)."""
    document = read_json_file(path, MAX_APPROVED_BYTES)
    if not isinstance(document, dict) or set(document) != {"baseline", "entries"}:
        raise RecordError("%s must be an object with exactly `baseline` and `entries`" % path)
    if not isinstance(document["baseline"], str) or not RELEASE_TAG.match(document["baseline"]):
        raise RecordError("%s: `baseline` must be a release tag such as v1.2.3" % path)
    if not isinstance(document["entries"], list):
        raise RecordError("%s: `entries` must be a list" % path)
    seen = set()
    for number, entry in enumerate(document["entries"], 1):
        label = "%s: entry %d" % (path, number)
        if not isinstance(entry, dict):
            raise RecordError("%s is not an object" % label)
        where = entry.get("where")
        if (not isinstance(where, list) or len(where) < 2 or not all(isinstance(part, str) and part for part in where)
                or where[0] not in STREAMS):
            raise RecordError("%s: `where` must be a list of text that starts with a stream (%s)" % (label, ", ".join(STREAMS)))
        image = where[0] == "images" and where[-1] == "pixels"
        wanted_keys = set(IMAGE_ENTRY_KEYS if image else ENTRY_KEYS) | ({COUNT_KEY} if "*" in where else set())
        if set(entry) - ({ALSO_KEY} if not image else {OTHER_DRAWS_KEY}) - {SOMETIMES_KEY} != wanted_keys:
            raise RecordError("%s must have exactly the keys %s%s" % (label, ", ".join(sorted(wanted_keys)),
                                                                     "" if image else " (and `also_in` when the difference has it)"))
        also = entry.get(ALSO_KEY)
        if ALSO_KEY in entry and (not isinstance(also, list) or not also or len(set(also)) != len(also)
                                  or not all(isinstance(name, str) and name for name in also)):
            raise RecordError("%s: `also_in` must list the later sessions that show the same difference" % label)
        if "*" in where and (not isinstance(entry[COUNT_KEY], int) or isinstance(entry[COUNT_KEY], bool)
                             or entry[COUNT_KEY] < 1):
            raise RecordError("%s: an entry with `*` must say with `count` how many differences it approves" % label)
        if where[0] == "*" or "*" in where[:2]:
            raise RecordError("%s: `*` cannot stand for a stream or the segment after it" % label)
        if image:
            others = entry.get(OTHER_DRAWS_KEY, [])
            if OTHER_DRAWS_KEY in entry and (not isinstance(others, list) or not others or len(others) > 4
                                             or not all(isinstance(other, dict)
                                                        and set(other) - {NOT_SEEN_KEY} == {"region", "pixels"}
                                                        and other.get(NOT_SEEN_KEY, True) is True for other in others)):
                raise RecordError("%s: `%s` must list up to four {region, pixels} objects (with `%s`: true on one "
                                  "whose pictures nobody has opened)" % (label, OTHER_DRAWS_KEY, NOT_SEEN_KEY))
            for drawn in [entry] + list(others):
                region = drawn["region"]
                if (not isinstance(region, list) or len(region) != 4
                        or not all(isinstance(edge, int) and not isinstance(edge, bool) and edge >= 0 for edge in region)
                        or region[0] > region[2] or region[1] > region[3]):
                    raise RecordError("%s: `region` must be [left, top, right, bottom] in pixels" % label)
                if not isinstance(drawn["pixels"], int) or isinstance(drawn["pixels"], bool) or drawn["pixels"] < 1:
                    raise RecordError("%s: `pixels` must say how many pixels differ" % label)
            if "*" in where:
                raise RecordError("%s: an image entry names one scenario; `*` is not accepted" % label)
        elif same(entry["from"], entry["to"]):
            raise RecordError("%s: `from` and `to` are equal, so it names no change" % label)
        if entry["kind"] not in KINDS:
            raise RecordError("%s: `kind` must be one of %s" % (label, ", ".join(KINDS)))
        if SOMETIMES_KEY in entry:
            if entry["kind"] == "intended":
                raise RecordError("%s: `%s` is for a known defect that shows from run to run, never for an intended "
                                  "change" % (label, SOMETIMES_KEY))
            if not isinstance(entry[SOMETIMES_KEY], str) or len(entry[SOMETIMES_KEY].strip()) < MIN_WHY:
                raise RecordError("%s: `%s` must say why the difference shows in some runs only (at least %d "
                                  "characters)" % (label, SOMETIMES_KEY, MIN_WHY))
            if "*" in where:
                raise RecordError("%s: `%s` names one difference; `*` is not accepted with it" % (label, SOMETIMES_KEY))
        elif entry["kind"] == OLD_DEFECT:
            raise RecordError("%s: kind %s needs `%s`: a defect of the old build that shows in every run is "
                              "an intended fix" % (label, OLD_DEFECT, SOMETIMES_KEY))
        if entry["kind"] == OLD_DEFECT and where[0] != "answers":
            raise RecordError("%s: kind %s is checked against the candidate's answer, so it is accepted in the "
                              "answers only" % (label, OLD_DEFECT))
        if not isinstance(entry["why"], str) or len(entry["why"].strip()) < MIN_WHY:
            raise RecordError("%s: `why` must say what changed and why (at least %d characters)" % (label, MIN_WHY))
        if not isinstance(entry["ref"], str) or not REFERENCE.match(entry["ref"]):
            raise RecordError("%s: `ref` must be the pull request or issue, as #123" % label)
        identity = canonical([where, entry.get("from"), entry.get("to"), entry.get("region"), entry.get(ALSO_KEY)])
        if identity in seen:
            raise RecordError("%s repeats an earlier entry" % label)
        seen.add(identity)
    return document["baseline"], document["entries"]


def _matches(entry, difference):
    where, path, keyed = entry["where"], difference["where"], difference["keyed"]
    if len(where) != len(path):
        return False
    for wanted, segment, is_key in zip(where, path, keyed):
        # `*` stands for one row key or list position, never for a segment that names a stream, a
        # session, a file, a table, a column or a member.
        if wanted == "*":
            if not is_key:
                return False
        elif wanted != segment:
            return False
    if "region" in difference:
        if "region" not in entry:
            return False
        return any(_drawn_matches(drawn, difference) for drawn in [entry] + list(entry.get(OTHER_DRAWS_KEY, [])))
    # The sessions a folded difference spans are part of what is approved: one that spreads to another
    # session is another difference.
    return ("region" not in entry and same(entry["from"], difference["from"]) and same(entry["to"], difference["to"])
            and list(entry.get(ALSO_KEY) or []) == list(difference.get(ALSO_KEY) or []))


def _unseen_draw(entry, difference):
    """Whether the measurement of an image entry that this difference matched is one marked `not_seen`."""
    if "region" not in difference or _drawn_matches(entry, difference):
        return False
    hits = [drawn for drawn in entry.get(OTHER_DRAWS_KEY, []) if _drawn_matches(drawn, difference)]
    return bool(hits) and all(drawn.get(NOT_SEEN_KEY) for drawn in hits)


def matched_draw(entry, differences):
    """For an image entry that lists other draws: which measurement this run's difference is, as text, or None
    when the run shows no difference of the entry's. A reader of the report sees whether the old build drew
    the scenario the usual way or the other one."""
    if OTHER_DRAWS_KEY not in entry:
        return None
    for difference in differences:
        if "region" in difference and list(difference["where"]) == list(entry["where"]):
            # A draw someone has looked at is named before one nobody has, as `_unseen_draw` decides it.
            numbered = list(enumerate([entry] + list(entry[OTHER_DRAWS_KEY])))
            for index, drawn in sorted(numbered, key=lambda pair: bool(pair[0] and pair[1].get(NOT_SEEN_KEY))):
                if _drawn_matches(drawn, difference):
                    return "%s, %d pixels in %s%s" % ("the entry's own measurement" if index == 0 else "other draw %d" % index,
                                                      drawn["pixels"], drawn["region"],
                                                      " (not seen by anyone)" if index and drawn.get(NOT_SEEN_KEY) else "")
    return None


def _drawn_matches(drawn, difference):
    left, top, right, bottom = drawn["region"]
    box = difference["region"]
    # Every differing pixel inside the region, the region no wider than the change it names, and about
    # as many pixels as the entry says: a box alone would approve anything drawn inside it.
    slack = max(IMAGE_PIXELS_SLACK, min(drawn["pixels"] // 4, IMAGE_PIXELS_SLACK_MAX))
    return (abs(difference["count"] - drawn["pixels"]) <= slack and left <= box[0] and top <= box[1]
            and box[2] <= right and box[3] <= bottom
            and box[0] - left <= IMAGE_REGION_MARGIN and box[1] - top <= IMAGE_REGION_MARGIN
            and right - box[2] <= IMAGE_REGION_MARGIN and bottom - box[3] <= IMAGE_REGION_MARGIN)


NO_PLACE = object()  # value_at: the path leaves what the answer holds before its last segment


def value_at(root, path):
    """The value at `path` below `root`, by the names `diff_values` gives its differences. ABSENT when only the
    last segment is missing (a member one build has and the other does not is named that way); NO_PLACE when
    the path names nothing: no such step, or a parent that is not there.
    A list is read by its keys and by position (the two builds' lists decide which one a difference uses, and
    only the candidate's is known here; a key wins), and `<order>` gives its keys."""
    value = root
    for position, segment in enumerate(path):
        if isinstance(value, dict):
            members = {_segment(key): member for key, member in value.items()}
        elif isinstance(value, list):
            keys = _list_keys(value)
            members = dict(zip([str(index) for index in range(len(value))], value))
            if keys is not None:
                members.update(zip([_segment(key) for key in keys], value))
                members.setdefault(ORDER, list(keys))
        else:
            return NO_PLACE
        if segment not in members:
            return ABSENT if position == len(path) - 1 else NO_PLACE
        value = members[segment]
    return value


def unmatched_old_defect(entry, entries, candidate_answers, candidate_is_published):
    """For an `old-build-defect` entry that matched nothing: (what the run showed, None) or (None, problem).
    No difference at its place means the two builds answered alike: both well, or both with the defect."""
    found = value_at(candidate_answers or {}, entry["where"][1:])
    if found is NO_PLACE:
        return None, "it names no place in the candidate's answers (no such step, or nothing above its last name)"
    if entry["where"][-1] == ORDER and isinstance(found, list) and isinstance(entry["to"], list):
        found = [key for key in found if key in entry["to"]]  # the order of the elements both builds hold
    if same(found, entry["to"]):
        return "the candidate holds the entry's new value", None
    reverse = any(other["kind"] == "regression" and SOMETIMES_KEY in other and other["where"] == entry["where"]
                  and same(other.get("from"), entry["to"]) and same(other.get("to"), entry["from"]) for other in entries)
    if candidate_is_published and reverse and same(found, entry["from"]):
        return "the candidate shows the defect the reverse entry records", None
    return None, ("the candidate answers %s there and the entry says %s: both builds have the defect, or the entry "
                  "is stale" % (short(found, 80), short(entry["to"], 80)))


def apply_approved(differences, baseline, entries, old_tag, candidate_is_published, candidate_answers=None, cases=None):
    """Sorts the differences into approved and not. Returns (unapproved differences, problems, per-entry counts).
    The run passes only when both of the first two are empty. `cases`, when given, receives for each
    `old-build-defect` entry that matched nothing what the run showed (by entry index)."""
    problems = []
    if baseline != old_tag:
        problems.append("the approved-changes file is for a candidate compared with %s, but the old build is %s"
                        % (baseline, old_tag))
    counts = [0] * len(entries)
    unapproved = []
    for difference in differences:
        hits = [index for index, entry in enumerate(entries) if _matches(entry, difference)]
        if len(hits) > 1:
            problems.append("entries %s all approve %s: one difference, one entry"
                            % (", ".join(str(index + 1) for index in hits), " / ".join(difference["where"])))
        if not hits:
            unapproved.append(difference)
        for index in hits:
            counts[index] += 1
            if not candidate_is_published and _unseen_draw(entries[index], difference):
                problems.append("entry %d (%s) approves a draw nobody has looked at (%s): a candidate about to be "
                                "published needs its pictures opened first"
                                % (index + 1, " / ".join(entries[index]["where"]), entries[index]["ref"]))
    for index, entry in enumerate(entries):
        if counts[index] == 0 and entry["kind"] == OLD_DEFECT:
            case, problem = unmatched_old_defect(entry, entries, candidate_answers, candidate_is_published)
            if problem:
                problems.append("entry %d (%s, %s) matches no difference, and %s"
                                % (index + 1, " / ".join(entry["where"]), entry["ref"], problem))
            elif cases is not None:
                cases[index] = case
        elif counts[index] == 0 and (SOMETIMES_KEY in entry or _stands_in(entry, entries, counts)):
            pass  # printed in every report as "matched nothing", or its place was taken (below)
        elif counts[index] == 0:
            problems.append("entry %d (%s, %s) matches no difference: remove it"
                            % (index + 1, " / ".join(entry["where"]), entry["ref"]))
        elif COUNT_KEY in entry and counts[index] != entry[COUNT_KEY]:
            problems.append("entry %d (%s, %s) approves %d difference(s) and matched %d: it names more or less "
                            "than it says" % (index + 1, " / ".join(entry["where"]), entry["ref"], entry[COUNT_KEY],
                                              counts[index]))
        if entry["kind"] == "regression" and not candidate_is_published:
            problems.append("entry %d (%s) approves a regression (%s): a candidate about to be published cannot ship one"
                            % (index + 1, " / ".join(entry["where"]), entry["ref"]))
    return unapproved, problems, counts


def _stands_in(entry, entries, counts):
    """Whether a `sometimes` entry matched in this run at the same place and with the same `to` as `entry`, or
    at a place above it with a `to` that holds the entry's value there.
    A change made on purpose at a place where the old build answers in two ways shows as one of two
    differences (5 -> 8 in the runs where the old build misbehaves, 7 -> 8 in the others): the intended
    entry is not stale in the runs that show the other one."""
    def holds(other):
        # The same place, or a place inside what the old build sometimes loses whole: then the other entry's
        # `to` is the whole element, and it must hold the intended value at the rest of the path.
        rest = entry["where"][len(other["where"]):]
        if (other["where"] != entry["where"][:len(other["where"])] or "to" not in entry or "to" not in other
                or "*" in rest):  # a `*` entry names several differences: it is checked by its count, in every run
            return False
        value = other["to"]
        for position, segment in enumerate(rest):
            if not isinstance(value, dict):
                return False  # a list inside is not walked: such an entry is stale in that run (declared)
            members = {_segment(key): member for key, member in value.items()}
            if segment not in members:
                # A member the candidate no longer has: right only for an entry that says so, at its own place.
                return position == len(rest) - 1 and same(entry["to"], ABSENT)
            value = members[segment]
        return same(value, entry["to"])

    return any(SOMETIMES_KEY in other and count > 0 and other is not entry and holds(other)
               for other, count in zip(entries, counts))


def proposed_entry(difference):
    """An entry a reviewer can paste for a difference, without the three things only a person knows."""
    entry = {"where": list(difference["where"])}
    if "region" in difference:
        entry["region"], entry["pixels"] = list(difference["region"]), difference["count"]
    else:
        entry["from"], entry["to"] = difference["from"], difference["to"]
        if difference.get(ALSO_KEY):
            entry[ALSO_KEY] = list(difference[ALSO_KEY])
    entry.update({"kind": "", "why": "", "ref": ""})
    return entry


def short(value, limit=200):
    text = value if isinstance(value, str) else canonical(value)
    return text if len(text) <= limit else text[:limit - 3] + "..."


def _describe_places(places):
    text = "; ".join("%d in %s" % (place["count"], place["region"]) for place in places[:IMAGE_PLACES_SHOWN])
    rest = places[IMAGE_PLACES_SHOWN:]
    return text + ("; %d in %d more places" % (sum(place["count"] for place in rest), len(rest)) if rest else "")


def _outside_approved(difference, entries):
    """The places of an image difference that reach outside every region the entries for that image name."""
    regions = [drawn["region"] for entry in entries if "region" in entry and list(entry["where"]) == list(difference["where"])
               for drawn in [entry] + list(entry.get(OTHER_DRAWS_KEY, []))]
    if not regions:
        return []
    return [place for place in difference["places"]
            if not any(region[0] <= place["region"][0] and region[1] <= place["region"][1]
                       and place["region"][2] <= region[2] and place["region"][3] <= region[3] for region in regions)]


def describe(difference, entries=()):
    where = " / ".join(difference["where"])
    if "region" in difference:
        text = "%s: %d pixel(s) differ, inside %s: %s" % (where, difference["count"], difference["region"],
                                                         _describe_places(difference["places"]))
        outside = _outside_approved(difference, entries)
        return text + ("; outside the approved region: %s" % _describe_places(outside) if outside else "")
    also = " (and after: %s)" % ", ".join(difference["also_in"]) if difference.get("also_in") else ""
    before, after = difference["from"], difference["to"]
    if isinstance(before, str) and isinstance(after, str) and ("\n" in before or "\n" in after):
        # Two long texts: the lines only one of them has say more than the first 200 characters of each.
        old_lines, new_lines = before.splitlines(), after.splitlines()
        in_old, in_new = set(old_lines), set(new_lines)
        gone = [line for line in old_lines if line not in in_new]
        come = [line for line in new_lines if line not in in_old]
        if gone or come:
            return "%s: lines only before %s -> lines only after %s%s" % (where, short(gone, 400), short(come, 400), also)
    return "%s: %s -> %s%s" % (where, short(before), short(after), also)
