#!/usr/bin/env python3
"""Tests of the registry's rules about signing keys (validate.py): revoked keys and a package's new key."""
import copy
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import validate  # noqa: E402

OLD, NEW = "ed25519:" + "ab" * 32, "ed25519:" + "cd" * 32
REPO = "https://github.com/example/me-inventory"


def version(number: str) -> dict:
    return {"version": number, "engine": "^0.7.0", "url": f"{REPO}/releases/download/v{number}/inventory-{number}.tar.gz", "sha256": "0" * 64}


def index(key: str = OLD, versions=("1.0.0",), revoked=()) -> dict:
    j = {"schema": 1, "packages": [{"id": "com.example.inventory", "displayName": "Inventory", "description": "Items.", "author": "Example",
                                    "license": "MIT", "repository": REPO, "publicKey": key, "versions": [version(v) for v in versions]}]}
    if revoked:
        j["revokedKeys"] = [{"key": k, "date": "2026-12-23", "reason": "The secret key leaked."} for k in revoked]
    return j


class RevokedKeys(unittest.TestCase):
    def assertProblem(self, errors, part):
        self.assertTrue(any(part in e for e in errors), f"{part!r} not in {errors}")

    def test_format(self):
        self.assertEqual(validate.rules(index()), [])
        self.assertEqual(validate.rules(index(revoked=[OLD])), [])
        for change, part in ((lambda e: e.update(key="ed25519:12"), "64 hex digits"), (lambda e: e.update(date="23.12.2026"), "YYYY-MM-DD"),
                             (lambda e: e.update(date="2026-13-01"), "YYYY-MM-DD"), (lambda e: e.pop("reason"), "reason"),
                             (lambda e: e.update(reason="two\nlines"), "reason")):
            j = index(revoked=[OLD])
            change(j["revokedKeys"][0])
            self.assertProblem(validate.rules(j), part)
        self.assertProblem(validate.rules(index(revoked=[OLD, OLD.replace("ab", "AB")])), "listed twice")
        self.assertProblem(validate.rules({**index(), "revokedKeys": {}}), "must be an array")
        self.assertProblem(validate.rules({**index(), "revokedKeys": [5]}), "64 hex digits")

    def test_revoking_is_one_line(self):
        self.assertEqual(validate.changes(index(), index(revoked=[OLD])), [])

    def test_nothing_new_with_a_revoked_key(self):
        base = index(revoked=[OLD])
        self.assertProblem(validate.changes(base, index(versions=("1.0.0", "1.1.0"), revoked=[OLD])), "1.1.0: its publicKey is revoked")
        upper = copy.deepcopy(base)
        upper["revokedKeys"][0]["key"] = OLD.replace("ab", "AB")
        self.assertProblem(validate.changes({"packages": []}, upper), "1.0.0: its publicKey is revoked")

    def test_new_key_needs_the_maintainer(self):
        base, moved = index(revoked=[OLD]), index(key=NEW, versions=("1.1.0",), revoked=[OLD])
        self.assertProblem(validate.changes(base, moved), "the publicKey changed")
        self.assertEqual(validate.changes(base, moved, allow_key_changes=True), [])

    def test_trusting_again_needs_the_maintainer(self):
        self.assertProblem(validate.changes(index(revoked=[OLD]), index()), "trusted again")
        self.assertEqual(validate.changes(index(revoked=[OLD]), index(), allow_key_changes=True), [])


if __name__ == "__main__":
    unittest.main()
