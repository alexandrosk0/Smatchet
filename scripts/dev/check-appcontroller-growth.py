#!/usr/bin/env python3
"""Fails when AppController gains state or public surface (rule `app-controller-growth`).

It counts three things in AppController and its Impl together: data members, synchronisation
members (std mutexes, condition variables, atomics, once flags) and public methods. None of the
three counts may be higher than at the merge base with <ref>. There is no stored number: the merge
base is the cap, so each merged reduction lowers it. Lines are not counted, and moving a member
between the two classes changes nothing. New state belongs in a service of its own
(docs/plans/appcontroller-service-extraction.md has the pattern).

  check-appcontroller-growth.py --base <ref>   the working tree against the merge base with <ref>
  check-appcontroller-growth.py --list         what is counted in the working tree

Counted: static members and constants, and each overload. A mutex inside a nested type counts as a
synchronisation member; the other fields of a nested type do not count as data members. Deleted
functions, friends, aliases and nested types are not counted. `#else` code is, `#if 0` code is not.

To escape, put this in a comment directly above the declaration, or at the end of its last line:
  // SMATCHET_DEVIATION(rule=app-controller-growth; reason=...; owner=...; revisit=...)
It covers that one declaration, and only one the merge base does not have.

Code this reader does not understand is an error, never a pass.

Exit: 0 no growth, 1 growth, 2 the check could not run.
"""

import argparse
import re
import subprocess
import sys
from collections import Counter, namedtuple
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RULE = "app-controller-growth"
# (file, qualified class name)
CLASSES = (
    ("Source/Core/include/AppController.h", "AppController"),
    ("Source/Core/src/AppControllerImpl.h", "AppController::Impl"),
)
DATA, SYNC, METHOD = "data member", "synchronisation member", "public method"
KINDS = (DATA, SYNC, METHOD)

SYNC_TYPE = re.compile(
    r"(?:recursive_|timed_|recursive_timed_|shared_|shared_timed_)?mutex|condition_variable(?:_any)?"
    r"|atomic(?:_\w+)?|once_flag")
IDENTIFIER = re.compile(r"[A-Za-z_]\w*")
# An attribute macro with arguments, such as GUARDED_BY(mutex_): never a function name here.
ATTRIBUTE_MACRO = re.compile(r"[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+_?")
ATTRIBUTE_WORDS = {"alignas", "decltype", "__attribute__", "__declspec"}
OPEN = {"(": ")", "{": "}", "[": "]"}
LEXEME = re.compile(
    r"""(?P<raw>(?:u8|[uUL])?R"(?P<delim>[^()\\\s]{0,16})\(.*?\)(?P=delim)")
      | (?P<comment>//[^\n]*|/\*.*?\*/)
      | (?P<string>(?:u8|[uUL])?"(?:[^"\\\n]|\\.)*")
      | (?P<number>\.?\d(?:'?[\w.])*)
      | (?P<char>(?:u8|[uUL])?'(?:[^'\\\n]|\\.)*')
      | (?P<word>[A-Za-z_]\w*)
      | (?P<punct>::|->|\.\.\.|<<|[^\s\w"'])
      | (?P<space>\s+)""", re.VERBOSE | re.DOTALL)

Member = namedtuple("Member", "kind name key where exempt")


class CannotRun(Exception):
    pass


class Token:
    __slots__ = ("text", "line", "marked")

    def __init__(self, text, line, marked=False):
        self.text = text
        self.line = line
        self.marked = marked


def has_marker(comment):
    for match in re.finditer(r"SMATCHET_DEVIATION\(([^)]*)", comment):
        rule = re.search(r"\brule=([\w,-]+)", match.group(1))
        if rule and RULE in rule.group(1).split(","):
            return True
    return False


def tokenize(text, where):
    """The tokens of `text` without comments. Each preprocessor line is one token that starts with #."""
    # A continued line keeps its line break as a blank, so that later line numbers stay right.
    text = text.replace("\r\n", "\n").replace("\\\n", "\x00")
    tokens = []
    position, line, pending = 0, 1, False
    while position < len(text):
        line_start = text.rfind("\n", 0, position) + 1
        if text[position] == "#" and not text[line_start:position].strip("\x00 \t"):
            end = text.find("\n", position)
            end = len(text) if end < 0 else end
            directive = text[position:end]
            # A block comment that opens on a directive line can run past its end.
            opened = directive.find("/*")
            if opened >= 0 and "//" not in directive[:opened] and "*/" not in directive[opened:]:
                end = position + opened
                directive = text[position:end]
            tokens.append(Token(re.sub(r"//.*|/\*.*?\*/|\x00", " ", directive), line))
            line += directive.count("\x00")
            position = end
            continue
        if text[position] == "\x00":
            line += 1
            position += 1
            continue
        match = LEXEME.match(text, position)
        if match is None:
            raise CannotRun(f"{where}:{line}: cannot read {text[position:position + 20]!r}")
        value = match.group()
        if match.lastgroup == "comment" or match.group("comment"):
            if has_marker(value):
                if tokens and tokens[-1].line == line:
                    tokens[-1].marked = True
                else:
                    pending = True
        elif not match.group("space"):
            literal = match.group("string") or match.group("raw") or match.group("char")
            newlines = value.count("\n") + value.count("\x00")
            tokens.append(Token('""' if literal else value, line + newlines, pending))
            pending = False
        line += value.count("\n") + value.count("\x00")
        position = match.end()
    return tokens


def brace_depth(tokens):
    return sum((t.text == "{") - (t.text == "}") for t in tokens)


def preprocess(tokens, where):
    """Drops the directives and keeps the code of every branch, `#if 0` excepted.

    Branches that each open the same brace (`#if A / struct S : B { / #else / struct S { / #endif`)
    keep the first one only; the others may then hold no complete declaration.
    """
    def group(index, depth):
        out = []
        while index < len(tokens):
            token = tokens[index]
            word = directive(token)
            if word in ("if", "ifdef", "ifndef"):
                branches = [(token, [])]
                index += 1
                while True:
                    body, index = group(index, depth + 1)
                    branches[-1][1].extend(body)
                    if index >= len(tokens):
                        raise CannotRun(f"{where}:{token.line}: #if without #endif")
                    end = tokens[index]
                    index += 1
                    if directive(end) == "endif":
                        break
                    branches.append((end, []))
                out.extend(join(branches))
            elif word in ("else", "elif", "endif"):
                if depth == 0:
                    raise CannotRun(f"{where}:{token.line}: #{word} without #if")
                return out, index
            elif word == "include":
                out.append(token)
                index += 1
            elif word is not None:
                index += 1
            else:
                out.append(token)
                index += 1
        return out, index

    def directive(token):
        if not token.text.startswith("#"):
            return None
        match = re.match(r"#\s*(\w*)", token.text)
        return match.group(1)

    def join(branches):
        live = [(head, body) for head, body in branches
                if not re.match(r"#\s*(?:el)?if\s*\(?\s*(?:0|false)\s*\)?\s*$", head.text)]
        if all(brace_depth(body) == 0 for _, body in live):
            return [t for _, body in live for t in body]
        if len({brace_depth(body) for _, body in live}) != 1:
            raise CannotRun(f"{where}:{branches[0][0].line}: the branches of this #if open different braces")
        for head, body in live[1:]:
            if any(t.text == ";" for t in body):
                raise CannotRun(f"{where}:{head.line}: a branch that opens a brace also declares something")
        return live[0][1]

    return group(0, 0)[0]


def texts(tokens):
    return [t.text for t in tokens]


class Reader:
    """Reads the member declarations of one class body."""

    def __init__(self, tokens, where):
        self.tokens = tokens
        self.where = where

    def fail(self, index, message):
        line = self.tokens[min(index, len(self.tokens) - 1)].line if self.tokens else 0
        raise CannotRun(f"{self.where}:{line}: {message}")

    def close(self, index):
        """The index after the bracket that closes the one at `index`."""
        stack = []
        for i in range(index, len(self.tokens)):
            text = self.tokens[i].text
            if text in OPEN:
                stack.append(OPEN[text])
            elif text in (")", "}", "]"):
                if not stack or stack.pop() != text:
                    self.fail(i, f"unexpected {text}")
                if not stack:
                    return i + 1
        self.fail(index, f"{self.tokens[index].text} is never closed")

    def close_angle(self, index, end):
        """The index after the > that closes the < at `index`, or None when it is a comparison."""
        depth, i = 0, index
        while i < end:
            text = self.tokens[i].text
            if text in OPEN:
                i = self.close(i)
                continue
            if text in (";", ")", "}", "]"):
                return None
            depth += (text == "<") - (text == ">")
            i += 1
            if depth == 0:
                return i
        return None

    def find_class(self, qualified):
        """The token range of the body of `qualified`, which must be defined exactly once."""
        name = qualified.replace("::", " :: ").split()
        found = []
        for i, token in enumerate(self.tokens):
            if token.text not in ("class", "struct") or texts(self.tokens[i + 1:i + 1 + len(name)]) != name:
                continue
            j = i + 1 + len(name)
            if j < len(self.tokens) and self.tokens[j].text == "final":
                j += 1
            if j >= len(self.tokens) or self.tokens[j].text not in (":", "{"):
                continue
            while j < len(self.tokens) and self.tokens[j].text not in ("{", ";"):
                j += 1
            if j < len(self.tokens) and self.tokens[j].text == "{":
                found.append((j + 1, self.close(j) - 1))
        if len(found) != 1:
            raise CannotRun(f"{self.where}: expected one definition of {qualified}, found {len(found)}")
        return found[0]

    def members(self, begin, end, access):
        """Every member declared between `begin` and `end`."""
        out = []
        i = begin
        while i < end:
            text = self.tokens[i].text
            if text == ";":
                i += 1
            elif text.startswith("#"):
                self.fail(i, "an #include inside the class hides members from this check")
            elif text in ("public", "protected", "private") and self.tokens[i + 1].text == ":":
                access = text
                i += 2
            else:
                i = self.declaration(i, end, access, out)
        return out

    def skip_statement(self, i, end):
        """After the ; that ends the declaration at `i`, or after its function body."""
        while i < end:
            text = self.tokens[i].text
            if text == ";":
                return i + 1
            if text in OPEN:
                i = self.close(i)
                if text == "{" and (i >= end or self.tokens[i].text != ";"):
                    return i
                continue
            i += 1
        self.fail(i - 1, "a declaration without an end")

    def declaration(self, start, end, access, out):
        i = start
        while self.tokens[i].text == "template":
            if self.tokens[i + 1].text != "<":
                self.fail(i, "template without <")
            i = self.close_angle(i + 1, end) or self.fail(i, "template < is never closed")
        text = self.tokens[i].text
        if text in ("friend", "using", "static_assert"):
            return self.skip_statement(i, end)
        if text == "typedef":
            while self.tokens[i].text != ";":
                i = self.close(i) if self.tokens[i].text in OPEN else i + 1
                if i >= end:
                    self.fail(start, "typedef without ;")
            return i + 1
        specifiers = i
        while self.tokens[i].text in ("static", "mutable", "const", "constexpr", "inline", "volatile"):
            i += 1
        if self.tokens[i].text in ("class", "struct", "union", "enum"):
            after = self.nested_type(start, specifiers, i, end, access, out)
            if after is not None:
                return after
        return self.function_or_data(start, specifiers, end, access, out)

    def nested_type(self, start, specifiers, i, end, access, out):
        """Reads a nested type. None when the keyword only names the type of a member."""
        keyword = self.tokens[i].text
        named = False
        j = i + 1
        while j < end:
            text = self.tokens[j].text
            if text == "{":
                break
            if text == ";":
                # `struct A;` and `enum E : int;` declare no member; `struct A a;` does.
                names = [t for t in texts(self.tokens[i + 1:j]) if t not in ("class", "struct", "final")]
                if ":" in names and keyword == "enum":
                    return j + 1
                return j + 1 if re.fullmatch(r"(?:\w+::)*\w+", "".join(names)) and self.adjacent(names) else None
            if text in ("(", "="):
                return None
            if text == "<":
                j = self.close_angle(j, end) or self.fail(j, "< is never closed")
                continue
            if text == "[":
                j = self.close(j)
                continue
            if text == ":" and keyword != "enum":
                named = True
                while j < end and self.tokens[j].text not in ("{", ";"):
                    j += 1
                continue
            named = named or bool(IDENTIFIER.fullmatch(text))
            j += 1
        if j >= end:
            self.fail(i, "a type without an end")
        # `struct A a{1};` : two names in a row before the brace.
        head = [t for t in texts(self.tokens[i + 1:j]) if t not in ("class", "struct", "final")]
        if ":" not in head and "<" not in head and not self.adjacent(head):
            return None
        body_end = self.close(j) - 1
        after = body_end + 1
        if self.tokens[after].text == ";":
            if keyword != "enum" and not named:
                # The fields of an anonymous union are members of the class itself.
                out.extend(self.members(j + 1, body_end, access))
                return after + 1
        else:
            stop = self.statement_end(after, end)
            self.data(start, specifiers, after, stop, out)
            stop += 1
        if keyword != "enum":
            out.extend(m for m in self.members(j + 1, body_end, "private") if m.kind == SYNC)
        return after + 1 if self.tokens[after].text == ";" else stop

    @staticmethod
    def adjacent(names):
        """False when two names follow each other without a :: between them."""
        return not any(IDENTIFIER.fullmatch(a) and IDENTIFIER.fullmatch(b) for a, b in zip(names, names[1:]))

    def statement_end(self, i, end):
        while i < end and self.tokens[i].text != ";":
            i = self.close(i) if self.tokens[i].text in OPEN else i + 1
        if i >= end:
            self.fail(i - 1, "a declaration without ;")
        return i

    def function_or_data(self, start, specifiers, end, access, out):
        i = specifiers
        while i < end:
            text = self.tokens[i].text
            following = self.tokens[i + 1].text if i + 1 < len(self.tokens) else ""
            if text == "operator":
                i += 1
                if following == "(":
                    i = self.close(i)  # operator()
                while i < end and self.tokens[i].text != "(":
                    i += 1
                return self.function(start, i, end, access, out)
            if following == "(" and (text in ATTRIBUTE_WORDS or ATTRIBUTE_MACRO.fullmatch(text)):
                i = self.close(i + 1)
            elif text == "(":
                inside = self.tokens[i + 1].text
                scoped = self.tokens[i + 1:self.close(i) - 1]
                if inside in ("*", "&") or "*" in [
                        b.text for a, b in zip(scoped, scoped[1:]) if a.text == "::"]:
                    stop = self.statement_end(i, end)  # a pointer to a function or an array
                    self.data(start, specifiers, specifiers, stop, out)
                    return stop + 1
                return self.function(start, i, end, access, out)
            elif text == "<":
                i = self.close_angle(i, end) or self.fail(i, "< is never closed")
            elif text == "[" and i + 1 < end and following == "[":
                i = self.close(i)
            elif text in ("=", "{", "[", ":", ",", ";"):
                stop = self.statement_end(i, end)
                self.data(start, specifiers, specifiers, stop, out)
                return stop + 1
            else:
                i += 1
        self.fail(start, "a declaration without an end")

    def function(self, start, paren, end, access, out):
        if paren >= end:
            self.fail(start, "an operator without parameters")
        name = self.tokens[paren - 1].text
        k = paren - 1
        while k > start and self.tokens[k].text != "operator" and paren - k < 8:
            k -= 1
        if self.tokens[k].text == "operator":
            name = "".join(["operator", *texts(self.tokens[k + 1:paren])])
        elif not IDENTIFIER.fullmatch(name):
            self.fail(paren, f"cannot tell what is declared before ( : {name}")
        elif self.tokens[paren - 2].text == "~":
            name = "~" + name
        i = self.close(paren)
        parameters = texts(self.tokens[paren:i])
        deleted = initialisers = False
        qualifiers = []
        while True:
            if i >= end:
                self.fail(start, "a function without an end")
            text = self.tokens[i].text
            if text == ";":
                break
            if text == "," and not initialisers:
                self.fail(i, "two declarations in one statement: write one each")
            if text == ":" and not initialisers:
                initialisers = True
            if text in OPEN:
                previous = self.tokens[i - 1].text
                body = text == "{" and not (initialisers and (IDENTIFIER.fullmatch(previous) or previous == ">"))
                i = self.close(i)
                if body:
                    i -= 1
                    break
                continue
            if text == "<":
                i = self.close_angle(i, end) or i + 1
                continue
            deleted = deleted or text == "delete"
            if text in ("const", "volatile", "&"):
                qualifiers.append(text)
            i += 1
        if access == "public" and not deleted:
            self.add(out, METHOD, name, (name, *parameters, *qualifiers), start, i)
        return i + 1

    def data(self, start, type_begin, declarators, stop, out):
        """Adds one member per declarator between `declarators` and `stop`."""
        parts, begin, i = [], declarators, declarators
        while i < stop:
            text = self.tokens[i].text
            if text in OPEN:
                i = self.close(i)
            elif text == "<" and self.close_angle(i, stop):
                i = self.close_angle(i, stop)
            elif text == ",":
                parts.append((begin, i))
                i += 1
                begin = i
            else:
                i += 1
        parts.append((begin, stop))
        synchronises = False
        for number, (begin, finish) in enumerate(parts):
            name, name_at = None, begin
            i = begin
            while i < finish:
                text = self.tokens[i].text
                if text in ("=", "{", ":"):
                    break
                following = self.tokens[i + 1].text if i + 1 < finish else ""
                if following == "(" and (text in ATTRIBUTE_WORDS or ATTRIBUTE_MACRO.fullmatch(text)):
                    i = self.close(i + 1)
                    continue
                if text == "(":
                    if name is not None and self.tokens[i + 1].text not in ("*", "&") and "::" not in texts(
                            self.tokens[i:self.close(i)]):
                        self.fail(i, "two declarations in one statement: write one each")
                    inner = [t for t in range(i, self.close(i)) if IDENTIFIER.fullmatch(self.tokens[t].text)]
                    if not inner:
                        self.fail(i, "a member without a name")
                    name, name_at = self.tokens[inner[-1]].text, inner[-1]
                    break
                if text == "[":
                    i = self.close(i)
                    continue
                if text == "<":
                    i = self.close_angle(i, finish) or self.fail(i, "< is never closed")
                    continue
                if IDENTIFIER.fullmatch(text) and not ATTRIBUTE_MACRO.fullmatch(text) or name is None:
                    name, name_at = text, i
                i += 1
            if name is None or not IDENTIFIER.fullmatch(name):
                self.fail(begin, "a member without a name")
            if number == 0:
                synchronises = any(SYNC_TYPE.fullmatch(t) for t in texts(self.tokens[type_begin:name_at]))
            self.add(out, DATA, name, (name,), start, stop)
            if synchronises:
                self.add(out, SYNC, name, (name,), start, stop)

    def add(self, out, kind, name, key, start, last):
        exempt = self.tokens[start].marked or self.tokens[last].marked
        out.append(Member(kind, name, (kind, *key), f"{self.where}:{self.tokens[start].line}", exempt))


def read_members(read):
    """The counted members of both classes. `read` gives the text of a repository path."""
    out = []
    for path, qualified in CLASSES:
        tokens = preprocess(tokenize(read(path), path), path)
        reader = Reader(tokens, path)
        begin, end = reader.find_class(qualified)
        found = reader.members(begin, end, "public" if "::" in qualified else "private")
        for kind in (DATA, METHOD):
            if not any(m.kind == kind for m in found):
                raise CannotRun(f"{path}: found no {kind} in {qualified}; the reader or CLASSES is out of date")
        out.extend(found)
    return out


def git(*args):
    result = subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, text=True,
                            encoding="utf-8", errors="replace", check=False)
    if result.returncode != 0:
        raise CannotRun(f"git {' '.join(args)} failed: {result.stderr.strip() or 'no output'}")
    return result.stdout


def read_tree(path):
    try:
        return (ROOT / path).read_text(encoding="utf-8", errors="replace")
    except OSError as error:
        raise CannotRun(f"cannot read {path}: {error.strerror}") from error


def compare(base, head):
    """The report lines for each kind that grew."""
    known = Counter(m.key for m in base if not m.exempt)
    counted = [m for m in head if not (m.exempt and not known[m.key])]
    report = []
    for kind in KINDS:
        before = sum(m.kind == kind and not m.exempt for m in base)
        after = [m for m in counted if m.kind == kind]
        if len(after) <= before:
            continue
        report.append(f"{kind}s: {before} at the merge base, {len(after)} now. New or changed:")
        left = Counter(known)
        for member in after:
            if left[member.key] > 0:
                left[member.key] -= 1
            else:
                report.append(f"  {member.where}: {member.name}")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--base", metavar="REF")
    mode.add_argument("--list", action="store_true")
    options = parser.parse_args()

    head = read_members(read_tree)
    if options.list:
        for member in head:
            print(f"{member.kind}\t{member.name}\t{member.where}{'  (marked)' if member.exempt else ''}")
        return 0
    # Two histories without a common commit make merge-base exit 1 with no message.
    merge_base = git("merge-base", options.base, "HEAD").strip()
    base = read_members(lambda path: git("show", f"{merge_base}:{path}"))
    report = compare(base, head)
    if report:
        print("FAIL: AppController grew (rule app-controller-growth).")
        print("\n".join(report))
        print("Put new state and its lock in a service of its own, and let callers use the service. When AppController\n"
              "must gain the member all the same (the one that owns a new service, for example), mark it:\n"
              f"  // SMATCHET_DEVIATION(rule={RULE}; reason=...; owner=...; revisit=...)")
        return 1
    counts = ", ".join(f"{sum(m.kind == kind for m in head)} {kind}s" for kind in KINDS)
    print(f"check-appcontroller-growth: ok ({counts}; none above the merge base).")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except CannotRun as error:
        print(f"check-appcontroller-growth: ERROR: {error}", file=sys.stderr)
        sys.exit(2)
