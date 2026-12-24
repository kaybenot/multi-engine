#!/usr/bin/env python3
"""Tests of compiler_cache.py: python3 scripts/ci/test_compiler_cache.py"""
import contextlib
import io
import os
import tempfile
import time
import unittest
from pathlib import Path

import compiler_cache as cc


class CompilerCache(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        self.cache, self.delta, self.state = root / "cache", root / "delta", root / "state.json"

    def write(self, root, name, text, age=3600):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        os.utime(path, (time.time() - age,) * 2)

    def run_tool(self, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            cc.main([str(a) for a in args])
        return out.getvalue()

    def names(self, root):
        return sorted(cc.files(root))

    def test_pull_request_saves_only_its_own_files(self):
        self.write(self.cache, "a/1R", "main")
        self.write(self.cache, "a/2M", "manifest")
        self.write(self.cache, "a/stats", "1")
        self.run_tool("begin", self.cache, self.delta, self.state)  # the first run: no delta yet
        self.write(self.cache, "a/1R", "main", age=0)  # a hit: only the time changes
        self.write(self.cache, "a/2M", "manifest, longer", age=0)
        self.write(self.cache, "b/3R", "new", age=0)
        self.assertIn("changed=true", self.run_tool("delta", self.cache, self.delta, self.state, "--used-only"))
        self.assertEqual(self.names(self.delta), ["a/2M", "b/3R"])

    def test_next_run_gets_main_and_its_own_files(self):
        self.write(self.cache, "a/1R", "main")
        self.write(self.delta, "b/3R", "used again")
        self.write(self.delta, "b/4R", "of an older commit")
        self.run_tool("begin", self.cache, self.delta, self.state)
        self.assertEqual(self.names(self.cache), ["a/1R", "b/3R", "b/4R"])
        self.write(self.cache, "b/3R", "used again", age=0)
        # nothing new: the saved delta still does
        self.assertIn("changed=false", self.run_tool("delta", self.cache, self.delta, self.state, "--used-only"))
        self.assertEqual(self.names(self.delta), ["b/3R"])

    def test_a_stopped_build_keeps_the_older_files(self):
        self.write(self.delta, "b/4R", "not reached this time")
        self.run_tool("begin", self.cache, self.delta, self.state)
        self.write(self.cache, "b/5R", "new", age=0)
        self.assertIn("changed=true", self.run_tool("delta", self.cache, self.delta, self.state))
        self.assertEqual(self.names(self.delta), ["b/4R", "b/5R"])

    def test_main_deletes_what_the_build_did_not_use(self):
        self.write(self.cache, "a/1R", "used")
        self.write(self.cache, "a/2R", "old")
        self.run_tool("begin", self.cache, self.delta, self.state)
        self.write(self.cache, "a/1R", "used", age=0)
        self.write(self.cache, "a/3R", "new", age=0)
        self.run_tool("prune", self.cache, self.state)
        self.assertEqual(self.names(self.cache), ["a/1R", "a/3R"])


if __name__ == "__main__":
    unittest.main()
