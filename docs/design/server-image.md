# The dedicated server image

A ready Docker image with the game server, so a game can be hosted on any Linux machine. The user's side is the manual page [A game server in Docker](../manual/en/16-server-in-docker.md).

## Decision

One image per engine release, `ghcr.io/kaybenot/multi-engine-server:<version>` (and `latest`), with the engine's Linux server, its libraries and .NET, **without a game**. The game's server build is mounted or copied to `/game`; what the server writes goes to the volume `/data`.

The image is for x64 and ARM64 (`linux/amd64`, `linux/arm64`) under one tag.

The native half always comes from the image, so `/game` may be a build for any platform. This is what makes a Linux server possible from a released engine on Windows: such an engine has no sources, and the editor's own Linux builds need them (WSL and `build.sh`).

## Approaches considered

- **A Dockerfile the editor writes into a Linux build.** Needs a Linux build first, which is the hard part on Windows.
- **Compiling the engine in the Dockerfile.** Half an hour per build, and not the server that was released.
- **`--game` / `--data` options in GameServer** instead of the entrypoint's folder of links. Cleaner, but the game's folder is used in several places on both sides (C++: crash reports, profiles, keys, content packages; C#: `EngineEnvironment.SavedDir`, the database's base folder, the drivers' folder), and the image would work only from the next release on. Worth doing if installs outside Docker need it; the entrypoint then becomes a few lines.
- **A Linux ARM archive in the release**, and the ARM image from it like the x64 one. The release has everything or nothing, so every release would wait for one more platform that only this image needs, and the hub would have to know an archive without an editor. An ARM editor for Linux would change that.
- **The ARM server under emulation or from a cross compiler** on an x64 machine. Emulation is many times slower, a cross compiler leaves the result untried. GitHub has ARM machines for public repositories.
- **Alpine / a smaller base.** The release is linked against glibc 2.38 and Ubuntu 24.04's libstdc++.

## Design

`scripts/docker/`:

- `Dockerfile`: the build context is an installed engine (an unpacked release archive). Base: the Ubuntu the release is built on. The editor's libraries and Steam Audio stay out; the renderer's libraries stay in, because terrain, water and effects link to them on the server too.
- `build.sh <engine folder> <tag>` reads from the engine its version (`EngineVersion.h`), the processor its server is compiled for and **the .NET version** its C# asks for (`Engine.Managed.runtimeconfig.json`). The runtime is copied from Microsoft's image of that version, so a move of the engine to a newer .NET needs no change here.
- `arm-engine.sh` makes the engine folder of the ARM image on an ARM64 machine: the server compiled from the release's tag without the graphics (as `./build.sh server` does), and the C# from the release's archive, which is the same on every processor. So the ARM image has no renderer libraries at all.
- `entrypoint.sh` puts the folder the server expects (see `GameRuntime.h`) together in `/server` on every start: the executable and libraries of the image, links to the game, links to `/data`. The SQLite library for Linux replaces the one of the build's platform. It refuses a game of another engine version (`engineVersion` in `game.json`; `ME_IGNORE_ENGINE_VERSION=1` turns that into a warning), and names Windows libraries that have no Linux counterpart and Linux libraries for another processor.
- The server runs as user 1654 under `tini`, so `docker stop` (SIGTERM) also works while it is still loading, and ends it cleanly after that.
- `smoke.sh` plays the web smoke test's game (`tests/web/SmokeGame`) as a Windows build of it: C#, the database across containers, the server's key, a clean stop, `--read-only`, and the engine's client joining with the server's key pinned.

`.github/workflows/server-image.yml` is separate from the release workflow. It runs when a Release run ends, and publishes the image of the latest release if the registry has none yet. So a failed image never blocks a release, and the next run (or a run by hand) makes up for it. Each half is built and tried on a machine of its own kind and pushed as `<version>-amd64` / `<version>-arm64`; the tags `<version>` and `latest` join them only when both passed. A version that has its tag is left alone, so 0.7.0 and older stay x64 only until someone runs the workflow for them by hand. A run by hand also builds an older version again, to pick up security updates of the base images. Pull requests that touch the image build it from the latest release and run the smoke test.

A new package on GitHub starts private: after the first publication the owner makes it public once (the package's settings → Change visibility).

## The server on ARM64

- `linux-server-arm` in `ci.yml` compiles the server on ARM in every run and runs the tests of what a server uses (the core, netcode, physics, ...), so a change that breaks ARM shows before a release, not in its image.
- Plain `char` is unsigned in Linux programs for ARM and signed on every other platform of the engine: `-fsigned-char` keeps it the same.
- The server's and a predicting client's physics must agree across processors: `-ffp-contract=off` (no fused multiply-add), as on Apple Silicon.
- The engine's client is not compiled for Linux on ARM, so the image's own test there has no client. The network is covered by the engine tests over real UDP.

## Not in it yet


- `MultiEngineRendezvous` (join codes for host co-op): a service of its own.
