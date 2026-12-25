#!/usr/bin/env python3
"""Posts the project's news to Discord (docs/design/discord.md). What it posts depends on the event of the workflow:

  workflow_run       a failed run: which jobs failed; a successful run that published a GitHub Release: the release
  push               the package registry: packages and versions that are new in index.json
  workflow_dispatch  a test message to both channels

Releases and packages go to DISCORD_WEBHOOK_NEWS, failures to DISCORD_WEBHOOK_CI. The URLs are secrets: whoever has one can
post, so they never appear in the output. Python standard library only.
"""
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request

GREEN, BLUE, RED = 0x2EA043, 0x388BFD, 0xDA3633
NEWS, CI = "DISCORD_WEBHOOK_NEWS", "DISCORD_WEBHOOK_CI"
WEBHOOK = re.compile(r"https://(?:(?:ptb|canary)\.)?discord(?:app)?\.com/api/(?:v\d+/)?webhooks/\d+/[\w-]+")
# Discord allows 4096 characters in a description; a long changelog is cut much earlier to stay readable
MAX_NOTES = 1800
FAILED = ("failure", "timed_out", "startup_failure")


def api(path: str):
    """GET of the GitHub API; None when there is no such thing."""
    request = urllib.request.Request(
        os.environ.get("GITHUB_API_URL", "https://api.github.com") + path,
        headers={"Authorization": "Bearer " + os.environ["GITHUB_TOKEN"], "Accept": "application/vnd.github+json"})
    try:
        with urllib.request.urlopen(request, timeout=30) as answer:
            return json.load(answer)
    except urllib.error.HTTPError as error:
        if error.code == 404:
            return None
        raise


def raw_file(repo: str, path: str, ref: str):
    request = urllib.request.Request(
        f"{os.environ.get('GITHUB_API_URL', 'https://api.github.com')}/repos/{repo}/contents/{path}?ref={ref}",
        headers={"Authorization": "Bearer " + os.environ["GITHUB_TOKEN"], "Accept": "application/vnd.github.raw+json"})
    with urllib.request.urlopen(request, timeout=30) as answer:
        return answer.read().decode("utf-8")


def plain(text: str) -> str:
    """Text without a meaning in Discord's Markdown."""
    return re.sub(r"([\\*_~`|>\[\]#])", r"\\\1", text)


def cut(text: str, length: int) -> str:
    return text if len(text) <= length else text[:length - 1].rstrip() + "…"


def notes(body: str, repo_url: str, release_url: str) -> str:
    """Release notes with links to the pull requests, cut between lines."""
    lines = [line.rstrip() for line in (body or "").splitlines() if line.strip()]
    lines = [re.sub(r"\(#(\d+)\)", rf"([#\1]({repo_url}/pull/\1))", line) for line in lines]
    kept, size = [], 0
    for line in lines:
        size += len(line) + 1
        if size > MAX_NOTES:
            kept.append(f"[…and {len(lines) - len(kept)} more]({release_url})")
            break
        kept.append(line)
    return "\n".join(kept)


def release_embed(release: dict, repo_url: str) -> dict:
    return {
        "title": cut(f"{release.get('name') or release['tag_name']} is out", 256),
        "url": release["html_url"],
        "description": notes(release.get("body"), repo_url, release["html_url"]),
        "color": GREEN,
        "timestamp": release["published_at"],
    }


def published_release(repo: str, run: dict):
    """The release this attempt of the run published. Release workflows tag the commit they built, and a repeated run of a
    released commit publishes nothing, so the release must be newer than the start of the attempt."""
    by_hand = run["name"] == "Release" and run.get("event") == "workflow_dispatch"  # may release another commit than main's
    for release in api(f"/repos/{repo}/releases?per_page=10") or []:
        if release["draft"] or (release["target_commitish"] != run["head_sha"] and not by_hand):
            continue
        if release["published_at"] >= run["run_started_at"]:  # both are ISO 8601 in UTC
            return release
    return None


def failure_embed(repo: str, run: dict) -> dict:
    jobs, page = [], 1
    while True:
        found = (api(f"/repos/{repo}/actions/runs/{run['id']}/jobs?per_page=100&page={page}") or {}).get("jobs", [])
        jobs += found
        if len(found) < 100:
            break
        page += 1
    lines = [f"❌ [{plain(job['name'])}]({job['html_url']})" for job in jobs if job["conclusion"] in FAILED]
    if len(lines) > 15:
        lines = lines[:15] + [f"…and {len(lines) - 15} more"]
    commit = run.get("head_commit") or {}
    text = [line for line in (commit.get("message") or "").splitlines() if line.strip()] or [""]
    # GitHub's merge commits carry the title of the pull request in the second paragraph
    merge = re.match(r"Merge pull request (#\d+) ", text[0])
    subject = f"{text[1]} ({merge[1]})" if merge and len(text) > 1 else text[0]
    lines.append(f"\nCommit [`{run['head_sha'][:7]}`]({run['repository']['html_url']}/commit/{run['head_sha']}) {plain(cut(subject, 200))}")
    return {
        "title": cut(f"{run['repository']['name']}: {run['name']} failed on {run['head_branch']}", 256),
        "url": run["html_url"],
        "description": "\n".join(lines),
        "color": RED,
        "timestamp": run["updated_at"],
    }


def package_embeds(old: dict, new: dict) -> list:
    before = {p["id"]: {v["version"] for v in p["versions"]} for p in old["packages"]}
    embeds = []
    for package in new["packages"]:
        known = before.get(package["id"])
        added = [v for v in package["versions"] if v["version"] not in (known or ())]
        if not added:
            continue
        versions = ", ".join(v["version"] for v in added)
        embeds.append({
            "title": cut(f"New package: {package['displayName']} {versions}" if known is None
                         else f"{package['displayName']} {versions} is out", 256),
            "url": package["repository"],
            "description": cut(package["description"], 1000),
            "color": BLUE,
            "fields": [
                {"name": "Author", "value": cut(package["author"], 200), "inline": True},
                {"name": "Engine", "value": cut(", ".join(dict.fromkeys(v.get("engine") or "any" for v in added)), 200), "inline": True},
                {"name": "Package id", "value": f"`{package['id']}`", "inline": True},
            ],
        })
    return embeds


def messages(event_name: str, event: dict) -> list:
    """What to post: (the variable with the webhook, embed) pairs."""
    repo = event["repository"]["full_name"]
    if event_name == "workflow_dispatch":
        return [(channel, {"title": f"{event['repository']['name']}: test message", "url": event["repository"]["html_url"],
                           "description": f"{what} will appear here.", "color": GREEN})
                for channel, what in ((NEWS, "Releases and new packages"), (CI, "Failures on main"))]
    if event_name == "workflow_run":
        run = event["workflow_run"]
        if run["conclusion"] in FAILED:
            return [(CI, failure_embed(repo, run))]
        release = published_release(repo, run) if run["conclusion"] == "success" else None
        return [(NEWS, release_embed(release, event["repository"]["html_url"]))] if release else []
    if event_name == "push":
        old, new = (json.loads(raw_file(repo, "index.json", ref)) for ref in (event["before"], event["after"]))
        return [(NEWS, embed) for embed in package_embeds(old, new)]
    raise SystemExit(f"::error::Nothing to post for the event {event_name}")


def send(channel: str, embed: dict, sleep=time.sleep) -> bool:
    url = os.environ.get(channel, "").strip()
    if not WEBHOOK.fullmatch(url):
        print(f"::error::The secret {channel} is not a Discord webhook URL (https://discord.com/api/webhooks/...)")
        return False
    # no mentions: a commit title or a package's description must not be able to ping the server
    body = json.dumps({"embeds": [embed], "allowed_mentions": {"parse": []}}).encode()
    # Discord refuses the default User-Agent of urllib
    headers = {"Content-Type": "application/json", "User-Agent": "DiscordBot (https://github.com/kaybenot/multi-engine, 1.0)"}
    problem = ""
    for attempt in range(4):
        wait = 2.0 ** attempt
        try:
            with urllib.request.urlopen(urllib.request.Request(url + "?wait=true", body, headers), timeout=30):
                print(f"Posted to {channel}: {embed['title']}")
                return True
        except urllib.error.HTTPError as error:
            problem = f"HTTP {error.code}"
            if error.code == 429:
                try:
                    wait = min(float(error.headers.get("Retry-After", wait)), 60.0)
                except ValueError:
                    pass
            elif error.code < 500:
                break
        except OSError as error:
            problem = type(error).__name__  # not its text: nothing that could hold the URL goes to the log
        if attempt < 3:
            sleep(wait)
    hint = " (the webhook was deleted: make a new one and update the secret)" if problem in ("HTTP 401", "HTTP 404") else ""
    print(f"::error::Discord did not take the message for {channel}: {problem}{hint}")
    return False


def main() -> int:
    event_name = os.environ["GITHUB_EVENT_NAME"]
    with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as file:
        event = json.load(file)
    found = messages(event_name, event)
    if not found:
        print("Nothing to post")
    ok = True
    for channel, embed in found:
        if os.environ.get(channel, "").strip():
            ok = send(channel, embed) and ok
        elif event_name == "workflow_dispatch":
            print(f"::error::The repository secret {channel} is not set")
            ok = False
        else:
            print(f"::notice::The repository secret {channel} is not set, not posted: {embed['title']}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
