# Multi Engine

![Multi Engine: a client-server game engine, from single-player to MMO](branding/banner.svg)
[![Discord](https://img.shields.io/badge/Discord-join-5865F2?logo=discord&logoColor=white)](https://discord.gg/RyXw2FUbUJ)
[![CI](https://github.com/kaybenot/multi-engine/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/kaybenot/multi-engine/actions/workflows/ci.yml?query=branch%3Amain)

A client-server game engine for multiplayer games, all the way up to MMOs, and for single-player games. The server is authoritative, the core is C++20, and gameplay is written in C# (.NET 11) on both sides. A single-player game is a client that runs the server inside its own process, so the game code is the same either way.

This repository holds the engine and its editor. Every game is a separate project with its own folder and Git repository.

> **Status:** early and moving fast (version 0.4). APIs and file formats can still change.

## Highlights

- **Networking built in.** Delta replication with interest management (AOI), typed RPCs, client-side prediction with reconciliation, interpolation, schema checks between client and server. You declare components and messages; the code generator writes the serialization.
- **Play mode with real networking.** F5 runs a server and N clients in one process over an in-memory network with simulated latency, jitter and packet loss.
- **A small core plus packages.** Physics (Jolt), navigation (Recast/Detour), skeletal animation, audio (miniaudio + Steam Audio), game UI, terrain, water, VFX, a database layer (SQLite / PostgreSQL / MySQL), accounts and sign-in, a profiler. Each package can be switched off per project.
- **A modern renderer.** A Vulkan RHI with Full and Compat tiers, an optional WebGPU backend (Dawn), a render graph, clustered forward shading, cascaded and atlas shadows, screen-space GI, Slang shaders, Shader Graph and renderer features you can write in C#.
- **A full editor.** Scene editing, a built-in C# code editor with a language server and linter, Shader / VFX / terrain graphs, an animation toolset, a UI builder, version control, a profiler and frame debugger.
- **Made to work with AI assistants.** The editor is an MCP server: Claude Code, Cursor or VS Code can edit scenes, write and check scripts, run play mode and build the game through its tools.

```
┌────────────────────────────────────────────────────────────┐
│ Gameplay (C#)  Game.Shared / Game.Server / Game.Client     │
├────────────────────────────────────────────────────────────┤
│ Engine.Managed (C#): World, Net, systems, hot reload       │
├──────────── packages (packages/, .dll libraries) ──────────┤
│ netcode · physics · rendering · graphics · audio · UI ·    │
│ navigation · animation · database · auth · profiler · ...  │
├────────────── core (core/, me.core.dll) ───────────────────┤
│ World, components, EventBus, assets, settings, packages    │
└────────────────────────────────────────────────────────────┘
```

## Quick start

**Windows.** Install the .NET 11+ SDK, CMake 3.20+ and the free "Build Tools for Visual Studio 2026" with the C++ component (no IDE needed; Visual Studio 2022 also works, but without the WebGPU backend), then:

```bat
build.bat                  :: engine, editor, server and client (Release)
build.bat editor           :: build and start the editor
build.bat test             :: build and run the tests
```

**Linux and macOS.** Linux: gcc 13+ or clang 17+, CMake, Ninja, the .NET 11 SDK. macOS (Apple Silicon, experimental): the Xcode command line tools, `brew install cmake ninja`, the .NET 11 SDK. Then:

```sh
./build.sh                 # engine, editor, server and client (Release)
./build.sh editor          # build and start the editor
./build.sh release server  # dedicated server only
```

The first build downloads and compiles the third-party libraries and takes a few minutes. The editor opens on a start screen: create a project from a template, then press F5 to play. To work with released engine versions, use [Multi Engine Hub](https://github.com/kaybenot/multi-engine-hub). To share a compiled engine without sources, run `deploy.bat`.

More in [Building](docs/engine-guide.md#building).

## Documentation

| Where | What |
|---|---|
| [Tutorials](docs/tutorials/en/01-start.md) | Your first multiplayer game, step by step. Start here. |
| [Manual](docs/manual/en/01-index.md) | Scripting, input and cameras, saving data, single- and multiplayer, the editor, graphics, performance. |
| [Engine guide](docs/engine-guide.md) | The full tour: building, the editor, rendering, networking, every system and package, AI tools, profiling. |
| `packages/<id>/Documentation~/en` | One section per package, with a usage example. |
| [Design notes](docs/design) | Design documents and benchmarks for individual features. |
| [Roadmap](ROADMAP.md) | What is planned next. |

`build.bat` also generates a documentation site with the complete C# API reference in `bin/docs`; in the editor it opens from Help → Documentation or with F1 in the code editor.

## Contributing

Working on the engine itself, by hand or with an AI agent? Read [AGENTS.md](AGENTS.md): the repository layout, how to build and test, and the conventions the code and docs follow.

## License

Multi Engine is free, under the [Multi Engine License](LICENSE): do what you like with the engine and its source, on two conditions.

- **Games show the engine's logo**, on the start screen (built in and on by default) or, if you turn that off, in the main menu. [How](docs/manual/en/19-engine-logo.md).
- The engine's copyright notice and those of the [third-party libraries](THIRD_PARTY_NOTICES.md) it uses ship with the game.

Games you make are yours: they can be closed source and sold, with nothing to pay. Versions up to 0.11.0 were released under the MIT License and stay under it.
