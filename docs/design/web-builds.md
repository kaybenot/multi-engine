# Web builds: the game in a browser

A game made with the engine runs in a browser: the C++ engine, the C# gameplay and the renderer in one WebAssembly
module, the browser's WebGPU for graphics, WebSocket to a dedicated server. There is no editor in the browser; the
editor makes the build (Build Settings → Web). This note records the decision, the approaches that were considered,
how it works and what is still open. The renderer part started as the browser probe of [rhi.md](rhi.md) §13.

## 1. Decision

- **C# runs as .NET's own WebAssembly runtime (Mono, `browser-wasm`), with the engine linked into its module.**
  The engine's C++ is compiled with Emscripten into one object (`MultiEngineWeb.o`), and the game's .NET WebAssembly
  project (`templates/web`) links it as a native library: C# and C++ share one memory and call each other directly,
  the way `NativeApi.h` does on the desktop (function pointers), with no JavaScript in between.
- **.NET 10, not .NET 11.** The .NET 10 workload (`wasm-tools`) ships Emscripten 3.1.56, which cannot link the
  engine (emdawnwebgpu, the browser's WebGPU, needs Emscripten 4+). Instead of waiting for .NET 11, the game's
  project links with the engine's Emscripten (6.0.2) and a patched copy of the runtime's JavaScript glue (§3.3).
- **Nothing waits.** A browser page must return to the browser every frame; the engine never blocks and the build
  has no Asyncify (which also breaks Mono's stack scanning). The client's main loop is a coroutine resumed once per
  animation frame, and the WebGPU backend answers readbacks later instead of waiting (§3.2).
- **WebSocket for multiplayer**, encrypted with the same `SecureChannel` as UDP (§3.5). WebTransport was considered
  and left for later (§2).
- **Singleplayer works fully in the page** (the local server runs in the module, in memory); a multiplayer game's
  dedicated server is a Windows or Linux build that listens for browsers beside UDP.

## 2. Approaches considered

| Question | Options | Chosen, why |
|---|---|---|
| C# | (a) wait for .NET 11 (newer Emscripten in the workload); (b) .NET 10 + the engine's Emscripten + a glue patch; (c) NativeAOT-LLVM (experimental, no supported workload); (d) C# compiled to JavaScript | (b): works today, the patch is four small changes made at build time from the installed runtime pack (§3.3), and it goes away with .NET 11 |
| Waiting for the GPU | (a) `-sASYNCIFY` (the probe's first version); (b) JSPI; (c) never wait | (c): Asyncify costs size and time on every wait and unwinds the stack under Mono's feet; JSPI is not in every browser. The backend only had a few waits (§3.2) |
| The main loop | (a) a callback per frame with the client's state in a struct; (b) a C++20 coroutine | (b): `runClient` keeps its locals and its order; `co_await NextFrame{}` is the only difference, the desktop resumes it in a loop |
| Networking | (a) WebSocket (TCP); (b) WebTransport (HTTP/3 datagrams) | (a): every browser, any proxy or host, a small server in the engine. Head-of-line blocking under loss is the price; the server drops unreliable messages to a connection that falls behind. (b) needs HTTP/3 and QUIC on the server: a later transport behind the same interface |
| Files | (a) fetch each file on demand (async); (b) download the game's files before start | (b): `AssetDatabase` and the virtual file system read synchronously; the page downloads `game/` (listed in `files.json`) into Emscripten's memory file system before C# starts |

## 3. Design

### 3.1. The engine for the browser (`build.bat web`, `./build.sh web`)

- `cmake/Web.cmake`: Emscripten 6.0.2, `-fwasm-exceptions -sSUPPORT_LONGJMP=wasm -msimd128` (they must match how
  .NET's runtime was compiled), `-sGROWABLE_ARRAYBUFFERS=0` (an Emscripten 6.0.2 bug with `TextDecoder`), no threads.
  Dependencies: SDL3 from source (Emscripten's port is not used), emdawnwebgpu from the same Dawn release as the
  desktop backend, Slang compiling shaders to WGSL only.
- **No threads**: `me::kThreads` is false, the job system runs jobs where they are submitted (`runAsync` runs at
  once), the HTTP server, save-game workers and the like are left out.
- **Packages are linked statically** (`ME_STATIC_PACKAGES`): each package's entry point is `mePackageEntry_<id>`
  and `me_link_packages` links every package of the build. `package.json` `"platforms"` says where a package runs;
  one without `web` (ENet, Steam Audio, editor tools) is not built for the web and `PackageSet` skips it at load.
- The client (`runtime/client/main.cpp`) and every web package are partially linked (`-r`) into
  `build/web/bin/MultiEngineWeb.o` (about 41 MB), with `MultiEngineWeb.rsp`: the link flags
  the final link needs (the WebGPU port, `-lwebsocket.js`, the engine's flags).
- `web test` also builds `engine_tests`, `prefab_tests`, `content_package_tests` and `realtime_tests` and runs them in
  Node.js (all pass; the replication fingerprint check is skipped there, since `sin`/`cos` of the wasm libm differ by
  a few bits).

### 3.2. WebGPU without waiting

The desktop backend waited on WebGPU futures in a few places. In a browser:

- **The device**: `me::render::prepareBrowserDevice(allowCpu)` asks for the adapter and the device with callbacks
  before the client starts (`AllowSpontaneous`); the client's coroutine waits for it frame by frame, then `init` takes
  the ready device. `--webgpu-cpu` (the page's `?cpu`) allows a software adapter (SwiftShader: tests).
- **Frames**: `beginFrame`, `endFrame`, `waitIdle` and `immediate` never wait; the browser keeps the order of the
  queue anyway.
- **Readbacks** (Readback buffers, timestamp queries): `mapLater` starts the map, `finishMaps` (at `beginFrame`)
  takes the ones that are done. A copy into a buffer whose previous read has not been answered yet is skipped with one
  warning (the renderer reads them two frames late anyway). Destroying a buffer abandons its map.
- Shader and pipeline errors are logged when the browser reports them (callbacks), not waited for.

### 3.3. C# in the module (`templates/web`)

- `Game.Web.csproj`: `Microsoft.NET.Sdk.WebAssembly`, net10.0, `WasmBuildNative`, SIMD and wasm exceptions (as the
  engine), `InvariantGlobalization`, not trimmed (the engine's assemblies find components by reflection), no native
  debug symbols and no `wasm-opt` (its DWARF and `trunc_sat` handling fails on the engine's object), and
  `NativeFileReference` `MultiEngineWeb.o` with `EmccExtraLDFlags @MultiEngineWeb.rsp`. The game's `Managed/*.dll`
  are references; `GameAssemblies.g.cs` lists them for the engine.
- `WebRuntime.targets` makes the .NET 10 workload link with the engine's Emscripten: it points
  `EmscriptenSdkToolsPath`, `EmscriptenUpstreamBinPath`, `EmscriptenUpstreamEmscriptenPath`, `EmscriptenNodeToolsPath`,
  `EmscriptenPrependPATH` and `WasmCachePath` at the active emsdk, exports `HEAP8`..`HEAPF64`, and copies the runtime
  pack's `native/src` with `es6/dotnet.es6.lib.js` patched for Emscripten 4+:
  1. no `_scriptDir =` assignment (Emscripten 4 declares it differently);
  2. the runtime methods the glue expects on `Module` (`FS`, `cwrap`, `addRunDependency`, ...) copied onto it, since
     Emscripten 4 adds them only after `preInit`;
  3. a lazy `Module.cwrap` (exports are bound only after instantiation);
  4. a `Module.ready` promise (removed in Emscripten 4).
  The patch is applied at build time to whatever runtime pack is installed and checks its own marker.
- `Program.cs` calls `WebHost.Run("/game", args, assemblies)`: C# calls `me_web_main` (`DllImport("MultiEngineWeb")`)
  with the address of `Bootstrap.Init`; the engine registers it with `DotNetHost::registerFunction` (there is no
  hostfxr in a browser), changes to `/game`, and starts the client coroutine from `emscripten_set_main_loop`. `Main`
  then awaits a task that never completes, or the runtime would exit.
- In a browser `GameAssemblies` and `PackageLoader` load the game's assemblies by name from the default context (they
  are in the bundle) instead of a `GameLoadContext`.
- `wwwroot/main.js` downloads `game/files.json` and the files it lists, starts .NET, writes the files to
  `/game` in its file system, then runs `Main`. `?cpu` adds `--webgpu-cpu`, `?arg=X` adds a client argument.

- **The packages' C#** calls its package's C functions with `[DllImport("me.audio")]` and the like. In a browser there
  are no such libraries, so the .NET build has to know that they are in the module: CMake links every package whole
  (`--whole-archive`; nothing in C++ refers to those functions) and lists the packages in `MultiEngineWeb.packages`,
  which `WebRuntime.targets` adds to the libraries the runtime's P/Invoke table is generated for.

### 3.4. The editor's Web build

Build Settings → Web (and the MCP tool `game_build` with `platform: "Web"`): the client folder is assembled as for
any platform in `Library/WebBuild/game` (C# of the packages that run in a browser, WGSL shaders from the engine's web
build, content not packed into `.mepak` yet), then `templates/web` is published with `dotnet publish` against
`build/web/bin`, which the editor makes with `build.bat web` the first time. The result is a static site in
`Builds/Web/<Game>/` (`index.html`, `_framework/`, `game/`) to put on any web server. The toolchain check looks for
emsdk (`EMSDK`) and the .NET 10 SDK with `wasm-tools`. A multiplayer game's Web build has no server folder; its
client gets `client.json` as usual.

### 3.5. Networking (`me.net.websocket`)

- A server transport (RFC 6455 on non-blocking sockets, served from `update`/`flush` like ENet) and a client: the
  browser's WebSocket (Emscripten's `websocket.h`) in a Web build, plain sockets elsewhere (`ws://` only).
- One game message is one binary WebSocket message: `[channel][bytes]`, sealed by `SecureChannel` when encryption is
  on. `SecureChannel` moved from `me.net.enet` to `me.netcode` for this, so every transport has it.
- The dedicated server listens for both kinds of players (`JoinedTransport`) when Project Settings → Network →
  WebSocket is on or with `--websocket-port`. The browser maps `client.json`'s host to `ws(s)://host:<port>/` and
  takes whole `ws://`/`wss://` addresses (a TLS proxy in front of the server for pages served over https).
- Limits: connections per address, message size, allowed pages (`Origin`), handshake (10 s) and idle (30 s)
  timeouts; unreliable messages to a connection with more than 256 KB waiting are dropped, past 8 MB it is closed.

### 3.6. Sound (`me.audio`, `src/WebOutput.*`)

Without shared memory the engine cannot mix on the browser's audio thread. The options were:

| Option | For and against |
|---|---|
| miniaudio's Web Audio backend | Nothing to write. It mixes in a `ScriptProcessorNode` (deprecated) on the page's thread with a fixed buffer: 512 frames (11 ms) break up at every frame of the game that is longer, a buffer for slow games delays every game |
| miniaudio with an `AudioWorklet` | Mixes on the audio thread; needs shared memory (COOP / COEP headers), Wasm workers and Asyncify, none of which the build has (§1) |
| **An `AudioWorklet` that plays what the page mixed ahead** (chosen) | Works on any page with WebGPU. How far ahead can follow the game's frame rate |

- The engine runs without a device (miniaudio only decodes and mixes). `AudioEngine::feedWeb` mixes blocks with a tick
  before each, so timelines keep the precision they have with the desktop's control thread, and `WebOutput` sends them
  to the worklet. It is called from the game's frame and from a 10 ms timer, which runs between frames when the GPU is
  what keeps the game waiting.
- **The lead** (how much is mixed ahead) is two blocks plus what the browser takes at once plus 1.25 times the longest
  recent time between two feeds. It grows at once, also when the worklet ran out of sound, and shrinks slowly. Its
  bound is a project setting (`webMaxAheadMs`, 250 ms); longer gaps (loading) are not counted, since no lead covers them.
- **Before the first key or click** a browser keeps the page silent. The engine then mixes into nothing in real time;
  otherwise every sound the game asked for would wait and play at once.
- A hidden page and a paused engine suspend the browser's audio, and the engine's time with it.
- **Decoding without threads**: `SoundCache::work` decodes queued sounds for 4 ms at a time, the shortest files first.
  Streamed sounds are read by miniaudio's jobs, which run right before each block is mixed (`readEngine`), 250 ms of
  sound a job.

## 4. Stages

| Stage | What | State |
|---|---|---|
| 1 | The renderer probe with Asyncify (rhi.md §13.1) | done earlier |
| 2 | The whole engine builds with Emscripten; engine tests in Node.js | done |
| 3 | WebGPU without waiting; the probe without Asyncify | done |
| 4 | C# (.NET 10) with the engine in one module; a singleplayer game runs in Chromium | done |
| 5 | `build.bat web` / `./build.sh web`, the editor's Web platform, the smoke test | done |
| 6 | WebSocket transport, dedicated servers take browsers | done |
| 7 | Smaller downloads (trimming with the engine's reflection rooted, AOT), content packages and fetching maps on demand | open |
| 8 | Sound in the browser, the packages' C# API | done |

## 5. Measurements (the smoke game, Release)

- `MultiEngineWeb.o`: 47 MB; `dotnet.native.wasm` (runtime + engine): 14.1 MB, 3.3 MB with brotli.
- The whole site: 35 MB uncompressed, 9.7 MB with the brotli files the publish writes (most of it the untrimmed .NET
  framework assemblies), plus the game's files.
- Headless Chromium with SwiftShader (CPU WebGPU, 4 cores): about 0.6 s a frame for the probe's scene. Not measured on
  a real GPU in a browser yet.

## 6. Testing

- `./build.sh web test` / `build.bat web test`: the engine tests and `audio_tests` (without a device) in Node.js.
- `tests/web/run-smoke.sh`: builds `tests/web/SmokeGame` (a C# server system that turns a replicated value, a C#
  client system that shows it) as the editor's Web build would, and plays it in headless Chromium (`smoke.cjs`,
  Playwright, a software WebGPU adapter). It also records what the page plays: silence before the first key, then the
  game's streamed music without a gap and its short sounds, each at its time. With `ME_NATIVE_BUILD=<bin with GameServer>` it also runs the game as
  multiplayer: the dedicated server with C# and the page joining over encrypted WebSocket with the server's key pinned.
- `websocket_tests` (package me.net.websocket): RFC examples, plaintext and encrypted connections, a pinned key,
  refusals, limits.
- Not in CI yet: the CI machines have no emsdk or .NET `wasm-tools`; a web job is a follow-up.

## 7. Limits and open issues

- **Download size**: the .NET framework is not trimmed (the engine finds components and systems by reflection);
  trimming with the engine's assemblies rooted, or AOT compilation of the game's code, would cut it a lot.
- **Content** is downloaded whole before the game starts and not packed (`.mepak` mounting in the browser and
  per-map downloads are next). Large games need per-map fetching and a cache (OPFS / IndexedDB).
- **No threads**: physics, animation and audio run on the page's thread. Threads need `SharedArrayBuffer` (COOP /
  COEP headers) and a threaded .NET runtime.
- **Sound** was checked in Chromium only, not in Firefox or Safari yet. A frame longer than the lead (loading a map)
  breaks it off; mixing on the audio thread needs the threads above.
- **Host co-op** cannot run in a page (it cannot listen); joining a friend by code needs UDP. A browser can play
  singleplayer or on a dedicated server.
- **An installed engine** (from the hub) has no `build/web`: Web builds need the engine's sources or a future release
  archive with `build/web/bin` and its shaders.
- The canvas is configured as `rgba8unorm`; browsers that prefer `bgra8unorm` add a copy (a console message in
  Chromium). The swapchain could use the preferred format.
- The editor's Web build was written and checked for syntax in the cloud, not run: the same steps are run by the smoke
  test.

## 8. Changed during implementation

- The probe's Asyncify was removed (it broke Mono and cost size); the backend changes were smaller than expected.
- `.NET 11` turned out not to be needed (§2).
- `SecureChannel` moved to `me.netcode` so that both transports share it.
- The client's loop became a coroutine instead of a per-frame callback, so the desktop and the browser share all of it.
