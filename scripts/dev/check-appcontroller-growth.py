#!/usr/bin/env python3
"""Fails when AppController gains state or public surface (rule `app-controller-growth`).

It counts three things in AppController and its Impl together: data members, synchronisation
members (std mutexes, condition variables, atomics, once flags) and public methods. None of the
three counts may be higher than at the merge base with <ref>. There is no stored number: the merge
base is the cap, so each merged reduction lowers it. Lines are not counted, and moving a member
between the two classes changes nothing. New state belongs in a service of its own
(docs/plans/shipped/appcontroller-service-extraction.md has the pattern).

  check-appcontroller-growth.py --base <ref>   the working tree against the merge base with <ref>
  check-appcontroller-growth.py --list         what is counted in the working tree

Counted: static members and constants, each overload, and a public `using Base::Name;`. A mutex inside
a nested type defined in these two files counts as a synchronisation member; the other fields of a
nested type do not count as data members. Deleted functions, friends, aliases and nested types are not
counted. `#else` code is, `#if 0` code is not.

To escape, put this in a comment directly above the declaration, or at the end of its last line:
  // SMATCHET_DEVIATION(rule=app-controller-growth; reason=...; owner=...; revisit=...)
It covers that one declaration, and only when the class then has more of that name than at the merge base.

Code this reader does not understand is an error, never a pass. So is a macro in a declaration, since it
can declare anything: ATTRIBUTES lists the ones that only annotate. An alias of a synchronisation type
is not seen as one.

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
# Words, with or without arguments, that annotate a declaration and declare nothing: dropped before reading.
ATTRIBUTES = {
    "SMATCHET_FORMAT_ARG", "SMATCHET_NODISCARD", "SMATCHET_PRINTF_LIKE", "GUARDED_BY", "PT_GUARDED_BY",
    "alignas", "__attribute__", "__declspec",
    "APIENTRY", "CALLBACK", "WINAPI", "__cdecl", "__fastcall", "__stdcall", "__thiscall", "__vectorcall"}
MACRO_NAME = re.compile(r"[A-Z][A-Z0-9_]{2,}")
SPECIFIERS = {"const", "constexpr", "explicit", "extern", "inline", "mutable", "static", "thread_local", "virtual",
              "volatile"}
TYPE_KEYWORDS = {"class", "enum", "struct", "typename", "union"}
BUILTIN_TYPES = {"auto", "bool", "char", "char16_t", "char32_t", "decltype", "double", "float", "int", "long", "short",
                 "signed", "unsigned", "void", "wchar_t"}
NOT_A_NAME = SPECIFIERS | TYPE_KEYWORDS | BUILTIN_TYPES | {
    "delete", "friend", "new", "operator", "private", "protected", "public", "static_assert",
    "template", "this", "typedef", "using"}
MAY_PRECEDE_A_WORD = SPECIFIERS | TYPE_KEYWORDS | {"new", "sizeof", "template"}
AFTER_PARAMETERS = {"const", "final", "noexcept", "override", "throw", "try", "volatile"}
OPEN = {"(": ")", "{": "}", "[": "]"}
LEXEME = re.compile(
    r"""(?P<raw>(?:u8|[uUL])?R"(?P<delim>[^()\\\s]{0,16})\(.*?\)(?P=delim)")
      | (?P<comment>//[^\n]*|/\*.*?\*/)
      | (?P<string>(?:u8|[uUL])?"(?:[^"\\\n]|\\.)*")
      | (?P<number>\.?\d(?:'?[\w.])*)
      | (?P<char>(?:u8|[uUL])?'(?:[^'\\\n]|\\.)*')
      | (?P<word>[A-Za-z_]\w*)
      | (?P<punct>::|->|\.\.\.|<<|[<>=!]=|[^\s\w])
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
            elif word in ("include", "define"):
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
            if any(t.text in (";", "}") for t in body):
                raise CannotRun(f"{where}:{head.line}: a branch that opens a brace also declares something")
        return live[0][1]

    out = group(0, 0)[0]
    for token in out:
        if token.text in ("'", '"', "\\"):  # text like don't is fine in `#if 0` only
            raise CannotRun(f"{where}:{token.line}: cannot read {token.text}")
    return out


def texts(tokens):
    return [t.text for t in tokens]


def runs_on(previous, text):
    """Whether the word `text` cannot follow `previous` in an expression or a type, unless one of them is a macro."""
    if not IDENTIFIER.fullmatch(text) or text in AFTER_PARAMETERS or previous in MAY_PRECEDE_A_WORD:
        return False
    if previous in BUILTIN_TYPES and text in BUILTIN_TYPES:
        return False
    return bool(re.fullmatch(r"\w+", previous[:1])) or previous in ('""', ")", "]", "}")


def drop_attributes(tokens, where):
    """The tokens without [[...]] and the ATTRIBUTES. A marker on a dropped token moves to the next one."""
    reader = Reader(tokens, where)
    out, i, marked = [], 0, False
    while i < len(tokens):
        text = tokens[i].text
        following = tokens[i + 1].text if i + 1 < len(tokens) else ""
        if text in ATTRIBUTES or text == "[" and following == "[":
            marked = marked or tokens[i].marked
            i = reader.close(i + 1) if text != "[" and following == "(" else reader.close(i) if text == "[" else i + 1
            continue
        out.append(Token(text, tokens[i].line, tokens[i].marked or marked))
        marked = False
        i += 1
        if text == "decltype" and following == "(":
            i = reader.close(i)
    return out


class Reader:
    """Reads the member declarations of one class body."""

    def __init__(self, tokens, where, class_name=""):
        self.tokens = tokens
        self.where = where
        self.class_name = class_name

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

    def close_angle(self, index, end, initialiser=False):
        """The index after the > that closes the < at `index`, or None when it is a comparison."""
        depth, i = 0, index
        while i < end:
            text = self.tokens[i].text
            if text in OPEN:
                i = self.close(i)
                continue
            if text in (";", ")", "}", "]") or text == "=" and initialiser:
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

    def nested_defined_outside(self, qualified, known):
        """The synchronisation members of `struct <qualified>::X { ... };`, X not in `known`."""
        name = qualified.replace("::", " :: ").split()
        out = []
        for i, token in enumerate(self.tokens):
            inner = i + 2 + len(name)
            if (token.text not in ("class", "struct", "union")
                    or texts(self.tokens[i + 1:inner]) != [*name, "::"]):
                continue
            j = inner
            while j < len(self.tokens) and self.tokens[j].text not in ("{", ";", "(", "=", ")"):
                j += 1
            last = inner
            while self.tokens[last + 1].text == "::":
                last += 2
            whole = "".join(texts(self.tokens[i + 1:last + 1]))
            if j < len(self.tokens) and self.tokens[j].text == "{" and not any(
                    k == whole for k in known):
                body = self.members(j + 1, self.close(j) - 1, "private", self.tokens[last].text)
                out.extend(m for m in body if m.kind == SYNC)
        return out

    def members(self, begin, end, access, class_name):
        """Every member declared between `begin` and `end`, the body of `class_name`."""
        outer, self.class_name = self.class_name, class_name
        out = []
        i = begin
        while i < end:
            text = self.tokens[i].text
            if text == ";":
                i += 1
            elif text.startswith("#"):
                self.fail(i, "an #include or a #define inside the class can hide members from this check")
            elif text in ("public", "protected", "private") and self.tokens[i + 1].text == ":":
                access = text
                i += 2
            else:
                i = self.declaration(i, end, access, out)
        self.class_name = outer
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
            after = self.skip_statement(i, end)
            if text == "using":
                after = self.statement_end(i, end) + 1
                self.hidden_type(i, after, out)
            if text == "using" and access == "public" and self.tokens[i + 2].text != "=":
                name = self.tokens[after - 2].text
                self.add(out, METHOD, name, (name, "using"), start, after - 1)
            return after
        if text == "typedef":
            stop = self.statement_end(i, end)
            self.hidden_type(i, stop, out)
            return stop + 1
        specifiers = i
        while self.tokens[i].text in SPECIFIERS:
            i += 1
        if self.tokens[i].text in ("class", "struct", "union", "enum"):
            after = self.nested_type(start, i, end, access, out)
            if after is not None:
                return after
        return self.function_or_data(start, specifiers, end, access, out)

    def hidden_type(self, begin, stop, out):
        """Adds the synchronisation members of the type that a typedef or an alias defines in place."""
        for j in range(begin, stop):
            if self.tokens[j].text == "{":
                words = texts(self.tokens[begin:j])
                keyword = next((k for k, word in enumerate(words) if word in ("class", "struct", "union")), None)
                if keyword is not None:
                    name = self.tokens[begin + keyword + 1].text
                    out.extend(m for m in self.members(j + 1, self.close(j) - 1, "private", name) if m.kind == SYNC)
                return

    def nested_type(self, start, i, end, access, out):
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
        body_end = self.close(j) - 1
        if not self.adjacent(head[:head.index(":")] if ":" in head else head):
            if ":" in head or ";" in texts(self.tokens[j:body_end]):
                self.fail(i, "a type with a word before its name that this check does not know: a macro?")
            return None
        name = head[0] if head else ""
        after = body_end + 1
        if self.tokens[after].text == ";":
            if keyword != "enum" and not named:
                # The fields of an anonymous union are members of the class itself.
                out.extend(self.members(j + 1, body_end, access, name))
                return after + 1
        else:
            stop = self.statement_end(after, end)
            self.data(start, after, stop, out, typed=True)
            stop += 1
        if keyword != "enum":
            out.extend(m for m in self.members(j + 1, body_end, "private", name) if m.kind == SYNC)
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

    def head(self, begin, name_at):
        """What stands before the name at `name_at`: "" nothing, "type" one type, else an error."""
        units, i = "", begin
        while i < name_at:
            text = self.tokens[i].text
            if text == "<":
                i = self.close_angle(i, name_at) or self.fail(i, "< is never closed")
                continue
            scope = self.tokens[i - 2].text if i - 2 >= begin and self.tokens[i - 1].text == "::" else ""
            if MACRO_NAME.fullmatch(scope):
                self.fail(i, f"{scope} before :: looks like a macro, which can declare anything")
            joined = scope == ">" or IDENTIFIER.fullmatch(scope) and scope not in SPECIFIERS
            if IDENTIFIER.fullmatch(text) and text not in SPECIFIERS and not joined:
                units += "b" if text in BUILTIN_TYPES else "k" if text in TYPE_KEYWORDS else "t"
            elif text not in ("*", "&", "::", "~") and not IDENTIFIER.fullmatch(text):
                self.fail(i, f"unexpected {text} in a declaration")
            i += 1
        if units and not re.fullmatch(r"b+|k?t", units):
            self.fail(begin, "more than a type before the name: a macro?")
        return "type" if units else ""

    def is_pointer(self, paren):
        """Whether ( opens the declarator of a pointer or reference: (*x), (&x) or (A::B::*x)."""
        i = paren + 1
        while IDENTIFIER.fullmatch(self.tokens[i].text) and self.tokens[i + 1].text == "::":
            i += 2
        return self.tokens[i].text == "*" or self.tokens[i].text == "&" and i == paren + 1

    def pointer_name(self, paren):
        """The index of the name declared in the declarator at `paren`, and of the ( when it is a function's."""
        last = self.close(paren) - 1
        i = paren + 1
        while i < last and self.tokens[i].text not in OPEN:
            i += 1
        name_at = i - 1
        if not self.is_name(self.tokens[name_at].text) or i < last and self.tokens[i].text == "{":
            self.fail(paren, "cannot tell what this declarator names")
        return name_at, i if i < last and self.tokens[i].text == "(" else None

    @staticmethod
    def is_name(text):
        return bool(IDENTIFIER.fullmatch(text)) and text not in NOT_A_NAME

    def function_or_data(self, start, specifiers, end, access, out):
        i = specifiers
        while i < end:
            text = self.tokens[i].text
            if text == "operator":
                paren = i + 3 if self.tokens[i + 1].text == "(" else i + 1  # operator()
                while paren < end and self.tokens[paren].text != "(":
                    paren += 1
                if paren >= end:
                    self.fail(start, "an operator without parameters")
                converts = IDENTIFIER.fullmatch(self.tokens[i + 1].text) and self.tokens[i + 1].text not in (
                    "new", "delete")
                if bool(self.head(specifiers, i)) == bool(converts):
                    self.fail(start, "an operator with an unexpected type: a macro?")
                name = "".join(texts(self.tokens[i:paren]))
                return self.function(start, name, paren, paren, end, access, out)
            if text == "(":
                if self.is_pointer(i):
                    name_at, paren = self.pointer_name(i)
                    if paren is None:
                        break
                    self.head(specifiers, i)
                    after = self.close(i)
                    if self.tokens[after].text not in OPEN:
                        self.fail(after, "cannot tell what this declares")
                    return self.function(start, self.tokens[name_at].text, paren, after, end, access, out)
                return self.named_function(start, specifiers, i, end, access, out)
            if text == "<":
                i = self.close_angle(i, end) or self.fail(i, "< is never closed")
            elif text in ("=", "{", "[", ":", ",", ";"):
                break
            else:
                i += 1
        if i >= end:
            self.fail(start, "a declaration without an end")
        stop = self.statement_end(i, end)
        self.data(start, specifiers, stop, out)
        return stop + 1

    def named_function(self, start, specifiers, paren, end, access, out):
        name_at = paren - 1
        name = self.tokens[name_at].text
        if name_at < specifiers or not self.is_name(name) or self.tokens[name_at - 1].text == "::":
            self.fail(start, f"cannot tell what is declared before ( : {name}")
        destructor = name_at > specifiers and self.tokens[name_at - 1].text == "~"
        typed = bool(self.head(specifiers, name_at))
        if typed == (name == self.class_name) or destructor and typed:
            self.fail(start, f"{name}(...) is not a function this check can read: a macro?")
        if typed and MACRO_NAME.fullmatch(name):
            self.fail(start, f"{name}(...) looks like a macro, which can declare anything")
        return self.function(start, "~" + name if destructor else name, paren, paren, end, access, out)

    def function(self, start, name, paren, last_paren, end, access, out):
        """Reads on after the name. `last_paren` is `paren`, or the ( or [ after a declarator like (*f())."""
        i = self.close(last_paren)
        parameters = texts(self.tokens[paren:self.close(paren)])
        deleted = initialisers = free = False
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
            if free and runs_on(self.tokens[i - 1].text, text):
                self.fail(i, f"unexpected {text} in a function's declaration: a macro?")
            deleted = deleted or text == "delete"
            free = free or initialisers or text in ("->", "=")
            if IDENTIFIER.fullmatch(text) and not free and text not in AFTER_PARAMETERS:
                self.fail(i, f"unexpected {text} after the parameters: a macro?")
            if text in ("const", "volatile", "&"):
                qualifiers.append(text)
            i += 1
        if access == "public" and not deleted:
            self.add(out, METHOD, name, (name, *parameters, *qualifiers), start, i)
        return i + 1

    def data(self, start, begin, stop, out, typed=False):
        """Adds one member per declarator before `stop`. `typed`: the type stands before `begin`."""
        type_begin, first, synchronises = begin, True, False
        while True:
            i = begin
            while i < stop and self.tokens[i].text not in ("=", "{", ":", "[", "(", ","):
                i = (self.close_angle(i, stop) or self.fail(i, "< is never closed")
                     if self.tokens[i].text == "<" else i + 1)
            name_at = i - 1
            before = name_at
            if i < stop and self.tokens[i].text == "(":
                paren = self.pointer_name(i)[1] if self.is_pointer(i) else i
                if paren is not None:
                    self.fail(i, "two declarations in one statement: write one each")
                before = i
                name_at = self.pointer_name(i)[0]
                i = self.close(i)
            name = self.tokens[name_at].text
            if name_at < begin or not self.is_name(name) or self.tokens[name_at - 1].text == "::" and before == name_at:
                self.fail(begin, "a member without a name")
            if bool(self.head(begin, before)) != (first and not typed):
                self.fail(begin, f"{name} is not declared as one type and one name: a macro?")
            if first and not typed:
                synchronises = any(SYNC_TYPE.fullmatch(t) for t in texts(self.tokens[type_begin:before]))
            self.add(out, DATA, name, (name,), start, stop)
            if synchronises:
                self.add(out, SYNC, name, (name,), start, stop)
            i = self.initialiser_end(i, stop)
            if i >= stop:
                return
            begin, first = i + 1, False

    def initialiser_end(self, i, stop):
        """The index of the , that ends the declarator whose name ends before `i`, or `stop`."""
        assigned = False
        while i < stop and self.tokens[i].text != ",":
            text = self.tokens[i].text
            previous = self.tokens[i - 1].text
            if runs_on(previous, text) or text == "(" and not assigned and previous != ")":
                self.fail(i, f"unexpected {text} after a member's name: a macro?")
            assigned = assigned or text in ("=", ":")
            if text in OPEN:
                i = self.close(i)
                if text == "{" and not assigned and i < stop and self.tokens[i].text != ",":
                    self.fail(i, "unexpected code after an initialiser: a macro?")
            elif text == "<":
                i = self.close_angle(i, stop, initialiser=True) or i + 1
            else:
                i += 1
        return i

    def add(self, out, kind, name, key, start, last):
        exempt = self.tokens[start].marked or self.tokens[last].marked
        out.append(Member(kind, name, (kind, *key), f"{self.where}:{self.tokens[start].line}", exempt))


def read_members(read):
    """The counted members of both classes. `read` gives the text of a repository path."""
    out = []
    for path, qualified in CLASSES:
        tokens = drop_attributes(preprocess(tokenize(read(path), path), path), path)
        reader = Reader(tokens, path)
        begin, end = reader.find_class(qualified)
        found = reader.members(begin, end, "public" if "::" in qualified else "private", qualified.split("::")[-1])
        found.extend(reader.nested_defined_outside("AppController", [name for _, name in CLASSES]))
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
    # A marker exempts a member only while its name occurs more often than at the merge base, so that a marker on a
    # member that was already there makes no room for another one.
    room = Counter((m.kind, m.name) for m in head)
    room.subtract((m.kind, m.name) for m in base if not m.exempt)
    counted = []
    for member in head:
        if member.exempt and room[member.kind, member.name] > 0:
            room[member.kind, member.name] -= 1
        else:
            counted.append(member)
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
