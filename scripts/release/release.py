#!/usr/bin/env python3
"""Engine releases: the release pull request, the version bump and the release manifest.

Used by .github/workflows/release.yml (see docs/manual/en/ for the user side and
docs/design/releases.md for the design). Only the Python standard library.

    release.py version                    prints the engine version (CMakeLists.txt)
    release.py check                      CMakeLists.txt and core/include/me/core/EngineVersion.h agree
    release.py plan                       is HEAD a release (its version has no tag yet)? -> GITHUB_OUTPUT
    release.py prepare-pr                 refreshes the branch release/next and the release pull request
    release.py notes <version>            the CHANGELOG.md section of a version (release notes)
    release.py manifest <version> <dir>   engine-release.json for the archives in <dir>

GitHub access (prepare-pr) uses GITHUB_TOKEN and GITHUB_REPOSITORY.
"""
from __future__ import annotations

import datetime as _dt
import hashlib
import json
import os
import re
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CMAKELISTS = ROOT / "CMakeLists.txt"
VERSION_HEADER = ROOT / "core" / "include" / "me" / "core" / "EngineVersion.h"
CHANGELOG = ROOT / "CHANGELOG.md"

RELEASE_BRANCH = "release/next"
SKIP_LABEL = "skip-changelog"
BUMP_LABELS = {"release:major": "major", "release:minor": "minor", "release:patch": "patch"}
DEFAULT_BUMP = "minor"
# The release manifest's format. Raised only when a change would break hubs that read it.
MANIFEST_SCHEMA = 1
MANIFEST_NAME = "engine-release.json"

_CMAKE_RE = re.compile(r"(project\(MultiEngine VERSION )(\d+\.\d+\.\d+)")
_HEADER_RE = re.compile(r'(kEngineVersion = ")(\d+\.\d+\.\d+)(")')
_ABI_RE = re.compile(r"kPackageAbiVersion = (\d+)")
_SECTION_RE = re.compile(r"^## \[(\d+\.\d+\.\d+)\]", re.M)


# ---------------------------------------------------------------------------- versions

def parse_version(text: str) -> tuple[int, int, int]:
    m = re.fullmatch(r"v?(\d+)\.(\d+)\.(\d+)", text.strip())
    if not m:
        raise ValueError(f"not a version: {text!r}")
    return int(m[1]), int(m[2]), int(m[3])


def bump(version: str, level: str) -> str:
    major, minor, patch = parse_version(version)
    if level == "major":
        return f"{major + 1}.0.0"
    if level == "minor":
        return f"{major}.{minor + 1}.0"
    if level == "patch":
        return f"{major}.{minor}.{patch + 1}"
    raise ValueError(f"unknown bump level: {level}")


def bump_level(labels: list[str]) -> str:
    """The release pull request's label decides; the biggest one wins when there are several."""
    levels = [BUMP_LABELS[l] for l in labels if l in BUMP_LABELS]
    for level in ("major", "minor", "patch"):
        if level in levels:
            return level
    return DEFAULT_BUMP


def cmake_version(text: str | None = None) -> str:
    m = _CMAKE_RE.search(text if text is not None else CMAKELISTS.read_text(encoding="utf-8"))
    if not m:
        raise SystemExit("ERROR: no 'project(MultiEngine VERSION x.y.z' in CMakeLists.txt")
    return m[2]


def header_version(text: str | None = None) -> str:
    m = _HEADER_RE.search(text if text is not None else VERSION_HEADER.read_text(encoding="utf-8"))
    if not m:
        raise SystemExit("ERROR: no 'kEngineVersion = \"x.y.z\"' in EngineVersion.h")
    return m[2]


def package_abi() -> int:
    m = _ABI_RE.search(VERSION_HEADER.read_text(encoding="utf-8"))
    if not m:
        raise SystemExit("ERROR: no kPackageAbiVersion in EngineVersion.h")
    return int(m[1])


def set_version(version: str) -> None:
    parse_version(version)
    for path, regex, repl in (
        (CMAKELISTS, _CMAKE_RE, lambda m: m[1] + version),
        (VERSION_HEADER, _HEADER_RE, lambda m: m[1] + version + m[3]),
    ):
        text = path.read_text(encoding="utf-8")
        new, n = regex.subn(repl, text, count=1)
        if n != 1:
            raise SystemExit(f"ERROR: version not found in {path}")
        path.write_bytes(new.encode("utf-8"))  # keep the file's line endings


# ---------------------------------------------------------------------------- changelog

def changelog_section(version: str, date: str, prs: list[dict]) -> str:
    lines = [f"## [{version}] - {date}", ""]
    if prs:
        for pr in prs:
            lines.append(f"- {pr['title'].strip()} (#{pr['number']})")
    else:
        lines.append("- Maintenance release.")
    return "\n".join(lines) + "\n"


def insert_section(changelog: str, section: str) -> str:
    """Puts the section above the newest one (after the file's introduction)."""
    m = _SECTION_RE.search(changelog)
    if not m:
        return changelog.rstrip("\n") + "\n\n" + section
    return changelog[: m.start()] + section + "\n" + changelog[m.start():]


def read_section(changelog: str, version: str) -> str | None:
    matches = list(_SECTION_RE.finditer(changelog))
    for i, m in enumerate(matches):
        if m[1] == version:
            end = matches[i + 1].start() if i + 1 < len(matches) else len(changelog)
            body = changelog[m.end():end]
            return body.split("\n", 1)[1].strip() if "\n" in body else ""
    return None


# ---------------------------------------------------------------------------- git and GitHub

def git(*args: str, check: bool = True) -> str:
    r = subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True)
    if check and r.returncode != 0:
        raise SystemExit(f"ERROR: git {' '.join(args)}: {r.stderr.strip()}")
    return r.stdout.strip()


def tag_exists(tag: str) -> bool:
    return bool(git("tag", "--list", tag))


def latest_release_tag() -> str | None:
    """The highest v<x.y.z> tag that is an ancestor of HEAD."""
    tags = [t for t in git("tag", "--merged", "HEAD", "--list", "v*").split() if re.fullmatch(r"v\d+\.\d+\.\d+", t)]
    return max(tags, key=parse_version) if tags else None


class GitHub:
    def __init__(self) -> None:
        self.token = os.environ.get("GITHUB_TOKEN", "")
        self.repo = os.environ.get("GITHUB_REPOSITORY", "")
        self.api = os.environ.get("GITHUB_API_URL", "https://api.github.com")
        if not self.token or not self.repo:
            raise SystemExit("ERROR: GITHUB_TOKEN and GITHUB_REPOSITORY are needed")

    def url(self, path: str) -> str:
        """The API URL of a path in this repository ("" is the repository itself: no trailing slash, which is a 404)."""
        if path.startswith("http"):
            return path
        base = f"{self.api}/repos/{self.repo}"
        return f"{base}/{path}" if path else base

    def request(self, method: str, path: str, body: dict | None = None):
        url = self.url(path)
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(url, data=data, method=method, headers={
            "Authorization": f"Bearer {self.token}",
            "Accept": "application/vnd.github+json",
            "X-GitHub-Api-Version": "2022-11-28",
            "User-Agent": "multi-engine-release",
        })
        try:
            with urllib.request.urlopen(req) as r:
                raw = r.read()
                return json.loads(raw) if raw else None
        except urllib.error.HTTPError as e:
            detail = e.read().decode(errors="replace")
            hint = ""
            if e.code == 403 and "pull request" in detail.lower():
                hint = ("\nEnable Settings > Actions > General > 'Allow GitHub Actions to create and approve "
                        "pull requests' in the repository.")
            raise SystemExit(f"ERROR: GitHub {method} {path}: {e.code} {detail}{hint}")

    def merged_prs(self, commits: list[str], new: set[str], since: str) -> list[dict]:
        """The pull requests merged into the default branch since a release, oldest first: those that brought `commits` (the
        branch's own), and those whose last commit is among `new` (every commit since the release, made after `since`). Several
        pull requests can come in through one that joins their branches: GitHub marks each as merged, but names only the
        joint one for all of their commits."""
        seen: dict[int, dict] = {}
        for sha in commits:
            for pr in self.request("GET", f"commits/{sha}/pulls") or []:
                if pr.get("merged_at") and pr["number"] not in seen:
                    seen[pr["number"]] = pr
        after = _dt.datetime.fromisoformat(since)
        page = 1
        while True:
            q = urllib.parse.urlencode({"state": "closed", "sort": "updated", "direction": "desc", "per_page": 100, "page": page})
            prs = self.request("GET", f"pulls?{q}") or []
            for pr in prs:
                if pr.get("merged_at") and pr["head"]["sha"] in new:
                    seen.setdefault(pr["number"], pr)
            # (merged after the release: updated after it too)
            if len(prs) < 100 or _dt.datetime.fromisoformat(prs[-1]["updated_at"].replace("Z", "+00:00")) < after:
                break
            page += 1
        return sorted(seen.values(), key=lambda p: (p["merged_at"], p["number"]))

    def open_release_pr(self) -> dict | None:
        owner = self.repo.split("/")[0]
        q = urllib.parse.urlencode({"state": "open", "head": f"{owner}:{RELEASE_BRANCH}"})
        prs = self.request("GET", f"pulls?{q}") or []
        return prs[0] if prs else None


# ---------------------------------------------------------------------------- commands

def cmd_version(_args: list[str]) -> int:
    print(cmake_version())
    return 0


def cmd_check(_args: list[str]) -> int:
    a, b = cmake_version(), header_version()
    if a != b:
        print(f"ERROR: CMakeLists.txt says {a}, EngineVersion.h says {b}", file=sys.stderr)
        return 1
    print(f"engine version {a}")
    return 0


def write_outputs(**values: str) -> None:
    out = os.environ.get("GITHUB_OUTPUT")
    lines = [f"{k}={v}" for k, v in values.items()]
    if out:
        with open(out, "a", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
    print("\n".join(lines))


def cmd_plan(_args: list[str]) -> int:
    """A commit is a release when its version has no tag yet: merging the release pull request is what
    changes the version. Every other push to the default branch refreshes the release pull request."""
    if cmd_check([]) != 0:
        return 1
    version = cmake_version()
    tag = f"v{version}"
    write_outputs(release="false" if tag_exists(tag) else "true", version=version, tag=tag)
    return 0


def cmd_prepare_pr(_args: list[str]) -> int:
    gh = GitHub()
    current = cmake_version()
    last = latest_release_tag()
    if last is None or not tag_exists(f"v{current}"):
        print(f"v{current} is not released yet: no release pull request until it is.")
        return 0
    # first parents only: on the default branch those are the merge (or squash) commits of pull requests
    commits = git("rev-list", "--first-parent", f"{last}..HEAD").split()
    new = set(git("rev-list", f"{last}..HEAD").split())
    since = git("log", "-1", "--format=%cI", last)
    prs = [p for p in gh.merged_prs(commits, new, since)
           if p["head"]["ref"] != RELEASE_BRANCH
           and SKIP_LABEL not in [l["name"] for l in p.get("labels", [])]]
    if not commits:
        print(f"Nothing merged since {last}.")
        return 0
    existing = gh.open_release_pr()

    labels = [l["name"] for l in existing.get("labels", [])] if existing else []
    level = bump_level(labels)
    version = bump(current, level)
    date = _dt.date.today().isoformat()

    git("config", "user.name", "github-actions[bot]")
    git("config", "user.email", "41898282+github-actions[bot]@users.noreply.github.com")
    git("checkout", "-B", RELEASE_BRANCH, "HEAD")
    set_version(version)
    text = CHANGELOG.read_text(encoding="utf-8") if CHANGELOG.exists() else ""
    CHANGELOG.write_bytes(insert_section(text, changelog_section(version, date, prs)).encode("utf-8"))
    git("add", str(CMAKELISTS), str(VERSION_HEADER), str(CHANGELOG))
    git("commit", "-m", f"Release v{version}")
    git("push", "--force", "origin", f"{RELEASE_BRANCH}:{RELEASE_BRANCH}")

    changes = "\n".join(f"- {p['title'].strip()} (#{p['number']})" for p in prs) or "- (no pull requests, direct commits only)"
    body = (
        f"Merging this pull request releases **Multi Engine {version}** (a `{level}` bump from {current}).\n\n"
        f"After the merge the release workflow builds the engine for Windows and Linux, tags `v{version}` and "
        f"publishes a GitHub Release with the archives and `{MANIFEST_NAME}`, which the hub reads.\n\n"
        f"## Changes since {last}\n\n{changes}\n\n"
        "## How to steer it\n\n"
        "- Add the label `release:patch` or `release:major` to this pull request to change the bump "
        f"(default: `{DEFAULT_BUMP}`); the next push to `main` updates it. Re-run the Release workflow to update it now.\n"
        f"- A pull request labelled `{SKIP_LABEL}` stays out of the list.\n"
        "- The branch is rewritten on every push to `main`: edit the change list in `CHANGELOG.md` on this branch "
        "only right before merging.\n\n"
        "This branch is pushed by GitHub Actions, so CI does not run on it; the release build is the check.\n"
    )
    title = f"Release v{version}"
    if existing:
        gh.request("PATCH", f"pulls/{existing['number']}", {"title": title, "body": body})
        print(f"Updated release pull request #{existing['number']}: {title}")
    else:
        default = gh.request("GET", "")["default_branch"]
        pr = gh.request("POST", "pulls", {"title": title, "head": RELEASE_BRANCH, "base": default, "body": body})
        print(f"Opened release pull request #{pr['number']}: {title}")
    return 0


def cmd_notes(args: list[str]) -> int:
    if len(args) != 1:
        raise SystemExit("usage: release.py notes <version>")
    text = CHANGELOG.read_text(encoding="utf-8") if CHANGELOG.exists() else ""
    section = read_section(text, args[0])
    print(section if section else f"Multi Engine {args[0]}.")
    return 0


# archive name -> platform: MultiEngine-<version>-<platform>.<zip|tar.gz>
def archive_platform(name: str, version: str) -> str | None:
    m = re.fullmatch(rf"MultiEngine-{re.escape(version)}-([a-z0-9]+-[a-z0-9_]+)\.(zip|tar\.gz)", name)
    return m[1] if m else None


def build_manifest(version: str, files: list[Path], commit: str, date: str, abi: int) -> dict:
    assets = []
    for f in sorted(files, key=lambda p: p.name):
        platform = archive_platform(f.name, version)
        if not platform:
            continue
        sha = hashlib.sha256()
        with open(f, "rb") as fh:
            for chunk in iter(lambda: fh.read(1 << 20), b""):
                sha.update(chunk)
        assets.append({
            "platform": platform,
            "file": f.name,
            "root": f"MultiEngine-{version}-{platform}",
            "size": f.stat().st_size,
            "sha256": sha.hexdigest(),
            "editor": "bin/editor.exe" if platform.startswith("windows") else "bin/editor",
        })
    return {
        "schema": MANIFEST_SCHEMA,
        "name": "Multi Engine",
        "version": version,
        "tag": f"v{version}",
        "commit": commit,
        "date": date,
        "packageAbi": abi,
        "requirements": {"dotnet": "11.0", "vulkan": "1.3"},
        "assets": assets,
    }


def cmd_manifest(args: list[str]) -> int:
    if len(args) != 2:
        raise SystemExit("usage: release.py manifest <version> <dir>")
    version, folder = args[0], Path(args[1])
    files = [p for p in folder.iterdir() if p.is_file()]
    commit = os.environ.get("GITHUB_SHA") or git("rev-parse", "HEAD")
    date = _dt.datetime.now(_dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    manifest = build_manifest(version, files, commit, date, package_abi())
    if not manifest["assets"]:
        raise SystemExit(f"ERROR: no MultiEngine-{version}-<platform> archives in {folder}")
    (folder / MANIFEST_NAME).write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(manifest, indent=2))
    return 0


COMMANDS = {
    "version": cmd_version,
    "check": cmd_check,
    "plan": cmd_plan,
    "prepare-pr": cmd_prepare_pr,
    "notes": cmd_notes,
    "manifest": cmd_manifest,
}


def main(argv: list[str]) -> int:
    if not argv or argv[0] not in COMMANDS:
        print(__doc__)
        return 2
    return COMMANDS[argv[0]](argv[1:])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
