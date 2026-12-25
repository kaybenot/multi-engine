#!/usr/bin/env python3
"""Tests of release.py (python3 scripts/release/test_release.py). Run by CI."""
import hashlib
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import release  # noqa: E402


class Versions(unittest.TestCase):
    def test_bump(self):
        self.assertEqual(release.bump("0.4.0", "minor"), "0.5.0")
        self.assertEqual(release.bump("0.4.3", "patch"), "0.4.4")
        self.assertEqual(release.bump("0.4.3", "major"), "1.0.0")
        self.assertRaises(ValueError, release.bump, "0.4", "minor")

    def test_bump_level(self):
        self.assertEqual(release.bump_level([]), "minor")
        self.assertEqual(release.bump_level(["bug", "release:patch"]), "patch")
        self.assertEqual(release.bump_level(["release:patch", "release:major"]), "major")

    def test_repo_versions_agree(self):
        self.assertEqual(release.cmake_version(), release.header_version())
        self.assertGreater(release.package_abi(), 0)

    def test_version_patterns(self):
        self.assertEqual(release.cmake_version("project(MultiEngine VERSION 1.2.3 LANGUAGES C CXX)"), "1.2.3")
        self.assertEqual(release.header_version('inline constexpr const char* kEngineVersion = "1.2.3";'), "1.2.3")


class Changelog(unittest.TestCase):
    INTRO = "# Changelog\n\nIntro.\n\n"
    OLD = "## [0.4.0] - 2026-12-20\n\n- First.\n"

    def test_insert_above_newest(self):
        section = release.changelog_section("0.5.0", "2027-01-02", [{"title": " Faster builds ", "number": 7}])
        text = release.insert_section(self.INTRO + self.OLD, section)
        self.assertEqual(text, self.INTRO + "## [0.5.0] - 2027-01-02\n\n- Faster builds (#7)\n\n" + self.OLD)
        self.assertEqual(release.read_section(text, "0.5.0"), "- Faster builds (#7)")
        self.assertEqual(release.read_section(text, "0.4.0"), "- First.")
        self.assertIsNone(release.read_section(text, "0.3.0"))

    def test_insert_into_empty(self):
        text = release.insert_section("# Changelog\n", release.changelog_section("0.5.0", "2027-01-02", []))
        self.assertIn("## [0.5.0] - 2027-01-02\n\n- Maintenance release.\n", text)


class Manifest(unittest.TestCase):
    def test_manifest(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            (folder / "MultiEngine-0.5.0-windows-x64.zip").write_bytes(b"zip")
            (folder / "MultiEngine-0.5.0-linux-x64.tar.gz").write_bytes(b"tar")
            (folder / "notes.md").write_text("x")
            (folder / "MultiEngine-0.4.0-windows-x64.zip").write_bytes(b"old")
            m = release.build_manifest("0.5.0", list(folder.iterdir()), "abc", "2027-01-02T00:00:00Z", 14)
        self.assertEqual(m["schema"], 1)
        self.assertEqual(m["tag"], "v0.5.0")
        self.assertEqual(m["packageAbi"], 14)
        self.assertEqual([a["platform"] for a in m["assets"]], ["linux-x64", "windows-x64"])
        win = m["assets"][1]
        self.assertEqual(win["file"], "MultiEngine-0.5.0-windows-x64.zip")
        self.assertEqual(win["root"], "MultiEngine-0.5.0-windows-x64")
        self.assertEqual(win["editor"], "bin/editor.exe")
        self.assertEqual(win["size"], 3)
        self.assertEqual(win["sha256"], hashlib.sha256(b"zip").hexdigest())
        self.assertEqual(m["assets"][0]["editor"], "bin/editor")


class MergedPullRequests(unittest.TestCase):
    def test_joined_branches(self):
        def pr(number, head, merged="2026-01-02T00:00:00Z"):
            return {"number": number, "head": {"sha": head}, "merged_at": merged, "updated_at": "2026-01-02T00:00:00Z"}

        class Fake(release.GitHub):
            def __init__(self):
                pass

            def request(self, method, path, body=None):
                if path == "commits/M/pulls":
                    return [pr(9, "J", "2026-01-01T23:59:58Z")]
                assert path.startswith("pulls?"), path
                # 9 joined 7 and 8; 6 was closed without a merge, 5 belongs to an older release
                return [pr(9, "J", "2026-01-01T23:59:58Z"), pr(8, "B"), pr(7, "A"), pr(6, "C", None), pr(5, "old")]

        found = Fake().merged_prs(["M"], {"M", "J", "A", "B", "C"}, "2025-12-31T00:00:00+00:00")
        self.assertEqual([p["number"] for p in found], [9, 7, 8])


class GitHubUrls(unittest.TestCase):
    def test_urls(self):
        import os
        from unittest import mock
        env = {"GITHUB_TOKEN": "t", "GITHUB_REPOSITORY": "o/r", "GITHUB_API_URL": "https://api.github.com"}
        with mock.patch.dict(os.environ, env):
            gh = release.GitHub()
        self.assertEqual(gh.url(""), "https://api.github.com/repos/o/r")
        self.assertEqual(gh.url("pulls"), "https://api.github.com/repos/o/r/pulls")
        self.assertEqual(gh.url("https://example.com/x"), "https://example.com/x")


if __name__ == "__main__":
    unittest.main()
