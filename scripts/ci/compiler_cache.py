#!/usr/bin/env python3
"""CI: keeps the compiler caches (ccache, sccache) small enough for GitHub's 10 GB per repository.

`main` saves the whole cache. A pull request starts from main's cache and saves only what it added to it, so a pull
request that touches a few files stores a few megabytes instead of a copy of everything.

  compiler_cache.py begin <cache> <delta> <state>    before the build: puts the pull request's own files (<delta>, may be
                                                     missing) into <cache> and notes what is there in <state>
  compiler_cache.py prune <cache> <state>            after a successful build on main: deletes what the build did not use
  compiler_cache.py delta <cache> <delta> <state> [--used-only]
                                                     after a build of a pull request: fills <delta> with the files that
                                                     main's cache does not have (--used-only: that this build used, for a
                                                     build that ran to its end); prints "changed=true" when a next run
                                                     would gain something from saving it

Both tools name a file after the hash of what is in it and set its time when they read it. ccache also has manifests
(a list of results per source file), which change under the same name: files count as equal with the same name and size.
Used by .github/actions/compiler-cache. Tests: test_compiler_cache.py.
"""
import json
import os
import shutil
import sys
import time
from pathlib import Path

# ccache's own bookkeeping: made again when missing
SKIP_NAMES = {"stats", "CACHEDIR.TAG", "ccache.conf"}


def files(root):
    """{path in the cache: (size, time)} of the cached results."""
    found = {}
    root = Path(root)
    for folder, folders, names in os.walk(root):
        if Path(folder) == root and "tmp" in folders:
            folders.remove("tmp")
        for name in names:
            if name in SKIP_NAMES or name.endswith(".lock"):
                continue
            path = Path(folder) / name
            stat = path.stat()
            found[path.relative_to(root).as_posix()] = (stat.st_size, stat.st_mtime)
    return found


def sizes(root):
    return {name: size for name, (size, _) in files(root).items()}


def megabytes(names, found):
    return sum(found[name][0] for name in names) / 1e6


def copy(names, source, target):
    for name in names:
        path = Path(target) / name
        path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(Path(source) / name, path)


def begin(cache, delta, state):
    Path(cache).mkdir(parents=True, exist_ok=True)
    base = sizes(cache)
    own = sizes(delta)
    copy(own, delta, cache)
    # 2 s: file times can be coarser than the clock
    Path(state).write_text(json.dumps({"base": base, "own": own, "time": time.time() - 2}))
    print(f"compiler cache: {len(base)} files from main, {len(own)} of this pull request")


def prune(cache, state):
    start = json.loads(Path(state).read_text())["time"]
    found = files(cache)
    unused = [name for name, (_, used) in found.items() if used < start]
    print(f"compiler cache: {len(found)} files, {megabytes(found, found):.0f} MB; "
          f"{len(unused)} not used by this build, {megabytes(unused, found):.0f} MB deleted")
    for name in unused:
        (Path(cache) / name).unlink()


def make_delta(cache, delta, state, used_only):
    saved = json.loads(Path(state).read_text())
    found = files(cache)
    own = [name for name, (size, used) in found.items()
           if saved["base"].get(name) != size and (not used_only or used >= saved["time"])]
    shutil.rmtree(delta, ignore_errors=True)
    Path(delta).mkdir(parents=True)
    copy(own, cache, delta)
    new = [name for name in own if saved["own"].get(name) != found[name][0]]
    print(f"compiler cache: {len(own)} files, {megabytes(own, found):.0f} MB that main does not have "
          f"({len(new)} new in this run)", file=sys.stderr)
    print(f"changed={'true' if new else 'false'}")


def main(args):
    used_only = "--used-only" in args
    args = [a for a in args if a != "--used-only"]
    if len(args) == 4 and args[0] == "begin":
        begin(*args[1:])
    elif len(args) == 3 and args[0] == "prune":
        prune(*args[1:])
    elif len(args) == 4 and args[0] == "delta":
        make_delta(*args[1:], used_only)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
