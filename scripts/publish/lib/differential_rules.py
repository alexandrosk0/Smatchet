"""Rules that complete the proposed entries of a draft differential run (differential-run.py annotate).

One pull request can cause hundreds of differences, so the reason is written once, as a rule, and the entries are made
from it. A rule is a pattern over the line the report prints for a difference; the first rule that matches decides, so
the order of the file matters. A pattern also fits the next change that looks like the one it was written for, and no
pattern can tell the two apart. So a rule only supplies the words: every entry that is not in the previous list
already is listed with its rule, and the list is written only for somebody who names the checksum of that listing. What
no rule matches, and what a `hold` rule matches, never gets an entry."""

import collections
import hashlib
import json
import os
import re

import differential

HOLD = "hold"  # a change that is known and not accepted: it must not fall through to a wider rule
RULE_KEYS = frozenset(("name", "kind", "ref", "why", "match"))
PROPOSED_KEYS = frozenset(("where", "kind", "ref", "why"))
SHOWN = 160  # characters of a value that are shown from just before the place where the two sides part
MAX_RULES_BYTES = 1024 * 1024
OFF = (False, 0, None, "", [], {})

Rule = collections.namedtuple("Rule", "name kind ref why match sometimes")
# kept: entries of the previous list that stay. new: (rule, completed entry, mark, line). open: (why it gets no entry,
# line). gone: entries of the previous list that do not stay. checksum: of all that is listed.
Result = collections.namedtuple("Result", "kept new open gone checksum")


def _rule(item, label):
    """One checked rule. A file that is wrong anywhere is refused whole."""
    if not isinstance(item, dict) or set(item) - {differential.SOMETIMES_KEY} != RULE_KEYS:
        raise differential.RecordError("%s must have exactly the keys %s (and `sometimes`)"
                                       % (label, ", ".join(sorted(RULE_KEYS))))
    if not isinstance(item["name"], str) or not item["name"]:
        raise differential.RecordError("%s: `name` must be text" % label)
    if item["kind"] not in differential.KINDS + (HOLD,):
        raise differential.RecordError("%s: `kind` must be one of %s" % (label, ", ".join(differential.KINDS + (HOLD,))))
    if not isinstance(item["ref"], str) or not differential.REFERENCE.match(item["ref"]):
        raise differential.RecordError("%s: `ref` must be the pull request or issue, as #123" % label)
    if not isinstance(item["why"], str) or len(item["why"].strip()) < differential.MIN_WHY:
        raise differential.RecordError("%s: `why` must say what changed (at least %d characters)" % (label, differential.MIN_WHY))
    sometimes = item.get(differential.SOMETIMES_KEY)
    if (sometimes is not None) != (item["kind"] == differential.OLD_DEFECT):
        raise differential.RecordError("%s: `sometimes` belongs to the kind %s, and only to it" % (label, differential.OLD_DEFECT))
    if not isinstance(item["match"], str) or not item["match"]:
        raise differential.RecordError("%s: `match` must be a regular expression" % label)
    try:
        match = re.compile(item["match"])
    except re.error as error:
        raise differential.RecordError("%s: `match` is not a regular expression: %s" % (label, error))
    return Rule(item["name"], item["kind"], item["ref"], item["why"], match, sometimes)


def load_rules(path):
    """(baseline tag, rules in the order of the file)."""
    document = differential.read_json_file(path, MAX_RULES_BYTES)
    if not isinstance(document, dict) or set(document) != {"baseline", "rules"} or not isinstance(document["rules"], list):
        raise differential.RecordError("%s must be an object with exactly `baseline` and a list `rules`" % path)
    if not isinstance(document["baseline"], str) or not differential.RELEASE_TAG.match(document["baseline"]):
        raise differential.RecordError("%s: `baseline` must be a release tag such as v1.2.3" % path)
    rules, names = [], set()
    for number, item in enumerate(document["rules"], 1):
        rule = _rule(item, "%s: rule %d" % (path, number))
        if rule.name in names:
            raise differential.RecordError("%s: rule %d repeats the name %s" % (path, number, rule.name))
        names.add(rule.name)
        rules.append(rule)
    return document["baseline"], rules


def _checked(proposed):
    """The proposed entries, each with the shape a draft run gives them."""
    if not isinstance(proposed, list):
        raise differential.RecordError("the proposed entries must be a list")
    for number, entry in enumerate(proposed, 1):
        where = entry.get("where") if isinstance(entry, dict) else None
        if not isinstance(where, list) or len(where) < 2 or not all(isinstance(part, str) for part in where):
            raise differential.RecordError("proposed entry %d: `where` must be a list of text" % number)
        image = where[0] == "images" and where[-1] == "pixels"
        wanted = ("region", "pixels") if image else ("from", "to")
        also = entry.get(differential.ALSO_KEY, [])
        extra = set(entry) - PROPOSED_KEYS - set(wanted) - (set() if image else {differential.ALSO_KEY})
        if extra or any(key not in entry for key in wanted) or not isinstance(also, list) or not all(isinstance(name, str) for name in also):
            raise differential.RecordError("proposed entry %d (%s) is not one a draft run writes" % (number, " / ".join(where)))
    return proposed


def line_of(entry):
    """The text the rules match: the report's line, in which a long value is cut."""
    if "region" in entry:
        return "%s: %s pixel(s) differ, inside %s" % (" / ".join(entry["where"]), entry["pixels"], entry["region"])
    return differential.describe(entry)


def _piece(text, start):
    left = len(text) - start - SHOWN
    return json.dumps(text[start:start + SHOWN], ensure_ascii=False) + (" and %d more character(s)" % left if left > 0 else "")


def parting(entry):
    """Where the two values part, for a line that does not show it: one that is cut, the lines of a longer text, of
    which the report shows only those the other side lacks, or values that differ in type alone. Empty when the line
    says all there is to compare."""
    if "region" in entry or differential.ABSENT in (entry["from"], entry["to"]):
        return ""
    before, after = entry["from"], entry["to"]
    sides = [value if isinstance(value, str) else differential.canonical(value) for value in (before, after)]
    if sides[0] == sides[1]:
        return "another type: %s -> %s" % (type(before).__name__, type(after).__name__)
    if all(differential.short(side) == side and "\n" not in side for side in sides):
        return ""
    start = max(len(os.path.commonprefix(sides)) - SHOWN // 4, 0)
    return "from character %d: %s -> %s" % (start, _piece(sides[0], start), _piece(sides[1], start))


def _holds(rule, entry, line):
    """A hold rule also looks at the whole values: what it waits for must not slip past it behind the cut."""
    return rule.match.search(line) or (rule.kind == HOLD and "region" not in entry and rule.match.search(
        "%s: %s -> %s" % (" / ".join(entry["where"]), differential.canonical(entry["from"]), differential.canonical(entry["to"]))))


def _mark(entry, known):
    """What a reader must not miss in a long listing. It decides nothing."""
    if "region" in entry:
        return "CHANGED" if known else ""
    marks = ["CHANGED"] if known else []
    before, after = entry["from"], entry["to"]
    if after == differential.ABSENT or (after in OFF and before != differential.ABSENT and before not in OFF):
        marks.append("GONE")
    elif entry["where"][0] == "files" and differential.CONFIG_FILE in entry["where"] and after not in OFF:
        marks.append("SETTING")
    return " ".join(marks)


def _identity(entry):
    return differential.canonical([entry["where"], entry.get("from"), entry.get("to"), entry.get("region"),
                                   entry.get("pixels"), entry.get(differential.ALSO_KEY)])


def annotate(proposed, rules, previous=()):
    """Splits the proposed entries into what the previous list holds already, what a rule completes, and the rest. A
    draft run proposes only what the list does not approve yet, so the rest of the previous list stays; an entry of it
    that matches nothing any more is named by the run itself."""
    proposed = _checked(proposed)
    approved = {_identity(entry) for entry in previous}
    places = {differential.canonical(entry["where"]) for entry in previous}
    new, still_open, again, held = [], [], set(), set()
    for entry in proposed:
        line = line_of(entry)
        rule = next((rule for rule in rules if _holds(rule, entry, line)), None)
        if rule is not None and rule.kind == HOLD:
            still_open.append(("HELD (%s, %s: %s)" % (rule.name, rule.ref, rule.why), line))
            held.add(_identity(entry))
        elif _identity(entry) in approved:
            again.add(_identity(entry))
        elif rule is None:
            still_open.append(("NO RULE", line))
        else:
            completed = dict(entry, kind=rule.kind, ref=rule.ref, why=rule.why)
            if rule.sometimes is not None:
                completed[differential.SOMETIMES_KEY] = rule.sometimes
            new.append((rule, completed, _mark(entry, differential.canonical(entry["where"]) in places), line))
    shown = {differential.canonical(entry["where"]) for entry in proposed if _identity(entry) not in again}
    kept, gone = [], []
    for entry in previous:
        # Several `sometimes` entries can stand for one place, so another value there says nothing about them.
        stays = (_identity(entry) not in held if differential.SOMETIMES_KEY in entry
                 else differential.canonical(entry["where"]) not in shown)
        (kept if stays else gone).append(entry)
    listing = [[[entry, mark] for _, entry, mark, _ in new], gone, still_open]
    checksum = hashlib.sha256(differential.canonical(listing).encode("utf-8", "surrogatepass")).hexdigest()
    return Result(kept, new, still_open, gone, checksum[:16])


def write_approved(path, baseline, entries, commit):
    """Writes an approved-changes file, and only when the gate would load it. Without `commit` that is only checked, so
    that nobody reads a listing whose list would then be refused."""
    document = {"baseline": baseline, "entries": entries}
    text = json.dumps(document, ensure_ascii=False, indent=2, sort_keys=True)
    try:
        data = text.encode("utf-8")
    except UnicodeEncodeError:  # half a surrogate pair in a build's answer: only an escape can hold it
        data = json.dumps(document, indent=2, sort_keys=True).encode("ascii")
    partial = path + ".tmp"
    try:
        with open(partial, "wb") as stream:
            stream.write(data + b"\n")
        differential.load_approved(partial)
        if commit:
            os.replace(partial, path)
    finally:
        if os.path.exists(partial):
            os.remove(partial)
