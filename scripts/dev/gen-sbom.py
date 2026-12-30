#!/usr/bin/env python3
# scripts/dev/gen-sbom.py — emit a CycloneDX SBOM from the FetchContent pin set.
#
# Closes the "no SBOM" half of the Tier-6 supply-chain gap
# (docs/security/DEEPER_AUDIT_PLAYBOOK.md target 31; the OSV/SBOM lane, item 4
# of the tooling epic in docs/self-improvement/categories/tooling.md).
#
# Why hand-author instead of run Syft/Trivy over build/_deps?
#   Smatchet has NO package-manager lockfile: every third-party dependency is a
#   CMake `FetchContent_Declare` pinned by an immutable `GIT_TAG <sha>` (plus the
#   json, libcurl and Lua archives, pinned by sha256). A source-tree scanner would have to
#   first `configure` the project — which clones ~13 repos over the network and
#   is slow/flaky in CI — and would still only recover versions from whatever
#   metadata each upstream happens to ship. The pin set in the CMake files IS the
#   authoritative bill of materials, so we read it directly. CMake stays the
#   single source of truth; this generator only reflects it (no separate manifest
#   to drift).
#
# Output: CycloneDX 1.5 JSON on stdout (or --output <path>). Each component
# carries the git commit both in its purl and in a `smatchet:git-commit`
# property so scripts/dev/osv-scan.py can query OSV.dev by commit — the precise
# match key for source deps pinned by SHA (see that script's header).
#
# Usage:
#   python3 scripts/dev/gen-sbom.py [--output sbom.cdx.json] [--repo-root .]
#
# Pure stdlib — no third-party imports, runs anywhere Python 3.8+ is present.

import argparse
import datetime
import json
import re
import sys
import uuid
from pathlib import Path

# CMake files that declare pinned third-party dependencies. Kept explicit (not a
# glob) so a new deps-bearing CMake file is a conscious add here — the SBOM must
# never silently miss a fetch site.
CMAKE_DEP_FILES = [
    "CMakeLists.txt",
    "cmake/ImGuiTestEngine.cmake",
    "tests/CMakeLists.txt",
]

_RE_REPO = re.compile(r"GIT_REPOSITORY\s+(\S+)")
# 40-hex git SHA + optional trailing "# comment" (the repo's pin convention:
#   GIT_TAG <sha>  # <name> <version>).
_RE_TAG = re.compile(r"GIT_TAG\s+([0-9a-fA-F]{40})\b\s*(?:#\s*(.*?)\s*)?$")
# Fallback: a "# v1.2.3 ..." version comment on a line ABOVE a bare GIT_TAG
# (Dear ImGui pins to a docking-branch commit with the version noted above it).
_RE_VER_COMMENT = re.compile(r"#\s*(v?\d[\w.\-]*)")


def _owner_repo(url: str):
    """github.com/<owner>/<repo>(.git) -> (owner, repo) or (None, None)."""
    m = re.search(r"github\.com[/:]([^/]+)/([^/]+?)(?:\.git)?$", url.strip())
    if not m:
        return None, None
    return m.group(1), m.group(2)


def parse_git_deps(root: Path):
    """Pair each GIT_REPOSITORY with the GIT_TAG that follows it, in file order.

    Within a FetchContent_Declare the repository always precedes its tag, and no
    stray GIT_TAG appears without a preceding repository, so an order-preserving
    walk pairs them unambiguously across single- and multi-line declarations.
    """
    deps = []
    for rel in CMAKE_DEP_FILES:
        path = root / rel
        if not path.exists():
            print(f"gen-sbom: WARNING — {rel} not found; skipping", file=sys.stderr)
            continue
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        pending_repo = None
        pending_repo_line = -1
        for i, line in enumerate(lines):
            mr = _RE_REPO.search(line)
            if mr:
                pending_repo = mr.group(1)
                pending_repo_line = i
                # No `continue`: the single-line declaration form puts
                # GIT_REPOSITORY and GIT_TAG on the SAME line, so fall through to
                # the tag check below.
            mt = _RE_TAG.search(line)
            if mt and pending_repo is not None:
                commit = mt.group(1)
                comment = (mt.group(2) or "").strip()
                if not comment:
                    # Look back a few lines for a version comment (ImGui shape).
                    for j in range(i - 1, max(pending_repo_line - 1, i - 5), -1):
                        mv = _RE_VER_COMMENT.search(lines[j])
                        if mv:
                            comment = mv.group(1)
                            break
                owner, repo = _owner_repo(pending_repo)
                # Human name: prefer the leading token of the pin comment when it
                # is not itself a version; else the repo basename.
                name = repo or "unknown"
                version = comment or commit[:12]
                if comment:
                    toks = comment.split()
                    if toks and not re.match(r"^v?\d", toks[0]):
                        name = toks[0]
                        version = " ".join(toks[1:]) or commit[:12]
                deps.append({
                    "name": name,
                    "version": version,
                    "repo_url": pending_repo,
                    "owner": owner,
                    "repo": repo,
                    "commit": commit,
                    "source_file": rel,
                })
                pending_repo = None
    return deps


# Pinned as release archives, not git refs: libcurl (cpr 1.9.2 would otherwise bundle its own 2021
# copy) and nlohmann/json (a clone is 331 MB for a header-only library). The three pin values of each
# live in one CMake file and are read from there, so the bill of materials cannot drift from what is
# built. Component name, CMake variable prefix, owner, repo, and what the version starts with.
ARCHIVE_PIN_FILE = "cmake/SmatchetThirdParty.cmake"
ARCHIVE_PINS = [
    ("json", "SMATCHET_JSON", "nlohmann", "json", "v"),
    ("curl", "SMATCHET_CURL", "curl", "curl", ""),
]

# SQLite ships inside SQLiteCpp as the amalgamation, with no pin of its own. The version is read
# from the fetched header when the tree has been configured and must match the table below, so a
# SQLiteCpp bump that changes SQLite cannot leave a stale entry behind. The commit is the
# `version-<x.y.z>` tag of https://github.com/sqlite/sqlite, the key the OSV scan matches on.
SQLITE_BUNDLED_VERSION = "3.53.4"
SQLITE_BUNDLED_COMMIT = "b09c88c14082339b66c7b7158d609a771e64ca69"
SQLITE_HEADER = ".fetchcontent-src/sqlitecpp-src/sqlite3/sqlite3.h"
_RE_SQLITE_VERSION = re.compile(r'^#define\s+SQLITE_VERSION\s+"([\d.]+)"', re.M)


class PinError(Exception):
    """A pin the bill of materials must carry could not be read, or disagrees with the tree."""


def parse_archive_pins(root: Path):
    """The dependencies of ARCHIVE_PINS. Raises PinError when any of a pin's three values is missing:
    a bill of materials that silently omitted the HTTP stack or the JSON parser would be worse than none."""
    path = root / ARCHIVE_PIN_FILE
    if not path.exists():
        raise PinError(f"{ARCHIVE_PIN_FILE} not found")
    text = path.read_text(encoding="utf-8", errors="replace")
    deps = []
    for name, prefix, owner, repo, version_prefix in ARCHIVE_PINS:
        version = re.search(rf'^set\({prefix}_VERSION\s+"(\d+\.\d+\.\d+)"\)', text, re.M)
        sha256 = re.search(rf'^set\({prefix}_SHA256\s+"([0-9a-f]{{64}})"\)', text, re.M)
        commit = re.search(rf'^set\({prefix}_GIT_COMMIT\s+"([0-9a-f]{{40}})"\)', text, re.M)
        if not (version and sha256 and commit):
            raise PinError(f"{ARCHIVE_PIN_FILE}: {prefix}_VERSION / _SHA256 / _GIT_COMMIT not all present")
        deps.append({
            "name": name,
            "version": version_prefix + version.group(1),
            "repo_url": f"https://github.com/{owner}/{repo}",
            "owner": owner,
            "repo": repo,
            "commit": commit.group(1),
            "sha256": sha256.group(1),
            "source_file": ARCHIVE_PIN_FILE,
        })
    return deps


def sqlite_dep(root: Path):
    """SQLite as bundled by SQLiteCpp. Raises PinError when a fetched header disagrees with the
    recorded version; with no fetched tree (the usual CI case) the recorded version is used."""
    header = root / SQLITE_HEADER
    if header.exists():
        found = _RE_SQLITE_VERSION.search(header.read_text(encoding="utf-8", errors="replace"))
        if not found or found.group(1) != SQLITE_BUNDLED_VERSION:
            seen = found.group(1) if found else "unreadable"
            raise PinError(f"bundled SQLite is {seen}, gen-sbom.py records {SQLITE_BUNDLED_VERSION}: "
                           "update SQLITE_BUNDLED_VERSION and SQLITE_BUNDLED_COMMIT")
    return {
        "name": "sqlite",
        "version": SQLITE_BUNDLED_VERSION,
        "repo_url": "https://github.com/sqlite/sqlite",
        "owner": "sqlite",
        "repo": "sqlite",
        "commit": SQLITE_BUNDLED_COMMIT,
        "source_file": "CMakeLists.txt (inside SQLiteCpp)",
    }


def supplemental_deps():
    """Deps NOT declared as git FetchContent — hand-tracked, kept in lockstep
    with CMakeLists.txt by review (each carries its source-line note)."""
    return [
        {
            # Source/Core/ThirdParty/stb: single-header image decoder and PNG writer, vendored.
            # Versions are the ones in each header's first line. No commit is recorded, so the
            # OSV scan lists these as unscanned; they decode attacker-supplied image bytes and
            # are covered by size and dimension caps applied before the decode.
            "name": "stb_image",
            "version": "2.30",
            "repo_url": "https://github.com/nothings/stb",
            "owner": "nothings",
            "repo": "stb",
            "commit": None,
            "source_file": "Source/Core/ThirdParty/stb/stb_image.h",
        },
        {
            "name": "stb_image_write",
            "version": "1.16",
            "repo_url": "https://github.com/nothings/stb",
            "owner": "nothings",
            "repo": "stb",
            "commit": None,
            "source_file": "Source/Core/ThirdParty/stb/stb_image_write.h",
        },
        {
            # Source/Core/ThirdParty/ImGuiColorTextEdit: vendored text editor widget, modified
            # in-tree (no upstream version to cite).
            "name": "ImGuiColorTextEdit",
            "version": "vendored",
            "repo_url": "https://github.com/BalazsJako/ImGuiColorTextEdit",
            "owner": "BalazsJako",
            "repo": "ImGuiColorTextEdit",
            "commit": None,
            "source_file": "Source/Core/ThirdParty/ImGuiColorTextEdit",
        },
        {
            # CMakeLists.txt ~L720-777: plain-HTTP tarball, TOFU-pinned by sha256
            # (lua.org publishes no git ref / no checksum companion).
            "name": "lua",
            "version": "5.3.6",
            "repo_url": "https://www.lua.org/ftp/lua-5.3.6.tar.gz",
            "owner": None,
            "repo": None,
            "commit": None,
            "sha256": "fc5fd69bb8736323f026672b1b7235da613d7177e72558893a0bdcd320466d60",
            "source_file": "CMakeLists.txt",
        },
        {
            # Source/Core/CMakeLists.txt (include dirs) + Source/Standalone/CMakeLists.txt
            # (TTF copy): vendored Font Awesome 6 icon-name header
            # (zlib) + optional Solid TTF (SIL OFL 1.1). Font asset — carried for
            # SBOM completeness; not a code-execution CVE surface.
            "name": "fontawesome",
            "version": "6",
            "repo_url": "https://github.com/FortAwesome/Font-Awesome",
            "owner": "FortAwesome",
            "repo": "Font-Awesome",
            "commit": None,
            "source_file": "Source/Core/CMakeLists.txt",
        },
    ]


def to_cyclonedx(deps, app_version="0.0.0"):
    now = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    components = []
    for d in deps:
        purl = None
        # A package URL names an exact upstream revision, so only a component pinned to a commit
        # gets one. A vendored copy is identified by its name and version alone.
        if d.get("owner") and d.get("repo") and d.get("commit"):
            purl = f"pkg:github/{d['owner']}/{d['repo']}@{d['commit']}"
        props = [{"name": "smatchet:source-file", "value": d["source_file"]}]
        if d.get("commit"):
            props.append({"name": "smatchet:git-commit", "value": d["commit"]})
        comp = {
            "type": "library",
            "bom-ref": purl or f"smatchet:{d['name']}@{d['version']}",
            "name": d["name"],
            "version": str(d["version"]),
            "scope": "required",
            "externalReferences": [
                {"type": "vcs", "url": d["repo_url"]},
            ],
            "properties": props,
        }
        if purl:
            comp["purl"] = purl
        if d.get("sha256"):
            comp["hashes"] = [{"alg": "SHA-256", "content": d["sha256"]}]
        components.append(comp)

    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "serialNumber": f"urn:uuid:{uuid.uuid4()}",
        "version": 1,
        "metadata": {
            "timestamp": now,
            "tools": [{"vendor": "Smatchet", "name": "gen-sbom.py", "version": "1"}],
            "component": {
                "type": "application",
                "bom-ref": "pkg:github/alexandrosk0/Smatchet",
                "name": "Smatchet",
                "version": app_version,
            },
        },
        "components": components,
    }


def main():
    ap = argparse.ArgumentParser(description="Emit a CycloneDX SBOM from the CMake FetchContent pin set.")
    ap.add_argument("--output", "-o", help="Write to this path instead of stdout.")
    ap.add_argument("--repo-root", default=None, help="Repo root (default: two levels up from this script).")
    ap.add_argument("--app-version", default="0.0.0",
                    help="Version of the application this bill of materials describes (the release tag).")
    args = ap.parse_args()

    root = Path(args.repo_root) if args.repo_root else Path(__file__).resolve().parents[2]
    try:
        deps = parse_git_deps(root) + parse_archive_pins(root) + [sqlite_dep(root)] + supplemental_deps()
    except PinError as e:
        print(f"gen-sbom: ERROR — {e}", file=sys.stderr)
        return 2
    if not deps:
        print("gen-sbom: ERROR — no dependencies parsed (CMake layout changed?)", file=sys.stderr)
        return 2

    sbom = to_cyclonedx(deps, args.app_version)
    text = json.dumps(sbom, indent=2)
    if args.output:
        Path(args.output).write_text(text + "\n", encoding="utf-8")
        print(f"gen-sbom: wrote {len(deps)} components -> {args.output}", file=sys.stderr)
    else:
        print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
