#!/usr/bin/env python3
"""fake-gh-promote.py — stands in for `gh` in tests/bats/release_promote.bats.

Serves what `release-gate.py promote` reads from one JSON file, the "world", and applies
the one write it makes to that file, so a test can look at the world afterwards.

  FAKE_GH_WORLD   the world file:
                    releases     list, as the REST API serves them (id, tag_name, draft,
                                 prerelease, published_at, assets[id, name, digest, size])
                    tags         tag name -> {"sha", "type"} (what git/ref/tags answers)
                    tag_objects  sha -> {"sha", "type"} (what git/tags answers for a nested tag)
                    issues       open issues (number, title, body, labels[], user, pull_request?)
                    runs         runs of release.yml (id, head_branch, head_sha)
                    jobs         run id -> jobs (name, conclusion, completed_at, run_attempt?);
                                 without `filter=all` only the newest attempt's jobs are served
                    asset_files  asset id -> path of the bytes that asset serves
                    attested     sha256 of a file -> {"ref", "commit", "workflow"}
  FAKE_GH_STATE   directory for the logs: `calls.log` (every argv), `patches.log` (every write).
  FAKE_GH_AFTER   "<substring>::<file>": after the first call whose arguments contain the
                  substring, the world is replaced by that file (something changed meanwhile).
  FAKE_GH_PATCH   "ignore": the write is logged and changes nothing. "fail": it changes the
                  world and then exits 1 (the answer was lost). "damage=<file>": after the
                  write the world is replaced by that file.
  FAKE_GH_DOWN_AFTER_PATCH  set: the first PATCH is carried out, and every call after it exits 1.
  FAKE_GH_FAIL_ON substring of the arguments: that call exits 1.
"""
import hashlib
import json
import os
import shutil
import sys
from urllib.parse import parse_qs, urlsplit


def load():
    with open(os.environ["FAKE_GH_WORLD"], encoding="utf-8") as handle:
        return json.load(handle)


def save(world):
    with open(os.environ["FAKE_GH_WORLD"], "w", encoding="utf-8") as handle:
        json.dump(world, handle)


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        digest.update(handle.read())
    return digest.hexdigest()


def option(args, name):
    return args[args.index(name) + 1] if name in args and args.index(name) + 1 < len(args) else None


def attestation(args, world):
    if args[:1] != ["verify"] or len(args) < 2:
        sys.stderr.write("fake-gh: only `attestation verify <file>` is implemented\n")
        return 2
    record = world.get("attested", {}).get(sha256(args[1]))
    if record is None:
        sys.stderr.write("fake-gh: no attestations found for subject\n")
        return 1
    # What is not asked for is not checked, as with the real command.
    asked = {"ref": option(args, "--source-ref"), "commit": option(args, "--source-digest"),
             "workflow": option(args, "--signer-workflow")}
    for key, value in asked.items():
        if value is not None and record.get(key) != value:
            sys.stderr.write("fake-gh: verification failed: %s is %s, expected %s\n" % (key, record.get(key), value))
            return 1
    if option(args, "--repo") is None:
        sys.stderr.write("fake-gh: --repo or --owner is required\n")
        return 2
    return 0


def patch(args, route, world, state):
    with open(os.path.join(state, "patches.log"), "a", encoding="utf-8") as log:
        log.write(" ".join(args) + "\n")
    mode = os.environ.get("FAKE_GH_PATCH", "")
    if mode == "ignore":
        return 0
    release_id = int(route.rsplit("/", 1)[1])
    fields = {}
    for index, arg in enumerate(args):
        if arg in ("-F", "-f") and index + 1 < len(args) and "=" in args[index + 1]:
            key, value = args[index + 1].split("=", 1)
            fields[key] = {"true": True, "false": False}.get(value, value) if arg == "-F" else value
    for release in world["releases"]:
        if release["id"] == release_id:
            for key in ("prerelease", "draft", "tag_name"):
                if key in fields:
                    release[key] = fields[key]
    save(world)
    if mode.startswith("damage="):
        shutil.copyfile(mode[len("damage="):], os.environ["FAKE_GH_WORLD"])
    if mode == "fail":
        sys.stderr.write("fake-gh: HTTP 502\n")
        return 1
    return 0


def api(args, world, state):
    path = args[-1]
    parts = urlsplit(path)
    query = parse_qs(parts.query)
    route = parts.path
    if "-X" in args:
        if option(args, "-X") != "PATCH" or "/releases/" not in route:
            sys.stderr.write("fake-gh: unexpected write %s\n" % " ".join(args))
            return 1
        return patch(args, route, world, state)
    per_page = int(query.get("per_page", ["30"])[0])
    page = int(query.get("page", ["1"])[0])

    def paged(items):
        return items[(page - 1) * per_page: page * per_page]

    segments = route.split("/")
    if "/releases/assets/" in route:
        source = world.get("asset_files", {}).get(segments[-1])
        if source is None:
            sys.stderr.write("fake-gh: HTTP 404\n")
            return 1
        with open(source, "rb") as handle:
            sys.stdout.buffer.write(handle.read())
        return 0
    if route.endswith("/releases"):
        body = paged(world["releases"])
    elif "/releases/" in route:
        found = [release for release in world["releases"] if str(release["id"]) == segments[-1]]
        if not found:
            sys.stderr.write("fake-gh: HTTP 404\n")
            return 1
        body = found[0]
    elif route.endswith("/actions/workflows/release.yml/runs"):
        listed = world.get("runs", [])
        body = {"workflow_runs": paged(listed), "total_count": len(listed)}
    elif "/actions/runs/" in route and route.endswith("/jobs"):
        listed = world.get("jobs", {}).get(segments[-2], [])
        if query.get("filter", ["latest"])[0] != "all" and listed:
            # As GitHub does: without filter=all only the jobs of the newest attempt are listed.
            newest = max(job.get("run_attempt", 1) for job in listed)
            listed = [job for job in listed if job.get("run_attempt", 1) == newest]
        body = {"jobs": paged(listed), "total_count": len(listed)}
    elif "/git/ref/tags/" in route:
        target = world.get("tags", {}).get(segments[-1])
        if target is None:
            sys.stderr.write("fake-gh: HTTP 404\n")
            return 1
        body = {"ref": "refs/tags/" + segments[-1], "object": target}
    elif "/git/tags/" in route:
        target = world.get("tag_objects", {}).get(segments[-1])
        if target is None:
            sys.stderr.write("fake-gh: HTTP 404\n")
            return 1
        body = {"object": target}
    elif route.endswith("/issues"):
        listed = world.get("issues", [])
        if "creator" in query:
            listed = [issue for issue in listed if (issue.get("user") or {}).get("login") == query["creator"][0]]
        body = paged(listed)
    else:
        sys.stderr.write("fake-gh: unexpected path %s\n" % path)
        return 1
    sys.stdout.write(json.dumps(body))
    return 0


def main(argv):
    state = os.environ["FAKE_GH_STATE"]
    line = " ".join(argv)
    with open(os.path.join(state, "calls.log"), "a", encoding="utf-8") as log:
        log.write(line + "\n")
    if os.environ.get("FAKE_GH_DOWN_AFTER_PATCH") and os.path.exists(os.path.join(state, "patched")):
        sys.stderr.write("fake-gh: HTTP 502\n")
        return 1
    if "PATCH" in argv and os.environ.get("FAKE_GH_DOWN_AFTER_PATCH"):
        open(os.path.join(state, "patched"), "w").close()
    fail_on = os.environ.get("FAKE_GH_FAIL_ON")
    if fail_on and fail_on in line:
        sys.stderr.write("fake-gh: HTTP 500\n")
        return 1
    world = load()
    if argv[:1] == ["api"]:
        code = api(argv[1:], world, state)
    elif argv[:1] == ["attestation"]:
        code = attestation(argv[1:], world)
    else:
        sys.stderr.write("fake-gh: only `api` and `attestation` are implemented\n")
        return 2
    after = os.environ.get("FAKE_GH_AFTER")
    marker = os.path.join(state, "after-done")
    if after and not os.path.exists(marker):
        needle, _, replacement = after.partition("::")
        if needle in line:
            shutil.copyfile(replacement, os.environ["FAKE_GH_WORLD"])
            open(marker, "w").close()
    return code


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
