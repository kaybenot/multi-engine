# Engine releases and the standalone hub

## Decision

The project hub moves out of the editor into its own application, **Multi Engine Hub**
([kaybenot/multi-engine-hub](https://github.com/kaybenot/multi-engine-hub)). The hub installs engine versions
side by side and opens each project with the engine version it belongs to. The engine versions come from
**GitHub Releases** of this repository, which a workflow publishes when the maintainer decides that the pull
requests merged so far make an update.

## Approaches considered

- **release-please** (Google's release PR bot): the same flow (a standing release pull request), but it builds
  the changelog and the bump from Conventional Commits (`feat:`, `fix:`). The history here uses plain sentences
  and merge commits, so nothing would ever be released without changing how every commit is written.
- **Changelog fragments** (changesets, towncrier): every pull request adds a file. Precise, but a chore on every
  pull request, and forgotten fragments mean missing entries.
- **A tag pushed by hand**: no tooling, but the version in the code, the changelog and the tag have to be kept
  in step by hand.
- **Chosen: a small release script** (`scripts/release/release.py`, Python standard library only) and one workflow.
  The changelog comes from the titles of merged pull requests, the bump from a label on the release pull request.

## Releases

`.github/workflows/release.yml` runs on every push to `main`:

1. **plan**: if the version in `CMakeLists.txt` has no `v<version>` tag yet, this commit is a release.
   Otherwise `release.py prepare-pr` refreshes the release pull request:
   - the merged pull requests since the newest `v*` tag (first-parent commits of `main`, then
     `GET /commits/{sha}/pulls`; and closed ones whose last commit is new on `main`, which finds pull requests
     that came in through a joint branch), except those labelled `skip-changelog`;
   - the next version: a `minor` bump by default, `release:patch` / `release:major` on the release pull request
     change it;
   - the branch `release/next` = `main` + one commit that sets the version in `CMakeLists.txt` and
     `core/include/me/core/EngineVersion.h` and adds a section to `CHANGELOG.md`. It is force-pushed on every run.
   - the pull request "Release v<version>" is opened or updated with the list of changes.
2. When the maintainer merges that pull request, the next run sees a version without a tag and **builds**:
   - Windows: `deploy.bat nozip` (Release build + `cmake --install` + MSVC runtime), archived as
     `MultiEngine-<version>-windows-x64.zip`;
   - Linux: `./build.sh release` + `cmake --install`, archived as `MultiEngine-<version>-linux-x64.tar.gz`.
   - Before them the job `web` builds the engine for the browser, without threads and with them. It is the same for every
     platform, and each archive gets it in `web/`, so an installed engine makes Web builds without Emscripten
     ([web builds](web-builds.md)).
3. **publish**, only when every platform built: `engine-release.json`, then `gh release create v<version>` on the
   built commit with the archives, the manifest and the `CHANGELOG.md` section as notes. The tag appears only now,
   so a failed build leaves no tag and the next push to `main` tries the release again.

**A fix for a released version** while `main` already has new features (0.8.1 was the first):

1. The fix goes to `main` as always, labelled `skip-changelog`, with a section for the patch version in `CHANGELOG.md`.
2. A branch from the version's tag gets the same fix, the patch version in both files (`release.py` `set_version`) and the
   same `CHANGELOG.md` section. The package ABI stays, so packages do not need a rebuild. Push it before the next step; GitHub
   deletes a branch whose pull request was merged, so do not count on an old one being there.
3. Actions > Release > Run workflow on `main` with that commit as `ref`: it builds, tags and publishes that commit.

The version on `main` stays as it is: the next release pull request still counts from the last tag in `main`'s history.

Package versions (`packages/*/package.json`) are not touched: packages are versioned on their own, and their
`engine` field is the minimum engine version.

The version is kept in two files because C++ needs it as a constant; CMake refuses to configure when they differ,
and CI runs `release.py check` and the script's tests (`scripts/release/test_release.py`).

The GitHub token of a workflow cannot open pull requests unless the repository allows it (Settings → Actions →
General → "Allow GitHub Actions to create and approve pull requests"). Pushes made with that token do not start
other workflows, so CI does not run on `release/next`; the release build is its check.

## The release manifest (`engine-release.json`)

The contract between releases and the hub. A hub reads only releases that carry this asset, and ignores fields
it does not know. `schema` changes only when a change would break existing hubs.

```json
{
  "schema": 1,
  "name": "Multi Engine",
  "version": "0.5.0",
  "tag": "v0.5.0",
  "commit": "<sha>",
  "date": "2027-01-10T12:00:00Z",
  "packageAbi": 14,
  "requirements": { "dotnet": "11.0", "vulkan": "1.3" },
  "assets": [
    { "platform": "windows-x64", "file": "MultiEngine-0.5.0-windows-x64.zip",
      "root": "MultiEngine-0.5.0-windows-x64", "size": 123, "sha256": "<hex>", "editor": "bin/editor.exe" },
    { "platform": "linux-x64", "file": "MultiEngine-0.5.0-linux-x64.tar.gz",
      "root": "MultiEngine-0.5.0-linux-x64", "size": 123, "sha256": "<hex>", "editor": "bin/editor" }
  ]
}
```

- `requirements.dotnet`: the oldest .NET SDK the release works with. The repository's
  `global.json` makes every build (local, CI, release) use it, and the release workflow checks the result:
  `Engine.Tools` targets the .NET of the SDK that built it.
- `root`: the single top folder inside the archive; `editor`: the editor's path inside it.
- `sha256`: the hub checks the download before it unpacks it.
- The hub finds the release list at `GET https://api.github.com/repos/kaybenot/multi-engine/releases` (public,
  no token; a token only raises the rate limit) and downloads `browser_download_url` of the assets.

## The editor's note about a newer release

The editor asks for the same release list when it starts (`editor/src/EngineUpdate.h`), so a person or an AI assistant
learns about a release without opening the hub and can judge whether it is worth it.

- It only tells. Installing stays with the hub (versions side by side) or git: an editor that replaced itself would
  break the rule that a project belongs to one engine version.
- A release counts when it has the manifest, is no draft or preview, is newer than `kEngineVersion` and, for an
  installed engine, has an archive for this platform. The changes are the release's notes; the .NET SDK and package
  ABI it needs come from its `engine-release.json`.
- People see a button in the menu bar and one Console line, not a dialog at start. AI assistants see `engineUpdate` in
  `project_info` and read the changes with `engine_updates`.
- The answer is kept for an hour in the user's folder (`engine-releases.json`): GitHub answers 60 requests an hour
  without a token, and agents start editors often. A failed request is silent and the last answer stays.
- `ME_ENGINE_RELEASES=<url>` reads `<url>/releases.json` and `<url>/v<version>/engine-release.json` instead of GitHub
  (tests, `file://` works).

## The hub

- C++20, SDL3 + Dear ImGui (the editor's stack and look), one executable that needs nothing installed; HTTPS
  through WinHTTP on Windows and libcurl on Linux, archives through the system's `tar` (bsdtar on Windows 10+).
- **Projects**: the list the editor's hub has today (open, add, clone, remove, delete with confirmation), plus
  each project's engine version (`engineVersion` in the `.meproject`). Opening a project starts
  `<engine>/bin/editor --project <folder>` of that version; a missing version is offered for download, a newer
  one as an upgrade.
- **Engines**: installed versions, available releases (with their notes), download / remove, and local engine
  folders added by hand (a source checkout with `build/Release/bin/editor.exe`).
- **New project**: the hub calls `editor --create-project <folder> --name <name>` of the chosen engine, so the
  template always matches the engine version.

## Stages

1. Release workflow, manifest, changelog (this note).
2. The engine's editor: `--create-project` (with stage 1, so the first release already has it), and the editor
   started without `--project` points to the hub.
3. The standalone hub (multi-engine-hub).
4. The hub is removed from the editor (Hub.cpp, its menus, the documentation).

## Changes during implementation

- The first run after the workflow lands on `main` releases the current version (0.4.0, no tag yet), which gives
  the hub a first release to read.
