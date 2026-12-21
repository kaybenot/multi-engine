#!/usr/bin/env python3
"""Checks the registry's index.json: the same rules as the engine (validatePackageRegistry in
core/src/packages/PackageRegistry.cpp), and with --download every new or changed version: the archive
is downloaded, its SHA-256 compared, it is unpacked safely and its package.json and signature checked.

  validate.py index.json                        rules only
  validate.py index.json --download [--base <old index.json>]
                                                also the release files (only versions not in the old index)
"""
import hashlib
import io
import json
import re
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import package_signature  # noqa: E402

ID = re.compile(r"^[a-z0-9_-]+(\.[a-z0-9_-]+)*$")
VERSION = re.compile(r"^(\d+)\.(\d+)\.(\d+)([-+].*)?$")
HEX64 = re.compile(r"^[0-9a-f]{64}$")
MAX_ARCHIVE = 512 * 1024 * 1024


def rules(index) -> list:
    errors = []
    if not isinstance(index, dict):
        return ["the index is not a JSON object"]
    if index.get("schema") != 1:
        errors.append('"schema" must be 1')
    packages = index.get("packages")
    if not isinstance(packages, list):
        return errors + ['"packages" must be an array']
    ids, previous = set(), ""
    for p in packages:
        if not isinstance(p, dict):
            errors.append('every entry of "packages" must be an object')
            continue
        pid = p.get("id", "") if isinstance(p.get("id"), str) else ""
        where = f"package {pid or '?'}"
        if not ID.match(pid) or len(pid) > 100:
            errors.append(f"{where}: invalid id (lowercase letters, digits, '-', '_', dots between parts)")
        if pid.startswith("me."):
            errors.append(f'{where}: ids starting with "me." are reserved for engine packages')
        if pid in ids:
            errors.append(f"{where}: listed twice")
        ids.add(pid)
        if previous and pid.encode() < previous.encode():
            errors.append(f"{where}: keep packages sorted by id (after {previous})")
        previous = pid
        for key in ("displayName", "description", "author", "license", "repository"):
            if not isinstance(p.get(key), str) or not p.get(key):
                errors.append(f'{where}: "{key}" is missing')
        repository = p.get("repository", "") if isinstance(p.get("repository"), str) else ""
        if repository and not repository.startswith("https://"):
            errors.append(f'{where}: "repository" must be an https URL')
        doc = p.get("documentation", "")
        if doc and (not isinstance(doc, str) or not doc.startswith("https://")):
            errors.append(f'{where}: "documentation" must be an https URL')
        key = p.get("publicKey", "")
        if not isinstance(key, str) or not key.startswith("ed25519:") or not HEX64.match(key[8:].lower()) or len(key) != 72:
            errors.append(f'{where}: "publicKey" must be "ed25519:<64 hex digits>"')
        versions = p.get("versions")
        if not isinstance(versions, list) or not versions:
            errors.append(f'{where}: "versions" must list at least one version')
            continue
        seen = set()
        repo = repository.rstrip("/")
        for v in versions:
            version = v.get("version", "") if isinstance(v, dict) and isinstance(v.get("version"), str) else ""
            vw = f"{where} {version or '?'}"
            if not VERSION.match(version):
                errors.append(f'{vw}: "version" must be major.minor.patch')
            if version in seen:
                errors.append(f"{vw}: listed twice")
            seen.add(version)
            if not isinstance(v, dict):
                continue
            if not v.get("engine"):
                errors.append(f'{vw}: "engine" (the engine versions it works with, e.g. "^0.5.0") is missing')
            url = v.get("url", "") if isinstance(v.get("url"), str) else ""
            if not url.startswith("https://") or not url.endswith(".tar.gz"):
                errors.append(f'{vw}: "url" must be an https URL of a .tar.gz archive')
            if repo.startswith("https://github.com/") and not url.startswith(repo + "/releases/download/"):
                errors.append(f'{vw}: "url" must be a release file of {repo} ({repo}/releases/download/...)')
            if not isinstance(v.get("sha256"), str) or not HEX64.match(v.get("sha256", "")):
                errors.append(f'{vw}: "sha256" must be 64 lowercase hex digits')
    return errors


def safe_extract(data: bytes, target: Path) -> Path:
    """unpacks a .tar.gz without links, absolute paths or '..'; returns the package folder"""
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as tar:
        for m in tar.getmembers():
            name = m.name
            if m.issym() or m.islnk() or m.isdev() or name.startswith("/") or ".." in Path(name).parts:
                raise ValueError(f"unsafe archive entry: {name}")
        tar.extractall(target)
    if (target / "package.json").exists():
        return target
    subdirs = [d for d in target.iterdir() if d.is_dir()]
    if len(subdirs) == 1 and (subdirs[0] / "package.json").exists():
        return subdirs[0]
    raise ValueError("no package.json at the archive's root (or in its one top folder)")


def check_release(package: dict, version: dict) -> list:
    where = f"package {package['id']} {version['version']}"
    req = urllib.request.Request(version["url"], headers={"User-Agent": "multi-engine-package-registry"})
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            data = r.read(MAX_ARCHIVE + 1)
    except Exception as e:  # noqa: BLE001
        return [f"{where}: cannot download {version['url']}: {e}"]
    if len(data) > MAX_ARCHIVE:
        return [f"{where}: the archive is larger than {MAX_ARCHIVE >> 20} MB"]
    digest = hashlib.sha256(data).hexdigest()
    if digest != version["sha256"]:
        return [f"{where}: the archive's SHA-256 is {digest}, the index says {version['sha256']}"]
    with tempfile.TemporaryDirectory() as tmp:
        try:
            folder = safe_extract(data, Path(tmp))
        except (ValueError, tarfile.TarError) as e:
            return [f"{where}: {e}"]
        try:
            manifest = json.loads((folder / "package.json").read_text(encoding="utf-8"))
        except ValueError:
            return [f"{where}: package.json is not valid JSON"]
        errors = []
        if manifest.get("id") != package["id"]:
            errors.append(f"{where}: package.json says id {manifest.get('id')}")
        if manifest.get("version") != version["version"]:
            errors.append(f"{where}: package.json says version {manifest.get('version')}")
        status, error = package_signature.verify(folder, package["publicKey"])
        if status != "valid":
            errors.append(f"{where}: the package must be signed with {package['publicKey']} ({status}{': ' + error if error else ''})")
        return errors


def changes(base: dict, index: dict) -> list:
    """what a pull request may not change: published versions, and a package's key (only the maintainer, by hand)"""
    errors = []
    new = {p["id"]: p for p in index["packages"]}
    for old in base.get("packages", []):
        p = new.get(old.get("id"))
        if p is None:
            continue  # a removed package: the maintainer's decision
        if old.get("publicKey") != p.get("publicKey"):
            errors.append(f"package {p['id']}: the publicKey changed - a new key needs the registry maintainer (see README)")
        versions = {v["version"]: v for v in p["versions"]}
        for v in old.get("versions", []):
            now = versions.get(v.get("version"))
            if now is not None and (now.get("url") != v.get("url") or now.get("sha256") != v.get("sha256")):
                errors.append(f"package {p['id']} {v.get('version')}: a published version never changes - release a new version")
    return errors


def main(argv: list) -> int:
    if not argv:
        print(__doc__, file=sys.stderr)
        return 2
    index_path = Path(argv[0])
    try:
        index = json.loads(index_path.read_text(encoding="utf-8"))
    except ValueError as e:
        print(f"ERROR: {index_path} is not valid JSON: {e}", file=sys.stderr)
        return 1
    errors = rules(index)
    base = {"packages": []}
    if "--base" in argv:
        base_path = Path(argv[argv.index("--base") + 1])
        if base_path.exists():
            base = json.loads(base_path.read_text(encoding="utf-8"))
    if not errors:
        errors += changes(base, index)
    if not errors and "--download" in argv:
        known = set()
        for p in base.get("packages", []):
            for v in p.get("versions", []):
                known.add((p.get("id"), p.get("publicKey"), v.get("version"), v.get("url"), v.get("sha256")))
        for p in index["packages"]:
            for v in p["versions"]:
                if (p["id"], p["publicKey"], v["version"], v["url"], v["sha256"]) in known:
                    continue
                print(f"checking {p['id']} {v['version']} ...")
                errors += check_release(p, v)
    for e in errors:
        print(e, file=sys.stderr)
    if errors:
        print(f"ERROR: {len(errors)} problem(s) in {index_path}", file=sys.stderr)
        return 1
    print(f"{index_path}: {len(index['packages'])} packages, OK")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
