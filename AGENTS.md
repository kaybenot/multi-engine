# Working on Multi Engine

Notes for anyone changing the engine itself, people and AI agents alike. What the engine does and how its parts work is in the [engine guide](docs/engine-guide.md); this file covers the repository, building, testing and conventions.

(Game projects made with the engine get their own `AGENTS.md` from `templates/project/`. That file is about writing games, not about this repository.)

## Repository layout

```
core/                C++ core (me.core.dll): world, components, events, assets, settings, package system
  include/me/world/        ComponentRegistry, World, EventBus, Transform/Name/ServerOnly
  include/me/assets/       AssetDatabase (.meta + id), Scene/prefab (JSON)
  include/me/runtime/      Project, ProjectSettings
  include/me/packages/     Package, PackageCatalog, PackageSet (packages enabled in a project), package ABI,
                           PackageRegistry (the registry's index.json), PackageSigning (signed packages)
  include/me/core/         Log, Hash, Input, Math, Profiler (ME_PROFILE_* macros), Performance, Version
packages/            engine packages (each: package.json, CMakeLists.txt, include/, src/, editor/, Managed/,
                     Documentation~/en/, Samples~/, locales/, tests/)
  me.netcode/              BitStream, ITransport, ServerHost (process), MapInstance (a map's world), ClientHost (+ prediction), PlaySession, NetcodeHooks
  me.net.enet/             UDP transport (ENet)
  me.net.websocket/        WebSocket transport: browsers (Web builds) on dedicated servers
  me.social/               status for friends (Presence) and joining them (Joining), shared by the platforms: MultiEngine.Social (C# only)
  me.steam/                Steam by its flat C API (the SDK is the developer's): transport, friends, achievements, MultiEngine.Steam (C#)
  me.discord/              status and Join on Discord, over the app's local pipe: MultiEngine.Discord (C# only)
  me.scripting.dotnet/     DotNetHost (hostfxr), ManagedModule, NativeApi.h (ABI with C#)
  me.physics/              Jolt Physics, physics editor tools, MultiEngine.Physics (C#)
  me.softbody/             cloth, ropes, jelly and balloons on me.physics, painting what is held, MultiEngine.SoftBody (C#)
  me.splines/              models placed and bent along a Spline, entities that follow it, MultiEngine.Splines (C#)
  me.rendering/            Model, lights, Mesh, Material, RenderingSettings, MultiEngine.Rendering (C#)
  me.graphics/             RHI (me/rhi) + Vulkan backend, RenderGraph, AppWindow (SDL3 + ImGui), API choice at startup
  me.graphics.webgpu/      WebGPU backend (Dawn: D3D12, D3D11, Vulkan, WARP; in a browser emdawnwebgpu), web/: the renderer probe
  me.render.universal/     SceneRenderer, clustered forward, shadows, renderer features, Slang shaders, MultiEngine.Rendering.Universal (C#)
  me.upscaling.dlss/, .fsr/, .xess/  NVIDIA DLSS, AMD FSR, Intel XeSS: upscalers and frame generators (the vendors' libraries are
                           downloaded: "vendorFiles" in package.json)
  me.raytracing/           rays through a scene on the GPU (hardware or its own tree) and a path tracer: the base of light baking
  me.lightbaking/          the scene of a map as a bake sees it (static models, terrains, materials, lights): lightmaps and probes start from it
  me.lightmaps/            baked light in textures: the Lightmaps window and the baker (editor), pages loaded around the camera, MultiEngine.Lightmaps (C#)
  me.lightprobes/          light probes: volumes with a sparse grid on the GPU, their bake, probes placed by hand, MultiEngine.LightProbes (C#)
  me.livelight/            light and reflections found with rays every frame, for cards with ray tracing (docs/design/live-light.md); surface cache GI, also
                           for others (docs/design/surface-cache-gi.md)
  me.animation/            skeletons, clips, AnimationPlayer, blend trees, Animator, client-side poses, MultiEngine.Animation (C#)
  me.animation.studio/     Animation Studio: the workspace for posing (IK within joint limits), keying and rig editing (editor only)
  me.audio/                AudioEngine (miniaudio), sound events, mixer and snapshots, Audio Designer, MultiEngine.Audio (C#)
  me.audio.steamaudio/     Steam Audio as the me.audio spatializer
  me.ui/                   game UI: .meui documents and .meuss sheets, layout, styles, bindings, UI Builder, MultiEngine.UI (C#)
  me.database/             Database window, MultiEngine.Database (C#: Db, queries, drivers)
  me.profiler/             recording, Profiler and Frame Debugger windows
  me.shadergraph/          Shader Graph, materials, texture import (editor only) + tests of every node
  me.modelimport.assimp/   model import (editor only)
  me.modeler/              in-editor modeling and graybox: PolyMesh, shapes, operations, CSG (editor only)
  me.versioncontrol.git/   Version Control window (editor only)
  ...                      terrain, vegetation, water, navigation, vfx, actions, interactions, projectiles, auth*: see the engine guide
cmake/Packages.cmake me_add_package (a package library from package.json: entry points, dependencies)
cmake/Sdk.cmake      installs the SDK (build/<Config>/sdk) for packages built outside the engine; also the deploy layout
cmake/Dependencies*.cmake  pinned third-party versions (fetched with FetchContent)
tools/               me-package (signing keys, signing and packing packages, registry entries), package-registry/
                     (the files of the package registry repository: index.json, its checks, its page)
scripts/             build-package.bat/.sh (a project's native package against the SDK), deploy/ (files for deploy.bat),
                     docker/ (the dedicated server image: build.sh, smoke.sh)
runtime/common/      GameRuntime: loading a built game (game.json, settings, packages)
runtime/server/      GameServer: the dedicated server (<Game>Server.exe in a game build)
runtime/client/      GameClient: the game client with a window (<Game>.exe in a game build)
runtime/web/         WebModule: the engine and .NET linked into the module of every Web build (build.bat web)
editor/              the editor: hub, menus, scene, inspector, project, package manager, project settings, build & run, crash handling
  src/code/                code editor: document, syntax highlighting, LSP client
  src/mcp/                 MCP server for AI assistants (HTTP on localhost, JSON-RPC, SSE notifications)
  src/BuiltinTools*.cpp    the editor's tools for AI assistants (scene, scripts, play mode, build, screenshots, docs)
  include/me/editor/       API for packages' editor libraries (EditorPackage, EditorContext, EditorTools, I18n, Git)
  locales/                 editor translations (<code>.json)
managed/             C#: Engine.Managed (the core API for games: World, systems, Net, events, Prefs),
                     Engine.Generators (code generator and linter rules), Engine.Tools (language server,
                     documentation generator, lint, MCP stdio bridge), Engine.DatabaseDrivers, Engine.Managed.Tests
docs/                engine-guide.md (the full tour), manual/en, tutorials/en, design/ (design notes and benchmarks)
branding/            the logo, icons and banners (SVG) and the bitmaps made from them (render.mjs)
templates/           new-project, package-repository and script templates, web/ (the .NET WebAssembly project of Web builds), prompts for AI
                     assistants (prompts/), services/AccountService
tests/               engine tests (incl. a game over real UDP), sdk_project (a package built from the SDK), TutorialSnippets,
                     web/ (a C# game played in headless Chromium: run-smoke.sh), nat/ (co-op through simulated routers: nat_lab.py)
build.bat / build.sh building on Windows / Linux (+ SDK install); deploy.bat packages a compiled engine
```

## Building and testing

| Command | What it does |
|---|---|
| `build.bat` | C# + C++ engine in Release: editor, GameServer, GameClient, tests, SDK, documentation site (`bin/docs`) |
| `build.bat debug` | the same in Debug |
| `build.bat test` | builds and runs all tests (Debug by default; `build.bat release test` for Release) |
| `build.bat editor [--project <dir>]` | builds and starts the editor |
| `./build.sh [release] [server\|runtime] [test]` | Linux; `server` builds only the dedicated server (no graphics libraries) |
| `build.bat web [test]` / `./build.sh web [test]` | the engine for the browser (Emscripten 6.0.2: `EMSDK` / `emsdk_env`) in `build/web`: `MultiEngineWeb.o`, linked with .NET (workload `wasm-tools`) into `module/`, which Web builds of games use, and the renderer probe; `test` runs the engine tests in Node.js. `tests/web/run-smoke.sh` then plays a C# game in headless Chromium ([web builds](docs/design/web-builds.md)) |
| `./scripts/sanitize.sh address\|thread` | Linux, Clang: the engine and its C++ tests with sanitizers (memory errors and undefined behaviour, or data races). CI runs both ([sanitizers](docs/design/sanitizers.md)) |

`build.bat test` covers, among others: `engine_tests` (core and netcode, including replication under packet loss and prediction), `render_tests` (`--gpu` for the GPU tests), `frame_capture_tests`, `editor_tools_tests`, `Engine.Managed.Tests` (C#, incl. the database), the SDK sample package, and `TutorialSnippets`, which compiles every complete C# file in `docs/tutorials/en` and in package samples as a game project. `engine_tests` runs first; the rest runs with `ctest`, several at a time, so a new test needs only its `add_test` (own temporary folder, no fixed port; `RUN_SERIAL` when it measures time). Set `ME_TEST_SKIP_GPU=1` / `ME_TEST_SKIP_EDITOR=1` on machines without a GPU or desktop (CI does). `ME_FAST_DEBUG=1` before configuring optimizes the simulation in a Debug build lightly, so its tests run several times faster (CI does).

After a change to global illumination also run `gi_motion` by hand (it is not part of `test`): it follows places in the world while the camera moves and compares their light with the path tracer ([global illumination in motion](docs/design/gi-in-motion.md)).

CI (`.github/workflows/ci.yml`) runs on pushes to `main` and on pull requests: `build.bat test` on Windows, `./build.sh test` on Linux and macOS, `./scripts/sanitize.sh` with both sanitizers and `./build.sh release server` on Linux. Every job starts from `main`'s compiler cache; a pull request saves only what it adds to it ([build speed](docs/design/build-speed.md#6-pull-request-checks)).

Faster local builds ([build speed](docs/design/build-speed.md)): `build.bat` and `build.sh` skip the C# build, the documentation site and the CMake configuration when their inputs did not change (`force` runs every step). Local MSVC builds use a precompiled header (`cmake/Precompiled.h`: the standard library and nlohmann/json) for every engine target that calls `me_warnings`; it is off with GCC and Clang and with a compiler cache as the launcher (CI), and `-DME_PRECOMPILED_HEADERS=ON/OFF` overrides that. Keep the engine's own headers out of it, and still name every include a file needs: builds without it must compile. Headers that only pass JSON around include `<nlohmann/json_fwd.hpp>`; a file that reads or builds JSON includes `<nlohmann/json.hpp>` itself.

The editor can rebuild itself (Tools → Rebuild Editor from Source, or the MCP tool `engine_rebuild`), so an agent working through the editor's MCP server does not need anyone to close it.

## Conventions

**Language.** Everything in the repository and on GitHub is in English: code, comments, documentation, commit messages, branch names, pull requests, issues and reviews. The only other languages are the translations of the engine's UI. The editor's UI texts are English in the code (`tr("Save")`) and translated in `editor/locales/<code>.json` and `packages/<id>/locales/<code>.json`; keep `{}` / `%d` placeholders intact.

**Documentation.**

- User documentation lives in `docs/manual/en`, `docs/tutorials/en` and `packages/<id>/Documentation~/en`. Files are numbered (`01-start.md`); links between pages use the slug (`[scripting](scripting.md)`), API links use `[World.Get](api:World.Get)`, package links `[Physics](package:me.physics)`.
- Every public C# type and member in `Engine.Managed` and package assemblies needs a `///` comment: a missing one is a compile error, and the comments become the API reference.
- Code in tutorials must compile: `TutorialSnippets` builds every `csharp` block that contains a `namespace`.
- When a feature changes behaviour users see, update its manual or package page and, if it is a headline feature, the [engine guide](docs/engine-guide.md). Keep the README short: it only points to the other documents.
- A new feature, graphics setting, volume effect or component goes into its package's `features.json`: the list AI assistants see (`engine_features`), checked by `editor_tools_tests` ([format](docs/manual/en/05-packages.md)).
- Larger features get a design note in `docs/design/<feature>.md`: the decision, approaches considered, the design, stages, and what changed during implementation. Measurements go in `docs/design/<feature>-benchmark.md`.

**Code.**

- C++20 in the core and packages, C# (.NET 11) for the managed layer and gameplay. Follow the style of the surrounding code.
- The core stays small: new functionality goes into a package. Packages talk to each other through interfaces (`me::NetcodeHooks`, `RendererExtensionRegistry`, `RendererFeatureRegistry`, ...), and a package's `package.json` must list every package whose headers it includes (`tests/dependency_tests.cpp` checks this).
- Game state is data in components; logic lives in systems. Anything a client sends must be validated on the server.
- A new third-party library gets a row in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) (and its FetchContent name in the license list of `cmake/Sdk.cmake`). Only permissive licenses (MIT, BSD, Zlib, Apache-2.0, ...): nothing copyleft that would bind games made with the engine. The engine has a permissive license of its own, MIT with the condition that games show the engine's logo ([LICENSE](LICENSE), [why](docs/design/start-screen.md)); engine packages say `"license": "LicenseRef-MultiEngine"` in `package.json`.
- Add tests next to the code they cover (`tests/` or `packages/<id>/tests/`), and keep CI green.

**Branches and commits.** Larger pieces of work are developed on a feature branch and merged into `main` through a pull request. Commit messages and pull request descriptions say what changed and why, in English.

**Releases.** Never change the engine version by hand. Every push to `main` refreshes the "Release v<version>" pull request (branch `release/next`: the version bump and a `CHANGELOG.md` section from the titles of merged pull requests, so write titles that read well in a changelog). Merging it builds Windows and Linux archives, tags `v<version>` and publishes a GitHub Release with `engine-release.json`, which the [hub](https://github.com/kaybenot/multi-engine-hub) reads. Label a pull request `skip-changelog` to leave it out; label the release pull request `release:patch` or `release:major` to change the default minor bump. Details: [releases](docs/design/releases.md).

## AI assistants and the editor

The editor exposes an MCP server on `http://127.0.0.1:47100/mcp`. When you work on a game project, prefer its tools (`scene_*`, `csharp_check`, `play_run`, ...) to editing files by hand. Without the editor, `bin/tools/Engine.Tools.dll` gives `docs list` / `docs read <id>`, `api <name>`, `api-overview` and `lint <game folder>`. See [AI assistants (MCP)](docs/engine-guide.md#ai-assistants-mcp) in the engine guide.
