#!/usr/bin/env python3
"""Signed Multi Engine packages, the same rules as the engine (core/include/me/packages/PackageSigning.h).

  package_signature.py verify <package folder> [ed25519:<public key>]
  package_signature.py sign <package folder>        (the secret key: ME_PACKAGE_SIGNING_KEY, 64 hex digits)

Needs the `cryptography` package (pip install cryptography).
"""
import hashlib
import json
import os
import sys
from pathlib import Path

SIGNATURE_FILE = "signature.json"
KEY_PREFIX = "ed25519:"


def repository_file(rel: str) -> bool:
    """belongs to the repository a package is developed in, not to the package: never signed, never packed"""
    return rel.split("/", 1)[0] in (".git", ".github") or rel in (".gitignore", ".gitattributes") or rel.endswith(".key")


def _ignored(rel: str) -> bool:
    if rel == SIGNATURE_FILE or repository_file(rel) or rel.endswith(".meta"):
        return True
    return rel.rsplit("/", 1)[-1] in (".DS_Store", "Thumbs.db")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def signed_files(folder: Path) -> dict:
    """relative path ('/') -> file, the files a signature covers"""
    files = {}
    for root, dirs, names in os.walk(folder):
        rel_root = Path(root).relative_to(folder).as_posix()
        if repository_file(rel_root):
            dirs[:] = []
            continue
        for name in names:
            path = Path(root) / name
            if path.is_symlink() or not path.is_file():
                continue
            rel = path.relative_to(folder).as_posix()
            if not _ignored(rel):
                files[rel] = path
    return files


def message(package_id: str, version: str, hashes: dict) -> bytes:
    text = "multi-engine package signature 1\n" + f"id {package_id}\n" + f"version {version}\n"
    for rel in sorted(hashes, key=lambda s: s.encode("utf-8")):
        text += f"{hashes[rel]} {rel}\n"
    return text.encode("utf-8")


def _manifest(folder: Path) -> dict:
    try:
        return json.loads((folder / "package.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}


def verify(folder: Path, expected_key: str = "") -> tuple:
    """(status, error): status is "unsigned", "valid" or "invalid" """
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey

    sig_path = folder / SIGNATURE_FILE
    if not sig_path.exists():
        return "unsigned", ""
    try:
        sig = json.loads(sig_path.read_text(encoding="utf-8"))
        assert isinstance(sig, dict) and sig.get("schema") == 1 and isinstance(sig.get("files"), dict)
    except (OSError, ValueError, AssertionError):
        return "invalid", "signature.json is not a package signature (schema 1)"
    key = sig.get("key", "")
    if not key.startswith(KEY_PREFIX) or len(key) != len(KEY_PREFIX) + 64:
        return "invalid", 'signature.json has no valid "key"'
    if expected_key and key != expected_key:
        return "invalid", f"signed with {key}, but {expected_key} is trusted for this package"
    manifest = _manifest(folder)
    package_id, version = manifest.get("id", ""), manifest.get("version", "0.0.0")
    if package_id != sig.get("id") or version != sig.get("version"):
        return "invalid", f"signature.json is for {sig.get('id')} {sig.get('version')}, the package is {package_id} {version}"
    listed = sig["files"]
    try:
        Ed25519PublicKey.from_public_bytes(bytes.fromhex(key[len(KEY_PREFIX):])).verify(
            bytes.fromhex(sig.get("signature", "")), message(package_id, version, listed))
    except (InvalidSignature, ValueError):
        return "invalid", "the signature does not match (signature.json was changed)"
    present = signed_files(folder)
    for rel in present:
        if rel not in listed:
            return "invalid", f"not signed: {rel}"
    for rel, digest in listed.items():
        if rel not in present and repository_file(rel) and (folder / rel).is_file() and not (folder / rel).is_symlink():
            present[rel] = folder / rel  # engine 0.6 signed them too
        if rel not in present:
            return "invalid", f"missing: {rel}"
        if sha256_file(present[rel]) != digest:
            return "invalid", f"changed: {rel}"
    return "valid", ""


def sign(folder: Path, seed_hex: str) -> str:
    """writes signature.json; returns the public key text"""
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

    manifest = _manifest(folder)
    if "id" not in manifest:
        raise SystemExit(f'ERROR: no package.json with an "id" in {folder}')
    private = Ed25519PrivateKey.from_private_bytes(bytes.fromhex(seed_hex.strip()))
    public = KEY_PREFIX + private.public_key().public_bytes_raw().hex()
    package_id, version = manifest["id"], manifest.get("version", "0.0.0")
    hashes = {rel: sha256_file(path) for rel, path in signed_files(folder).items()}
    signature = private.sign(message(package_id, version, hashes)).hex()
    doc = {"schema": 1, "id": package_id, "version": version, "key": public,
           "files": dict(sorted(hashes.items())), "signature": signature}
    (folder / SIGNATURE_FILE).write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
    return public


def main(argv: list) -> int:
    if len(argv) >= 2 and argv[0] == "verify":
        status, error = verify(Path(argv[1]), argv[2] if len(argv) > 2 else "")
        print(status + (f": {error}" if error else ""))
        return 0 if status == "valid" else 1
    if len(argv) >= 2 and argv[0] == "sign":
        seed = os.environ.get("ME_PACKAGE_SIGNING_KEY", "")
        if len(seed.strip()) != 64:
            print("ERROR: set ME_PACKAGE_SIGNING_KEY to the secret key (64 hex digits, me-package keygen)", file=sys.stderr)
            return 1
        print("Signed with " + sign(Path(argv[1]), seed))
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
