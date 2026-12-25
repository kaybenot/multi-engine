#!/usr/bin/env python3
"""Tests of discord.py; nothing is sent."""
import contextlib
import email.message
import io
import json
import os
import sys
import tempfile
import unittest
import urllib.error
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import discord  # noqa: E402

URL = "https://discord.com/api/webhooks/123/top-secret_token"
REPO = {"name": "engine", "full_name": "me/engine", "html_url": "https://github.com/me/engine"}
SHA = "a" * 40


def run(conclusion="success", **more):
    return {"id": 7, "name": "CI", "conclusion": conclusion, "head_sha": SHA, "head_branch": "main", "repository": REPO,
            "html_url": "https://github.com/me/engine/actions/runs/7", "run_started_at": "2027-01-01T10:00:00Z",
            "updated_at": "2027-01-01T11:00:00Z", "head_commit": {"message": "Fix *it* (#5)\n\nmore"}, **more}


def release(**more):
    return {"draft": False, "target_commitish": SHA, "published_at": "2027-01-01T10:50:00Z", "tag_name": "v1.0.0",
            "name": "Engine 1.0.0", "html_url": "https://github.com/me/engine/releases/tag/v1.0.0", "body": "- A (#1)\n- B (#22)\n", **more}


def package(pid, *versions):
    return {"id": pid, "displayName": pid.title(), "description": "d", "author": "a", "repository": "https://github.com/a/" + pid,
            "versions": [{"version": v, "engine": ">=0.6.0"} for v in versions]}


def http_error(code, **headers):
    message = email.message.Message()
    for key, value in headers.items():
        message[key.replace("_", "-")] = value
    return urllib.error.HTTPError(URL, code, "no", message, io.BytesIO())


class Messages(unittest.TestCase):
    def of_run(self, the_run, answer):
        with mock.patch.object(discord, "api", return_value=answer):
            return discord.messages("workflow_run", {"repository": REPO, "workflow_run": the_run})

    def test_failure(self):
        jobs = {"jobs": [{"name": "windows", "conclusion": "failure", "html_url": "https://x/1"},
                         {"name": "linux", "conclusion": "success", "html_url": "https://x/2"}]}
        [(channel, embed)] = self.of_run(run("failure"), jobs)
        self.assertEqual(channel, discord.CI)
        self.assertEqual(embed["title"], "engine: CI failed on main")
        self.assertIn("[windows](https://x/1)", embed["description"])
        self.assertNotIn("linux", embed["description"])
        self.assertIn(r"Fix \*it\*", embed["description"])
        self.assertNotIn("more", embed["description"])

    def test_failure_of_a_merge(self):
        message = "Merge pull request #49 from me/branch\n\nFaster shadows"
        [(_, embed)] = self.of_run(run("failure", head_commit={"message": message}), {"jobs": []})
        self.assertTrue(embed["description"].endswith(r"Faster shadows (\#49)"))

    def test_cancelled_and_plain_success(self):
        self.assertEqual(self.of_run(run("cancelled"), [release()]), [])
        self.assertEqual(self.of_run(run(), []), [])

    def test_release(self):
        [(channel, embed)] = self.of_run(run(), [release(target_commitish="b" * 40), release()])
        self.assertEqual(channel, discord.NEWS)
        self.assertEqual(embed["title"], "Engine 1.0.0 is out")
        self.assertIn("([#22](https://github.com/me/engine/pull/22))", embed["description"])

    def test_release_of_an_older_version(self):  # started by hand on main for a commit of another branch
        [(channel, embed)] = self.of_run(run(name="Release", event="workflow_dispatch"), [release(target_commitish="b" * 40)])
        self.assertEqual(channel, discord.NEWS)
        self.assertEqual(self.of_run(run(name="CI", event="workflow_dispatch"), [release(target_commitish="b" * 40)]), [])

    def test_release_is_posted_once(self):
        self.assertEqual(self.of_run(run(run_started_at="2027-01-02T10:00:00Z"), [release()]), [])
        self.assertEqual(self.of_run(run(), [release(draft=True)]), [])

    def test_long_notes(self):
        text = discord.notes("\n".join(f"- Change {i} (#{i})" for i in range(200)), "https://r", "https://rel")
        self.assertLess(len(text), 2000)
        shown = text.count("- Change")
        self.assertTrue(text.endswith(f"[…and {200 - shown} more](https://rel)"))

    def test_packages(self):
        old = {"packages": [package("one", "1.0.0"), package("same", "1.0.0")]}
        new = {"packages": [package("one", "1.1.0", "1.0.0"), package("same", "1.0.0"), package("two", "0.1.0")]}
        self.assertEqual([e["title"] for e in discord.package_embeds(old, new)], ["One 1.1.0 is out", "New package: Two 0.1.0"])
        with mock.patch.object(discord, "raw_file", side_effect=[json.dumps(old), json.dumps(new)]) as read:
            found = discord.messages("push", {"repository": REPO, "before": "b", "after": "c"})
        self.assertEqual([c.args[2] for c in read.call_args_list], ["b", "c"])
        self.assertEqual([channel for channel, _ in found], [discord.NEWS] * 2)


class Sending(unittest.TestCase):
    def send(self, *answers, url=URL):
        out, self.waits = io.StringIO(), []
        with mock.patch.dict(os.environ, {discord.CI: url}), contextlib.redirect_stdout(out), \
                mock.patch("urllib.request.urlopen", side_effect=answers) as self.opened:
            ok = discord.send(discord.CI, {"title": "t"}, self.waits.append)
        self.assertNotIn("top-secret", out.getvalue())
        return ok

    def test_posts_without_mentions(self):
        self.assertTrue(self.send(io.BytesIO(b"{}"), url=URL + "\n"))
        request = self.opened.call_args.args[0]
        self.assertEqual(request.full_url, URL + "?wait=true")
        self.assertEqual(json.loads(request.data), {"embeds": [{"title": "t"}], "allowed_mentions": {"parse": []}})

    def test_tries_again(self):
        self.assertTrue(self.send(http_error(429, Retry_After="3"), http_error(502), TimeoutError(), io.BytesIO(b"{}")))
        self.assertEqual(self.waits, [3.0, 2.0, 4.0])

    def test_gives_up(self):
        self.assertFalse(self.send(http_error(404)))
        self.assertFalse(self.send(*[http_error(500)] * 4))
        self.assertFalse(self.send(url="https://example.com/top-secret"))
        self.opened.assert_not_called()

    def main(self, event_name, event):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder, "event.json")
            path.write_text(json.dumps(event), encoding="utf-8")
            env = {"GITHUB_EVENT_NAME": event_name, "GITHUB_EVENT_PATH": str(path), discord.NEWS: "", discord.CI: ""}
            with mock.patch.dict(os.environ, env), contextlib.redirect_stdout(io.StringIO()), \
                    mock.patch.object(discord, "api", return_value={"jobs": []}):
                return discord.main()

    def test_missing_secret(self):
        # fails only the test by hand: a fork or a repository without Discord stays green
        self.assertEqual(self.main("workflow_run", {"repository": REPO, "workflow_run": run("failure")}), 0)
        self.assertEqual(self.main("workflow_dispatch", {"repository": REPO}), 1)


if __name__ == "__main__":
    unittest.main()
