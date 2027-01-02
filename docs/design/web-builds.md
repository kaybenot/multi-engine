# Web builds: the game in a browser

A game made with the engine runs in a browser: the C++ engine, the C# gameplay and the renderer in one WebAssembly
module, the browser's WebGPU for graphics, WebSocket to a dedicated server. There is no editor in the browser; the
editor makes the build (Build Settings → Web). This note records the decision, the approaches that were considered,
how it works and what is still open. The renderer part started as the browser probe of [rhi.md](rhi.md) §13.

## 1. Decision

- **C# runs as .NET's own WebAssembly runtime (Mono, `browser-wasm`), with the engine linked into its module.**
  The engine's C++ is compiled with Emscripten into one object (`MultiEngineWeb.o`), which a .NET WebAssembly
  project links as a native library: C# and C++ share one memory and call each other directly,
  the way `NativeApi.h` does on the desktop (function pointers), with no JavaScript in between.
- **The module is linked once, when the engine is built, not for every game** (§3.3). C# is interpreted, so a game adds only
  its assemblies. A release brings the module, and an installed engine makes Web builds with nothing but the .NET SDK.
- **.NET 11.** Its workload (`wasm-tools`) has the engine's Emscripten, 6.0.2, so the runtime links with the engine as it
  is. Web builds started on .NET 10 (Emscripten 3.1.56) with a patched copy of the runtime's JavaScript glue (§8).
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
| C# | (a) wait for .NET 11 (newer Emscripten in the workload); (b) .NET 10 + the engine's Emscripten + a glue patch; (c) NativeAOT-LLVM (experimental, no supported workload); (d) C# compiled to JavaScript | (b) at first, (a) since .NET 11 is out: the same Emscripten on both sides and no patch |
| What a game's author installs | (a) emsdk, `wasm-tools` and the engine's sources, as at first; (b) the editor downloads and runs all of them; (c) the release has `MultiEngineWeb.o` and each game links it; (d) the release has the linked module | (d): (a) is a day of work for one button; (b) hides it, but takes gigabytes of disk and a long first build; (c) still needs Emscripten and the workload. (d) adds about 14 MB to a release and makes every Web build faster, since nothing is linked. Its price: §7 |
| Waiting for the GPU | (a) `-sASYNCIFY` (the probe's first version); (b) JSPI; (c) never wait | (c): Asyncify costs size and time on every wait and unwinds the stack under Mono's feet; JSPI is not in every browser. The backend only had a few waits (§3.2) |
| The main loop | (a) a callback per frame with the client's state in a struct; (b) a C++20 coroutine | (b): `runClient` keeps its locals and its order; `co_await NextFrame{}` is the only difference, the desktop resumes it in a loop |
| Networking | (a) WebSocket (TCP); (b) WebTransport (HTTP/3 datagrams) | (a): every browser, any proxy or host, a small server in the engine. Head-of-line blocking under loss is the price; the server drops unreliable messages to a connection that falls behind. (b) needs HTTP/3 and QUIC on the server: a later transport behind the same interface |
| Files | (a) fetch each file on demand (async); (b) download the game's files before start | (b), by map: `AssetDatabase` and the virtual file system read synchronously, so whole content packages are downloaded; what only one map uses comes when a player goes there (§3.7) |

## 3. Design

### 3.1. The engine for the browser (`build.bat web`, `./build.sh web`)

- `cmake/Web.cmake`: Emscripten 6.0.2, `-fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -sSUPPORT_LONGJMP=wasm -msimd128` (they must match how
  .NET's runtime was compiled), `-sGROWABLE_ARRAYBUFFERS=0` (an Emscripten 6.0.2 bug with `TextDecoder`), no threads.
  Dependencies: SDL3 from source (Emscripten's port is not used), emdawnwebgpu from the same Dawn release as the
  desktop backend, Slang compiling shaders to WGSL only.
- **No threads** (a second build has them, §3.8): `me::kThreads` is false, the job system runs jobs where they are submitted (`runAsync` runs at
  once), the HTTP server, save-game workers and the like are left out.
- **Packages are linked statically** (`ME_STATIC_PACKAGES`): each package's entry point is `mePackageEntry_<id>`
  and `me_link_packages` links every package of the build. `package.json` `"platforms"` says where a package runs;
  one without `web` (ENet, Steam Audio, editor tools) is not built for the web and `PackageSet` skips it at load.
- The client (`runtime/client/main.cpp`) and every web package are partially linked (`-r`) into
  `build/web/bin/MultiEngineWeb.o`, with `MultiEngineWeb.rsp`: the link flags the final link needs (the WebGPU port,
  `-lwebsocket.js`, the engine's flags).
- Then `runtime/web/WebModule.csproj` links it with .NET's runtime into the module games use, `build/web/module` (§3.3). This
  takes the `wasm-tools` workload and the engine's C# (`bin/managed`).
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

### 3.3. C# in the module (`runtime/web`, `templates/web`)

**The engine's module** (`runtime/web/WebModule.csproj`, run by `build.bat web`) is `dotnet.native.wasm` and
`dotnet.native.js`: .NET's runtime, its interpreter and the engine.

- `Microsoft.NET.Sdk.WebAssembly`, net11.0, `WasmBuildNative`, SIMD and wasm exceptions (as the engine),
  `InvariantGlobalization`, no native debug symbols and no `wasm-opt` (its DWARF and `trunc_sat` handling fails on the
  engine's object), and `NativeFileReference` `MultiEngineWeb.o` with `EmccExtraLDFlags @MultiEngineWeb.rsp`.
- `WebModule.targets` makes the .NET workload link with the active emsdk, whose cache has the WebGPU port: it points
  `EmscriptenSdkToolsPath`, `EmscriptenUpstreamBinPath`, `EmscriptenUpstreamEmscriptenPath`, `EmscriptenNodeToolsPath`,
  `EmscriptenPrependPATH` and `WasmCachePath` at it.
- What C# can call is fixed when a module is linked: a table of the `[DllImport]` functions, bridges for the shapes of calls
  (below), entries for `[UnmanagedCallersOnly]` methods. The build makes them from the assemblies it is given: all of .NET's
  (so it is not trimmed), `Engine.Managed` and every package's.
- `WasmLinkIcalls` is off: the table of .NET's internal calls that the build links otherwise finds them by metadata token, and
  the tokens of a game's trimmed `System.Private.CoreLib` are other ones ("runtime and class libraries are out of sync").
  .NET's usual table finds them by name. The other tables do that anyway.
- Beside the module are `MeWebModule.props`, the exact version of .NET it was linked with, and `CallShapes.txt`.

**A game's project** (`templates/web/Game.Web.csproj`) builds nothing native:

- The module goes in the place of the runtime pack's `dotnet.native.*` (`WasmNativeAsset`, as the workload hands over what it
  linked). The rest of the runtime pack (`System.Private.CoreLib`, `dotnet.runtime.js`) must be of the same version, so
  `WebRuntime.targets` sets the version of `KnownRuntimePack` from `MeWebModule.props`, whatever SDK the author has. NuGet
  downloads it once (25 MB, and 6 MB for the WebAssembly SDK and the trimmer).
- `WasmNativeWorkload` is off: an SDK that has the `wasm-tools` workload would otherwise insist on linking.
- The game's `Managed/*.dll` are references; `GameAssemblies.g.cs` lists them for the engine.
- `Program.cs` calls `WebHost.Run("/game", args, assemblies)`: C# calls `me_web_main` (`DllImport("MultiEngineWeb")`)
  with the address of `Bootstrap.Init`; the engine registers it with `DotNetHost::registerFunction` (there is no
  hostfxr in a browser), changes to `/game`, and starts the client coroutine from `emscripten_set_main_loop`. `Main`
  then awaits a task that never completes, or the runtime would exit.
- In a browser `GameAssemblies` and `PackageLoader` load the game's assemblies by name from the default context (they
  are in the bundle) instead of a `GameLoadContext`.
- **Trimming** (`TrimMode=partial`): .NET's own assemblies are cut down to what is used, the game's, the packages' and the
  engine's stay whole (`TrimmerRootAssembly` for every file in `Managed/`), as they are found by reflection.
  `System.Text.Json`'s reflection stays on. A game that uses a .NET type only by its name in a string adds a
  `TrimmerRootAssembly` for its assembly.
- **Calls through function pointers** (all of `NativeApi`): .NET's interpreter calls native functions only of shapes
  the build made a bridge for, and the build makes them for `[DllImport]` methods. The untrimmed framework happened to
  have enough of those. `templates/web/CallShapes.targets` reads the shapes from the assemblies' metadata, and the module is
  linked with a `[DllImport]` for each (`CallShapes.g.cs`). A game's build warns about a shape in the game's own code that the
  module does not have. A function that takes a function pointer has no bridge at all: such a
  parameter must be a `void*` (`EventSubscribe` was one: any `[Handler]` of an event ended the game), the build warns.
- `wwwroot/main.js` downloads the game's packages (§3.7) and the runtime side by side, starts .NET, writes the loose
  files (`game.json`, `client.json`) to `/game` in its file system, then runs `Main`. A web server that does not
  compress is asked for the `.br` / `.gz` files the publish made, and the page unpacks them. `?cpu` adds `--webgpu-cpu`, `?arg=X` adds a client argument.

- **The packages' C#** calls its package's C functions with `[DllImport("me.audio")]` and the like. In a browser there
  are no such libraries, so the .NET build has to know that they are in the module: CMake links every package whole
  (`--whole-archive`; nothing in C++ refers to those functions) and lists the packages in `MultiEngineWeb.packages`,
  which `WebModule.targets` adds to the libraries the runtime's P/Invoke table is generated for.

### 3.4. The editor's Web build

Build Settings → Web (and the MCP tool `game_build` with `platform: "Web"`): the client folder is assembled as for
any platform in `Library/WebBuild/game` (C# of the packages that run in a browser, WGSL shaders of the engine
for the browser, content packed into `.mepak` packages, §3.7), then `templates/web` is published with `dotnet publish`. The
engine for the browser is in `<engine>/web` of an installed engine (with `threads/` and `shaders/`; the release workflow's job
`web` makes it for the archives of all platforms); from the engine's sources the editor makes `build/web/module` with `build.bat web`
the first time. `me.graphics.webgpu` is part of every Web build, also when the project has it off: a browser has no other
graphics API. The result is a static site in
`Builds/Web/<Game>/` (`index.html`, `_framework/`, `game/`) to put on any web server. The toolchain check looks for
the .NET 11 SDK, and only where the engine for the browser is missing for emsdk (`EMSDK`) and `wasm-tools`. Build And Run starts
`Engine.Tools serve`, a small web server for this computer alone with the headers for threads (§3.8), which opens the browser. A multiplayer game's Web build has no server folder; its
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

### 3.7. Content per map

The first version downloaded every file of the game, unpacked, before it started. Now:

- **The build** packs the content as for the desktop (`packGameContent`, `me/runtime/GameContent.h`, shared by the editor
  and `me_pack_game`, the smoke test's tool), and puts what only one map uses into `Map.<Map>.mepak` and me.audio's
  sound banks. `findMapContent` finds that out from the files: any asset id in a file, as text or as 8 bytes, is a
  reference. What the default map, `game.json`, a script (an id, a path or a name in a string, an id as a number) or
  nothing at all refers to is common. Only `.mesh`, `.tex`, `.acoustics` and sounds are split off: a local server
  simulates maps whose packages are not there, so scenes, prefabs and collision data are always present.
- **The page** downloads the common packages, keeps packages in the browser's Cache Storage under an address with their
  hash, and tries again when the connection breaks. A second visit downloads only what changed.
- **The client** (`runtime/client/WebMaps`) takes a package from the page into WebAssembly memory
  (`ContentPackage::openMemory`; no second copy in a file system) and mounts it.
- **Going to another map** (`ClientHost::setMapGate`): when the server moves the player to a map whose packages are not
  there, the client asks for them, stays in the old map with its connection alive, drops messages of the new instance
  that are not reliable, and enters the map when they are mounted. `mapReady()` is false meanwhile, so the loading screen
  shows, with a percentage. A local game waits before its server starts.
- **Something used outside of its map** in a way the build could not see (an id put together at run time): the missing
  file is reported (`vfs::setMissingHandler`), its package downloaded with a warning, and assets and sounds that
  could not be read are tried again (`AssetManager::retryFailed`, `vfs::generation`).
- Packages stay in memory once they are there. `mapFiles()->prepare(map)` (C++, `me/maps/MapFiles.h`) starts a map's
  download early.

### 3.8. Threads

Browsers give a page shared memory, and with it threads, only when its server sends `Cross-Origin-Opener-Policy: same-origin`
and `Cross-Origin-Embedder-Policy: require-corp`. Many hosts cannot, and a module built with threads does not start there. So:

- **Two builds.** `build.bat web-threads` / `./build.sh web-threads` compiles the engine with `-pthread` into `build/web-threads`
  (`ME_WEB_THREADS`, `me::kThreads` is true), and the web project is published a second time with .NET's multithreaded
  runtime (`-p:MeThreads=true`, `WasmEnableThreads`; NuGet brings the runtime, no other workload is needed). The site has both,
  `_framework/` and `threads/_framework/`; `main.js` takes the second when `crossOriginIsolated` is true. Players download one of them.
  The game's content is shared.
- **A project turns it on** (Project Settings → Player → Threads in the browser, `webThreads`, off by default): it doubles
  the time a Web build takes and helps only on a server with the headers. The build writes them into `_headers`, which Netlify
  and Cloudflare Pages read. `Engine.Tools serve` serves a build on this computer with the headers (or `--no-threads`).
- **The game runs in a worker.** .NET's threaded runtime moves `Main` off the page's thread. A worker has WebGPU, but no
  document and no `AudioContext`: what needs them is called on the page's thread and waited for (`me::onPage`, `me/core/WebPage.h`, and
  `MAIN_THREAD_EM_ASM`). It draws into an `OffscreenCanvas`: a second canvas, `#picture`, under `#canvas`, which stays with SDL for its input.
- **C# only on .NET's threads.** A thread the engine starts must not call C# in a browser. The local server therefore ticks in the
  client's frame, and one map after another (`instanceThreads` 1), whatever the project says.
- **Workers are made in advance** (`pthreadPoolInitialSize`): a thread started when none is free would wait for ever.
- **Sound** is still mixed ahead (§3.6); a thread calls the feeder in place of the page's timer.
- File access of every thread goes through the page's thread, so a program whose first thread is busy starves the others. The
  tests in Node.js have the same rule and run `main` on a thread of its own (`PROXY_TO_PTHREAD`).

## 4. Stages

| Stage | What | State |
|---|---|---|
| 1 | The renderer probe with Asyncify (rhi.md §13.1) | done earlier |
| 2 | The whole engine builds with Emscripten; engine tests in Node.js | done |
| 3 | WebGPU without waiting; the probe without Asyncify | done |
| 4 | C# with the engine in one module; a singleplayer game runs in Chromium | done |
| 5 | `build.bat web` / `./build.sh web`, the editor's Web platform, the smoke test | done |
| 6 | WebSocket transport, dedicated servers take browsers | done |
| 7 | Smaller downloads (trimming with the engine's reflection rooted), content packages and fetching maps on demand | done |
| 8 | Sound in the browser, the packages' C# API | done |
| 9 | Threads where the site allows them (§3.8) | done |

## 5. Measurements (the smoke game, Release)

- `MultiEngineWeb.o`: 57 MB.
- The engine and .NET (`_framework`, brotli, as browsers download it), measured before and after trimming:

  | | untrimmed | trimmed |
  |---|---|---|
  | everything | 11.1 MB | 5.4 MB |
  | of it `dotnet.native.wasm` (runtime + engine) | 4.2 MB | 3.7 MB |

- The module linked once for every game (§3.3) keeps the whole native part of .NET: the smoke game's `_framework` is 6.3 MB
  (brotli), `dotnet.native.wasm` 4.8 MB of it. In a release archive it takes about 6.5 MB without threads, as much with them, and
  0.6 MB for the WGSL shaders.
- `wasm-opt -Os` over the trimmed module saves another 0.25 MB and takes 50 s: not done.
- Headless Chromium with SwiftShader (CPU WebGPU, 4 cores): about 0.6 s a frame for the probe's scene. Not measured on
  a real GPU in a browser yet.

- Threads (Node.js, 4 cores): a tick of a pile of 2048 boxes takes 3.4 ms instead of 5.7 ms. `_framework` is 5.5 MB with threads
  (brotli). Not measured with a real GPU, where the drawing itself does not get faster.

## 6. Testing

- `./build.sh web test` / `build.bat web test`: the engine tests and `audio_tests` (without a device) in Node.js.
- `tests/web/run-smoke.sh`: builds `tests/web/SmokeGame` (a C# server system that turns a replicated value, a C#
  client system that shows it, two maps) as the editor's Web build would, and plays it in headless Chromium (`smoke.cjs`,
  Playwright, a software WebGPU adapter). It also records what the page plays: silence before the first key, then the
  game's streamed music without a gap and its short sounds, each at its time. Then the player goes to the second map: its package must be asked for only then and once, the game must wait for
  it (the server holds it back for 3 s), and its mesh must be seen and its sound heard. A second visit must take every
  package from the cache, and the runtime must come compressed from a server that does not compress. With `ME_NATIVE_BUILD=<bin with GameServer>` it also runs the game as
  multiplayer: the dedicated server with C# and the page joining over encrypted WebSocket with the server's key pinned.
- `websocket_tests` (package me.net.websocket): RFC examples, plaintext and encrypted connections, a pinned key,
  refusals, limits.
- With `ME_WEB_THREADS=1` the smoke test plays the build with threads on a page with the headers.
- CI runs the smoke test (singleplayer) and the tests in Node.js in its jobs `web` and `web-threads`, which install emsdk and `wasm-tools` to build the
  module; the game itself is published without emsdk's variables.

## 7. Limits and open issues

- **Download size**: every package of the engine is linked, also those a game has switched off (their code is most of
  `dotnet.native.wasm`). Linking only the game's packages would cut it further.
- **Content**: packages of maps are not unloaded, so a long game through many maps holds them all in memory. A map's
  scenes, prefabs and collision data are downloaded at the start, a streaming map's cells too.
- **Threads** were checked in headless Chromium only (singleplayer, and multiplayer over WebSocket). The local server's own thread and maps ticked side
  by side stay desktop features. Pages with the headers can load files of other sites (ads, analytics) only when those allow it.
- **Sound** was checked in Chromium only, not in Firefox or Safari yet. A frame longer than the lead (loading a map)
  breaks it off; mixing on the audio thread is possible in the build with threads, but not done.
- **Host co-op** cannot run in a page (it cannot listen); joining a friend by code needs UDP. A browser can play
  singleplayer or on a dedicated server.
- **One module for every game** has what .NET and the engine's packages call, not what a game's own C# might add: a
  `[DllImport]` of a C function no package has, an `[UnmanagedCallersOnly]` method or a call through a function pointer of a new
  shape (the build warns about that one) ends the game in a browser. C++ of a project's own packages is not there either, as before.
- The canvas is configured as `rgba8unorm`; browsers that prefer `bgra8unorm` add a copy (a console message in
  Chromium). The swapchain could use the preferred format.
- The editor's Web build was written and checked for syntax in the cloud, not run: the same steps are run by the smoke
  test.

## 8. Changed during implementation

- The probe's Asyncify was removed (it broke Mono and cost size); the backend changes were smaller than expected.
- .NET 11 was not needed at first: .NET 10 linked with the engine's Emscripten and four small patches to the runtime's
  glue for Emscripten 4+. With the engine's move to .NET 11 the patches were removed.
- .NET 11 uses the standard WebAssembly exception instructions, so the engine does too: a module with both the standard
  and the older ones (Emscripten's default) does not load. The page needs a browser
  that has them (Chrome and Edge 137, Firefox 131, Safari 18.4), not only WebGPU.
- `SecureChannel` moved to `me.netcode` so that both transports share it.
- The client's loop became a coroutine instead of a per-frame callback, so the desktop and the browser share all of it.
- At first every game linked the engine with .NET itself, which took emsdk, the `wasm-tools` workload and the engine's
  sources. The first person who tried it from an installed engine was told so by the editor and gave up. Now the engine's
  build links it once and releases bring the result.
- An installed engine had no `.wgsl` files, only SPIR-V, so `--rhi=webgpu` and Web builds found no shaders there. Builds of games with
  WebGPU take them from `<engine>/web/shaders`.
