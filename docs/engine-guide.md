# Engine guide

The full tour of Multi Engine: building it, game projects, the editor, rendering, gameplay code, networking, the built-in systems and packages, AI assistants and tooling. For a step-by-step start, see the [tutorials](tutorials/en/01-start.md); for the details of one area, the [manual](manual/en/01-index.md) and each package's own pages (`packages/<id>/Documentation~/en`).

Multi Engine is a client-server engine for multiplayer games (all the way to MMOs) and single-player games. The server is authoritative, the core is C++, and you write gameplay in C# on both sides. A single-player game is a client that runs the server inside its own process, so the game code is the same. This repository is only the engine and the editor. Every game is a separate project in its own folder and its own Git repository.

- **Play mode in the editor (F5)**: a server and N clients in one process, with an in-memory network that simulates lag and packet loss.
- **Multiplayer build**: a separate dedicated server (no window) and a separate client with a window, connected over encrypted UDP (ENet), with per-player limits against floods and malformed packets.
- **Single-player build**: a client alone with a local server (in-memory network), a start menu, pause and saved games in slots (see [Single-player games](#single-player-games)).

```
┌────────────────────────────────────────────────────────────┐
│ Gameplay (C#)  Game.Shared / Game.Server / Game.Client     │  ← you add features here
├────────────────────────────────────────────────────────────┤
│ Engine.Managed (C#): World, Net, systems, hot reload       │
│ + package assemblies: MultiEngine.Physics / .Rendering /   │
│   .Rendering.Universal / .Database / .Audio / .UI          │
├──────────── packages (packages/, .dll libraries) ──────────┤
│ me.netcode: replication, AOI, RPC, prediction, play mode   │
│ me.net.enet (UDP) · me.net.websocket (browsers) ·          │
│ me.steam · me.discord · me.social (status, joining) ·      │
│ me.scripting.dotnet (.NET, NativeApi)                      │
│ me.physics (Jolt) · me.rendering (data) · me.graphics      │
│ (Vulkan, render graph) · me.render.universal (forward+,    │
│ renderer features) · me.audio (+ Steam Audio) ·            │
│ me.ui (game UI) · me.navigation (navmesh, agents) ·        │
│ me.actions · me.interactions · me.projectiles (combat) ·   │
│ me.database · me.profiler ·                                │
│ editor: me.shadergraph · me.modelimport.assimp · git       │
├────────────── core (core/, me.core.dll) ───────────────────┤
│ World + ComponentRegistry: components as raw bytes         │
│ EventBus, assets and scenes, ProjectSettings, Profiler     │
│ package system: catalog, dependencies, library loading     │
└────────────────────────────────────────────────────────────┘
```

The core is almost empty: everything outside it is a **package** that a project switches on or off, and every package has its own documentation with a usage example (see [Packages](#packages)).

## Building

### Windows (no IDE needed)

Requirements: .NET 11+ SDK, CMake 3.20+ and the MSVC compiler. The free "Build Tools for Visual Studio 2026" with the C++ component are enough (Visual Studio 2022 builds the engine too, but without the WebGPU backend: the prebuilt Dawn needs MSVC 14.50+); the full IDE is not needed. `build.bat` finds MSVC through `vswhere` and sets up the environment itself.

```bat
build.bat                  :: C# + C++ engine (Release): editor, GameServer, GameClient, tests
build.bat debug            :: the same in Debug (for debugging the engine: the editor is several times slower)
build.bat test             :: builds and runs the engine tests (Debug by default; build.bat release test: Release)
build.bat editor           :: builds and starts the editor (optionally --project D:\Games\MyGame)
build.bat clean
```

Output goes to `build\<Config>\bin\` (C++) and `bin\managed\` (C#). The default configuration is Release, so that the editor you use every day is the fast one. A Debug editor has `[Debug]` in its window title, and the configuration is also shown in the About window and by the MCP tools (`project_info`: `editorBuild`, `editor_state`: `window.build`). `Engine.Tools editor start` starts the Release editor when it is built (`--config debug` or `ME_EDITOR_CONFIG=Debug`: Debug).

The editor can rebuild itself: **Tools → Rebuild Editor from Source** closes it, builds in its configuration and starts it again with the same project. The result and compiler errors appear in the console of the editor that came back; after a failed build the previous one comes back. The MCP tool `engine_rebuild` does the same, so an AI assistant that changed the engine does not have to ask anyone to close the editor. Game scripts and game builds are done by the editor; `build.bat` does not touch them.

The first build downloads and compiles the dependencies (SDL3, Vulkan, volk, VMA, Dear ImGui, ImGuizmo, assimp, Slang, ENet, Jolt Physics). It takes a few minutes; later builds are incremental.

### Linux and macOS

`build.sh` is the counterpart of `build.bat` on Linux and macOS (Linux: gcc 13+ or clang 17+, CMake, Ninja, .NET 11 SDK, and for the client and the editor the X11/Wayland headers SDL3 needs; macOS on Apple Silicon, macOS 14+: the Xcode command line tools, `brew install cmake ninja`, .NET 11 SDK). Output goes to `build/linux-<config>/bin` or `build/macos-<config>/bin`.

```sh
./build.sh                 # Release: the engine, the editor, the tests
./build.sh editor          # builds and starts the editor (optionally --project ~/Games/MyGame)
./build.sh release server  # only the dedicated server (no window, no Vulkan): what a Linux server needs
./build.sh release runtime # server + game client
./build.sh test            # the tests (Debug), the same set as build.bat test
ME_CMAKE_ARGS="-DCMAKE_CXX_COMPILER=clang++" ./build.sh
```

On macOS Vulkan comes from MoltenVK (Vulkan over Metal), which the build downloads and puts next to the executables: neither you nor your players install a Vulkan SDK. `ME_VULKAN_LIBRARY=<path>` uses another Vulkan library, e.g. the Vulkan SDK's `libvulkan.1.dylib` for its validation layers. macOS is experimental: CI builds and tests it, but the team has not run it on a Mac yet (see [design/desktop-platforms.md](design/desktop-platforms.md)).

From the editor on Windows, a Linux game build goes through WSL (see [Platforms](#platforms)).

### Sharing the engine (deploy.bat)

So that someone can use the engine without building it from source:

```bat
deploy.bat                 :: build.bat release + package: dist\MultiEngine-<version>-<commit>-windows-x64\ and .zip
deploy.bat nobuild         :: no build, packages what is already in build\Release
deploy.bat nozip           :: the folder alone, no .zip
```

The package is the installed engine (`cmake --install`, see `cmake/Sdk.cmake`): the editor, GameServer and GameClient, package libraries, C#, shaders, the shader compiler (Slang), templates, documentation, the SDK for C++ packages and the MSVC runtime libraries. It has no sources. The editor recognises such a copy by itself (`cmake\MultiEngineConfig.cmake` next to `bin\editor.exe`) and takes everything from it, so the folder can be unpacked anywhere. In that case the menu has no "Rebuild Editor from Source", and Linux game builds do not work (they need the sources; a Linux server still runs from the [Docker image](manual/en/16-server-in-docker.md)).

The recipient unpacks the .zip and runs `MultiEngine.bat`, which checks for the .NET SDK and starts the editor. They need only the .NET 11+ SDK and a GPU with Vulkan 1.1 or newer (the editor draws with Vulkan; the Full tier: Vulkan 1.3, or 1.2 with KHR extensions). Requirements and first steps for them are in `FIRST-STEPS.txt` in the package (source: `scripts/deploy/`).

### Platforms

| Platform | Editor | Game build |
|---|---|---|
| Windows | yes | yes (MSVC) |
| Linux | yes (`build.sh`, release archives; CI runs every test, the editor's self-tests on Xvfb) | from the Linux editor, or from the editor on Windows through **WSL**: Build Settings → Linux shows whether there is a distribution with `cmake`, `c++` and `ninja`, and what to install. The "dedicated server only" option needs no windowing libraries, which is exactly what a Linux server usually needs. |
| macOS (Apple Silicon) | experimental (`build.sh`, release archives, CI builds and tests it) | from the editor on a Mac (the game gets MoltenVK next to it). Builds are not signed with an Apple Developer ID yet: players open the game with right-click > Open. |
| Web (browser) | no | Build Settings → Web: a static site (`Builds/Web/<Game>/index.html`) with the engine, the game's C# (.NET's WebAssembly runtime) and the renderer in one WebAssembly module, drawing with the browser's WebGPU. An installed engine needs nothing more for it: the release has the engine for the browser, and the first Web build downloads .NET for browsers (about 30 MB). From the engine's sources the editor builds the engine for the browser the first time (`build.bat web`: emsdk with Emscripten 6.0.2 in `EMSDK`, and `dotnet workload install wasm-tools`). **Build And Run** opens the game in the browser from a small web server on this computer. Singleplayer runs entirely in the page; a multiplayer game's browsers join its Windows or Linux server over WebSocket ([me.net.websocket](../packages/me.net.websocket/Documentation~/en/index.md)). Players download about 6.3 MB of engine and .NET, then the content; what only one map uses comes when they go to that map. Threads (Project Settings → Player → Threads in the browser) are used where the web server sends the headers they need. Sound starts with the player's first key or click, as browsers want it ([Audio](../packages/me.audio/Documentation~/en/index.md#in-a-browser)). Limits and design: [design/web-builds.md](design/web-builds.md). |

A Linux build compiles the engine in WSL (`./build.sh release server|runtime`) and assembles the folders `Builds/Linux/<Game>Server` and `Builds/Linux/<Game>`. C# is portable, so the game scripts are the same. Such a build needs the .NET 11 runtime on the computer it runs on; a build made on its own system (Windows, Linux, macOS) brings its own in `dotnet/`. What to give to players, and what to do when a game does not start there: [Giving the game to players](manual/en/20-giving-the-game-to-players.md).

Without WSL: the Docker image `ghcr.io/kaybenot/multi-engine-server:<version>` runs the server folder of a Windows build on Linux (x64 and ARM), .NET included ([A game server in Docker](manual/en/16-server-in-docker.md)).

## Game projects

The engine and the game are separate. A project is a folder anywhere on disk (e.g. next to the engine), usually with its own Git repository:

```
MyGame/
  MyGame.meproject      name, engine version
  ProjectSettings/      project settings (Player, Network, Physics, ...) and the package list, goes to git
  Packages/             the project's packages (C# from git, a folder or a registry), each with package.json
  MyGame.sln            C# scripts (open in VS Code / Rider if you like)
  Assets/               everything the game uses: maps (.map), scenes, prefabs, models, textures...
  Scripts/Shared/       components and messages (server + client)  -> Game.Shared.dll
  Scripts/Server/       server systems (+ server-only components)  -> Game.Server.dll
  Scripts/Client/       client systems                             -> Game.Client.dll
  Library/              generated: compiled scripts, imported models (not in git)
  Builds/               game builds from the editor: server + client (not in git)
  Saved/                written by play mode: the SQLite database and Prefs (not in git; delete = start from scratch)
```

A project does not contain the path to the engine. The editor writes it to `Library/Engine.props` when it opens the project. Without the editor (e.g. on a CI server), the environment variable `MULTI_ENGINE_DIR` is enough. The same file has the scripts compiled with optimizations, for play mode and for game builds alike; to step through them in a C# debugger, put `<Optimize>false</Optimize>` in `Scripts/Directory.Build.props`, below the import of `Library/Engine.props`, and take it out again before a game build.

Every file in `Assets/` gets a `.meta` file with a stable id. Components refer to models and prefabs by that id (`AssetRef` in C#), so renaming or moving a file breaks nothing. You create a new project in the editor (File → New Project...) from a template in `templates/`, with starting settings for the kind of game: standard, realistic, stylized, or browser and weak computers (`templates/project-presets.json`: settings, packages and changes to the template's files; the dialog, `--preset`, the tool `project_create` and the hub all read it). It starts with a sun, a sky, automatic exposure, tonemapping and ambient occlusion, and with ready-made profiles for day, sunset, night and interiors ([Volumes](../packages/me.rendering/Documentation~/en/volumes.md)).

### Content packages

A game build does not ship its content as thousands of loose files. The last step of a build packs each folder's `Content/` into `Content.mepak`, the sounds and audio events (`Content/Audio/`) into `Audio.mepak` and the client's compiled shaders into `Shaders.mepak`, next to the executable. Files are compressed with zstd (Project Settings → Player → *Compression*, 1 to 19; the game unpacks every level equally fast), except formats that are compressed already, and sounds, which stay as they are so music streams straight from the package.

The game opens the packages at start and mounts them over the folders they replaced, through the engine's virtual file system (`me/core/VirtualFiles.h`). Every reader of content (scenes, prefabs, meshes, textures, animation, navigation, terrain, UI, fonts, sounds, shaders) asks it for the same paths as before, so a packed build and a build with loose files behave the same, and so does play mode in the editor, which reads the project's loose files. Packages are memory-mapped and read from any thread. Packages mounted later win (`Content.patch1.mepak` after `Content.mepak`), and a path no package has is looked for on disk.

*Pack content* off (Player) gives the old layout with loose files, handy for looking into a build. The format and the design: [content packages](design/content-packages.md).

### Project settings

Edit → Project Settings. Each section is a separate file in `ProjectSettings/`, so changes are easy to read in a diff and easy to merge in git:

| File | Contents |
|---|---|
| `Player.json` | the game's name for players (window title, exe name), its icon, company, version, window size, full screen, vsync, frame rate limit, HDR output and its brightness, where the client keeps Prefs (user folder or game folder), whether builds pack their content and how hard they compress it |
| `Input.json` | input actions: maps, actions, bindings, composites, interactions, stick dead zone, press threshold (Input Actions window) |
| `Network.json` | port, tickrate, view distance (AOI), max clients, snapshot budget (and its limits per player), interpolation delay, crowds (differences, send rate by distance, simplified far crowds, component priorities), spawns over several ticks |
| `Prediction.json` | player character prediction: on/off, correction threshold, smoothing, teleport distance |
| `Physics.json` | gravity, simulation steps per second, body limit, push force of characters, collision layers and their matrix (a page added by the physics package; C#: `PhysicsLayers`) |
| `Rendering.json` | render path (clustered forward, or deferred with the `me.render.deferred` package), max lights in view, shadows (`shadows`: filter, PCF kernel, depth precision, cascades, distance, atlas, shadow caching, bias) |
| `Packages.json` | enabled engine packages, project packages and their sources, the registry address |
| `Database.json` | the database of play mode and of the built server (kind, connection string), how often to save, how long to wait when shutting down (a page added by the database package) |
| `<Other>.json` | package sections (the engine keeps them even if it does not know the package) |

Settings with a slider have a number field next to them: the slider covers the typical range, and the field (drag, or double-click and type) accepts any value within the limits the engine really supports. Values are checked and clamped to those limits. Play mode in the editor and builds use the same settings: a build gets them in `game.json`, so the server and the client run with exactly what the project had when it was built. The old `server` block of `.meproject` is moved automatically the first time a project is opened.

## The editor

```bat
build.bat editor
```

Change the language in Edit → Preferences... → Language (language names are written in their own language, labels in the current one).

**Main menu:**

| Menu | Contents |
|---|---|
| **File** | Scenes (new, open, save, save as, set as start scene), projects (new, open, clone, recent, close), Build Settings (Ctrl+Shift+B), Build and Run (Ctrl+B / F7), Exit |
| **Edit** | Undo/Redo, Duplicate, Delete, Frame Selected, Rename, Play/Pause/Step, **Project Settings...**, **Preferences...** (of the editor) |
| **Assets** | Create (folder, scene, prefab, C# scripts), Show in Explorer, Open, Delete, Import New Asset, Refresh (Ctrl+R, together with compiling scripts), Reimport All, Open C# Project |
| **Entity** | Create Empty (Ctrl+Shift+N), 3D Object, Light (sun, ambient, point, spot, area), Camera, server marker, Move to View (Ctrl+Alt+F), Create Prefab from Entity |
| **Component** | Add a component to the selected entity (grouped: Engine, the game's namespaces), New C# Component... |
| **Window** | General (Scene, Game, Inspector, Hierarchy, Project, Console, Input Actions), Multiplayer (Play Settings, Network), Package Manager, Build Settings, Project Settings, Analysis (Events, Ctrl+8; Prefs; package windows: Profiler, Frame Debugger), Database (Ctrl+9), Version Control, Reset Layout |
| **Tools** | Package Manager, Build Scripts (Ctrl+R), Open C# Project, Build Tools (the compiler on this computer, rebuilding the engine with a restart in Release or Debug, C++ of the project's packages), Rebuild Editor from Source, package items |
| **Window → AI Assistants (MCP)** | The editor's MCP server: how to connect Claude Code / Claude Desktop / Cursor / VS Code, connected clients, enabling and disabling tools, read-only mode, call history (see [AI assistants (MCP)](#ai-assistants-mcp)) |
| **Help** | Documentation, tutorials (first steps), C# API reference, scripting guide, engine guide (this page), check for engine updates, About, engine folder, logs and crash reports |

Packages add their own items to these menus (e.g. Gizmos → "Show all collision shapes" comes from the physics package).

**Scene view tools.** Everything done with the mouse in the scene view is a tool of one palette, a strip on the left of the view: the editor's Move / Rotate / Scale (W / E / R) first, then the packages' groups (Terrain: sculpt, paint, holes, the points of roads and rivers; Modeler; Navigation: the ends of a link; Animation: posing bones). One tool is active at a time, its options are in a panel at the top right of the view, and Esc or Q returns to the last transform tool. Packages add tools with `EditorPackage::registerPaletteTools` (`editor/include/me/editor/SceneTools.h`). Manual: Editor → Scene and Game views.

**Modeler (graybox).** The `me.modeler` package adds a **Modeler** group to the scene view's tool palette (draw shape, cut opening, measure, paint, edit mesh with Vertex / Edge / Face) and a **Modeler** window next to the Inspector. You lay out a level from shapes drawn straight in the scene (box, cylinder, stairs, ramp, arch, wall with an opening, an extruded free-form outline) with snapping to the grid and to corners, and then edit them: extrude (Shift+drag the gizmo), inset, bevel, loop cut, knife, bridge, merge, boolean subtraction, mirror, painting with graybox colours. Every shape has a `Mesh` collider, so you can walk on it in play mode right away. The modeler turns an imported model (FBX, glTF, ...) into an editable copy: it welds split vertices and joins triangles into quads. Everything is undone with Ctrl+Z, and shapes can be exported to OBJ and refined in Blender. Details are on the package's page in the documentation.

**Multi Engine Hub.** Projects and engine versions are managed by [Multi Engine Hub](https://github.com/kaybenot/multi-engine-hub), a separate application: it lists your projects, installs engine versions from GitHub Releases, creates projects (with `editor --create-project`), clones them from git, deletes them, and opens every project with the engine version it was made for. The editor started on its own (e.g. a source build, `build.bat editor`) shows a small start screen: open or create a project, the recent ones, and a link to the hub. File → Close Project goes back to it. Preferences can open the last project straight away.

**Edit mode.** A scene is a list of entities with components. There are no object classes with their own logic: an enemy that respawns is an entity with the `ServerOnly` + `Spawner` components (prefab, how many at once, how often), and the behaviour comes from C# systems that read such entities.

| Panel | What it does |
|---|---|
| **Hierarchy** | The scene's entities. + Create: empty entity, 3D object, server marker (spawner, spawn point). Right-click: rename, duplicate (Ctrl+D), delete (Del), create prefab. Dragging an entity onto a folder in Project makes a prefab of it. |
| **Inspector** | The entity's components, generated from their C# description. Add Component (a list of engine and game components), X removes a component. Fields: numbers, vectors, angles in degrees, colours, text. An asset field (model, prefab) accepts a file dragged from Project or a choice from a list. The letter next to a field: U/R/O = sent to clients, S = server only. For a selected file it shows its settings: model import scale, prefab editing, script preview. |
| **Scene** | The 3D view (Vulkan) with the editor camera, also in play mode. Right mouse + WASD/QE: fly. Left click: select. W/E/R: move/rotate/scale (gizmo), World/Local, Snap (right-click: steps). F: frame the selection. Drag models and prefabs from Project straight onto the ground. Lights and cameras have icons, and a selected camera shows what it sees (frustum). |
| **Game** | What the player sees: the scene's camera (edit mode) or the client's camera (play mode; with several clients, chosen on the window's toolbar), without the grid and editor overlays, in the chosen aspect ratio (free, 16:9, 16:10, 4:3, 21:9). In play mode this is the player's window: clicking it gives the keyboard, mouse and gamepad to that client, and Esc releases a locked mouse. Without a camera: "No cameras rendering". A tab next to Scene (Ctrl+6); dragged beside it, you can play and select at the same time. |
| **Input Actions** | Window → General → Input Actions: action maps, actions and their bindings (keyboard, mouse, gamepad, "Listen"), composites (up/down/left/right, negative/positive, with a modifier), interactions (press, release, hold, tap, multi-tap), scale. See [Input and cameras](#input-and-cameras). |
| **Project** | The project's files: Assets and Scripts. Create (folder, scene, prefab, C# component, server/client system, RPC message, event), rename (F2), duplicate, delete (to the recycle bin), move by dragging, search. Files dragged from Explorer onto the editor window are copied to the current folder. Double-click: a scene opens, a script opens in the code editor. Models, materials, shader graphs, prefabs and textures have thumbnails instead of icons (rendered in the background a few per frame, refreshed when their files change). |
| **Play Settings** | Number of clients and the simulated network: latency, jitter, packet loss (live). Port, tickrate and view distance are in Project Settings. Script compilation. |
| **Console** | Engine, C# and compiler logs. Double-click on a compiler error opens the file at that line. |
| **Network** | In play mode: kB/s, visible entities and snapshots per client. |
| **Version Control** | The project's git: changes (select files, message, Commit / Commit and Push), history with a branch graph, branches (new, switch, merge), remote (origin URL or "Publish to GitHub" through the GitHub CLI), Fetch / Pull / Push. A project without git can be initialised with one click. Files changed since the last commit are marked in the Project panel, and the branch is shown on the top bar. Signing in to GitHub is handled by git itself (Git Credential Manager). |
| **Build Settings** | Platform (Windows, Linux, macOS) with the state of its tools, "dedicated server only", Build: scripts + ready folders `Builds/<Platform>/<Game>Server` and `Builds/<Platform>/<Game>`, their content packed into compressed `.mepak` files (see [Content packages](#content-packages)). Build and Run (Ctrl+B / F7): build, then the server and the set number of clients, each in its own process, over real UDP. You can also start only the server, add a client or stop everything. |
| **Package Manager** | Engine packages (enable / disable for the project) and project packages (add from git, a folder or the package registry, update, remove, build C++, import samples, signatures). See [Packages](#packages). |
| **Project Settings** | Player, Network, Prediction, Rendering, Packages and package pages (Physics, Database). See [Project settings](#project-settings). |
| **Events** | Window → Analysis → Events (Ctrl+8). In play mode: every world's events live, who sent them, who received them, pause on a chosen event, manual sending. See [Events (Event Bus)](#events-event-bus). |
| **Profiler / Frame Debugger** | Window → Analysis. See [Profiler, Frame Debugger and in-game performance](#profiler-frame-debugger-and-in-game-performance). |
| **Database** | Window → Database (Ctrl+9): tables, rows, editing records, an SQL console. See [Saving data](#saving-data-database-and-prefs). |
| **Prefs** | Window → Analysis → Prefs: local settings of the server and of each play-mode client (key / value), editable. |

**C# scripts.** A new script is created from a template and opens in the built-in code editor (see below; in Preferences you can choose VS Code, Cursor, Rider or the default application instead). When you save a file, the editor compiles the project (`dotnet build`) and reloads the code: a new component is in the "Add Component" list right away. If you delete or break a script, its components stay in the scene as "missing script", with their data kept.

**Models.** assimp imports FBX, glTF/GLB, OBJ, DAE, 3DS, PLY and STL (in the editor only) into the engine's own `.mesh` format in `Library/Imported`. The game and the server never read FBX. Models with bones or animation also get a skeleton (`.skel`) and clips (`.anim`), and the model inspector lists them (see [Skeletal animation](#skeletal-animation)). Models with textures (embedded in the FBX or next to the file) get `.mat` materials with the textures in a `<model> Materials` folder; models without textures have their material colours baked into the vertices.

**Prefabs** are small scenes: the first entity is the root, and the others are usually attached to it (`Attachment`: a weapon in a hand, the wheels of a vehicle, parts of a building). A spawner creates enemies from a prefab (`World.Instantiate(prefab, position, rotation)` in C# creates all of the prefab's entities and returns the root), and a change to the prefab in the inspector takes effect at the next respawn. Entities placed in a scene are **instances**: linked to the prefab, they follow every change to it except the values they override (marked in the inspector, with revert and apply to prefab). Prefabs can contain other prefabs (**nested prefabs**; open a prefab in the Scene view and place other prefabs into it), and a prefab whose root is an instance of another is a variant of it. Scene files still hold every entity in full, so the game and the server load them as before; the editor rewrites them when a prefab changes, and game builds bring them up to date too. Details: [design/nested-prefabs.md](design/nested-prefabs.md).

**Attaching entities** (`Attachment`: parent, offset, rotation, optionally a bone). The engine has no transform hierarchy: after the simulation the server computes an attached entity's transform from its parent's, and clients draw it from the parent's interpolated transform or one of its bones (package `me.animation`), so both move as one. In the editor, dragging an entity onto another in the Hierarchy attaches it where it stands, and the Hierarchy shows it under its parent.

**Play mode** (F5) saves the scene to memory, starts a server with that scene and N clients, and the Game window shows (and controls) the first client. The edited scene does not change: after Stop everything is as it was. The Hierarchy and the Scene view switch between worlds (Server, Client N), so you see what really reached each client, and entities can be selected and moved during play too (the changes are gone after Stop). During play, a change to the code of systems is reloaded live; a change to components takes effect after Stop.

**Game builds.** The server (`<Game>Server.exe`, no window) gets `Game.Shared` and `Game.Server`, the client (`<Game>.exe`) gets `Game.Shared` and `Game.Client`. Server code never goes into the client's folder. Both folders contain the engine and the game's content, and run without the editor:

```
SampleGameServer.exe --port 7777 [--bind 0.0.0.0] [--scene Assets/Scenes/X.scene] [--db "<connection string>"] [--db-provider postgres]
SampleGame.exe --connect 192.168.1.10:7777 [--user-data D:\Player2]
```

The same without a command line: `server.json` next to the server (`{"port": 7777, "bind": "0.0.0.0"}`) and `client.json` next to the client (`{"server": "192.168.1.10:7777"}`). The build writes them with the project's port and does not overwrite them on later builds; the command line wins.

Controls and the camera belong to the game (input actions from Project Settings, the camera as a scene entity), so the client has no shortcuts of its own apart from F9 (profiler recording). It needs .NET 11+ (the runtime).

Shortcuts: Ctrl+P or F5 play/stop, Ctrl+Shift+P or F6 pause, Ctrl+Alt+P step, Ctrl+S / Ctrl+Shift+S save / save as, Ctrl+N new scene, Ctrl+O open scene, Ctrl+Shift+N new entity, Ctrl+Alt+F move to view, Ctrl+Z / Ctrl+Y undo / redo, Ctrl+D duplicate, F2 rename, F focus, Ctrl+R build scripts, Ctrl+B or F7 build and run, Ctrl+Shift+B build settings, Ctrl+1/3/4/5/6 Scene/Inspector/Hierarchy/Project/Game, Ctrl+Shift+C console, Ctrl+7 profiler, Ctrl+8 events, Ctrl+9 database, Ctrl+0 version control. The editor's preferences (language, recent projects) and window layout are in `%APPDATA%\MultiEngine\Editor`, not in the engine or the project.

### Code editor, completion and linter

Window → General → **Code Editor** (Ctrl+2) is the built-in C# editor. It opens `.cs` files on a double-click in the Project panel, from the console (double-click on a compiler error) and after a script is created. It has tabs, find and replace (Ctrl+F / Ctrl+H), go to line (Ctrl+G), undo, the usual selection and editing shortcuts (Ctrl+D, Alt+↑/↓, Ctrl+/, Tab / Shift+Tab), bracket closing and automatic indentation. The full list of shortcuts is in the documentation (Help → Documentation → Code editor). For bigger work, **Open in External Editor** moves the file to VS Code (or another editor from Preferences).

Completion and analysis come from the **engine's language server** (`managed/Engine.Tools`, the `lsp` command), which the editor starts in the background when a project opens, so the project is already loaded by the time you open the first file. It is Roslyn from the installed .NET SDK (the same compiler that builds the scripts; nothing to download). It loads the `Game.*` projects the way `dotnet build` sees them (NuGet packages, `.editorconfig`), and a change in `Game.Shared` is visible in `Game.Server` and `Game.Client` at once, without compiling:

- completion across the project and engine snippets (`component`, `serversystem`, `clientsystem`, `serverrpc`, `clientrpc`, `event`, `handler`, `query`, `emit`), `override` + space,
- hover: signature, documentation, parameters, example, and what the thing is to the engine (a component and which fields are replicated, a message and its direction, a system and where it runs),
- parameter hints, semantic colours (types, methods, fields, variables),
- live errors: the compiler, the engine's rules and .NET analyzers (F8: next problem), quick fixes (Ctrl+.: missing `using`, a typo in a name, `partial`),
- F12 / Ctrl+click: go to definition (also into the engine's sources), Shift+F12: find usages, F2: rename across the project, Ctrl+Shift+F: format, **F1: the documentation page** of the name under the cursor.

The **engine linter** is an analyzer in `Engine.Generators.dll` that every game project references (like the generator), so it works in the editor, in `dotnet build`, in VS Code, Rider and Visual Studio. The ME1xx rules catch code that compiles but would fail in the game: a wrong `[Handler]` shape, a message handled or sent in the wrong direction, a system without a parameterless constructor, `World` / `Net` used in a constructor, game state in a system's fields, `[Sync]` outside a component, `async` in systems; and a hint where a `[Sync]` float is sent in full although `[Quantize]` would make it smaller. Set each rule's severity in the project's `.editorconfig` (`dotnet_diagnostic.ME107.severity = none`). The same errors for a whole project, e.g. in CI: `dotnet bin/tools/Engine.Tools.dll lint <game folder>`.

The server speaks standard LSP, so it can be connected to other editors (`dotnet <engine>/bin/tools/Engine.Tools.dll lsp`, root = the game folder). Turn it off in Edit → Preferences → Scripts.

### Documentation

On every build, `build.bat` generates the documentation site in `bin/docs`, made of:

- **tutorials** (`docs/tutorials/en/*.md`): a first multiplayer game step by step, from an empty project to a build, for people who see the engine for the first time (Help → Tutorials); the pages have "previous / next" links;
- the core **manual** (`docs/manual/en/*.md`): C# scripting, the code editor, saving data, packages, and this engine guide;
- **a page for every package** (`packages/<id>/Documentation~/en/*.md`): what it is for, a **usage example**, and, added automatically from `package.json` and the code, what it requires, what requires it, where it runs, which libraries it has, samples to import (`Samples~`), its C# API and C++ headers;
- the **C# API** from the `///` comments in `Engine.Managed` and the package assemblies (a missing comment on a public type or member is a compile error), grouped into the core and packages;
- the list of analyzer rules.

The pages work straight from disk (search: Ctrl+K) and open from Help → Documentation, the Documentation button in the Package Manager, or F1 in the code editor. By hand: `dotnet bin/tools/Engine.Tools.dll docs [--out <folder>]`.

In `.md` files, the link `[World.Get](api:World.Get)` leads to an API page, `[Physics](package:me.physics)` to a package's page, and `[text](file.md)` to another page of the same package or of the manual.

### Fault tolerance

A full "sandbox" (e.g. every package in its own process) would slow down every call and make writing code much harder, so the engine has light layers that cost nothing in normal work:

1. **ImGui errors** (e.g. an unbalanced `Push/Pop`, which used to crash the editor through the Snap button) do not stop the program. The editor reports them in the console and repairs the UI stack.
2. **The game's C# code**: a system's exception is caught at the C#/C++ boundary, printed once (not every tick) with the full stack, and the game keeps running.
3. **Packages and play mode**: every package call and every play-session update goes through `guard()`. A C++ exception or a hardware fault (e.g. a bad pointer, through SEH on Windows) ends only that part: the package is disabled until the project is reopened, play mode stops, a report with a minidump goes to `%APPDATA%\MultiEngine\Editor\CrashReports`, and the editor keeps running. A `try` without an exception costs nothing, and `guard` sits at the boundaries (once per package per frame), not in hot loops.
4. **A real crash** (outside those boundaries) writes a report and a minidump and copies of what is unsaved (the open scene and the files open in other windows: graphs, animations, sounds, UI documents), and shows a message. Independently, at a set interval (Preferences → 60 s by default) the same copies go to `Library/Recovery`. The next time the project opens, the editor offers to restore them; a restored file is an unsaved undo step on top of the file on disk. Scripts in the code editor are not copied.

Open a minidump in Visual Studio or WinDbg next to `editor.pdb`. Help → "Show Editor Logs and Crash Reports" opens the folder with the reports.

### Translations

The editor's texts are written in English in the code (`tr("Save")`, `trf("{} entities", n)`), and translations live in JSON files:

```
editor/locales/<code>.json             the editor's texts
packages/<id>/locales/<code>.json      a package's texts (they come with the package)
```

```json
{ "code": "de", "name": "Deutsch", "englishName": "German",
  "strings": { "Save": "Speichern", "{} entities": "{} Entitäten" } }
```

A new language: Edit → Preferences... → "Add or complete a translation", enter the code (e.g. `de`) and the name. The editor collects all texts from the code of the editor and the packages and writes `editor/locales/de.json` with empty values (existing translations are kept, so the same command fills in missing texts after an engine update). After filling it in and restarting the editor, the language is in the list, without rebuilding. A missing text is shown in English. Placeholders `{}` and `%d` must stay in the translation. Each package translates its own texts with its own file, so it never changes the editor's texts (e.g. "Edit" in a graph and the Edit menu).

## Rendering

The renderer lives in `packages/me.graphics` (RHI, Vulkan backend, render graph) and `packages/me.render.universal` (the render pipeline).

- **Vulkan without the SDK, two tiers.** volk loads the driver at run time. The Full tier (Vulkan 1.3, or 1.2 with KHR extensions) uses dynamic rendering and synchronization2; the Compat tier (Vulkan 1.1+) draws the same scenes through render passes and classic barriers done in the backend, with simplified expensive effects ([design/rhi.md](design/rhi.md)). The renderer writes to the RHI layer, not to Vulkan.
- **What games need.** Game client: a GPU with Vulkan 1.1+ (Full: 1.3, or 1.2 with KHR extensions). With the `me.graphics.webgpu` package, also Windows without Vulkan: WebGPU through Dawn on Direct3D 12 or Direct3D 11 (feature level 11), Compat tier; the client switches to it by itself when Vulkan does not work, and says why (`client.log`, F3). Choosing, settings and testing: the manual page [Supported hardware and graphics tiers](manual/en/10-graphics-hardware.md). Browser: games run in browsers with WebGPU (Build Settings → Web, [design/web-builds.md](design/web-builds.md)). Mobile: the plan in [design/rhi.md](design/rhi.md) §13.
- **Frames in flight.** Several frames are recorded in parallel with GPU work. Resources are destroyed through `defer()` only when the GPU is certainly done with them.
- **Shaders in Slang** (`packages/me.render.universal/shaders`). They compile to SPIR-V at build time, and later the same source can generate code for Metal and D3D12.
- **Shader warm-up and a persistent pipeline cache.** The driver compiles a pipeline (shader + formats + state) for the player's GPU on first use, which on a new GPU or after a driver update causes hitches. The engine creates pipelines ahead of time (on first launch, under a map's loading screen or in the background, on several threads) and keeps the result (`VkPipelineCache`) on the player's disk, so the next start only loads it. Project Settings → Rendering → Shader Warmup, C# `ShaderWarmup`, design and measurements: [design/pipeline-cache.md](design/pipeline-cache.md).
- **Shaders without what a scene does not use.** Light probes, lightmaps, decals, light patterns and reflection probes are part of every lit shader, and code that never runs still costs registers in every pixel. For views without some of them the engine makes a second, smaller pipeline from the same shader in the background and draws with it as soon as it is ready; the complete one stays ready for the moment a decal or a probe appears. Nothing to set. Design: [design/lean-pipelines.md](design/lean-pipelines.md).
- **Materials.** Every object is drawn by a compiled shader (a shader graph or the engine's default material) + a block of property values + up to 16 textures. All shaders share the same bindings: frame data (camera, matrices, time, screen, sun, ambient), the material block and textures. Opaque objects are grouped by material and mesh (instancing), transparent ones are drawn back to front.
- **Meshes made by game code.** `RuntimeMeshes.Set(name, meshData)` (C#) makes a mesh from memory, to draw and to collide with, and returns an asset id that follows from the name, the same on the server and on every client. No files, and no mesh data on the network: each side makes it from the same seed. Replacing and removing it reaches the renderer, physics and everything else that uses models. Design: [design/runtime-meshes.md](design/runtime-meshes.md).
- **Layers of textures on meshes.** A mesh may show several sets of ground textures that pass into each other: a road's shoulder into grass. `MeshData.Layers` (C#) or painted vertex colors say how much of four layers each vertex shows, over a base; the `Layered Lit` shader graph (Create → Layered Material) blends them by the textures' heights, placed in the world, from three sides on cliffs. The *Layers* nodes do the same in graphs of your own. Design: [design/layered-surfaces.md](design/layered-surfaces.md).
- **Reliefs from height maps.** The `Standard Relief` shader graph (Create → Relief Material) gives bricks, cobbles and bark on a flat mesh real depth, a shadow of their own and a real outline (parallax occlusion mapping with silhouettes). The silhouettes switch off on their own, for each material, quality level or player, which is cheaper. The node *Parallax Occlusion Mapping* does the same in graphs of your own. Design: [design/parallax-relief.md](design/parallax-relief.md).
- **Lights are in the ECS.** Components: `DirectionalLight` (sun: colour, intensity; direction from the `Transform` rotation), `AmbientLight` (sky / horizon / ground), `PointLight` (colour, intensity, range), `SpotLight` (+ inner and outer cone angle) and `AreaLight` (a rectangle or disc of a given size, one- or two-sided: soft highlights like from a window or a screen). Lights shine along the entity's forward axis (-Z), so you set the direction by rotating it. The first `DirectionalLight` is the main light (the sun); further ones act as extra lights. The sun and ambient reach every client regardless of distance, other lights behave like normal entities (view distance, interpolation). Entity → Light adds them in the editor; a selected light shows its range, cone or surface. A light's **Cookie** gives it a pattern: a texture (window bars, leaves, clouds) or the `.ies` file of a real lamp ([design note](design/light-patterns.md)).
- **Render path: clustered forward.** The view is divided into a grid of clusters, 16 × 9 tiles × 24 depth slices (exponential: thin near, thick far). Every frame the CPU assigns each light to the clusters its range reaches (a screen rectangle + a slice range, then a sphere–AABB test against the cluster), and a pixel only computes the lights of its own cluster. Thousands of lights therefore do not slow down every pixel, and transparent materials and every shader graph work unchanged (it is still forward). The path is chosen in Project Settings → Rendering (`RenderPath`). The limit on lights in view (nearest win) is there too. Code: `src/ClusteredForward.cpp` (CPU) and `shaders/lib/me_lighting.slang` (shader). With many lights in view (Auto: from 128; Project Settings → Rendering → Light assignment) a compute shader assigns them instead (`shaders/lightclusters.slang`).
- **Render path: deferred** (package `me.render.deferred`, off by default). Further paths are packages: a **lighting path** (`me/render/LightingPath.h`) registers for a value of `RenderPath` and takes over the opaque items whose shader has a G-buffer stage (`psGBuffer`, compiled for every lit opaque shader graph and the default material). Deferred draws them into a G-buffer (albedo, normal, smoothness / metallic, emission; 20 bytes per pixel, `shaders/lib/me_gbuffer.slang`) and lights it with one full-screen pass that reads the same frame set as forward materials (light clusters, shadow maps, sky, screen-space effects) and calls the same `meShadeLit()`, so both paths look alike. Unlit, transparent and custom-depth materials, terrains, water and particles stay forward and are drawn after it over the same depth. Ambient occlusion, reflections, contact shadows and screen-space GI read the G-buffer's normals and depth, so its objects are not drawn a second time in the depth prepass. With MSAA the G-buffer is multisampled and every surface in a pixel is lit once. Projects without the package are lit entirely forward. Design: [design/deferred-rendering.md](design/deferred-rendering.md).
- **HDR on the display** (off by default): on a monitor with HDR turned on, highlights get as bright as the display can show, tonemapped to its peak; the UI keeps its brightness. HDR10 and scRGB with Vulkan, and browsers that have it. Players turn it on and calibrate it through `DisplaySettings` in C#; without HDR the picture is the usual one ([design](design/hdr-output.md)).
- **DLSS, FSR, XeSS and frame generation** (packages `me.upscaling.dlss`, `me.upscaling.fsr`, `me.upscaling.xess`, off by default; Windows, Vulkan). A quality level names an upscaler, or *Automatic* for the best one on the player's card; it draws the scene smaller and takes the place of the anti-aliasing. All three also show generated frames between the drawn ones. The vendors' libraries are not in the engine: the Package Manager downloads them after you accepted the license, and game builds take them along. C#: `Upscaling`. More: [upscaling and frame generation](manual/en/17-upscaling.md), design: `docs/design/upscaling.md`.
- **Texture streaming.** Textures start with their small levels; the sharp ones are loaded in the background for what is near or large on the screen, within the quality level's texture memory, a few megabytes per frame. `TextureStreaming.IsSharp` (C#) tells a loading screen when the surroundings are sharp. Design: [design/texture-streaming.md](design/texture-streaming.md).
- **GPU culling.** Large scenes (Auto: from 256 objects) are culled on the GPU: a compute pass tests every object against the camera and each sun cascade and writes the instances and the arguments of indirect draws; objects whose materials share a shader are drawn with one multi-draw indirect call, also when their materials, textures or meshes differ: instances point to their material's values, the textures of all materials are in one table (Vulkan with descriptor indexing; design: `docs/design/draw-call-batching.md`), and static meshes share vertex and index buffers (the mesh arena, its buffer size is in Project Settings > Rendering). Same picture as the CPU path. WebGPU (browsers too) has no multi-draw: the GPU culls the same way and every batch that may show is an indirect draw of its own. Objects that stand still cost little CPU time: every view keeps their bounds and drawing order and works them out again only when they change. Design: `docs/design/gpu-driven.md`, `docs/design/mesh-arena.md`, `docs/design/still-objects.md`.
- **Shadows** (Project Settings → Rendering → Shadows). Before the camera view, every frame draws the shadow maps planned by `ShadowPlanner` (`src/Shadows.cpp`, CPU only, tested in `render_tests`):
  - **Main light: cascades (CSM).** The view up to the shadow distance is split into 1–4 slices, each with a layer of a depth texture array. By default the slices **fit the visible depth**: the GPU measures the range and histogram of pixel depths (a Depth Range pass, read back 2 frames later), and the planner splits the cascades where the pixels are (in an interior with a window, the near cascade's texel is ~3× smaller); without a measurement, a mix of uniform and logarithmic splits. A cascade is a sphere around its slice with its radius quantised to steps (with hysteresis), so its size does not change as the camera turns, and its centre snaps to whole texels: shadow edges do not shimmer when moving. *Staggered* draws farther cascades in turn (one per frame), *Sun direction step* changes the shadows' sun direction in steps (day cycle). Objects in front of the light's near plane are kept thanks to depth clamp. Shadows fade out at the end of the distance.
  - **Contact shadows** (optional): a short ray towards the sun through the depth buffer (prepass) closes shadows where the cascades are too coarse; steps per quality level. Debug views in the scene view (*Draw mode*): cascades, texel density, updates, the contact shadow mask. Manual: [Shadows and global illumination](manual/en/12-shadows-and-gi.md).
  - **Point, spot and area lights: an atlas.** A spot light gets one square tile, point and area lights six (the faces of a cube around the light). The tile size depends on how much of the screen the light's range covers; tiles are allocated as power-of-two blocks. At most "Max shadowed lights" of the most visible lights with `castShadows` get a shadow.
  - **Shadow caching.** A tile is redrawn only when what it sees has changed: every frame the renderer finds the casters that came, went, moved or look different, and redraws the tiles (cube faces) they are or were in. With GPU culling those tiles are culled on the GPU like the cascades ([design/gpu-driven.md](design/gpu-driven.md)). A static street with lamps costs zero shadow passes per frame. Materials that move vertices (wind, waves) are always redrawn.
  - **Filtering** always uses hardware depth comparison (a comparison sampler, 2×2 texels per sample): *Hardware PCF* with a 1 sample / 3×3 / 5×5 / 7×7 kernel (4 / 9 / 16 samples, the "optimized PCF" from The Witness) or *PCSS* for the sun (a blocker search, then PCF with a width that depends on the distance to the occluder: sharp at contact, softer farther away; sun size in degrees). Local lights always use PCF.
  - **Bias** in shadow-map texels, so the same values work for every cascade and tile: depth bias pushes objects away from the light in the shadow pass, normal bias moves the shadow lookup along the surface normal.
  - **The shadow pass uses the material's vertex shader** (with different frame data: the light is the camera), so vertex animation from a shader graph casts a correct shadow. The pipeline is depth-only; graphs with alpha clipping have an extra `psShadow` entry point that cuts the shadow map the same way as the image. Transparent materials do not cast shadows.
  - **In the ECS:** `DirectionalLight` / `PointLight` / `SpotLight` / `AreaLight` have `castShadows` (the sun yes by default, local lights no by default: a point light with a shadow is 6 views) and `shadowStrength`; `Model` has "Cast Shadows" in the inspector (the `kModelNoShadowCasting` bit in `flags`, in C# `Model.FlagNoShadowCasting`). Only the first `DirectionalLight` (the main light) casts a shadow. In Shader Graph, the sun's shadow comes from the Shadow output of the Main Light node and the engine input "Main Light Shadow".
  - **What is not there (yet) and why:** VSM/EVSM need moment maps (RG32F/RGBA32F colour, a blur, 2–4× the memory) and suffer from light bleeding, so they do not fit a depth-only pass; `ShadowFilter` has room for them. Bindless gives nothing with two shadow textures (it only makes sense for material textures). Recording shadows in secondary command buffers from many threads does not pay off with instanced draws; GPU culling + multi-draw indirect would gain more, and shadow views are already planned independently of each other.
  - **GPU test:** `render_tests --gpu build\Debug\shadowtest [--validation]` draws a test scene in a hidden window, saves `.ppm` images and checks pixels (shadow darker than light, no acne, PCSS softer away from the occluder, tile caching).
- **Screen-space indirect lighting (SSGI)** (the *Screen Space GI* environment effect, quality Off / Low / Medium / High / Ultra per quality level, for the player: `GraphicsSettings.ScreenSpaceGI`). Light bounced off what is visible on screen, computed every frame at ¼ (Ultra ½) resolution: horizons with a visibility mask (32 sectors per direction, constant thickness: light passes behind thin objects), the occluders' light from the previous frame's colour history (before fog and transparents; further bounces over time), the sky / `AmbientLight` in open directions, temporal accumulation with motion vectors and an à-trous bilateral filter. The result is spherical harmonics (luminance L1 + chrominance L0) that the material evaluates for its own normal (with the normal map) in `meIndirectDiffuse`; it replaces GTAO. With `me.livelight` in the project and a card that can trace rays, what the picture cannot answer comes from a grid of probes around the camera, kept up with a few rays a frame, which also lights leaves and cloth: an arcade stays lit when the sunny court leaves the view. No baking, a moving sun; Full, Compat and WebGPU (Compat / WebGPU at most Medium). Screen-space infrastructure shared with SSR: a depth pyramid, colour history with mips, reprojection, bilateral upsampling (`shaders/lib/me_screen.slang`). Code: `src/ScreenSpaceGI.cpp`, `shaders/ssgi.slang`; design [design/ssgi.md](design/ssgi.md), manual: "Shadows and global illumination".
- **Live light**, experimental (package `me.livelight`, the *Live Light* environment effect, `GraphicsSettings.LiveLight`). On cards with ray tracing units rays take the place of SSGI's search on the screen: a ray per pixel at half the resolution, lit from last frame's picture where the hit is visible, else from a cache of light in the world (a hash table of places, each updated with rays to the sun, a lamp and one bounce further), else on the spot. A room is lit through its door, mirrors show what is behind the camera, and walls of 5 cm keep light out. Other cards show the bake, probes, SSGI and reflections. Design: [design/live-light.md](design/live-light.md).
- **Surface cache GI and the choice of a method** (package `me.livelight`, the *Surface Cache GI* and *Global Illumination* environment effects, `GraphicsSettings.SurfaceCache` and `GraphicsSettings.GlobalIllumination`). The light is kept on patches of the surfaces in view, a few rays per patch and frame update it, and pixels only look it up: far fewer rays than live light, also on cards without ray tracing units (the engine's own trees in a compute shader). A map, a quality level or the player choose between baked, screen space, surface cache and ray traced; where one cannot run, the next simpler one does. Design: [design/surface-cache-gi.md](design/surface-cache-gi.md); how every method is checked while the camera moves: [design/gi-in-motion.md](design/gi-in-motion.md).
- **Ambient occlusion beside every method.** GTAO at half resolution darkens the light of the surroundings where things touch: all of it with sky, lightmaps and probes, and beside the surface cache and live light what is smaller than they can tell apart (SSGI has its own). For the player: `GraphicsSettings.AmbientOcclusion`. Design: [design/ambient-occlusion.md](design/ambient-occlusion.md).
- **One base light.** What reaches a surface from its surroundings (not from the lights drawn this frame) is chosen in one place, `shaders/lib/me_baselight.slang`: the light an object brings along (`DrawItem::light`, per instance, so objects with different light stay one draw), else the sky / `AmbientLight`. Materials in forward and deferred, SSGI, fog, water and particles all ask there. Lights have a mode (Live / Mixed / Baked) and `LightBaking` says what a bake does with a Static entity; baking itself is not there yet. The *Light sources* draw mode shows where surfaces take their light from. Design: [design/base-light.md](design/base-light.md).
- **Lightmaps** (package `me.lightmaps`): the light of still objects, path traced on the GPU in the editor, with any number of bounces and soft shadows. Lights choose by their mode what is baked: *Baked* all of it, *Mixed* what bounces and the shadows far from the camera, *Live* nothing. Screen-space GI adds what moving objects change on top. Design: [lightmaps](design/lightmaps.md).
- **Reflection probes.** A `ReflectionProbe` is a box with a prefiltered cube of its surroundings: baked in the editor, taken on demand or live. The reflected ray is corrected for the box, the brightness follows the light of the place, and the sky seen through windows is the one of now. Order: screen-space reflections, probes, the sky. Probes are found through the light clusters (no per-object assignment, no extra storage buffer). Design: [design/reflection-probes.md](design/reflection-probes.md).
- **Decals.** A `Decal` is a box that throws a material's picture onto the surfaces in it (color, normal, smoothness, metal, emission): walls, models, terrain and glass, in every render path. The editor's Decal tool puts them where the mouse points; `Decals.Place` leaves marks from C# without entities, and the oldest make room for new ones. Found through the light clusters like the probes. Design: [design/decals.md](design/decals.md).
- **Fog.** Height fog worked out along every view ray, and near the camera optionally volumetric fog: cells over the screen lit by the sun with its shadows and by lamps, with local fog volumes and noise. Both take the light of the place they are in (light probes, or what the running GI method found), so dark rooms stay clear while beams show in them. Design: [design/fog.md](design/fog.md).
- **Light shafts and lens flares.** Two volume effects, off by default: rays around the sun found in the picture alone, for weak cards and scenes without volumetric fog (which draws real ones and takes their place), and flares of the sun and lamps with the ghosts of real lenses, covered by whatever covers the light. Games make looks of their own (`.lensflare`: elements, textures, colors). Design: [design/lens-flares.md](design/lens-flares.md).
- **Depth of field.** *Gaussian* (two distance ranges, soft) or *Bokeh* (a thin lens, highlights become discs), with the focus at a distance or on what is in the middle of the picture (autofocus), gathered at half resolution without grain and only where something is blurred. Design: [design/depth-of-field.md](design/depth-of-field.md).
- **Motion blur** of the camera and of moving objects, with every anti-aliasing and render path, as long as a film camera's shutter is open: the same at 30 and at 300 frames a second. Players turn it on and off (`GraphicsSettings.MotionBlur`, `DepthOfField`). Design: [design/motion-blur.md](design/motion-blur.md).
- **GPU skinning.** An entity with a skinned mesh that something poses (package `me.animation`) gets a bone matrix palette and pose bounds in its `DrawItem`. A "Skinning" compute pass (the first in the graph) deforms such a mesh once per frame into that frame's vertex buffer (one dispatch for all instances of a mesh; with GPU culling they are also drawn with one call), and all later passes (camera, cascades, atlas, renderer features) draw it like a normal mesh. Shader graphs therefore see the skinned position in object space, and the pre-skinning pose comes from the Bind Pose Position / Bind Pose Normal nodes (a separate vertex stream; for static meshes it is the same buffer). The renderer does not depend on animation: it asks `me::skinPoseSource()` (`me/rendering/SkinnedPose.h`).
- **Blend shapes** (morph targets, shape keys) are imported from FBX and glTF, for still and skinned models. Weights come from the entity's `BlendShapes` component (Inspector, server), from clips, and from client code (`BlendShapeWeights`: lip-sync, blinking). The same compute pass adds the shapes whose weight is not 0, only to the blocks of vertices they move, so models without them cost nothing. [Design note](design/blend-shapes.md).
- **Several renders per frame.** The data of every `render()` (frame, materials, lights, clusters, instances) is appended to the frame's ring buffer and gets its own descriptor set, so one frame can draw the scene, previews and thumbnails. Thumbnails and previews have no shadows (their renderers get no shadow settings).
- **Render graph** (`me/render/RenderGraph.h`, package `me.graphics`). Every frame is described as passes (Raster, Compute, Transfer, Custom) and the resources they use. The graph inserts barriers and layout transitions itself, begins and ends dynamic rendering, culls passes whose output nobody reads, takes transient textures from a pool (textures with non-overlapping lifetimes share memory) and measures each pass's GPU time. Building the graph takes microseconds, so it is rebuilt every frame. The Frame Debugger captures the whole frame from it, step by step.
- **Renderer features.** Between the pipeline's passes (Shadows, Opaque, Grid, Transparent, Final) there are 10 injection points (BeforeRendering … AfterRendering) where any feature can add its own passes. The list is in Project Settings → Rendering → Renderer Features (add, reorder, enable, fields). Built in: **Full Screen Pass** (a built-in effect or a Full Screen Shader Graph with the Blit Source and Scene Depth nodes) and **Render Objects** (redrawing objects from a queue and render layers `Model.Layers` with another material and depth test: outlines, x-ray). You write your own features **in C#** (a `RendererFeature` class in the game's scripts, public fields = settings) or in C++ in a package. A feature only describes passes (a few calls per frame) and all the drawing happens in C++, so a C# feature is as fast as a C++ one.
- **Renderer extensions** (`me/render/RendererExtension.h`). The renderer knows nothing about terrain, water or effects: packages register their extensions in `RendererExtensionRegistry` when they are enabled, and every `SceneRenderer` creates instances of them (and recreates them when the registry changes). An extension gathers view data from the world, prepares it (upload, culling), adds compute passes and draws in the prepass, the opaque pass, the sun's cascades and after the sky (water surfaces, the underwater view). Terrain (`me.terrain/render`, `shaders/terrain.slang`) and water (`me.water/render`, `shaders/water*.slang`) have their code and shaders in their own packages; effects (`me.vfx/render`, `shaders/vfx.slang` and the VFX shader library `shaders/lib/me_vfx*.slang`) simulate and draw the particles in their extension, through generic hooks: GPU-computed "extension lights" binned into the renderer's light clusters (frame set bindings 18 and 19), the transparent sorting and a pipeline layout for particle vertex sources in shader-graph pipelines. Each of these three packages can be disabled in the Package Manager.
- **The contract for the future:** world → instance list → `SceneRenderer::render` → render graph.
- **Culling on the GPU.** The camera, the cascades and the local lights' tiles are culled in compute passes and drawn with multi-draw indirect. Occlusion culling leaves out what is hidden behind other objects, terrain patches included, and in the shadow maps the casters that the sun or the lamp cannot see, in two steps within the frame, so the picture is the same and nothing appears late (*Occlusion culling* in Project Settings → Rendering, `SceneRenderer::setOcclusionCulling`; [design/gpu-driven.md](design/gpu-driven.md)).
- **Depth first.** With leaves and other alpha-clipped surfaces or from 4 lamps, the depth of the opaque objects is drawn first even when no effect needs it, so only what one sees is lit (*Depth first* in Project Settings → Rendering, `SceneRenderer::setDepthPrepass`; [design/depth-prepass.md](design/depth-prepass.md)).

## Shaders and materials (Shader Graph)

Package `me.shadergraph` (editor only). You build shaders from blocks (nodes), and the game gets ready SPIR-V: it compiles nothing at run time.

```
Assets/Water.shadergraph   graph (JSON)        -> Library/Imported/<id>.shader  (SPIR-V + property list)
Assets/Water.mat           graph + values      (e.g. another colour, another texture)
Assets/Waves.png           texture             -> Library/Imported/<id>.tex     (compressed: BC7, BC5, BC6H; + mipmaps)
Assets/MyNodes.slang       custom nodes        (functions marked // @node)
```

**Material types.** A Lit graph has a type: standard, skin (soft red edges of light, ears that glow), leaves (light from the other side), clear coat (car paint), cloth (sheen) or glass (refraction, frosting, absorption). `Create → Material of a Type` needs no graph; a material's type can be changed in the Inspector. [Design note](design/material-types.md).

**Creating and using.** Project → Create → Shader Graph (Lit / Unlit / Full Screen), then Create → Material (or right-click the graph → Create Material). You assign the material in the `Model` component (the `material` field) or by dragging it from the Project panel onto a model in the scene view. `Model.material` can also point straight at a graph (then with its default values). A `MaterialValues` component changes up to four properties of the material for one entity (team colors, a hit flash, a texture of its own) without breaking instancing. Groups of nodes used in several graphs go into a **subgraph** (Create → Shader → Shader Subgraph): its blackboard properties are the node's inputs, its Output node the outputs. No material = the engine's default material (vertex colours × tint).

**The Shader Graph window** (double-click a `.shadergraph`):

| Part | What it does |
|---|---|
| **Canvas** | Right-click or Space: add a node (search, categories). Dragging from a pin: a connection; dropping it on empty space opens the search with nodes of a matching type and connects them right away. Dragging a connected input detaches the link. Alt+click on a link: delete. Middle / right button: pan, wheel: zoom, F: frame selection. Ctrl+C/V/X/D, Delete, Ctrl+Z/Y, Ctrl+S. Unconnected inputs have value fields on the nodes. |
| **Vertex / Fragment** | Output nodes. Vertex only says where the vertex is in object space (unchanged by default): the engine does the object → world → screen transform itself. Fragment: Base Color, Normal, Metallic, Smoothness, Emission, Ambient Occlusion, Alpha, Alpha Clip (Lit), and in Unlit the final colour. |
| **Blackboard** | Material properties (colour, texture, float, vectors, int, bool). Drag one onto the canvas to use it. The reference name (`_BaseColor`) is the key in `.mat` files. |
| **Engine inputs** | Under the Blackboard: values the engine gives every shader, grouped (Camera, Main Light, Lights, Ambient, Time, Screen, Object, Matrices). Drag one onto the canvas (or double-click) to get a small node with one output, e.g. "Main Light Direction" or "Camera Position". They are in the node search too. |
| **Graph inspector** | Graph: Lit/Unlit, opaque/transparent, blend mode, rendered faces (front / back / both), depth write and test, alpha clipping, normal space, queue. Node: its settings (e.g. the Custom Function code). Property: type, default value, slider, HDR, texture filtering and wrapping. |
| **Preview** | A sphere / cube / plane with the current graph, compiled in the background on every structural change (rotate: drag, zoom: wheel). Changing a value alone (a field on a node, a property's default value, a texture) compiles nothing: the preview is compiled with these values as hidden material parameters, so it reacts live while you drag. The saved shader has them as constants. "Preview Selected Node" shows the result of one node. Errors are attached to nodes (red frame + description). "Show Generated Code" shows the Slang. |

**Nodes** (about 160): Input (constants, colour, time, position / normal / tangent / view direction in different spaces, UV, vertex colour, screen position, instance ID, front/back face), **Input > Scene: engine values** (Camera, Main Light = the sun, Ambient, Screen, Object = the entity's Transform and tint, Transformation Matrix: model / view / projection and inverses, Object To Clip), textures (Sample Texture 2D / LOD, Triplanar, Texel Size, Texture Asset), Math (basic, advanced, range, round, trigonometry, vectors with Transform between spaces, Fresnel, Rotate About Axis, interpolation, derivatives, matrices, waves), Artistic (contrast, hue, saturation, white balance, channel mixer, 22 Blend modes, masks, normal maps: blend / strength / from height / from texture / unpack), Procedural (gradient / simple / simplex / fractal noise, Voronoi, ellipse, rectangle, polygon, checkerboard), UV (Tiling And Offset, Rotate, Twirl, Spherize, Radial Shear, Polar, Flipbook, Parallax), Channel (Split, Combine, Swizzle, Flip), Logic (Branch, Comparison, And/Or/Not, ...), Lighting (Lit Shading, Main Light Diffuse / Specular, Additional Lights: point / spot / area lights from the pixel's cluster; custom lighting in Unlit graphs, e.g. toon). Lit Shading and the Lit master take all lights into account.

**Custom nodes**, two ways:

1. **Custom Function** in a graph: inputs and outputs as a list of types (`float3 Color, float Amount`), and Slang code typed in the inspector or a function from a `.slang` file.
2. **A node library**: any `.slang` file in Assets (Create → Shader → Slang Node Library gives an example). Every function marked with a comment appears in the node menu in the Custom category; parameters are inputs, `out` parameters and the return value are outputs:

```hlsl
#include "me_nodes.slang"   // the engine's helpers (noise, blend, colours); me_core.slang: camera, sun, matrices

// @node Effects/Dissolve: Burns the surface away along the noise.
float4 Dissolve(float4 Color, float Noise, float Amount /*= 0.5*/, out float Alpha)
{
    Alpha = step(Amount, Noise);
    return Color;
}
```

**Materials and textures in the inspector.** `.mat`: the choice of graph, the values of its visible properties (changes show in the scene and the preview while you drag; the file is saved when you release), "reset" returns to the graph's values, a preview on a sphere. **Pack maps...** next to the ORM map makes one from separate occlusion, roughness and metallic textures. Textures: type (sRGB colour / normal map / linear data; guessed from the file's name at first), mipmaps, maximum size, preview.

**How it works.** The graph is turned into Slang code (`CodeGen.cpp`) that defines only `sgVertex()` and `sgSurface()` and includes `shaders/lib/me_graph_main.slang`: that file has the entry points, transforms and lighting (PBR: GGX + Lambert, sun + ambient + clustered lights), shared with the default material. After the engine's shader library changes, graphs are recompiled when the project opens. `slangc` (downloaded when the engine is built) compiles the code to SPIR-V. The engine's shader library: `packages/me.render.universal/shaders/lib` (`me_core.slang`, `me_lighting.slang`, `me_shadows.slang`, `me_nodes.slang`, `me_graph_main.slang`). The `shadergraph_tests` test compiles every node in every entry point (`vsMain`, `psMain` and `psShadow` for shadow maps).

## Adding a feature

Example: healing. All the "networking" work is declarations and one handler.

You create scripts in the editor (Project → Create) or as plain files in the right `Scripts/` folder.

**1. `Scripts/Shared`: data and messages** (both sides see them)

```csharp
[Component]
public partial struct Mana : IComponent
{
    [Sync(SyncMode.Reliable)] public int Current;   // sent to everyone who sees the entity
    [Sync(SyncMode.OwnerOnly)] public int Regen;    // only to the owner
}

[ServerRpc] public partial record CastHeal(EntityId Target);              // client -> server
[ClientRpc] public partial record Healed(EntityId Target, int Amount);    // server -> clients
```

**2. `Scripts/Server`: logic** (authoritative, validates everything)

```csharp
public sealed class HealSystem : ServerSystem
{
    [Handler]
    void OnCastHeal(Player player, CastHeal msg)
    {
        var self = Net.ViewerOf(player);
        ref var mana = ref World.Get<Mana>(self);
        if (mana.Current < 10 || !World.Has<Health>(msg.Target)) return;
        mana.Current -= 10;                          // changing a field = automatic replication
        World.Get<Health>(msg.Target).Current += 25;
        Net.SendNearby(msg.Target, new Healed(msg.Target, 25));
    }
}
```

**3. `Scripts/Client`: presentation and input**

```csharp
public sealed class HealFx : ClientSystem
{
    [Handler] void OnHealed(Healed msg) => /* effect, a number above the head */;
}
// somewhere in input handling:  Net.Send(new CastHeal(target));
```

You do not write serialization, packet IDs or registration. The generator (`Engine.Generators`) and type discovery at startup do that. Systems are created automatically for every class that derives from `ServerSystem` or `ClientSystem`.

## Events (Event Bus)

A component is **state** (it lasts, is saved in the scene, replicated), an RPC is **a message between the server and a client**. An event is a third thing: a one-off "this happened" for everyone interested **in the same world** (the server or one client): other systems, UI, audio, quests, statistics. No adding components to entities for a moment just to pass data along.

| You need | Use |
|---|---|
| data that lasts and should be visible in the editor / on clients (HP, inventory) | a component |
| to tell the other side something (client → server, server → clients) | an RPC |
| to tell the rest of the same side something (a player picked up an item, an enemy died, a UI button was clicked) | an event |

A typical interaction in the world combines both: the client sends an RPC ("I open the chest"), the server's handler checks it and emits a `ChestOpened` event, and loot, quests and logs each react to it on their own, without knowing about each other.

```csharp
// Scripts/Shared (or Server / Client if only one side uses it). Project → Create → C# Event
[Event]
public partial struct ItemPicked : IEvent
{
    public EntityId Player;
    public AssetRef Item;
    public int Count;
}

// emitting: in a system or any code that has a World
Events.Emit(new ItemPicked { Player = self, Item = item, Count = 1 });

// push: a method in any system of this side
[Handler] void OnItemPicked(in ItemPicked e) { ... }

// pull: every system has its own cursor and sees every event exactly once
foreach (ref readonly var e in Events.Read<ItemPicked>()) { ... }

// an object outside systems (e.g. a UI window)
var sub = World.Events.Subscribe<ItemPicked>(OnPicked, "InventoryWindow");
sub.Dispose();  // end of the subscription
```

Why this way and not a classic event bus with immediate callbacks:

- **Deferred.** `Emit` only copies the event into a queue. Handlers run right after the system that emitted it finishes its call (and at the end of the frame), in emission order. A handler can therefore create and destroy entities, and a `ref` to a component that the emitting code still holds stays valid. Events emitted in a handler arrive in the same pass, after the ones already waiting. A loop A → B → A is stopped after 65,536 events with a warning.
- **Data like components.** A struct without references (numbers, `Vector3`, `EntityId`, `AssetRef`, `FixedString64` for short text), described by the generator. No allocations, read in place (`ref readonly`), and the editor shows every event's fields without extra code.
- **Push and pull.** `[Handler]` for reactions, `Read<T>()` for batch processing in `OnTick` (e.g. all hits this frame). An event can be read in the frame it was emitted and in the next one, then it is gone. That way a reader sees it whether it runs before or after the emitting system.
- **Local.** Every world has its own bus (`World.Events`), nothing goes over the network and nothing goes into the schema hash. Changing an event's struct works with hot reload without stopping the game. `[Handler]` subscriptions are reattached automatically; redo `Subscribe` ones in `OnReload`.

C++ (engine packages, e.g. physics zones: `TriggerEntered`) uses the same bus: `world.events().registerType<T>("Name", {ME_FIELD(...)})`, `emit(T{...}, "Package")`, `subscribe<T>(fn, "name")`. The C# counterpart is an `[Event]` with the same name and field layout.

**In the editor:** Window → Analysis → **Events** (Ctrl+8), in play mode:

- choice of world (server, each client, by default the one in the scene view),
- a list of types: how many there were in the last frame, how many handlers and readers (`R`) each type has; clicking one shows only that type, its handlers (call count, average time) and readers,
- a live log: frame, event, **who sent it** (`System.Method`, a package or "Editor"), how many handlers it reached (an orange 0 is an event nobody handled), field values; a text filter, hiding types, details of the selected event,
- **Pause** on a type stops play mode when such an event is emitted in any world, and marks it in the log,
- **Send**: enter values and emit an event by hand (or "Emit Again" the selected one), e.g. to check UI without playing.

Recording only runs while the window is open (or a pause on a type is set). Otherwise events cost only a copy into the queue. The Profiler shows `Server events` / `Client events` counters and separate handler zones.

## Input and cameras

The engine has no built-in controls or player camera. It provides **input actions** and **cameras as entities**, and the game joins them in client systems (full description: Help → Documentation → Input and cameras).

**Input actions** (`ProjectSettings/Input.json`, Window → General → Input Actions). An action is something the player does (`Jump`, `Move`, `Look`), of type `Button`, `Axis` or `Vector2`, with bindings: a key, a mouse button, mouse movement, the wheel, a stick, a trigger, a gamepad button (`Keyboard/Space`, `Mouse/Delta`, `Gamepad/LeftStick`, ...). Composites: `2DVector` (WASD as a vector), `1DAxis` (two keys as an axis) and `Modifier` (the binding works only while a modifier is held, e.g. right mouse + mouse movement). Button interactions: press, release, hold (`HoldProgress`), tap, multi-tap. A binding can have a scale (negative inverts the axis), sticks have a dead zone.

```csharp
Vector2 move = Input.Action("Move").Vector;
if (Input.Action("Jump").Triggered) ...
if (Input.PressedControl is { } c) Input.Action("Jump").SetBinding(0, c);   // player's keys, saved in Prefs
```

There is one way to use them: a client system reads the action state in `OnTick`. The engine evaluates all actions once per frame, before the first system runs, so every system sees the same values, with no callbacks and no allocations. Events do not suit continuous values (movement, looking around), and buttons have "this frame" fields anyway (`Triggered`, `WasPressed`, `WasReleased`). C# evaluates actions from `InputState` (`core/include/me/core/Input.h`: keys, mouse, gamepad from SDL3), filled in by the client window or the editor's Game window (`me.graphics`: `InputCollector`). For things that are not actions there is device access (`Input.MousePosition`, `Input.IsDown(Key.F3)`, `Input.Gamepad(i)`, `Input.Touches`), and `Input.CursorMode` sets the cursor: free, locked for turning the camera (`Input.CursorLocked`) or confined to the view. Gamepads keep a slot each (0..3) while connected: `Input.Player(i)` is local player `i`'s own input for split screen (their gamepad; player 0 also the keyboard and mouse), and UI documents can be tied to a player's camera and gamepad (`UiDocument.Camera`, `UiDocument.Player`). Touch screens give `Input.Touches` and the `Touch/Press`, `Touch/Position`, `Touch/Delta` bindings; sticks and buttons on the screen are UI elements that play actions (`Joystick`, `Button` with an action). `Input.Rumble` shakes the gamepad of the player (`Input.Player(i)`: theirs), and `Input.LastDevice` tells what they used last.

**Several people on one screen, online too** (`LocalPlayers`, C#): each has a client of their own in the same window (`GameSession` keeps one `ClientHost` per person), so each has a connection, an account, a world, Prefs and a copy of the client systems, and a part of the screen (`LocalPlayers.Layout`, `LocalPlayer.View`). Game code written for one player works as it is. The first player's client leads the screen from the menu into games; `LocalPlayers.Add` brings in the others at any time, with a gamepad or a share of the keyboard. See [design/split-screen-online.md](design/split-screen-online.md) and the manual's "Single- and multiplayer games".

**Cameras** (`Camera` in `me.rendering`): an entity with `Camera` (perspective / orthographic, field of view, range, priority, background colour) and `Transform`. The client draws the camera with the highest priority, looking along the entity's -Z. A camera is client-side: in the scene it has the **`ClientOnly`** component (`me.netcode`), so the server does not create it, and every client creates its own copy with a local id before the game code starts (play mode: `PlaySession`, build: the client reads the scenes of the default map). Client systems move it freely (`Camera.FindActive(World)`, `Transform.LookAt`, `Camera.ScreenPointToRay`). Without a camera the client shows "No camera". The renderer draws several views with one set of resources (`SceneRenderer::createTarget` / `setTarget`): that is how the editor has the Scene and Game windows, cameras draw into render textures (every frame, every Nth frame with `Camera.RenderInterval`, or on `Camera.RequestRender()`, and cheaper than the game's quality level with `Camera.Effects` and `Camera.RenderScale`) and split screen puts several cameras on the screen (see [design/render-targets.md](design/render-targets.md)).

## Saving data: database and Prefs

Components live as long as the world. What has to survive a restart is saved by two mechanisms (full description with examples: the Database package page and the "Saving data" chapter of the manual):

| You need | Use | Where |
|---|---|---|
| game data across server sessions: accounts, characters, inventory, guilds, world state | `Db` (package `me.database`) | server |
| local settings: volume, keys, last server | `Prefs` in any system | client (and server) |

**A database without SQL.** A record is a plain C# class with a key. The engine creates tables, columns and queries itself:

```csharp
[Persistent("players")]
public sealed class PlayerSave
{
    [Key] public string Account = "";
    [Indexed] public string Name = "";      // its own indexed column: fast lookups
    public int Level = 1;
    public List<string> Items = new();      // lists, nested classes, Vector3, enums
}

Db.Save(save);                                                   // does not block the tick
var save = await Db.LoadOrCreateAsync<PlayerSave>(account);      // code after await: next tick, server thread
var top = await Db.Query<PlayerSave>().Where(p => p.Level > 10).OrderByDescending(p => p.Level).Take(10).ToListAsync();
Db.Set("world.day", 12);                                         // single values
```

- **A record is JSON** (the `_data` column) plus columns for the key and `[Indexed]` fields. Adding or removing a field needs no migration (missing fields get the class's default values), and a new `[Indexed]` is filled from the saved records. C# `Where` / `OrderBy` are translated to SQL for every database. Indexed fields are read from their column, others from the JSON.
- **Saving in the background.** `Save` copies the record and returns at once. One thread writes the collected changes in batches, in a transaction, every *flush interval* (0.5 s by default). Reads see writes that are still waiting, and a query first waits for the write. When the server stops, everything is written.
- **Failures.** When the database does not answer, writes wait and are retried. If the server shuts down while the database is still down, they stay in `Saved/Database/unsaved-*.json` and are written at the next start. A write rejected by the database (e.g. a duplicate value of `[Indexed(Unique = true)]`) does not block others and goes to `Saved/Database/rejected.jsonl`.
- **`await` in systems.** Every world has its own `SynchronizationContext`: code after `await` returns to the world's thread at the start of the next tick (server) or frame (client). After the world stops or a hot reload, pending code is abandoned, so it does not keep old game code in memory. Analyzer rule ME109 warns only about `ConfigureAwait(false)`.

**Where the data lives** (Project Settings → Database, the file `ProjectSettings/Database.json`): a separate profile for play mode and for the built server. By default **SQLite**, i.e. one file without installing anything (`Saved/Database/editor.db` in the project, `Saved/game.db` next to the server). For production, **PostgreSQL** or **MySQL / MariaDB**: on the same machine as the game server (e.g. Docker) or as a hosted database. The game code does not change. `${NAME}` in a connection string is an environment variable (passwords stay out of git), and the server's `--db` / `--db-provider` and `ME_DB_CONNECTION` / `ME_DB_PROVIDER` override the build's profile. Players never connect to the database, only the server does.

The database code is in C# (`managed/Engine.Managed/Database`, through ADO.NET). The drivers (Microsoft.Data.Sqlite, Npgsql, MySqlConnector) are built by `managed/Engine.DatabaseDrivers` into `bin/managed/Database/`. They are loaded only on the first use of `Db`, and a game build copies them only to the server (with native SQLite for the build's platform). The client never gets them. `managed/Engine.Managed.Tests` tests it all (`build.bat test`): SQLite always, PostgreSQL and MySQL / MariaDB when `ME_TEST_POSTGRES` / `ME_TEST_MYSQL` contain connection strings.

**Prefs** are local, typed settings that survive a restart: `Prefs.Get("volume", 0.8f)`, `Prefs.Set("volume", 0.5f)`, `Prefs.Section<GraphicsSettings>()` (a whole settings class, saved by itself). A value can be anything that serializes to JSON. Saving is automatic (a second after a change and on exit) and atomic, with a `.bak` copy, so a crash does not corrupt the file. The client keeps Prefs in the user's folder (`%APPDATA%\Company\Game\prefs.json`), not in the game folder, which may be read-only and is cleaned on updates. Project Settings → Player → *Prefs in the game folder* switches to `Saved/prefs.json` next to the game (portable games), and `--user-data <folder>` picks any folder. In play mode the server and each client have their own file in the project's `Saved/Prefs/`. Window → Analysis → Prefs shows and edits them, also during play.

## How networking works

| Mechanism | How |
|---|---|
| **Tickrate** | The server runs the simulation at a fixed step (20 Hz by default, Project Settings → Network) and sends changes every tick. The client updates every frame. |
| **Delta** | Per client and per entity, the server keeps a "shadow": what the client has already acknowledged. It sends only the fields that differ from it. |
| **`Unreliable` fields** (position) | Unreliable channel. A field is sent until the client acknowledges it (ACK: the newest tick + a bitmask of the 32 previous). A lost packet breaks nothing; whole packets are never retransmitted. |
| **`Reliable` / `OwnerOnly` fields** (HP, gold) | Reliable, ordered channel, sent only on change. |
| **AOI (interest management)** | A 2D grid. A client gets only entities within `interestRadius` of its "viewer", with hysteresis when leaving. Spawn and despawn are automatic. |
| **Bandwidth budget** | A snapshot starts with about 1200 B per client per tick and follows the player's connection from there: up while there is more to send and packets arrive, down when they queue up or get lost (8 to 128 KB/s by default). Entities that did not fit get a higher priority in the next tick; component types can have their own priority (`[Component(NetPriority = 4)]` in C#, or Network → Crowds). |
| **Spawns** | Thousands of entities coming into view at once (joining, entering a city) are spawned over several ticks: the closest and the important ones first, linked entities together, as fast as the player's connection confirms them, up to 512 KB/s by default ([design](design/crowd-replication.md)). |
| **Crowds** | Numbers (integers, quantized floats, positions) go as differences to the values the client confirmed; entities beyond 40 m are sent less often (up to every 3rd tick at the view distance) and clients interpolate over the longer gaps. A crowd of 300 NPCs costs about half the bytes. Entities marked `CrowdMember` go farther: beyond 60 m a client has only their look, and their places come together, about 4 bytes each, twice a second ([design](design/crowd-replication.md)). |
| **Quantisation** | `[Quantize(min, max, bits)]`: a position takes 24 bits per axis instead of 32. A change smaller than a step is not sent. `Transform.Position` (`WorldPosition`) is exact at any distance from the origin, and its range and precision on the network are project settings ([far worlds](design/far-worlds.md)). Rotation (`Transform.Rotation`, a quaternion, and any `Quaternion` field) goes as "smallest three": 2 bits + 3 × 10 bits, error below 0.2°. `[Angle]` wraps an angle into its range (instead of clamping), so an angle that grows forever on the server reaches clients correctly. |
| **Interpolation** | The client renders about 100 ms in the past and interpolates between states: position linearly, rotation by slerp, both from the same moment (`ClientNet.TryGetInterpolated`). A server that lost time (a hitch in a local game, where the missed ticks are dropped) is noticed within a second or two: the client's clock then runs slower until there is a next state to interpolate towards again. |
| **RPC** | Typed messages. The ID is an FNV-1a hash of the name, computed the same way in C++ and C#. The server rejects unknown IDs and messages in the wrong direction. |
| **Version compatibility** | On connecting, the client and the server compare a schema hash (components and messages). An incompatible client is rejected. |

Components without `[Sync]` fields never leave the server. They can live only in `Game.Server.dll`, which in a multiplayer game you do not give to players (a single-player game has it in the client, because it runs a local server).

`tests/engine_tests.cpp` checks the most important guarantee: with 15% packet loss, jitter, a small bandwidth budget, components being added and removed and a client joining late, every client reaches exactly the server state it is allowed to see. It also checks that `OwnerOnly` fields do not leak to other players.

### Player movement prediction

Without prediction the client sends "I want to go right", the server moves the character at the next tick, and the client sees it only in a later snapshot. At 20 Hz with interpolation that is a delay of about 100–200 ms plus ping. With prediction the character moves at once, without waiting for the server:

1. Every frame the client code says what the player wants: `Net.SetMoveIntent(direction, jump)`. The character makes its steps at the start of the next frame, before the client code runs, so a camera placed on it with `Net.TryGetInterpolated` stands where that frame shows the character.
2. The engine turns that into commands at a fixed rate (60/s, independent of FPS and the server's tickrate), immediately computes the movement with the same physics code as the server, and sends the commands. Each one goes in several consecutive packets, so a lost packet costs nothing.
3. The server executes the same commands (at most as many as time allows, so a sped-up client gains nothing) and every tick sends back the character's state after the last command.
4. The client compares that state with its prediction for that command. If the difference exceeds 2 cm (another player blocked it, something pushed it, the server teleported it), it returns to the server's state and replays the commands the server has not seen yet. The visible jump is smoothed (Project Settings → Prediction), and large differences (a teleport) snap at once.

Other players and NPCs are still interpolated from snapshots, without prediction, so there is no risk of "predicting" them in the wrong place. The editor's Network panel shows, for each client, the number of corrections and unacknowledged commands. The `character prediction and correction` test checks it all with 80 ms lag, jitter and 5% packet loss: the character moves at once, after stopping it matches the server to within 1 cm, there is not a single correction, and a teleport from the server is corrected.

### Fast interactions over the network (block, dodge, parry, projectiles)

For combat where milliseconds matter, the engine provides mechanisms, not mechanics: it has no parrying, stance or health, but it has a shared timeline and the knowledge of who saw what and when (design: [design/realtime-interactions.md](design/realtime-interactions.md), manual: [What the source, the target and a watcher see](manual/en/15-source-target-watcher.md), tutorial 10).

- **Network time and the input stream** (`me.netcode`): `NetTime.Now` in microseconds on the server and the clients; "Network" input actions go to the server with the moment the devices were read; the server clamps the times to the range allowed by the measured latency.
- **Timed actions** (`me.actions`): `.action` files with windows (`Actions.IsInWindow(entity, ActionTags.Guard, time)` gives the same answer everywhere), a start from the moment of the press, one message per action.
- **High-fidelity groups** (`NetFidelity`): every client shows entities close to each other with one small delay; the server knows that delay and keeps a history of their states.
- **Interactions** (`me.interactions`): `Interactions.Request` at the moment of contact, resolved by the game's `[InteractionResolver]` the way the target (`TargetView`), the source (`SourceView`) or the server saw it; the judge's client knows the result at once, watchers get the contact and an elastic hit-stop.
- **Projectiles** (`me.projectiles`): the trajectory is computed from time, the launch is sent once, hits are judged on the target's timeline.
- **Security and telemetry**: per-channel event limits, `[InputValidator]`, fast-clock detection, `NetTelemetry` (JSON export, the MCP tool `net_telemetry`).

A game that does not use this pays nothing: without network actions and without `NetFidelity` there are no extra messages and no work in the tick.

## Single-player games

A single-player game is a client that runs the server in its own process (**the local server**, `LocalServer` in `me.netcode`) and connects to it through an in-memory network. It is the same `ServerHost` as on a dedicated server, so maps, packages, replication and the game code (`Scripts/Shared | Server | Client`) do not change. By default the client ticks the server on its own thread before its own frame; Network → Local game → Server loop can give the server its own thread, or tick it right after the player's commands so the frame shows their result at once. Play mode in the editor has always worked this way.

| | |
|---|---|
| **Game type** | Project Settings → Player → Game type: `multiplayer` (default: dedicated server + client), `singleplayer` (a client alone with a local server), `both`. Start mode: `auto` (a local game or connecting straight away) or `menu` (the game code decides). |
| **Session** | `Session.StartLocal(new LocalGame { Map, Save })`, `Session.Connect(address)`, `Session.Leave()`, `Session.Mode` (None / Local / Remote), the `SessionChanged` event. On the server, `Net.IsLocal` (a local game) and `Net.IsHost(player)` (its host, not a friend who joined). |
| **Pause** | `Simulation.Paused` and `Simulation.TimeScale` (server), `Session.RequestPause(bool)` and `Net.ServerPaused` (client). Only the host of a local game may pause unless `GlobalSystem.OnPauseRequested` says otherwise. While paused the server does not tick, and the client's interpolation stops with it. |
| **Saved games** | `SaveGames.SaveAsync(slot)` / `LoadAsync` / `List` / `Latest` / `Delete`: all map instances, the global world, characters and player owners, simulation time. `[Transient]` skips momentary state. Files `Saves/<slot>.mesave` next to Prefs, saved atomically with a `.bak`. |
| **Local network** | Network → Local game: 60 Hz, 1.5 ticks of interpolation, no snapshot budget. Prediction stays. A player without `me.auth` has the account `local`. Server loop: `frame` (default), `thread` (the server on its own thread), `afterCommands` (a tick right after the player's commands, no interpolation: action games). |
| **Host co-op** | `Session.OpenToNetwork(port)` opens a local game to friends: the local server gets a second transport (ENet, UDP) next to the in-memory network, and friends join with `Session.Connect`. Needs game type `both`, or `singleplayer` with Player → Host co-op; `Session.CloseToNetwork()` disconnects them. Without `me.auth` friends are guests with stable accounts (`guest:<hash>` of an id their game keeps), so they get their characters back after rejoining or loading a save. The host asks its router to forward the port (NAT-PMP, UPnP; `Session.PublicAddress`). With a rendezvous service (`MultiEngineRendezvous`, Project Settings → Network → Local game) the host gets `Session.JoinCode` and friends join with `Session.ConnectWithCode`: UDP hole punching through both routers, or the service's relay when that fails. |
| **Build** | `singleplayer`: only the client folder, with `Game.Server.dll` and the server parts of packages. `both`: such a client + a dedicated server. The build window warns that server code goes to players. |

More: the manual page [Single- and multiplayer games](manual/en/09-single-and-multiplayer.md), the tutorial [Single-player game](tutorials/en/07-singleplayer.md), the design: [design/singleplayer.md](design/singleplayer.md).

## Loading screens and heavy work

- **One screen, one progress.** While a map loads, the engine covers the picture until its files, scenes, models, textures, shaders and the server's first view are there. A UI document of the game draws it (Project Settings → Player → Loading screen, or per map) and reads `$progress`, `$step`, `$busy`, `$map`; without one there is a plain screen.
- **From game code, without a change of map.** `await LoadingScreen.Run("@loading.city", async load => ...)` on a client; `Net.LoadingScreen(player, text, work)` on a server, which covers the player before it moves them and lets the screen go when their game shows the new place.
- **Work in pieces.** `await Work.Yield()` in a loop keeps a frame or tick short: every world has a time for such work (settings, `Work.Budget`), more of it behind the screen.
- **The picture keeps moving.** Scenes are read on another core, the systems of a local game's server start over several frames, and a player who changes the map stays in the old one until the new one has started.
- **Loading ahead.** `Assets.PreloadAsync(prefab, texture)` and `Maps.PreloadAsync("Crypt")` keep things ready in memory until they are disposed.
- **The first screen.** A built game starts with "Made with Multi Engine" and loads behind it (Project Settings → Player → Start screen). The game's own picture or UI document can take the middle, with the engine's logo small in a corner, and the loading screens share its background, colors and animations; Project Settings previews both. The engine's license asks for the logo there or in the main menu ([the engine's logo in your game](manual/en/19-engine-logo.md)).
- **Who is still loading.** `Net.IsLoading(player)` and the event `PlayerLoaded`. Alone in a local game the world waits behind the screen.

More: [the manual page](manual/en/18-loading-screens.md), design: [design/loading-screens.md](design/loading-screens.md).

## Physics (Jolt Physics)

Physics is the `me.physics` package (`packages/me.physics`), which a project without physics can disable. Physics is computed by [Jolt Physics](https://github.com/jrouwe/JoltPhysics) 5.7: multithreaded, deterministic, used among others in Horizon Forbidden West. ECS components are the source of truth, and Jolt only does the computation. Every tick the engine creates, changes and removes bodies so that they match the components, and writes the results back to `Transform`. Game code never sees Jolt types.

| Component | What it does |
|---|---|
| `Collider` | Shape: box, sphere, capsule, cylinder, tapered capsule and cylinder (cones), convex hull, plane or mesh (`Mesh`: the model's triangles from `Library/Imported/<id>.col`, exact for stairs, ramps and level geometry; dynamic bodies collide with its convex hull; `Background`: the shape is made on other threads and the body comes when it is ready, `Physics.Preload` makes it ahead). Size times `Transform.Scale`, offset `Center`, turned by `Rotation`. `Seamless` says that the ground goes on past a mesh's border, so wheels cross the seam between two pieces without a bump ([design](design/ground-seams.md)). `Body` makes it one more shape of another entity's body (tables, cars, turrets; [design](design/collider-shapes.md)). Without a `RigidBody` it is a static object: a wall, a tree, a floor. An entity with a collider but no model is invisible in the game (a collision area only); the editor shows it as an outline. |
| `RigidBody` | Motion: `Static`, `Kinematic` (moved by game code through `Transform`, e.g. doors or platforms, and pushes other bodies) or `Dynamic` (simulated: falls, collides, can be pushed). Mass, friction, restitution, damping, gravity, rotation lock. `Velocity` can be written to throw a body. |
| `CharacterController` | A walking character (Jolt CharacterVirtual): slopes (`MaxSlope`), stairs (`StepHeight`), gravity, jumping, air control, pushing crates. Players control it through input with prediction (see [Player movement prediction](#player-movement-prediction)). NPCs go where server code sets `Move`. Writing `Velocity` on the server is a knockback. |
| `AlwaysRelevant` | The entity reaches every client regardless of distance (floor, terrain, large colliders). |
| `Joint` | Connects its body to another body or to the world (Jolt constraints): `Fixed` (welded), `Hinge` (doors, wheels), `Slider` (drawers, lifts), `Point` (ball and socket), `Distance` (ropes, springs), `Cone` and `SixDof` (ragdolls: swing cones, twist and per-axis limits), `Gear`, `RackAndPinion`, `Pulley` and `Path` (carts, lifts and cable cars on the curve of a `Spline`, [design](design/path-joint.md)), with limits, springy limits, a velocity or position motor, at a set speed if wanted (cones and six degrees of freedom hold a whole pose), friction and a break force (`JointBroken` event); several joints on one body through `Joint.Body`. Simulated on the server only. |
| `Vehicle`, `VehicleWheel` | A dynamic body that is driven, and its wheels: suspension, engine, gears, differentials, anti-roll bars, hand brake (Jolt's vehicle constraint). The player who owns it drives it, with prediction like their character; the server drives the others. Cars and trucks, motorcycles that lean into bends, tracked vehicles. Clients turn, steer and spring the wheels themselves (entities or bones of the model). [Design](design/vehicles.md) |
| `Spline` (core) | A curve through any number of points, edited in the scene view: smooth by itself, with Bézier handles, a B-spline or straight. `Path` joints ride on it, roads and rivers of terrains follow it. C#: `Splines` makes curves and finds places along them (rails, pylons, camera dollies). The package `me.splines` places and bends models along one and moves entities on it. |
| `Collider` as a zone (`Trigger`) | A zone: nothing collides with it, and bodies and characters entering and leaving it are `TriggerEntered` / `TriggerExited` events on the EventBus (server: per map instance, in a deterministic order, also when an entity disappears inside the zone or changes map; client: the same for what it sees, for effects). |

From game code (the static `Physics` class from the `MultiEngine.Physics` assembly, working on the world whose code is running): `Physics.Raycast`, `Physics.SphereCast` (e.g. a camera with collision), `Physics.OverlapSphere` / `OverlapBox` (results into a `Span<EntityId>`, no allocations, in entity order) on the server and the client, and `Physics.AddImpulse(entity, impulse)` on the server; queries take `ignore` and a layer mask. **Collision layers** (`Collider.Layer`, `CharacterController.Layer`, 0..31) have names and a "who collides with whom" matrix in Project Settings → Physics; C# gets them as `PhysicsLayers.<Name>` (generated like `InputActions`), and queries take a `LayerMask`. The server simulates everything. The client has the same collision shapes (they are replicated) and computes only the movement of its own character and of the vehicles it drives.

In the editor you add colliders like any component. A selected entity shows its shape in the scene view: green static, blue dynamic, orange kinematic, pink zone, turquoise character. Gizmos (scene view toolbar) → "Show all collision shapes" shows them all, and the "Fit to Model" button sizes the shape to the model. A selected joint shows its anchor, its axis with the range its limits allow and a line to what it is connected to.

## Navigation (navmesh and agents)

Package `me.navigation` (`packages/me.navigation`): a navmesh baked in the editor from level geometry (**Static** entities with a `Collider`, terrains, water, `NavModifier` volumes, `NavLink` connections) through [Recast](https://github.com/recastnavigation/recastnavigation), in tiles, in the background and incrementally; the files sit next to the map (`Assets/Maps/<Map>.navmesh/`). The server loads a map's navmesh once per process and shares it between the map's instances. Agents are components: `NavAgent` (speed, agent type, areas, `Direct` movement or through a `CharacterController`), `NavDestination` (the target) and `NavAgentState` (status, velocity, remaining distance). Game code only sets destinations (`Navigation.SetDestination`), and the server's navigation system (data in arrays, work spread over the instances' threads, deterministic) finds paths within a fixed budget of A* nodes per tick, steers agents along corridors, avoids others (ORCA) and puts agents in sleeping cells to sleep. Long routes go over a graph of tiles, and a crowd heading for one place shares one flow field; carving `NavObstacle` obstacles rebuild navmesh tiles only in their own instance. On terrain that is generated around players, where game code digs, and where it asks (`Navigation.Rebuild`), the server makes tiles in the background while the game runs.

C# queries (`Navigation.SamplePosition`, `Raycast`, `Linecast`, `FindPath`, `RandomPointInRadius`, `IsReachable`) work on the server, and on the client after enabling "Navmesh on clients" (Project Settings → Navigation; on streaming maps the client keeps only the tiles of the cells around the camera). In the editor: the **Navigation** window (bake, statistics, overlay), in play mode the agents in the scene view (selected: path, corners, velocities, status) and their cost in the Instances window; MCP tools `bake_navmesh`, `navmesh_status`, `find_path`. Samples in the Package Manager: "Patrol and Chase" and "Crowd".

More: the package's documentation (Help → Navigation package), the tutorial [First NPC walking on the navmesh](tutorials/en/08-first-npc.md), the manual page [From a click to a point in the world](manual/en/11-click-to-world.md), design and measurements: [design/navigation.md](design/navigation.md), [design/navigation-benchmark.md](design/navigation-benchmark.md).

## Skeletal animation

Package `me.animation` ([documentation](../packages/me.animation/Documentation~/en/index.md)). ECS and animation get along fine if you separate three kinds of data:

| Data | Where | Example |
|---|---|---|
| **asset** (immutable, shared) | files in `Library/Imported` | skeleton `.skel`, clips `.anim` (sampled at 30/s, tracks bound to bones by name) |
| **state** (small, fixed size, replicated) | a component | `AnimationPlayer`: clip, clip file, speed, fade (inertialized transition by default, cross-fade on request), flags, start counter |
| **working data** (variable size, computed every frame) | the package's system, by `EntityId` | local pose, bone matrices, skinning palette, pose bounds |

Bones are not entities, and poses are not components and do not go over the network: the server replicates only which clip is playing, and every client computes the pose itself (`AnimationSystem`, a `me::HostSystem` added to `ClientHost`). The server does not compute poses, but it knows clip lengths from their metadata (`Animation.ClipLength`). Pose bounds come from per-bone boxes computed at import (the cost depends on the number of bones, not vertices), so shadows and culling see the animated model. The GPU does the deformation (see [Rendering](#rendering)).

**Blend trees** (`.blendtree`: 1D by one parameter or 2D by two, e.g. walk / run / strafe) mix clips by parameters from the `AnimationParameters` component (`Animation.SetFloat`); thresholds and positions can be taken from the clips' root velocity saved at import. **Materials from files:** a model with textures gets a `<model> Materials` folder with the textures and `.mat` files on the `Standard Lit` shader graph, and the `.mesh` has parts (submeshes) with their own materials. The import connects every map: color, normal, occlusion / roughness / metallic (one packed ORM map; separate files are packed) and emission, from what the file says and from the names of the textures beside it. Meshes carry tangents (the file's, or MikkTSpace-compatible ones). glTF glass, clearcoat and sheen become [material types](design/material-types.md). [Design note](design/material-maps.md).

From C#: `Animation.Play(entity, "Run", fade, speed, loop)`, `Animation.Play(entity, blendTree)`, `Animation.SetFloat(entity, "Speed", v)`, `Animation.Stop`, `Animation.SetPaused`, `Animation.TryGetBone(entity, "Hand", out pos, out rot)` (client: attaching items to bones), `Animation.ClipLength(model, "Attack")`, `Animation.ClipVelocity(model, "Walk")` (how fast the clip moved the character before the import made it "in place": for matching the playback speed without foot sliding). The import converts the file's units to metres (FBX from Mixamo is in centimetres) and has a Y rotation (characters from Mixamo and glTF face +Z, while forward in the engine is -Z: 180°). The package's **Waving Tentacles** sample has a ready glTF model.

**Animation controller** (`.animator`, the Animator window: states with clips or blend trees, transitions with conditions on `float` / `bool` / `trigger` parameters, exit time and fade (inertialized or cross-fade), Any State, state events) is a state machine as an asset. The server evaluates it without poses (it knows only clip lengths), so the server knows which state an entity is in and when a gameplay event fires (`AnimationEvent` on the EventBus, e.g. "Hit" at 40% of an attack). Clients get only the state hash and an entry counter in the `Animator` component, blend to it themselves and emit cosmetic events (footsteps) themselves. From C#: `Animation.UseController`, `SetBool`, `SetTrigger`, `IsInState`, `StateTime`.

**Custom clips** (`.clip`, the **Animation** window): keys for bones and any component fields (a door's rotation, a lamp's brightness, fields of the game's C# components), curves, events and markers, recording changes from the Inspector and the gizmo, a preview on an entity without changing the scene. A clip also animates parts of an entity tree (`Attachment`), recognised by the `AnimationTarget` component, so the same clip plays on every copy of a prefab. A clip plays from the start tick written by the server, and replicated fields that both sides compute are not sent during the motion (a door: one start message instead of a stream of `Transform`). In the same window: posing bones (IK, pins, mirror, a pose library, onion skin, trajectories), **correction layers** on animations from files (the corrections survive an FBX reimport), key reduction, smoothing, loop repair, foot contacts. **Retargeting** (the Retarget window, offline to `.clip` files): by bone names, humanoid (Mixamo, UE, Rigify, VRM, CMU) or bone chains of any creature; BVH files (motion capture) import like models. **Animator layers**: up to three state machines above the base one, override (with a bone mask) or additive, with a weight (`Animation.SetLayerWeight`); the server evaluates all layers and their gameplay events. Editor code in C# has `AnimationClips` and `Retargeting`, and AI assistants have the tools `animation_clip`, `animation_pose`, `animation_retarget`. Decisions and measurements: [design/animation-editing.md](design/animation-editing.md).

**Animation Studio** (package `me.animation.studio`, [documentation](../packages/me.animation.studio/Documentation~/en/index.md)) is the main place to animate characters: drag a bone in the viewport and the limb follows with IK within the joint limits of the model's **rig** (`.rig`: hinge and ball joints with swing cones and twist ranges, IK chains, controls; baked into the `.skel`, so run-time IK keeps to the same limits), with full-body reach, pins, symmetry and keying into `.clip` files. Imported takes are converted into Studio clips by default. Clips chain: follows links, exit poses and entry variants give exact hand-overs (inertialized transitions everywhere else), and the Sequence view plays a whole combo as the game will. Root motion is made in place or put back in one click. AI assistants and editor C# get the same operations (`animation_studio`, `AnimationStudio`). Tutorial: [Animate a character in the Studio](tutorials/en/15-animate-in-studio.md). Design and stages: [design/animation-studio.md](design/animation-studio.md).

Run-time IK is the `AnimationIk` component (two-bone, FABRIK, CCD and aim goals within the rig's joint limits; see the package documentation). `FootPlacement` puts the feet on stairs and slopes (rays down under each foot, hips lowered, legs bent with IK; clients only). **Hit capsules** on every bone come from the skeleton, or from the model's rig where it sets its own (the Capsules tool of Animation Studio), and the Scene view draws them ([design](design/rig-hit-capsules.md)): the server poses bones only when game code asks (`Animation.RaycastBones`, `OverlapBones`), at the present or as they were at a lag-compensated hit's time, before a clip or state changed too. **Ragdolls** need no setup either: `Animation.StartRagdoll(character)` makes physics bodies from the skeleton with the limits of its rig, limp or with motors that hold the animated pose, so a character staggers and stays on its feet ([design](design/ragdolls.md)). Shoved harder it catches itself with steps, or falls (`RagdollFlags.Step`), and a single limb can be a ragdoll on an animated character (`Animation.StartRagdollLimb`; [design](design/ragdoll-limbs-and-steps.md)). Far from every camera, models get new bones every 2nd to 8th frame, and outside every view 4 times less often still (pose update LOD); clips are compressed on disk and in memory (`.anim` v6: quantized keys and key reduction within 0.03° / 0.2 mm). Design: [design/animation-stage3.md](design/animation-stage3.md), [design/animation-stage4.md](design/animation-stage4.md).

## Audio

Packages `me.audio` ([documentation](../packages/me.audio/Documentation~/en/index.md)) and `me.audio.steamaudio` ([documentation](../packages/me.audio.steamaudio/Documentation~/en/index.md)). The sound project is part of the game project: a separate **`Audio/`** folder next to `Assets/` (`Sources/` with wav / ogg / flac / mp3 files, `Events/` with `.audioevent` events, `Mixer.json` with buses and snapshots, `audio.project.json` with settings and global parameters). Game code plays events, not files. An event is a timeline: tracks of clips (trimmed, faded, crossfaded, stretched) and of notes played by instruments, graphs of effects on single clips, tracks and the event (and chains on buses), parameters that drive modulation (curves, LFOs, envelopes, followers), a tempo with sections and quantized transitions for adaptive music, edited in the **Audio Designer** window (windows for each clip, track and event; a piano roll with a keyboard to play and record on, a step sequencer, export with loudness, freezing). Sounds can also be **made in the engine**: a `.soundgraph` is a graph of oscillators, noise, physical models, envelopes, filters and formulas that plays like a sound file or as an instrument ([sound graphs](../packages/me.audio/Documentation~/en/sound-graphs.md)). `me.audio.music` adds a synthesizer and a sampler; a game build bakes what does not react to the game into Ogg Vorbis.

| Data | Where | Example |
|---|---|---|
| the sound project (files, events, buses, snapshots) | `Audio/`, client only in a build | `Footsteps.audioevent`: 4 steps at random, ±1 semitone, max 30 m |
| what plays on an entity and with which parameters | the `AudioEmitter`, `AudioParameters` components (replicated) | server: `Audio.Play(door, AudioEvents.Doors.Open)` |
| a one-shot sound from the server | an RPC to players in range | server: `Audio.PlayOneShot(AudioEvents.Explosion, position)` |
| playback, mixing, 3D | client: `AudioEngine` (miniaudio) + spatializer (Steam Audio) | `Audio.Start(AudioEvents.Car.Engine, car).SetParameter("Rpm", rpm)` |

ECS fits this naturally: the server plays nothing, it only sets data (`AudioEmitter`). Every client has its own audio system that every frame takes the listener (`AudioListener` or the camera), starts and moves the emitters' sounds, and fades out the sounds of disappearing entities. Steam Audio plugs into `me.audio` through the spatializer interface (`me/audio/Spatializer.h`), so it can be disabled or replaced. Walls and obstacles are entities with the `AcousticGeometry` component (a box, a model's mesh or terrain, with a material): Steam Audio computes occlusion and transmission through walls from them, and the reverb of the room the listener is in (reflection simulation on a separate thread; parametric, or convolution in ambisonics). `AcousticProbes` volumes are baked in the editor: baked reverb, pathing that carries sounds around corners and through doors, and the reflections of sounds that never move (*Bake reflections* on their emitter); their probes stand over the floors or along the navigation mesh, and an `AcousticProbe` entity is one placed by hand. An event's clip can nest another event, and game builds give every map a sound bank (its sounds preloaded when a client gets there, the sounds only it plays in a package of their own). The editor has the Audio Designer window, an event inspector with a preview (also 3D), the Audio Mixer window with snapshots, the Audio Profiler (what each event, track and effect costs), the Project Settings → Audio page and the MCP tools `audio_event`, `audio_sound_graph` (makes a sound from nodes and measures it), `audio_sound_nodes`, `audio_analyze`, `audio_plugins`, `audio_render` (an assistant "listens" to an event: loudness, bands, levels), `audio_mixer` and `audio_status`. Effects and instruments are plugins (`me/audio/Plugin.h`): a project package adds its own in C++. The C# class `AudioEvents` (generated from `Audio/Events`) names every event and the sections and labels of music events; game code gets the music's beats and bars as events (`AudioBar`) and moves it with `TransitionTo` and `Audio.PlayStinger`.

## Game UI

Package `me.ui` ([documentation](../packages/me.ui/Documentation~/en/index.md)). Menus, HUDs, inventories and name plates above characters. It is not the browser model (HTML/CSS with a cascade). Elements hang on **anchors** in their parent, and simple **containers** (row, column, grid, wrap) help lay things out side by side. A document is designed at a reference resolution and scaled to the screen. Styles are **classes without a selector cascade**, with **colour tokens** and states (hover, pressed, focused, disabled, selected) with smooth transitions. Style sheets (`.meuss`) are shared between documents.

| Data | Where | Example |
|---|---|---|
| a screen, HUD, template | `Assets/UI/*.meui` (JSON), the **UI Builder** window | `MainMenu.meui`: a panel with a column of buttons, gamepad navigation |
| what to show | the `UiDocument` component on a `ClientOnly` entity (screen or 3D world) | client: `Ui.Open(UiDocuments.Hud.Asset, flags: UiFlags.SourcePlayer)` |
| game → UI | **bindings** to components of the source entity, variables `$x`, other elements `#x` | `HP {Health.current} / {Health.max}`, a bar's value `Health.current / Health.max` |
| UI → game | events on the EventBus: `UiClicked`, `UiValueChanged`, `UiSubmitted`, `UiCanceled` + *Send event* actions with any game event | `[Handler] void OnClick(in UiClicked e) { if (e.Element == UiDocuments.MainMenu.Play) ... }` |
| reactions | game event → actions (show, hide, flash a class, set text) | `Game.DamageTaken` with `Entity = $source` → *Flash* `hit` |

The UI gets input before game code (`HostSystem::preUpdate`), so a click on a button does not reach the game, typing in a text field does not move the character (for this `InputState` now has IME text and key repeats), and a *Modal* document takes all input away from the game. Drawing goes through ImGui draw lists over the scene image (the `render::ViewOverlayHooks` interface) in the client, in the editor's Game window (also outside play mode, as a preview) and in the UI Builder, so the preview looks like the game. The UI Builder has a canvas at any resolution (presets and dragging the frame's corner), moving and resizing with the mouse, anchor markers, a *Try* mode and an inspector for layout, style per state, bindings, events, reactions and navigation. Saving reloads the document everywhere at once, including a running play mode. Elements animate (keyframes of opacity, translate, scale and colors; show and hide animations; `Ui.Tween` from C#), texts can be rich (bold, colors, sizes, icons, clickable links) and localized by keys (`@menu.play`, string tables in `Assets/Localization`), text fields can be multi-line, and a `ListView` shows lists of any length with rows only for what is in view. Masks clip elements to any shape (ellipse, polygon, a picture) with sharp or soft edges, a document can draw into a render texture (`UiDocument.targetTexture`: in-game screens that take the mouse on any mesh that shows them, drawn every frame, every Nth or on request), and the UI Builder edits animations on a timeline. A `Joystick` and a `Button` with an input action are controls for a touch screen, held by several fingers at once. The C# class `UiDocuments` (generated from `.meui` files) names documents and their elements. MCP tools: `ui_document`, `ui_status`.

## Packages

The engine is a small **core** (`core/`, the `me.core` library: the world and components, events, assets and scenes, project settings, profiler macros and the package system) plus **packages** in `packages/<id>/`. Each package is a folder with a `package.json` and shared libraries loaded at run time: `<id>.dll` (runtime: server, client, play mode) and `<id>.editor.dll` (editor), plus optionally C# assemblies. Every executable loads only the packages of its own context: the dedicated server has no renderer, and editor packages never go into builds.

| Package | Where | What it gives | C# |
|---|---|---|---|
| `me.netcode` | server, client, editor | replication with AOI, RPC, prediction, in-memory network, play session; network time, an input stream with exact times, prediction of your own components, high-fidelity groups with history and view levels, elastic hit-stop, input limits and validators, player telemetry | (in the C# core: `Net`, `[Sync]`, `[ServerRpc]`, `NetTime`, `Inputs`, `NetGroups`, `History`, `NetTelemetry`) |
| `me.net.enet` | server, client | UDP transport (ENet) for builds, encrypted (X25519, XChaCha20-Poly1305, a server key clients can check) | |
| `me.net.websocket` | server, client | WebSocket transport: Web builds join dedicated servers, which listen for browsers beside UDP (same encryption) | |
| `me.social` | client, editor | the status friends see on Steam and Discord (`Presence`) and joining a friend's game from there (`Joining`), one API for every platform | `MultiEngine.Social` |
| `me.steam` | client, editor | Steam: status and Join game, invitations, co-op over Steam's network, friends, achievements, statistics, the overlay (off by default; the developer provides the Steamworks SDK) | `MultiEngine.Steam` |
| `me.discord` | client, editor | the game's status on the player's Discord profile with a Join button (off by default; nothing to download) | `MultiEngine.Discord` |
| `me.scripting.dotnet` | everywhere | .NET hosting, the ABI with C# (`NativeApi.h`), package assemblies | |
| `me.physics` | everywhere | Jolt: `Collider` (box, sphere, capsule, cylinder, cone, convex hull, mesh, plane; several on one body), `RigidBody` (continuous collision detection, locked axes, forces), `PhysicsSurface` (belts, one-way platforms), `CharacterController`, `Joint` (hinges, sliders, ropes, welds, ragdoll cones, six degrees of freedom, gears, racks, pulleys, paths), `Spline` curves, `Vehicle`s, zones (`TriggerEntered` / `TriggerExited`), collision events, collision layers, queries (raycast, casts and overlaps of any shape, first hit or all), movement prediction; editor tools | `MultiEngine.Physics` |
| `me.softbody` | everywhere | cloth, ropes, jelly and balloons on Jolt's soft bodies: the `SoftBody` component (a sheet, a rope or the entity's model), held by entities, bones or painted points; capes that lie on a character; `Wind`; simulated on clients for looks or on the server as a part of the game | `MultiEngine.SoftBody` |
| `me.rendering` | everywhere | appearance data: `Model`, lights, mesh and material formats, Settings → Rendering (the server too, without a GPU) | `MultiEngine.Rendering` |
| `me.graphics` | client, editor | RHI with a Vulkan backend (Full: 1.3, or 1.2 with `VK_KHR_dynamic_rendering` and `VK_KHR_synchronization2`; Compat: 1.1+), window and input (SDL3), ImGui, **render graph** | |
| `me.graphics.webgpu` | client, editor | an optional second backend: WebGPU through Dawn (D3D12, D3D11, Vulkan, WARP), Compat tier; the client's fallback when Vulkan does not work; a game build contains Dawn (about 11 MB) only with this package | |
| `me.render.universal` | client, editor | the render pipeline: clustered forward, shadows, materials, **renderer features** | `MultiEngine.Rendering.Universal` |
| `me.render.deferred` | client, editor | the render path *Deferred* of the Universal Render Pipeline: a G-buffer and one lighting pass for lit opaque materials, the same lights and shadows as forward (off by default) | |
| `me.upscaling.dlss` | client, editor | NVIDIA DLSS Super Resolution, DLAA, DLSS Frame Generation with Reflex (off by default; Windows; NVIDIA's libraries are downloaded in the Package Manager) | |
| `me.upscaling.fsr` | client, editor | AMD FSR upscaling and frame generation (the same way) | |
| `me.upscaling.xess` | client, editor | Intel XeSS upscaling and frame generation (the same way) | |
| `me.raytracing` | client, editor | rays through a scene on the GPU (Vulkan ray queries, or the scene's own tree on every other card) and a path tracer that gives the light arriving at lightmap texels, probes or pixels: the base of light baking (off by default) | |
| `me.lightbaking` | client, editor | the scene of a map for light baking: static models, foliage, terrains, plants and things along curves with their materials, lights by mode, the sky; in the editor a denoiser for lightmaps, Open Image Denoise (off by default) | |
| `me.lightmaps` | everywhere | light baked into textures over the still parts of a map (Tools > Lightmaps): directional, so normal maps stay visible, or occlusion alone; shadow masks for Mixed lights; several bakes mixed while the game runs (day and night); BC6H pages loaded around the camera within a memory limit | |
| `me.lightprobes` | everywhere | light probes: boxes with a sparse grid of probes (or probes only around places set by hand) that hold the baked light for everything without a lightmap: characters, particles, fog, water, glass, props. Asked per pixel on the GPU; every probe knows how far it sees, so light stays in its room even behind a 5 cm wall. Probes stand close at walls and objects and far apart in open places, large volumes load around the camera, and the light can follow the sky and the sun. Volumes move and turn with their entity, prefabs bring theirs, baked alone and lit by the day and the place they stand in. Generated worlds: `LightProbeField` keeps probes around the cameras up to date while the game runs, also after digging and building ([light probes](design/light-probes.md), [adaptive probes](design/adaptive-probes.md), [generated worlds](design/generated-light.md)) | `MultiEngine.LightProbes` |
| `me.livelight` | client, editor | live light on graphics cards with ray tracing and surface cache GI on others too: light from the surroundings and reflections, also of what is not on screen, without a bake; optionally the sun's shadows. Turned on per map with the *Live Light* effect ([live light](design/live-light.md)) | |
| `me.terrain` | everywhere | heightmap terrains, any number of them side by side: CDLOD LOD with geomorphing, tiles streamed around the camera with coarser copies for the distance, a material from layers (height / slope / curvature / noise rules / generator masks under painting, height blend, triplanar), heights in layers (generated by the generator or imported from RAW / PNG, sculpting on top that survives regeneration), brushes with erosion, non-destructive Terrain Volumes (plateaus and ramps with walkable embankments, roads and rivers along splines, mountains, craters...), height-field collision (Jolt), endless ground generated around the players while the game runs (`TerrainWorld`), digging and building up from game code (`Terrain.Lower`, `Raise`, `Paint`, ...) that players see and saves keep, `Terrain.Sample` on both sides | `MultiEngine.Terrain` |
| `me.water` | everywhere | water surfaces (ocean, lake, river) as components: a deterministic wave simulation shared by the server and clients (`Water.Sample`, buoyancy of bodies), drawn by a renderer extension (FFT waves on the GPU, refraction, reflections, the underwater view) | `MultiEngine.Water` |
| `me.navigation` | everywhere | a navmesh (Recast) baked in the background, in tiles and incrementally, and agents (Detour) run by the server in a data-oriented system: thousands of NPCs per map instance, paths within a fixed budget per tick, avoidance (ORCA), `Direct` movement (crowds) or through `CharacterController`, areas with costs, links (jumps, ladders), carving obstacles, sleeping cells, long routes over a tile graph, flow fields, tile streaming on the client; C# queries (`SamplePosition`, `Raycast`, `Linecast`, `FindPath`); the Navigation window, an overlay and agent debugging in play mode | `MultiEngine.Navigation` |
| `me.vfx` | everywhere | visual effects (VFX Graph): the `VisualEffect` component, one-shot effects from C#, the VFX Graph window compiling graphs to shaders; particles simulated and drawn on the GPU by its renderer extension (particle lights in clusters) | `MultiEngine.Vfx` |
| `me.animation` | everywhere | skeletal animation: skeletons and clips, `AnimationPlayer`, blend trees, an animation controller (a state machine evaluated on the server, events), poses computed on clients (skinning is done by `me.render.universal`) | `MultiEngine.Animation` |
| `me.audio` | everywhere | audio as a sound project inside the game project: the `Audio/` folder, sound events (timeline, effects, modulation, tempo and transitions, notes), sounds generated by graphs, Audio Designer, a mixer with effects and snapshots, plugins, baking in builds, `AudioEmitter` / `AudioParameters` / `AudioListener`, miniaudio (only the client plays) | `MultiEngine.Audio` |
| `me.audio.music` | client, editor | instruments for `me.audio`: a subtractive synthesizer and a sampler (zones, drum kits, SFZ and SoundFont 2 import) | |
| `me.audio.steamaudio` | client, editor | Steam Audio as the spatializer: HRTF (binaural), panning, distance, air absorption, occlusion and transmission through `AcousticGeometry`, room reverb (parametric or convolution), reflections per sound, baked probes (over the floors, along the navigation mesh or placed by hand, in tiles that load around the listener), pathing and baked reflections | |
| `me.ui` | client, editor | game UI: `.meui` documents (anchors, containers, scaling), styles and `.meuss` sheets, bindings to components, UI events on the EventBus, reactions, gamepad navigation, the UI Builder window, `UiDocument` (screen / 3D world) | `MultiEngine.UI` |
| `me.actions` | everywhere | timed actions (`.action`): a timeline with named windows (attack, block, cancel), events, root motion, volumes; one network change per action, the same `IsInWindow` answers on the server and clients, a predicted start; the Action window | `MultiEngine.Actions` |
| `me.interactions` | everywhere | resolving fast interactions the way one of the sides saw them (`TargetView` / `SourceView` / `ServerTime`), compensation limits, the game's resolvers (`[InteractionResolver]`), result prediction for the judge, contact for watchers, the Interaction Debugger, the Interaction Sandbox sample | `MultiEngine.Interactions` |
| `me.projectiles` | everywhere | projectiles on a known trajectory: the launch sent once, zero network traffic in flight, segments (bounce, takeover), hits judged on the target's timeline, a predicted shot | `MultiEngine.Projectiles` |
| `me.database` | server, editor | `Db` (SQLite / PostgreSQL / MySQL), the Database window | `MultiEngine.Database` |
| `me.auth` | everywhere | accounts and sign-in: verifying players in the handshake, `player.Account`, providers (dev, guest, session tickets, custom), bans, entry rules, `Auth.LoginAsync` for a login screen, a secure token store, Project Settings → Auth | `MultiEngine.Auth` |
| `me.auth.ticket` | everywhere | the game's own accounts: ES256 JWT tickets from the account service (`templates/services/AccountService`) | `MultiEngine.Auth.Ticket` |
| `me.auth.oidc` | everywhere | OpenID Connect / JWT: Supabase, Firebase, Auth0, Keycloak, Cognito, EOS, Google, Apple; PKCE in the browser, device code | `MultiEngine.Auth.Oidc` |
| `me.auth.webhook` | everywhere | verification through your own backend or PlayFab | `MultiEngine.Auth.Webhook` |
| `me.auth.steam` | everywhere | Steam accounts (Web API tickets; the developer provides the Steamworks SDK) | `MultiEngine.Auth.Steam` |
| `me.profiler` | everywhere | recording (zones, GPU, C++ sampling), the Profiler and Frame Debugger windows, the remote profiler | |
| `me.shadergraph` | editor | Shader Graph, materials, texture import | |
| `me.vegetation` | everywhere | plants on terrains without an entity for any: a `.vegetation` file with rules (layers, slope, height, patches), a brush on top, the same plants on the server and every client, worked out near cameras and near what moves; levels of detail, shadows, collision with trunks; `Vegetation.Near`; `Plants.Place` and `Plants.PlaceGrass` for ground that is not a terrain | `MultiEngine.Vegetation` |
| `me.splines` | everywhere | tools along a `Spline`: `SplineObjects` (a model every few meters, without entities), `SplineMesh` (a model repeated and bent to the curve: rails, pipes, walls, bridges), both with collision that agents can walk on or avoid, `SplineFollow` (platforms, trains, cameras) | `MultiEngine.Splines` |
| `me.terrain.graph` | everywhere | terrain graphs (`.terraingraph`): noise, shapes, maths, filters, hydraulic and thermal erosion, masks; computed in world space, multithreaded and deterministic (neighbouring terrains without seams), live preview; in games they generate endless terrain, the same on every platform; when disabled, terrains keep what was generated | |
| `me.modelimport.assimp` | editor | importing FBX / glTF / OBJ / ... to `.mesh` (+ skeleton `.skel` and clips `.anim`) | |
| `me.modeler` | editor | modelling and graybox in the editor: shapes drawn in the scene view, editing vertices / edges / faces, boolean operations, editable copies of imported models; `.polymesh` files compiled to `.mesh` and `.col` collision meshes | |
| `me.versioncontrol.git` | editor | the Version Control window | |

Every package has its own documentation page with a usage example (`packages/<id>/Documentation~`) and, where it makes sense, samples to import (`Samples~`: Falling Boxes, Zones and Queries, Orbiting Lights, Renderer Features (C#), Visit Counter, Chat, Effect Nodes, Login Screen, Interaction Sandbox).

```jsonc
// packages/<id>/package.json (the same in a project's Packages/<id>/)
{
  "id": "me.physics", "displayName": "Physics (Jolt)", "version": "0.4.0", "engine": "0.4.0",
  "category": "Simulation", "description": "...", "author": "...", "license": "MIT",   // SPDX identifier
  "dependencies": { "me.netcode": "^0.4.0" },   // ranges: ^ ~ >= = *
  "contexts": ["server", "client", "editor"],
  "native": ["runtime", "editor"],              // me.physics.dll, me.physics.editor.dll
  "managed": ["MultiEngine.Physics"],           // C# assemblies loaded with the engine
  "samples": [ { "displayName": "Falling Boxes", "description": "...", "path": "Samples~/FallingBoxes" } ]
}
```

```cmake
# packages/<id>/CMakeLists.txt (or Packages/<id>/Native/CMakeLists.txt in a project, with find_package(MultiEngine))
me_add_package(
    TARGET physics
    SOURCES src/PhysicsPackage.cpp ...
    EDITOR_SOURCES editor/PhysicsEditor.cpp
    RUNTIME_FACTORY createPhysicsPackage
    EDITOR_FACTORY createPhysicsEditor)   # reads package.json: library names, dependencies, entry points
```

The runtime library exposes an object derived from `me::Package` (`core/include/me/packages/Package.h`): `configure(ProjectSettings)`, `registerComponents`. Packages extend each other through interfaces: whoever wants to hear about server and client worlds also derives from `me::NetcodeHooks` (package me.netcode); renderer features register in `RendererFeatureRegistry` (me.render.universal). A package's API is simply its public headers (`include/`). The editor library derives from `me::editor::EditorPackage` (`editor/include/me/editor/EditorPackage.h`) and, through `EditorContext`, adds menus, windows, Project Settings pages, inspector widgets, scene-view drawing, file badges, asset importers and status bar text. The simplest example is `packages/me.versioncontrol.git`, the complete one is `packages/me.physics`, and the smallest package built outside the engine is `tests/sdk_project/Packages/com.example.hello`.

**Packages without the engine's sources.** After every build, `build.bat` installs the **SDK** (`build/<Config>/sdk`: headers, import libraries, `MultiEngineConfig.cmake`). Someone who received a compiled engine adds a package without rebuilding the editor:

- C#: `Packages/<id>/Scripts/Shared|Server|Client` (compiled with the game) or a ready assembly in `Packages/<id>/Plugins/Managed/` listed in `"managed"`;
- C++: `Packages/<id>/Native/CMakeLists.txt` with `find_package(MultiEngine)` and `me_add_package`. The editor builds it itself (Package Manager → Build, `scripts/build-package.bat`) into `Library/PackageBuilds/<id>` and loads it; or ready libraries in `Packages/<id>/Plugins/windows-x64/`, which then need no compiler at all.

When loading, the engine checks the package's ABI version (`kPackageAbiVersion`), so a library built for another engine version is refused with a message. `build.bat test` builds a sample package from the SDK, outside the engine tree, and checks that the engine loads it.

**The Package Manager** (Tools → Package Manager) has two parts:

- **Engine packages** are enabled and disabled per project (also in Project Settings → Packages). The choice is saved in `ProjectSettings/Packages.json`, required packages are locked, and dependencies are enabled automatically. A change takes effect at once (no rebuild). Components of a disabled package stay in the scene with their data, marked "?", and come back when it is enabled again. A game build gets the same choice (`game.json`) and only the libraries of the enabled packages.
- **Project packages** in `Packages/<id>/`: + Add → from git (URL, optionally a `#tag` or branch), from a folder, or from the registry (the Registry list). Where a package comes from is saved in `Packages.json`, so after cloning a project "Restore" fetches the missing packages. There is also Update and Remove (to the recycle bin). In a package's details: documentation, dependencies, Build (C++) and **Samples → Import** (a copy into `Assets/Samples/<package>/<sample>`, whose scripts compile with the game).

**The package registry** is free and lives on GitHub: [multi-engine-packages](https://github.com/kaybenot/multi-engine-packages) holds only `index.json`, a list of packages in their own repositories; a package is added by a pull request, its versions are `.tar.gz` archives in its repository's Releases, and its manual is its `Documentation~` folder. The Package Manager loads the list (another registry can be set per project), installs a version (newest for this engine by default) after checking the archive's SHA-256 and the publisher's **signature**, and offers updates; the hub's Packages page shows the same list. Publishers sign every file with an Ed25519 key (`me-package keygen / sign / pack`, `signature.json`); the engine refuses native libraries of a package whose files do not match, and a package installed signed keeps its key. The index also lists **revoked keys** (a leaked secret key): nothing signed with one is installed, and installed packages signed with one load no native libraries. Details: [design/package-registry.md](design/package-registry.md).

```jsonc
{ "schema": 1, "packages": [
  { "id": "com.example.inventory", "displayName": "Inventory", "description": "...", "author": "...", "license": "MIT",
    "category": "Gameplay", "repository": "https://github.com/example/me-inventory", "publicKey": "ed25519:<hex>",
    "versions": [ { "version": "1.0.0", "engine": "^0.5.0", "sha256": "<hex>",
                    "url": "https://github.com/example/me-inventory/releases/download/v1.0.0/com.example.inventory-1.0.0.tar.gz" } ] }
] }
```

## AI assistants (MCP)

The editor has a built-in **MCP** (Model Context Protocol) server at `http://127.0.0.1:47100/mcp`, for this computer only. An AI assistant (Claude Code, Claude Desktop, Cursor, VS Code) connected to the editor uses its tools. It can browse and change the scene and components (every change is an undo step), write C# scripts and compile them with a list of errors, start play mode, play as the player (`play_input`, an `inputs` sequence in `play_run`) and inspect the server's world, take screenshots of the Scene and Game windows, build the game and read the documentation and the C# API. The server runs from the moment the editor starts, also with no project open. An editor that an assistant started in the background and forgot closes itself and keeps its unsaved changes ([working in the background](manual/en/14-ai-in-background.md)).

```text
claude mcp add --transport http multi-engine http://127.0.0.1:47100/mcp     (Claude Code)
bin\tools\Engine.Tools.exe mcp                                              (Claude Desktop and other stdio clients)
```

**Window → AI Assistants (MCP)** has ready configurations to copy, a list of connected clients, enabling and disabling individual tools, a read-only mode and the call history.

**Fewer tokens and fewer mistakes.** Tool results are compact JSON. A misspelled argument or choice is told with the list of what the tool takes, not silently replaced by a default. The assistant looks into code without reading whole files (`csharp_outline`, `csharp_find`, `files_search`) and changes only the parts it needs (`file_edit`). It checks compiler errors and the engine's rules in a second without building (`csharp_check`, through the code editor's C# language server). It creates and changes many entities with one call (`scene_create_entities`, `scene_update_entities`), and tests the game with one `play_run`: play mode runs for a few seconds or until a condition, and a summary of errors, the log and changes in the server's world comes back. New projects have `AGENTS.md` and `CLAUDE.md` with the rules of the engine and the project, and the server offers ready prompts from `templates/prompts` (in Claude Code as the commands `/mcp__multi-engine__new_feature`, `fix_errors`, `review_scene`, `test_play`).

**What the engine can do.** `engine_features` lists the engine's features with their state in the project, what is missing for them on this computer, when they make sense and roughly what they cost, so that an assistant does not leave out what it never heard of. The texts are in `packages/<id>/features.json`; a test fails when a setting, volume effect or component is missing there.

**AGENTS.md and the API for assistants.** The part of a project's `AGENTS.md` between the `<!-- multi-engine:generated:begin/end -->` markers is written by the editor (when the project opens, the packages change or the game type changes): the engine version, the game type, the enabled packages with a description and their documentation pages, an API map and the rule "do not guess the engine's API, look it up". It does not touch the rest of the file. `api_overview` and `Library/AI/api-overview.md` are an API map of the project's packages (one line per type), and `csharp_api_search` searches only the project's packages (the rest on request, marked). Without the editor, `Engine.Tools api <name>`, `api-overview`, `docs list` / `docs read <id>` give the same (they read the documentation XML files from `bin/managed` and the Markdown, so they also work in a compiled engine without sources).

**Package tools.** The MCP server is part of the editor, and packages add tools. A package's editor part registers them in `EditorPackage::registerTools` (API: `editor/include/me/editor/EditorTools.h`, independent of MCP), and the C# of games and packages through the `[EditorTool]` attribute on a static method. Engine packages add `git_*`, `db_*`, `physics_*`, `profiler_record`, `shadergraph_*` / `material_create`, `model_import` and `modeler_*` (graybox shapes, editing them, boolean operations). A disabled package takes its tools away, and clients are notified that the list changed. Details and examples are in the manual: Help → Documentation → AI assistants (MCP).

## Profiler, Frame Debugger and in-game performance

The `me.profiler` package (the windows Window → Analysis → **Profiler**, Ctrl+7, and **Frame Debugger**) and performance statistics in the core (`me/core/Performance.h`, C# `MultiEngine.Performance`), which always work, also without the profiler. The manual chapter [Finding performance and rendering problems](manual/en/13-performance.md) says where to start; details and measurements: [design/profiler-frame-debugger.md](design/profiler-frame-debugger.md), [design/profiler-benchmark.md](design/profiler-benchmark.md).

| Where | What | How |
|---|---|---|
| editor | **Profiler: timeline** | zones per thread (with file and line: Ctrl+click opens the source, with text / a number and the C# memory allocated in the zone), waits (GPU, swapchain, present) highlighted, **GPU** tracks with passes and label groups (cascades, atlas tiles, VFX systems) on the CPU clock (calibrated Vulkan timestamps); clicking a GPU zone opens that pass in the Frame Debugger |
| editor | **Profiler: tables** | Hierarchy (calls, total, self, GC Alloc, max, % of frame), inverted view, callers / callees, search, threshold, "slowest frames", **Compare** (two ranges or two files) |
| editor | **Modules** | counters grouped by the packages that register them (rendering, memory, network, physics, navigation, audio, animation, assets, UI, scripts, your own packages), per-frame charts |
| editor | **Memory** | GPU heaps with budgets, every texture and buffer with its name, size and creation site, the graph's pool, the C# heap, the process; snapshots and comparing them |
| editor | **Functions (samples)** | 1 kHz C++ sampling (Windows, names from the PDB): every function with its self and total time and the zone it spent it in |
| editor | **Deep C# profiling** | game scripts built with a zone in every method (editor only, never in a game build) |
| editor | **Frame Debugger** | a capture of a Scene / Game view frame: every graph pass, label groups, every command (draw, dispatch, copy, clear), textures before and after every step (channels, range, histogram, mips, layers, 3D slices, depth, visualisation modes, difference, PNG / EXR export), pipeline state with names from reflection, buffers as a table or raw, **replay up to any command**, highlighting what a draw drew, **pixel history**; capture in RenderDoc when the editor runs under it |
| game (C#) | **`Performance`** | frame time, FPS, CPU, GPU, waiting, draw calls, entities, memory, GC, ping, jitter, packet loss, server statistics; custom metrics (`Performance.Metric("AI", Unit.Milliseconds)`, `Measure()`, `Set`), watched zones (`Watch`), averages / percentiles / 1% low and history without allocations, spikes with causes, `Summary()`, CSV |
| game (UI) | **`Chart`** (me.ui) | line, area, bars coloured by thresholds, stacked bars, histogram, sparkline; bound to a statistic by name without code, or data from C#; **`DebugHud`**: texts, values and charts without a document; the **Performance Overlay** sample under a shortcut |
| builds | recordings and benchmarks | client: **F9** → `Profiles/client-*.meprof`; server: `--profile [s]`; both: `--benchmark <s> <file.csv>` (a CSV of frames and a summary of statistics, then exit), `--remote-profiler [port]` (editor: Profiler → Remote: a recording and statistics of the running game, localhost only, with a token), `--debug-hud` |
| AI (MCP) | tools | `profiler_record`, `profiler_start` / `profiler_stop` (zones, GPU passes, modules, functions), `performance_stats`, `frame_capture`, `frame_debugger_inspect` |
| C++ | zones | `ME_PROFILE_SCOPE`, `ME_PROFILE_FUNCTION`, `ME_PROFILE_SCOPE_TEXT`, `ME_PROFILE_SCOPE_VALUE`, `ME_PROFILE_WAIT`, metrics `perf::metric` / `perf::Measure` (`me/core/Performance.h`); without recording a zone costs one pointer check |

A new pass or a new renderer feature appears in the Frame Debugger and on the GPU track by itself (the frame's structure comes from the render graph and the RHI command list); a coverage test (`frame_capture_tests` in `build.bat test`) makes sure every pass, resource and pipeline has a name. How to make your own pass readable: the manual chapter, section "For authors of renderer features".
