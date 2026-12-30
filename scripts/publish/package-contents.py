#!/usr/bin/env python3
"""package-contents.py — compare a release package's file list with the previous release.

v0.7.0 shipped without its Lua scripts and no check noticed, because nothing
compared a package with the one before it (audit finding 27). This script is
that comparison, used by scripts/publish/test-release-smoke.sh (the portable
zips) and scripts/publish/test-installer-smoke.sh (the installed tree).

A package is a zip, a directory, or a `.list` file saved by `list` (how the
installed tree of the previous release is kept after it is uninstalled). Its
file list is every file path in it, with forward slashes; directories are not
listed. Two lists must be equal,
except for the changes written down in the approved-changes file:

    # scripts/publish/package-contents-approved.txt
    baseline: v0.7.0
    portable + Scripts/Automation.lua
    installer - Old.dll

`baseline` is the release the changes are relative to. A line is a package name,
`+` (added since the baseline) or `-` (removed), and a path. An intended change
to a package goes through a reviewed edit of that file; a change that is not in
it fails, and so does a line for a change that did not happen.

Subcommands:
  list <package>             Print the file list.
  baseline                   Print the baseline tag of the approved-changes file.
  compare                    Compare a candidate with the previous release's package.
  fetch                      Download a release's packages through `gh api`.
  releases                   Print the newest published release tags, newest first.

Exit codes: 0 equal apart from approved changes; 1 they differ, or an input is
wrong; 2 usage error.

Tests: tests/bats/release_package_diff.bats.
"""

import argparse
import hashlib
import json
import os
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_APPROVED = os.path.join(HERE, "package-contents-approved.txt")
# The packages a release is compared on, and the glob-free suffix that finds each asset.
ASSET_SUFFIXES = {
    "portable": "-portable.zip",
    "light": "-light-portable.zip",
    "installer": "-setup.exe",
}


class ContentsError(Exception):
    pass


def file_list(package):
    """Sorted file paths of a zip or a directory, forward slashes, no directories."""
    if os.path.isdir(package):
        found = []
        for root, _dirs, files in os.walk(package):
            for name in files:
                relative = os.path.relpath(os.path.join(root, name), package)
                found.append(relative.replace(os.sep, "/"))
        return sorted(found)
    if not os.path.isfile(package):
        raise ContentsError("no such package: %s" % package)
    if package.endswith(".list"):
        try:
            with open(package, "r", encoding="utf-8") as handle:
                return sorted(line.strip() for line in handle if line.strip())
        except OSError as error:
            raise ContentsError("cannot read %s: %s" % (package, error))
    try:
        with zipfile.ZipFile(package) as archive:
            names = [info.filename.replace("\\", "/") for info in archive.infolist() if not info.is_dir()]
    except (zipfile.BadZipFile, OSError) as error:
        raise ContentsError("cannot read %s as a zip: %s" % (package, error))
    return sorted(name for name in names if not name.endswith("/"))


def read_approved(path):
    """Returns (baseline tag, {package: {"+": set, "-": set}})."""
    try:
        with open(path, "r", encoding="utf-8") as handle:
            lines = handle.read().splitlines()
    except OSError as error:
        raise ContentsError("cannot read the approved-changes file %s: %s" % (path, error))
    baseline = None
    changes = {}
    for number, raw in enumerate(lines, 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("baseline:"):
            if baseline is not None:
                raise ContentsError("%s:%d: a second baseline line" % (path, number))
            baseline = line[len("baseline:"):].strip()
            continue
        parts = line.split(None, 2)
        if len(parts) != 3 or parts[1] not in ("+", "-") or parts[0] not in ASSET_SUFFIXES:
            raise ContentsError("%s:%d: expected `<%s> <+|-> <path>`, got: %s"
                                % (path, number, "|".join(sorted(ASSET_SUFFIXES)), raw))
        entry = changes.setdefault(parts[0], {"+": set(), "-": set()})
        if parts[2] in entry["+"] or parts[2] in entry["-"]:
            raise ContentsError("%s:%d: %s %s is listed twice" % (path, number, parts[0], parts[2]))
        entry[parts[1]].add(parts[2])
    if not baseline:
        raise ContentsError("%s has no `baseline: <tag>` line" % path)
    return baseline, changes


def compare(package, candidate, previous, approved_path, previous_tag):
    """Returns a list of problem lines; empty means the package is as approved."""
    baseline, changes = read_approved(approved_path)
    if previous_tag != baseline:
        return ["the approved changes in %s are relative to %s, but the package is being compared with %s. "
                "Set `baseline: %s` there and list only the changes since that release."
                % (approved_path, baseline, previous_tag, previous_tag)]
    candidate_files = set(file_list(candidate))
    previous_files = set(file_list(previous))
    if not candidate_files:
        return ["%s holds no files: %s" % (package, candidate)]
    if not previous_files:
        return ["the %s package of %s holds no files: %s" % (package, previous_tag, previous)]
    approved = changes.get(package, {"+": set(), "-": set()})
    added = candidate_files - previous_files
    removed = previous_files - candidate_files
    problems = []
    for path in sorted(removed - approved["-"]):
        problems.append("%s: %s was in %s and is missing now" % (package, path, previous_tag))
    for path in sorted(added - approved["+"]):
        problems.append("%s: %s is new since %s" % (package, path, previous_tag))
    for path in sorted(approved["-"] - removed):
        problems.append("%s: `- %s` is approved but the file was not removed" % (package, path))
    for path in sorted(approved["+"] - added):
        problems.append("%s: `+ %s` is approved but the file was not added" % (package, path))
    return problems


def cmd_list(options):
    for path in file_list(options.package):
        print(path)
    return 0


def cmd_baseline(options):
    print(read_approved(options.approved)[0])
    return 0


def cmd_compare(options):
    problems = compare(options.package, options.candidate, options.previous, options.approved, options.previous_tag)
    if not problems:
        print("package-contents: %s matches %s apart from the approved changes (%d files)"
              % (options.package, options.previous_tag, len(file_list(options.candidate))))
        return 0
    print("package-contents: the %s package does not match %s:" % (options.package, options.previous_tag), file=sys.stderr)
    for problem in problems:
        print("  - " + problem, file=sys.stderr)
    print("If a difference is a mistake, fix the packaging (scripts/publish/release-github.sh, the Inno Setup "
          "script). If it is intended, add or remove its line in %s in a reviewed change and release from a "
          "commit that has it." % os.path.relpath(options.approved), file=sys.stderr)
    return 1


def _gh(args, binary=False):
    command = [os.environ.get("PACKAGE_CONTENTS_GH", "gh"), "api"] + args
    try:
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    except OSError as error:
        raise ContentsError("cannot run %s: %s" % (command[0], error))
    if result.returncode != 0:
        raise ContentsError("`gh api %s` failed: %s" % (args[-1], result.stderr.decode("utf-8", "replace").strip()[:400]))
    return result.stdout if binary else result.stdout.decode("utf-8", "replace")


def published_tags(repo, candidate_tag):
    """Tags of the published releases other than the candidate, newest first. Drafts are left out; a prerelease
    is a release users can install, so it stays."""
    try:
        releases = json.loads(_gh(["repos/%s/releases?per_page=100" % repo]))
    except ValueError:
        raise ContentsError("the release list is not JSON")
    if not isinstance(releases, list):
        raise ContentsError("the release list is not a list")
    published = [release for release in releases
                 if isinstance(release, dict) and not release.get("draft") and release.get("published_at")
                 and isinstance(release.get("tag_name"), str) and release["tag_name"] != candidate_tag]
    published.sort(key=lambda release: release["published_at"], reverse=True)
    return [release["tag_name"] for release in published]


def latest_published_tag(repo, candidate_tag):
    """The most recently published release that is not a draft and not the candidate."""
    tags = published_tags(repo, candidate_tag)
    if not tags:
        raise ContentsError("no published release to compare with")
    return tags[0]


def cmd_releases(options):
    if options.count < 1:
        raise ContentsError("--count must be at least 1")
    tags = published_tags(options.repo, options.candidate_tag)
    if not tags:
        raise ContentsError("no published release other than %r" % options.candidate_tag)
    for tag in tags[:options.count]:
        print(tag)
    return 0


def cmd_fetch(options):
    tag = options.tag
    if options.expect_latest:
        latest = latest_published_tag(options.repo, options.candidate_tag)
        if latest != tag:
            raise ContentsError(
                "the approved-changes baseline is %s, but the latest published release is %s. Before releasing, set "
                "`baseline: %s` in scripts/publish/package-contents-approved.txt and list only the changes since "
                "that release (a reviewed change)." % (tag, latest, latest))
    try:
        release = json.loads(_gh(["repos/%s/releases/tags/%s" % (options.repo, tag)]))
    except ValueError:
        raise ContentsError("the release %s is not JSON" % tag)
    assets = release.get("assets") if isinstance(release, dict) else None
    if not isinstance(assets, list):
        raise ContentsError("release %s has no asset list" % tag)
    os.makedirs(options.dest, exist_ok=True)
    wanted = [name for name in sorted(ASSET_SUFFIXES) if name not in options.skip]
    for package in wanted:
        suffix = ASSET_SUFFIXES[package]
        matches = [asset for asset in assets if str(asset.get("name", "")).endswith(suffix)
                   and (package != "portable" or not asset["name"].endswith(ASSET_SUFFIXES["light"]))
                   and "arm64" not in asset["name"]]
        if len(matches) != 1:
            raise ContentsError("release %s has %d assets ending in %s, expected one" % (tag, len(matches), suffix))
        asset = matches[0]
        data = _gh(["-H", "Accept: application/octet-stream", "repos/%s/releases/assets/%d" % (options.repo, asset["id"])],
                   binary=True)
        digest = asset.get("digest")
        if isinstance(digest, str) and digest.startswith("sha256:"):
            if hashlib.sha256(data).hexdigest() != digest[len("sha256:"):].lower():
                raise ContentsError("%s does not match the digest GitHub records for it" % asset["name"])
        elif len(data) != asset.get("size"):
            raise ContentsError("%s: downloaded %d bytes, expected %s" % (asset["name"], len(data), asset.get("size")))
        target = os.path.join(options.dest, os.path.basename(asset["name"]))
        with open(target, "wb") as handle:
            handle.write(data)
        print("package-contents: fetched %s (%d bytes)" % (asset["name"], len(data)))
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description="Compare a release package's file list with the previous release.")
    commands = parser.add_subparsers(dest="command")
    commands.required = True

    list_parser = commands.add_parser("list")
    list_parser.add_argument("package")
    list_parser.set_defaults(handler=cmd_list)

    baseline_parser = commands.add_parser("baseline")
    baseline_parser.add_argument("--approved", default=DEFAULT_APPROVED)
    baseline_parser.set_defaults(handler=cmd_baseline)

    compare_parser = commands.add_parser("compare")
    compare_parser.add_argument("--package", required=True, choices=sorted(ASSET_SUFFIXES))
    compare_parser.add_argument("--candidate", required=True, help="zip or directory being released")
    compare_parser.add_argument("--previous", required=True, help="the same package of the previous release")
    compare_parser.add_argument("--previous-tag", required=True)
    compare_parser.add_argument("--approved", default=DEFAULT_APPROVED)
    compare_parser.set_defaults(handler=cmd_compare)

    fetch_parser = commands.add_parser("fetch")
    fetch_parser.add_argument("--repo", required=True)
    fetch_parser.add_argument("--tag", required=True, help="release to download (the approved-changes baseline)")
    fetch_parser.add_argument("--dest", required=True)
    fetch_parser.add_argument("--skip", action="append", default=[], choices=sorted(ASSET_SUFFIXES))
    fetch_parser.add_argument("--expect-latest", action="store_true",
                              help="fail unless --tag is the latest published release other than --candidate-tag")
    fetch_parser.add_argument("--candidate-tag", default="")
    fetch_parser.set_defaults(handler=cmd_fetch)

    releases_parser = commands.add_parser("releases")
    releases_parser.add_argument("--repo", required=True)
    releases_parser.add_argument("--count", required=True, type=int, help="how many releases to print, newest first")
    releases_parser.add_argument("--candidate-tag", default="", help="a tag to leave out (the one being released)")
    releases_parser.set_defaults(handler=cmd_releases)

    options = parser.parse_args(argv)
    try:
        return options.handler(options)
    except ContentsError as error:
        print("package-contents: %s" % error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
