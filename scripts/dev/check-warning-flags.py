#!/usr/bin/env python3
"""Assert that every first-party target compiles with the warning flags of stage S0.

usage: check-warning-flags.py [--require TARGET]... <compile_commands.json>...

The flag lists below repeat the ones in the root CMakeLists.txt (smatchet_apply_strict_warnings) on purpose: this is the
second copy that notices when a flag, or a call for a new target, goes missing. A target counts as first-party when it
compiles a source under Source/ or tests/ of this repository that is not under a ThirdParty/ directory.

Checked per compile command: the flags of the compiler in use, warnings as errors, no switch that turns one of them off
or, where the last one counts (-std=, -Wformat=, /permissive), a later one with another value, third-party include
directories (a known directory name, or outside the repository) passed as system directories, and no first-party
directory passed as one, because a compiler reports nothing for a header that it finds there.

Exit codes: 0 all good, 1 a finding, 2 bad usage or an input that is missing, unreadable or holds no first-party source.
"""

import argparse
import json
import os
import re
import sys

CL_AND_CLANG_CL = [
    "/W4", "/utf-8", "/permissive-", "/Zc:__cplusplus", "/Zc:inline",
    "/we4263", "/we4264", "/we4265", "/we4287", "/we4296", "/we4311", "/we4555", "/we4826", "/we4905", "/we4906",
    "/we4928", "/we5038",
]
CL_ONLY = ["/Zc:throwingNew", "/external:W0", "/external:anglebrackets"]
GCC_AND_CLANG = ["-Wformat=2", "-Wnon-virtual-dtor", "-Woverloaded-virtual", "-Wimplicit-fallthrough", "-Wvla"]
GNU_DRIVER_ONLY = ["-Wall", "-Wextra", "-std=c++14"]

CPP14_ON_CL = "/std:c++14"  # the default there, so it can be absent

# cl.exe reports the /W4 warnings of these test targets and does not fail on them. clang-cl, Clang and GCC do.
REPORT_ONLY_ON_CL = {
    "SmatchetTests", "SmatchetLuaTests", "subproc_helper_env", "subproc_helper_exit", "subproc_helper_flood",
    "subproc_helper_sleep",
}

# Not a warning flag, but checked here because this runs on every pull request that changes code: without it cl.exe
# stops at 65,279 sections per object file (C1128), and the Release build for ARM64, which runs after the merge only,
# got there first.
# clang-cl changes to the larger format by itself.
BIG_OBJECTS_ON_CL = {"SmatchetTests"}

# Switches that turn off a check, or its error, whatever comes before them. A /wd for another code is
# allowed when it is one token; "/wd 4127" is refused, because the code is not read.
CL_CODES = "|".join(flag[3:] for flag in CL_AND_CLANG_CL if flag.startswith("/we"))
SILENCER = re.compile(
    r"-w|--no-warnings|-Wno-.*|-fpermissive|"
    r"[-/](w|wd|wo|W[0-3]|WX-|Wv:.*|Zc:(__cplusplus|inline|throwingNew)-|w[do1-4](%s))"
    % CL_CODES)
THIRD_PARTY_DIR = re.compile(r"/(\.fetchcontent-[^/]+|_deps|ThirdParty)(/|$)", re.IGNORECASE)
TOKEN = re.compile(r'(?:\\"|[^\s"]|"(?:\\.|[^"\\])*")+')
INCLUDE = re.compile(r"^(-isystem|[-/]external:I|[-/]imsvc|[-/]I)(.*)$")


def slashes(path):
    return re.sub(r"/+", "/", path.replace("\\", "/"))


def compiler_family(tokens):
    """'cl', 'clang-cl' or 'gnu', from the first token that names a compiler (a cache launcher can come before it)."""
    for token in tokens[:3]:
        name = re.sub(r"\.exe$", "", slashes(token.strip('"')).rsplit("/", 1)[-1].lower())
        if name.startswith("clang-cl"):
            return "clang-cl"
        if name == "cl":
            return "cl"
        if re.search(r"(clang|g)\+\+|^c\+\+", name):
            return "gnu"
    return None


def include_dirs(tokens):
    """(directory, is_system) for every include switch, in both the joined and the separate spelling."""
    result = []
    i = 0
    while i < len(tokens):
        match = INCLUDE.match(tokens[i])
        i += 1
        if not match:
            continue
        directory = match.group(2)
        if not directory and i < len(tokens):
            directory = tokens[i]
            i += 1
        result.append((slashes(directory.replace('"', "")), match.group(1)[1:] != "I"))
    return result


def is_below(directory, parent):
    return (directory + "/").lower().startswith(slashes(parent).rstrip("/").lower() + "/")


def plain(token):
    """The switch without quotes and without the prefix that hands it on to Clang or to the preprocessor."""
    return re.sub(r"^([-/]clang:|-Wp,)", "", token.replace('"', ""))


def option_name(switch):
    """The part that two spellings of one option share when the last of them on the command line counts, else None."""
    if re.fullmatch(r"-Werror=format(=\d)?", switch):
        return "-Wformat"  # it also sets the level
    match = re.fullmatch(r"(-std|-W(?!error)[a-z-]+)(=.*)?|(/permissive)-?|(/external:W)\d|(/std:).*", switch)
    return next(filter(None, (match.group(i) for i in (1, 3, 4, 5))), None) if match else None


def overridden(tokens, expected, family):
    last = {}
    for token in tokens:
        switch = plain(token)
        standard = re.fullmatch(r"--?std(?:=(.*))?|-ansi", switch)
        if standard and not switch.startswith("-std:"):
            # A value that is a token of its own is not read, and counts as a wrong one. In cl mode it overrides /std:.
            switch = ("-std=" if family == "gnu" else "/std:") + (standard.group(1) or "")
        if family != "gnu" and re.match(r"-(permissive|external:|std:)", switch):
            switch = "/" + switch[1:]
        last[option_name(switch)] = (switch, token)
    found = []
    for flag in expected:
        name = option_name(flag)
        if name in last and last[name][0] != flag:
            found.append("%s is overridden by %s" % (flag, last[name][1]))
    return found


def has_third_party_name(path, *parents):
    """Whether a directory below the first of `parents` that holds the path has a third-party name. The names above it
    do not count: a checkout can itself be in a ThirdParty directory."""
    for parent in parents:
        if is_below(path, parent):
            path = path[len(slashes(parent).rstrip("/")):]
            break
    return THIRD_PARTY_DIR.search(path) is not None


def problems_in(tokens, target, repo, build_dir):
    family = compiler_family(tokens)
    if family is None:
        return ["the compiler is not recognised: " + " ".join(tokens[:3])]
    # cl.exe and clang-cl take a switch with either lead character.
    switches = {"/" + t[1:] if family != "gnu" and t.startswith("-") else t for t in tokens}
    expected = []
    if family != "gnu":
        expected += CL_AND_CLANG_CL
    if family == "cl":
        expected += CL_ONLY
    else:
        expected += GCC_AND_CLANG
    if family == "gnu":
        expected += GNU_DRIVER_ONLY
    if family == "cl" and target in BIG_OBJECTS_ON_CL:
        expected.append("/bigobj")
    if family != "cl" or target not in REPORT_ONLY_ON_CL:
        expected.append("-Werror" if family == "gnu" else "/WX")

    def has(flag):
        return flag in switches or (family != "gnu" and "/" + flag[1:] in switches)

    found = ["missing " + flag for flag in expected if not has(flag)]
    found += ["has " + token.replace('"', "") for token in tokens if SILENCER.fullmatch(plain(token))]
    found += overridden(tokens, [flag for flag in expected if option_name(flag) and has(flag)]
                        + ([CPP14_ON_CL] if family != "gnu" else []), family)
    for directory, is_system in include_dirs(tokens):
        ours = is_below(directory, repo) or is_below(directory, build_dir) or not re.match(r"/|[A-Za-z]:", directory)
        third_party = has_third_party_name(directory, repo, build_dir) or not ours
        if third_party and not is_system:
            found.append("third-party directory is not a system directory: " + directory)
        elif is_system and not third_party:
            found.append("first-party directory is a system directory: " + directory)
    return found


def check(database, repo):
    """{target: {problem: first file}} for the first-party targets of one compilation database."""
    with open(database, encoding="utf-8") as handle:
        entries = json.load(handle)
    result = {}
    for entry in entries:
        source = slashes(entry["file"])
        if not re.match(re.escape(repo) + r"/(Source|tests)/", source, re.IGNORECASE) or has_third_party_name(source, repo):
            continue
        command = entry.get("command") or " ".join('"%s"' % a if " " in a else a for a in entry["arguments"])
        match = re.search(r"CMakeFiles[\\/]+([^\\/]+)\.dir[\\/]", entry.get("output") or command)
        target = match.group(1) if match else "(unknown target)"
        problems = result.setdefault(target, {})
        for problem in problems_in(TOKEN.findall(command), target, repo, entry["directory"]):
            problems.setdefault(problem, source)
    return result


def main():
    parser = argparse.ArgumentParser(description="Assert the stage S0 warning flags per first-party target.")
    parser.add_argument("--require", action="append", default=[], metavar="TARGET",
                        help="fail when no database compiles this target")
    parser.add_argument("--repo", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."),
                        help=argparse.SUPPRESS)
    parser.add_argument("databases", nargs="+")
    args = parser.parse_intermixed_args()
    repo = slashes(os.path.normpath(args.repo)).rstrip("/")

    failed = 0
    seen = set()
    for database in args.databases:
        try:
            targets = check(database, repo)
        except (OSError, ValueError, KeyError) as error:
            print("check-warning-flags: cannot read %s: %s" % (database, error), file=sys.stderr)
            return 2
        if not targets:
            print("check-warning-flags: %s compiles no first-party source" % database, file=sys.stderr)
            return 2
        seen.update(targets)
        for target, problems in sorted(targets.items()):
            if not problems:
                continue
            failed += 1
            print("%s (%s):" % (target, database))
            for problem, source in sorted(problems.items()):
                print("  %s  [%s]" % (problem, source))
    for target in args.require:
        if target not in seen:
            failed += 1
            print("%s: not compiled by any of the databases" % target)
    if failed:
        print("Warning flags: %d target(s) with a finding." % failed)
        return 1
    print("Warning flags: %d first-party target(s) carry stage S0." % len(seen))
    return 0


if __name__ == "__main__":
    sys.exit(main())
