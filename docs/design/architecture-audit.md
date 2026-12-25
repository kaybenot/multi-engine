# Architecture audit: stages 3–7 (foundations)

The design document and work log of stages 3–7 of the plan from the architecture audit (November 2026). Stages 0–2 (safeguards, audio) are described in [audio-engine.md](audio-engine.md); the entity storage and its measurements have their own document: [ecs.md](ecs.md).

Every stage ended with a full `build.bat test` (17 C++ test suites, editor tests in agent and undo mode, C# tests, documentation samples) and a separate commit. Section 6 says plainly what from the plan was **not** done.

The work has two rounds: the first (commits `e5df6bc`…`06687f6` on `main`) built the foundations, the second (the `audyt-dokonczenie` branch) finishes what the first left in section 6. Parts added in the second round are marked "(completion)".

## 1. Stage 3: the runtime outside `me.netcode`

**Problem.** Packages that have nothing to do with networking (audio, water, effects, terrain) depended on `me.netcode`, because `ClientHost`, `MapInstance`, `HostSystem` and the package hooks lived there. The physics interface belonged to the package that implements it.

**Solution.**

- `core/include/me/runtime/WorldHost.h`: `WorldHost` is a running world (its `World`, time, pause, transforms for drawing, physics, systems). `ClientHost` and `MapInstance` implement it; packages outside networking see only this interface. `WorldHooks` is the equivalent of `NetcodeHooks` for such packages (a server / client world was created, is going away).
- `core/include/me/runtime/HostSystem.h`: a `HostSystem` has a phase (`Input`, `PrePhysics`, `Gameplay`, `PostPhysics`, `Animation`, `Audio`, `PreRender`), a name and a list of systems it must run after. `SystemSchedule` orders them: phase, then the order of addition, taking `after()` into account.
- The physics interface (`PhysicsWorld.h`, components, collision file formats) is in `core/include/me/physics`. The `me.physics` package became the Jolt implementation.
- `package.json` has a new `editorDependencies` field: packages needed only by the package's editor code. It is read by CMake (`cmake/Packages.cmake`), `PackageManifest` and the dependency test.
- The package loading order tolerates mutual optional dependencies (two packages, each of which uses the other when it is enabled).

**Result.** `me.audio`, `me.water`, `me.vfx`, `me.terrain` do not depend on `me.netcode`. The list of known violations in `tests/dependency_exceptions.txt` shrank from 20 entries to one (the renderer ↔ `me.vfx` cycle), and after stage 5 it is empty.

## 2. Stage 4: shared services

### 2.1 `JobSystem` (`core/include/me/core/JobSystem.h`)

One thread pool per process. A worker thread has its own queue (it takes the newest job, idle threads steal the oldest from others), plus queues of jobs submitted from other threads, by priority.

- `run()` + `wait()`: a job executed later; the waiting thread helps with other jobs.
- `parallelFor(count, grain, fn, maxThreads)`: fixed ranges of `grain` elements, so the result does not depend on the number of threads. The `worker` passed to `fn` is unique among the threads of one call (a scratch memory index).
- The `Background` priority (loading, decoding): only idle worker threads, never a thread that is waiting for something. A frame does not start a long load because it was waiting for a short job.

Pool clients:

| Who | Before | Now |
|---|---|---|
| the server's `WorkerPool` (`me.netcode`) | its own threads per server | a thread limit over the shared pool; API unchanged |
| the terrain graph pool (editor) | its own threads | `JobSystem::parallelFor` |
| `SoundCache` (`me.audio`) | a loading thread | `Background` jobs, several sounds at once |
| the renderer's mesh and texture loader | an "Asset loader" thread | one `Background` job at a time, in request order |
| navigation mesh building | threads created for every build | pool jobs |
| `AssetManager` | – | `Background` jobs |

#### The remaining threads on the pool (completion)

`core/include/me/core/SerialJobs.h`: a queue of work items executed one after another as one `Background` job at a time. It replaces the "own thread that reads files" pattern: work items do not overlap (they need no locks between them), and the destructor abandons what has not started and waits for the work in progress.

| Who | Before | Now |
|---|---|---|
| `PipelineLibrary` (`me.graphics`, background pipeline compilation) | up to 8 own threads per device | up to as many `Background` jobs at once ("runners"), each drains the queue and ends; `stopPipelineThreads()` compiles the rest of the queue in place and waits for the runners |
| `NavMeshStreamer` (navigation mesh cells of a streamed map) | a thread per streamer | `SerialJobs` |
| `CellStreamer` (the client's map cells) | a thread per streamer | `SerialJobs`, each work item takes the nearest cell from the queue |
| `EditorTask` (`Where::Worker` steps: opening a project, import, baking) | a `std::thread` per step | a `Background` job per step |
| the background Shader Graph compiler and VFX compiler (editor) | a thread per compilation series | `SerialJobs` |
| the terrain graph preview (`PreviewWorker`) | a thread per window | `SerialJobs`; the `Evaluator` with its cache is a field of the object |
| navigation mesh baking and checking stale tiles (editor) | a `std::thread` per job | a `Background` job |
| waveforms in the audio editor (`WaveformCache`) | a thread | `SerialJobs` |

All long work goes with the `Background` priority: only worker threads with nothing else to do take it, and a thread that is waiting for something (`wait`, `parallelFor`) never starts someone else's compilation or import.

**What stayed a separate thread and why.** The criterion: a device thread, blocking input / output or waiting for a child process. Such work would keep a pool thread idle for the whole wait.

| Thread | Reason |
|---|---|
| audio control (`AudioEngine`) | a device thread: it wakes up at the rhythm of the mixer's blocks and cannot wait for a free pool thread |
| Steam Audio reflections | its own time-driven simulation loop, lives as long as the spatializer |
| `HttpServer` (accepting and handling connections) | blocking sockets |
| the profiler's sampler (`Sampler`) | must run independently of the pool it samples |
| the server console (`runtime/server/main.cpp`) | blocking stdin reads |
| LSP (`LspClient`), process pipe readers (`Platform.cpp`) | blocking pipe reads |
| Git, building scripts / the game / packages (`EditorApp`, `BuildAndRun`, `PackageBuild`), tools that run commands (`BuiltinToolsProject`), `slangc` in the compilers (`std::async` per process) | waiting for a child process |
| the package registry, the instance window, the remote profiler, the database editor | blocking network connections |
| MCP tools with `ToolThread::Worker` (`ToolRegistryImpl`) | a call may block up to the tool's time limit (network, processes) |
| saving game state (`SaveGames`, `std::async`) and checking the project layout (`ContentBrowser`) | blocking file writes / scans whose result someone waits for through a `future` |
| `AgentSelfTest` | the HTTP client of the editor's self-test, outside the editor by definition |

The criterion "`std::thread` only in `JobSystem` and where a thread blocks on a device, input / output or a process" is met.

#### `parallelFor` in animation and in shadow culling (completion)

Both places were measured in Release on the same machine (16 hardware threads, RTX 3070) before and after the change.

**Animation.** `AnimationSystem::update` now makes two passes: a serial one (playback state, state machines, events, component fields) and a parallel "posing" one (`poseInstance`: sampling clips and layers, blending, model space, the skinning palette, bounds), in which an entity depends only on itself. Chunks of 16 entities, so the result does not depend on the number of threads. `animation_bench --frames 300`, ms per frame:

| Case | 100 entities before | 100 after | 1000 entities before | 1000 after |
|---|---:|---:|---:|---:|
| bones (one clip) | 0.194 | 0.065 | 2.140 | 0.329 |
| bones (crossfade) | 0.330 | 0.103 | 3.469 | 0.715 |
| bones (blend tree, 2 clips) | 0.326 | 0.089 | 3.519 | 0.607 |
| animator, base layer | 0.261 | 0.091 | 2.772 | 0.626 |
| animator + override layer | 0.396 | 0.129 | 4.348 | 0.982 |
| animator + additive layer | 0.466 | 0.144 | 5.119 | 1.052 |
| animator + both layers | 0.594 | 0.182 | 6.378 | 1.414 |

**Culling.** The renderer does not cull camera objects on the CPU (the GPU does that); on the CPU it computes the bounds of shadow casters and tests them against the cascades (`SceneRenderer::planShadows`). Bounds and tests of the cascades drawn in this frame go through `parallelFor` in chunks of 2048 objects (a cascade mask per object, the caster lists assembled afterwards in order, so the drawing order is the same). `render_bench`, 200 frames:

| Scene | objects | shadow culling before | after | frame CPU before | after |
|---|---:|---:|---:|---:|---:|
| forest | 28,981 | 1.20 ms | 0.37 ms | 4.83 ms | 4.19 ms |
| crowd | 241 | 0.145 ms | 0.141 ms | 0.84 ms | 0.78 ms (noise) |

Scenes below 2048 objects are computed as before on the renderer thread (one chunk). The tests of local light atlas tiles stayed serial: the hash of a tile's contents depends on the order of objects.

### 2.2 `AssetManager` (`core/include/me/assets/AssetManager.h`)

- A package registers a loader for a C++ type (`registerLoader<T>`), code asks for an asset by id: `load<T>(id)` returns immediately with an `AssetRef<T>` (state: loading / ready / error), `get<T>(id)` reads before returning, `preload<T>(ids)` starts many at once.
- An asset requested twice is read once; it lives as long as someone holds it, `trim()` frees unused ones.
- **One place that decides about files.** Hot reload is on by default (editor, tools, tests): `pollChanges()` checks the files of loaded assets a few times per second. A built game (`GameRuntime::load`) turns it off, and from then on no cache asks the disk for a file's time.
- There is not a single `last_write_time` in runtime code outside `AssetManager.cpp`.

#### Package caches on `AssetManager` (completion)

All package asset caches now keep their data in `AssetManager`. The classes used by the rest of the code (`ActionLibrary`, `AnimationAssets`, `UiAssets`, `VolumeProfileCache`, `TerrainStore`, `NavMeshLibrary`, `AudioEngine::event`) stayed as thin facades with the same API, so the systems, the editor and C# needed no changes.

What was added to `AssetManager` to make this possible:

| Function | What for |
|---|---|
| `AssetLoaderOptions` | where the loader gets the file from (`importedExtension`: derived data `Library/Imported/<id>.skel`, needs no database entry), what kind of assets it reads (`kind`, `extension`), whether a missing file is normal (`optional`), whether the file should be watched (`watch`), the budget, the warning prefix |
| `loadNow<T>` / `get<T>` | a synchronous load where code reads the file immediately today (server tick, tools, tests) |
| `loadFresh<T>` | like `loadNow`, but with hot reload on it checks the file time first (see the decisions below) |
| `loadFile<T>` / `getFile<T>` | an asset that is a file outside the database (the navigation mesh index, a prefab from a database other than the active one) |
| `find<T>` | the asset if it is in memory; never reads |
| `put<T>` | an asset given from memory (the editor shows what is being edited; a test without a file); without a file it stays "pinned" |
| `generation<T>()` | a per-type change counter (reload, `put`, invalidation): systems that keep things made from assets compare it once per frame |
| `refresh()` | the same check as `pollChanges()`, but immediately and on the calling thread (tests, tools) |
| `setBudget<T>` / `typeStats<T>` | a per-type memory budget: over the budget, assets that nobody holds and that were not used in the last two frames are dropped, least recently used first; a loader's `held` says when something still uses what is in an asset ([mesh memory](mesh-memory.md)) |
| `preloadSet(ids)` → `AssetSet` | a background load of everything the registered loaders make from a list of assets (by asset kind), kept in memory as long as the set lives |
| `AssetLoaderSet` | registering a package's loaders: when the `Package` object starts, unregistered in its destructor; the facades call `ensure()` so that code without a package object (tests, tools) works too |

Versions (`AssetRef::version()`) are unique in the process, so comparing versions also detects a slot created anew. Changing the active asset database (`setActiveAssets`, `AssetDatabase::close`) invalidates everything that has a file.

| Cache | Type in `AssetManager` | Notes |
|---|---|---|
| foliage (`WorldView.cpp`) | `FoliageAsset` | `foliageAsset(id)` in `me.rendering` |
| `VolumeProfileCache` | `VolumeProfile` | the cache now only keeps the profile with overrides from C# on top; the editor's `put()` is `AssetManager::put` |
| `ActionLibrary` | `ActionDef` (`.action` from `Library/Imported`) | the loader resolves tags; definitions from `add()` are pinned; a tag change invalidates the type |
| `AnimationAssets` | `Skeleton`, three variants of the clip set (everything / properties / metadata), `BlendTree`, `AnimatorController` | `generation()` is the sum of the types' generations |
| `UiAssets` | the document and the style sheet together with the warnings from reading | a file that cannot be parsed is also an asset (warnings for the editor) |
| prefabs (`Scene.cpp`) | `PrefabAsset` (JSON) | by id when the database is active; by path otherwise |
| collision shapes (`JoltPhysicsWorld.cpp`) | mesh, convex hull, height field as separate types | each is created only when a body needs it; the size from `Shape::GetStats()` |
| sound events (`AudioEngine`) | `AudioEventDesc` | `reloadProject()` invalidates the type |
| `NavMeshLibrary` | `NavMeshSet` (by the folder's index file) | a 1-byte budget: only meshes in use stay in memory (like the earlier `weak_ptr`) |
| `TerrainStore` | `TerrainData`, `TerrainMaterial` | `watch = false` (see the decisions) |
| renderer: meshes, textures | `MeshData` (32 MB budget), `TextureData` (64 MB budget) | see below |
| renderer: materials, shaders, effects | `MaterialFile`, `CompiledShader`, `vfx::CompiledEffect` | through `defaultAssetLoader` |

**The renderer.** The public API did not change: `SceneRenderer` still gets `setMeshLoader` / `setAssetLoader` (tests and previews pass their own loaders). `defaultAssetLoader(assets)` records in `AssetLoader::project` the database it reads from; as long as it is the process's active database, the renderer takes meshes and textures straight from `AssetManager` (`load<MeshData>` in the background, or `loadNow` without asynchronous mode) and uploads them to the GPU in `applyAsyncLoads()` within the same 4 ms budget per call. The data in main memory is shared by all renderers of the process (the scene view, the game view and thumbnails read a file once if they ask at the same time) and disappears shortly after the upload (budgets). GPU resources remain the renderer's property. The `AsyncLoads` queue stayed for loaders passed in from outside.

**Map preload.** `GameWarmup` (the client and play mode) calls `AssetManager::trim(1)` and `preloadSet()` on a map change for the assets the map's scenes refer to (`mapAssetReferences`): meshes, textures, model skeletons and clips, prefabs, sound events, UI documents, terrains… load in the background behind the loading screen instead of one by one in the first frame that needs them. The set is released when the game enters the `Gameplay` phase. Streamed maps are skipped (their files list far more than the client holds in memory at once).

**Decisions.**

- *Reloads come through `pollChanges()`*, which the client and editor loops call, and so do the facades (`ActionLibrary::poll()`, `AnimationAssets::poll()`, `UiAssets::poll()` called by systems every tick, so the development server and tests check files too). The difference from the old caches: a changed file is read in the background, not on the thread that asks for it first; until then everyone sees the previous version. A file that disappeared leaves the last loaded version (previously `AnimationAssets` returned a missing asset in that case).
- *Three places use `loadFresh` instead of waiting for `pollChanges()`*: prefabs (`instantiatePrefab`), collision shapes and navigation meshes. The old code checked the file time there on every use, and editor flows depend on it (saving a prefab and spawning it immediately, reimporting a model and recreating bodies), as does the `NavigationTests` test (a new bake visible to the next instance). In a built game `loadFresh` does not touch the disk.
- *The renderer's GPU resources* are invalidated as before, by the editor after an import (`invalidateAsset` / `invalidateMesh`), and the renderer then also invalidates the data in `AssetManager`. This cannot be based on `pollChanges()`, because copies of meshes and textures in main memory are deliberately not kept (budgets), so there is nothing to watch. Materials, shaders and effects are read through `loadFresh` when the GPU object is created.
- *`TerrainStore` has `watch = false`*: terrain is edited in memory (brushes), and the editor saves the file itself, so automatically loading a changed file would replace the object someone is sculpting. Rereading is decided, as before, by `TerrainStore::fileChanged()`. In edit mode the store holds an `AssetRef` to everything it handed out, so neither `trim()` nor the budget takes anything from it. `AssetManager` provides loading, memory statistics and the map preload here.
- *`VfxRuntime` is not an asset cache* (it is a request queue: events, overrides, one-shots), so there was nothing to move; compiled effects are read by the renderer through `defaultAssetLoader` (the row above).
- *`SoundCache`* (decoded samples) stays `me.audio`'s own cache: it has its own event pinning, streaming of long files and the memory limit from stage 2, and its work already goes through `JobSystem`.
- *A pack format* was not created; the design is in section 6.
- `kPackageAbiVersion` = 12 (the layout of `detail::AssetSlot` and the facade classes changed).

### 2.3 The shared game view frame (`me/render/GameFrame.h`)

The steps that `runtime/client/main.cpp`, `GameView.cpp` and `EditorViewport.cpp` each assembled separately: `buildGameView` (camera, lights, environment, time), `applyGameQuality` / `applyProjectQuality` (the quality level chosen by the game and the player's shadow options), `renderGameView` (drawing with a shader warm-up frame). The build and play mode in the editor use the same functions.

#### `ClientFrame`: one frame loop (completion)

`me/render/ClientFrame.h` (`render::ClientFrame`) puts these steps into one class. The owner configures it (renderer, packages, the frame name in the profiler, whether it is the editor) and calls the steps in order:

| Step | What it does | Who calls it |
|---|---|---|
| `begin()` | `perf::frame()`, the profiler's frame marker, `AssetManager::pollChanges()`, the clock (`dt` ≤ 0.25 s) | `runtime/client/main.cpp`, `editor/src/main.cpp` |
| `endUpdate(dt)` | package work once per frame after the worlds update (`FrameHooks`) | both, after `session.update` / `EditorApp::update` |
| `prepareGameView(in)` | camera, lights, environment, the image cut after a map change, the shader warm-up step | the client, `GameView.cpp` |
| `drawGameOverlays(o)` | the game UI and package overlays | the client, `GameView.cpp` |
| `renderGameView(cmd, i)` | objects to draw, game quality, the pipeline phase, the warm-up frame, the image (without a camera: black) | the client, `EditorViewport.cpp` |
| `endRender()` | frame statistics (profiler, `GraphicsSettings.LastFrame`) | the client, `EditorViewport.cpp` |

The differences between the build and the editor are in one place (`Config::editor`): the editor sets the game quality and the pipeline phase only around drawing the game view and also draws it during the warm-up, while the built client shows a loading screen then. The editor's scene view (the editor camera, highlights, gizmos) stays in `EditorViewport.cpp`; from `ClientFrame` it takes the process steps (`begin`, `endUpdate`, `endRender`) and drawing the game view.

**One `AudioEngine::update()`.** A new interface `me/runtime/FrameHooks.h` (core): a package that has something to do once per process frame implements `onFrameUpdated(dt)`. `AudioPackage` calls `AudioEngine::update()` in it and switches the engine to `frameDriven` mode; each client world's `AudioSystem` and the audio editor then stop calling `update()` themselves. With two clients in play mode, 3D positions go to the spatializer once per frame, not three times. Code without such a frame (tests, tools) works as before: `AudioSystem` calls `update()` after its world.

**Decisions.**

- The class is in `me.render.universal`, not in `runtime/common`: the editor does not link the `me_game_runtime` library, and all the steps the class assembles (`GameFrame.h`, `WorldView.h`, `ViewOverlay.h`, `GameWarmup.h`) are already there.
- Window events, input and the session stay with the loop's owner (SDL in the client, ImGui and `PlaySession` in the editor): their shared part is the order enforced by `begin` → update → `endUpdate`.
- Before drawing, the editor checks whether the prepared view is still current (`gameViewIs`): the Stop button is part of the same UI frame, so the client world may no longer exist.

Checked in the running editor (play mode, the game view) and in a built game launched from the editor (`game_build`: menu, new game, HUD, sound): [the game view in play mode](architecture-audit/stage3-game-view-play.png), [the client from a build](architecture-audit/stage3-client-from-build.png).

## 3. Stage 5: the renderer

- **The renderer ↔ `me.vfx` cycle removed.** The compiled effect format (`VfxEffect.h/.cpp`) and the services interface (`VfxRenderServices.h`) moved to `me.rendering` (`me/rendering/…`): it is a rendering asset format, like a mesh or a material (the services interface disappeared in 3.2: since particles are in the package, the renderer calls nothing from `me.vfx`). The renderer no longer lists `me.vfx` in its manifest, `me.vfx` optionally uses the renderer. The dependency test's exception list is empty.
- **`SceneRenderer.cpp` (3941 lines) split by topic**, without a change in behaviour (splitting the class itself: 3.1):

| File | Contents |
|---|---|
| `SceneRenderer.cpp` | the frame (`render`, `renderView`), `shutdown` |
| `SceneRendererInit.cpp` | `init`: layouts, built-in pipelines and resources |
| `SceneRendererPipelines.cpp` | pipelines and their variants (materials, shadows, prepass) |
| `SceneRendererAssets.cpp` | buffers, meshes, textures, shaders and materials, background loading |
| `SceneRendererTargets.cpp` | render targets, shadow maps, frame resource sets, quality limits |
| `SceneRendererDraw.cpp` | drawing ranges, motion vectors, GPU skinning, extensions, the editor grid |
| `SceneRendererShadows.cpp` | planning and recording the shadow pass |
| `SceneRendererInternal.h` | shared headers, small helper functions, the background loader |

  The largest renderer file now has 1486 lines (`Vfx.cpp`); `SceneRenderer.cpp` 1370.
- The headers `PostProcess.h`, `Shadows.h`, `ScreenEffects.h` are public (`me/render/…`), and `RendererExtension::collect` gets a `WorldHost` (stage 3): renderer extensions do not reach into the `src/` directory or into `me.netcode`.

Image tests (`render_tests`, `frame_capture_tests`, `pipeline_cache_tests`) pass without changes to the reference images.

### 3.1 The `SceneRenderer` class in layers (completion)

The class was split by responsibility into four layers and a facade. Each layer is a separate class in a separate header, has its own state and its own methods and sees only the layers below it (linear inheritance):

| Class (`me/render/…`) | Responsibility | State |
|---|---|---|
| `GpuResources` | device objects: buffers, images, meshes, textures and their loading (on first use or in the background) | `meshes_`, `textures_`, loaders, load queues, mesh skinning resources |
| `PipelineCache` | shaders and the pipelines made from them: main, variants, prepass, shadows; layouts shared by all shaders; saving pipeline "recipes" | `shaders_`, layouts, the missing pipeline policy |
| `MaterialSystem` | materials: shader, property values, textures; which shader pipeline draws a material | `materials_`, the texture set pool, built-in materials |
| `VisibilitySystem` | what the frame draws and where: sorted objects, skinned and moving objects, shadow casters in every cascade and atlas tile | `sorted_`, caster lists, `ShadowPlanner` |
| `SceneRenderer` | the frame: targets, shadow maps, passes, renderer features, extensions (including `me.vfx` particles: 3.2) | the rest |

- **Public API unchanged.** The layers' public methods are public methods of `SceneRenderer` (public inheritance), so packages, the editor and tests needed no change at all. Nested types (`SceneRenderer::PipelineRecipe`, `MeshLoader`, `kMeshLoading`…) are still available under the old names.
- **Upward dependencies are explicit.** Where a lower layer needed something from the frame, a narrow contact point was created: `GpuResources::uploadLoaded()` says what arrived (the frame itself invalidates the shadow cache and material texture sets), `PipelineCache` asks the frame through three virtual functions (the particle pipeline layout, the shadow map format, anti-aliasing), and `VisibilitySystem::selectShadowCasters()` gets the view, the shadow settings and the statistics as arguments.
- **Headers.** `SceneRenderer.h` has 438 lines (it was 904); the types the caller passes (`DrawItem`, `SceneView`, `SceneLight`, `AssetLoader`…) are in `SceneTypes.h`. The largest renderer file is `SceneRenderer.cpp` (1413 lines); `Vfx.cpp` (1487) left the renderer for `me.vfx` (3.2).
- **Decision: layers instead of separate objects.** The audit spoke of four objects that the facade assembles. The renderer code and friend classes (`RenderContext`, `TerrainRenderer` in `me.terrain`, the water extension, and until 3.2 also `Vfx`) reach into the renderer's fields in several hundred places; replacing them with object fields would require changing every one of them, also in packages, which the task forbade ("packages and the editor need no changes"). Layers give a division of responsibility, an explicit direction of dependencies and smaller headers without touching those places. What they do not give: a layer cannot be created or tested without the others.

Check: `render_tests`, `render_tests --gpu`, `frame_capture_tests --stress`, `pipeline_cache_tests` with the same result as before the change (in `--gpu` the same two failures, AO and SSGI, which have been in the logs since 2026-11-16: unrelated to this work); the editor (scene view, play mode) looked at in agent mode.

### 3.2 Particles as a renderer extension in `me.vfx` (completion)

Particle simulation and drawing (`Vfx.cpp`, `Vfx.h`) left the renderer for `packages/me.vfx/render` and work as a full extension behind `RendererExtension`. The renderer no longer has any particle code: the `vfx_` field, `friend class Vfx` and all 27 calls from the frame are gone; in their place the frame calls hooks on every extension. The `Vfx` logic did not change: the differences in the file are replacing references to the renderer's fields with its public functions.

**New hooks** (`me/render/RendererExtension.h`). The interface now distinguishes two roles. *Scene geometry* (terrain, water) is the existing `prepare` / `record` / `drawPrepass` / `drawOpaque` / `drawShadows`, called when `prepare()` returns true; a view with such geometry has opaque content (prepass, MSAA). *Effects* (particles) are not scene geometry, so they do not enable the prepass or MSAA by themselves; their hooks are called on every extension, regardless of `prepare()`:

| Hook | When in the frame | What particles use it for |
|---|---|---|
| `beginView(ExtensionFrame)` | after the view's objects are sorted, before the frame buffers are written | effect instances, the spawn plan, materials (`useMaterial`), culling by the view matrix without jitter |
| `recordSimulation` | the "Prepare" group, after skinning | the "VFX Simulation" compute pass: once per frame |
| `recordViewCompute` | before the depth prepass | "VFX Lights & Sort": particle lights into the view's clusters, sorting |
| `drawOpaqueEffects` | in the opaque pass, after objects and after `drawOpaque` | opaque and cutout outputs |
| `drawShadowEffects` | in every cascade of the main light | shadows of mesh particles |
| `recordBeforeTransparent(color, depth)` | before the transparent pass | copies of depth ("VFX Depth") and colour ("VFX Scene Color") |
| `readTransparent(RGBuilder)` | the transparent pass declaration | reading those copies |
| `transparentDraws` + `drawTransparent(index)` | in the transparent pass | the renderer merges the extensions' draws with the sorted scene objects (queue, then farthest first) and calls each in its place |
| `lights(ExtensionLights)` | when the frame set is written | binding buffers 18 and 19 (particle lights and their bins) and `FrameData::vfx` |
| `particlePipelineLayout()` | creating a shader pipeline with the particles' `vertexSource` | the pipeline layout: the renderer's sets 0–2, the particles' set 3, 128 bytes of constants |
| `invalidateAsset`, `dropTarget` | an asset change on disk, removing a render target | the compiled effect and its instances, the target's depth history |
| `effects()` → `EffectPlayer` | the renderer's effect API | `SceneRenderer::effectStats`, `effectError`, `prewarmEffect` and the error mesh in place of a broken effect ask the extension that plays `SceneLighting::effects` |

`ExtensionInit` now carries the layouts of sets 1 and 2, the compiled shader directory, the buffer alignment and the number of light grid clusters; `ExtensionFrame` the render target number; `ExtensionDraw` and `ExtensionShadowDraw` the frame counters (`RenderStats`) to which the extension adds its draws.

**Access instead of friendship.** What `Vfx` read from fields has public functions in the layers (each is a narrow question, not a whole container):

| Was (field) | Is (public function) |
|---|---|
| `meshes_[h]` | `GpuResources::meshBuffers(handle)`: vertex and index buffers, counts |
| `materials_[m].textures`, `.shader` | `MaterialSystem::materialTextureSet(m)`, `shadowPipelineForMaterial(m)` |
| `shaders_[h].pipeline` | `PipelineCache::shaderReady(h)` |
| `materialOffsets_[m]` | `SceneRenderer::materialBlockOffset(m)` |
| `build_.frameSet`, `build_.frameOffset` | pointers in `ExtensionFrame` (they already existed, terrain and water used them) |
| `sorted_`, `skinnedOffset_`, `rings_[i].skinned` | `SceneRenderer::frameItems()`, `skinnedVertices(object, frame, …)` |
| `samplers_[f][w]`, `createImage`, `destroyImageLater`, `assetLoader_`, `allocateInputSet` | the same functions as public (`samplerFor`, `assetLoader()`) |
| `stats_` | `ExtensionDraw::stats` |
| set layouts, `alignment_`, `ClusteredLights::kClusters` | `ExtensionInit` fields |

**What changed in behaviour.**

- A renderer without `me.vfx` loaded has no particles and no particle GPU resources (previously every `SceneRenderer` created them in `init()`). The extension is created like terrain and water: at the first `render()` or `prewarmEngine()` / `prewarmEffect()`, and anew when the extension registry changes (a package was added or removed); effect instances then start from the beginning. Registration is reference-counted, so additional package sets (play mode) rebuild nothing.
- The renderer's `shutdown()` closes the extensions first (they destroy their own shaders and materials) and resets their version, so a renderer set up again creates them anew (previously terrain and water did not come back).
- `kPackageAbiVersion` 12 → 13 (new virtual functions and structure fields in `RendererExtension.h`).
- The services interface `VfxRenderServices.h` removed: `Vfx` is in the package and calls `VfxRuntime::report` directly.
- The web trial (`packages/me.graphics.webgpu/web/CMakeLists.txt`) no longer compiles particles (it has no package system or effects in the scene); `Vfx.cpp` and the `me.vfx` header path disappeared from its list. It was not built (no Emscripten on this machine).

**What stayed in the renderer and why.** The shader binding contract belongs to the renderer: bindings 18 and 19 in the frame set layout, `FrameData::vfx`, `ShaderVertexSource` in pipeline creation (the particle pipeline layout comes from the extension) and the `shaders/lib/me_vfx.slang` library, which every compiled effect and `me_lighting.slang` include. The `vfx.slang` kernels (`csReset`, `csLightBin`…) compile together with it in the renderer's shaders; the extension loads them from the shader directory given in `ExtensionInit`. `SceneLighting::effects`, `AssetLoader::effect` and the effect format in `me.rendering` also stayed: they are data the caller passes to the renderer, not particle code. (Later the shaders moved too and the bindings became generic "extension lights": section 6, Stage 5.)

Check: on the same machine before and after the change. `render_tests --gpu`: 832 checks, the same two failures (AO and SSGI from section 6); with `--vfx` (effects from VFX Graph templates): 880 checks, the same two. Of the 63 `--gpu` images, 56 are identical byte for byte; the other 7 are SSGI scenes, which also differ between two runs of the code from before the change. Effect images depend on the clock (the simulation step and the seed take real time), so they were compared numerically: the mean old–new difference is 0.01–1.1 levels per channel, the same as between two runs of the old code (0.01–1.1), and looked at side by side. `frame_capture_tests --stress` (with and without effects) and `pipeline_cache_tests` (119 checks; after the warm-up no pipeline is created during the game) unchanged. Full `build.bat test`: 17 suites, undo and agent mode green; the "documentation samples" step failed on `NETSDK1004` (the known NuGet race from section 6) and passed when run again on its own. The package dependency test passes with an empty exception list. The editor was looked at in agent mode on a copy of a project with effects: [the scene view](architecture-audit/stage5-particles-scene.png), [the client world in play mode](architecture-audit/stage5-particles-play.png), the VFX Graph window with an effect preview (a separate renderer; the counter "64 particles, 1 lights").

## 4. Stage 6: the editor

Done: **a style regression lock**. `tests/editor_style_tests.cpp` counts in the editor code (`editor/`, `packages/*/editor/`) colours written as `IM_COL32(...)` and raw `ImGui::Button` / `SmallButton`. Today's state is in `tests/editor_style_baseline.txt`; a file that has more than its line (or a new file with any) breaks the build. The numbers can only go down (`editor_style_tests <directory> --update` after migrating a file). The shared widgets (`Timeline`, `CurveEditor`, `ui::color(Role)`, `LevelMeter`, `Fader`) were created in stage 2 and the audio editor uses them.

### 4.1 Buttons and the first theme colours (completion)

**Buttons.** Raw `ImGui::Button` / `ImGui::SmallButton` in the editor and package code were replaced with editor widgets: 374 of 391 calls in 58 files.

| Was | Is | Count |
|---|---|---:|
| `ImGui::Button(label)` | `ui::button(label)` | 181 |
| `ImGui::Button(label, ImVec2(width, 0))` | `ui::button(label, ui::Icon::None, nullptr, false, width)` (full width: `-1`) | 62 |
| `ImGui::SmallButton(label)` | `ui::smallButton(label)`: a new widget, a button the height of a text line aligned to the baseline | 131 |

17 remain (the style lock: `tests/editor_style_baseline.txt`): 3 in the widgets themselves (`EditorUi.cpp`), 1 in `Widgets.h`, 5 invisible buttons with their own size under hand-drawn tiles (`##box`, Modeler icons), 2 tall buttons ("Capture a frame", "Record"), "+ Add block" on the VFX canvas and 6 square "x" in the UI Builder, which should become `ui::iconButton` with an icon (a change in look, to be reviewed separately).

**Colours.** The style lock now counts 569 `IM_COL32` colours (it was 587) in 41 files (it was 77). Migrated files: `GameView.cpp`, `AssetPicker.cpp`, `ProjectMaps.cpp`, `VersionControlModule.cpp`, and in `BuildAndRun.cpp` the text colours given as `ImVec4` (the lock does not count them, but they had the same problem). Three roles were added for what is drawn on the game image, which is dark regardless of the theme: `PictureBack` (the bars around the image), `PictureText`, `PictureTextDim`. Git history lines take their colours from `ui::seriesColor`.

The effect visible in the screenshots: in the light theme the warnings in the Version control and Build Settings windows were yellow on white and unreadable; now they take `Role::Warn`, which the theme darkens. Screenshots before and after, both themes: [light before](architecture-audit/stage6a-before-light.png), [light after](architecture-audit/stage6a-after-light.png), [dark before](architecture-audit/stage6a-before-dark.png), [dark after](architecture-audit/stage6a-after-dark.png). The buttons look the same as before the change (the same size and position); checked in the running editor in agent mode: the UI tree sees them as buttons with labels, clicks work ("Project Settings…" opens the window, "all" / "none" and "Refresh" in Version control).

### 4.2 Theme colours (completion)

**State.** The style lock counts 5 `IM_COL32` colours in 5 files (it was 569 in 41), and all five are data, not theme colours:

| File | What it is |
|---|---|
| `editor/src/EditorViewport.cpp` | the light's colour (the area light icon in the scene view) |
| `packages/me.modeler/editor/ModelerScene.cpp` | the material colour of the face under the cursor |
| `packages/me.modeler/editor/ModelerPanels.cpp` | a prototype material colour swatch |
| `packages/me.terrain/editor/TerrainInspector.cpp` | the brush mask preview (a grey shade from the mask value) |
| `packages/me.vfx/editor/VfxGraphWidgets.cpp` | the colours of an effect gradient's keys |

Beyond what the lock counts: about 140 text colours written as `ImVec4(...)` in `TextColored` / `PushStyleColor` (errors, warnings, "running" states) now take `Role::Bad` / `Warn` / `Good` / `Info`. The editor code no longer has an `ImVec4` with a hard-coded colour outside the palette itself (`Colors.cpp`), the theme definitions in `EditorUi.cpp` and the transparent `ImVec4(0, 0, 0, 0)`. The change touched 64 files in three commits (the editor core; graphs and animation; the remaining packages), each after a full `build.bat test`.

**The palette (`me/editor/Colors.h`).** 387 different values could not be reduced to roles alone, so the palette has four layers; the comment at the top of the header says which one to use:

| What it concerns | Call | How it reacts to the theme |
|---|---|---|
| a meaning shared by many windows | `ui::color(Role)`; new roles: `Info`, `Highlight` (a selected key, a node frame, a dragged connection), `Canvas`, `Paper` (the code background), `NodeBack`, `NodePart`, `NodePartHead`, `Outline`, `Shadow`, `Shade` (the area outside a range), `OnFill`, `OnSignal` | computed from the theme's background, text and accent; signals darken in light themes |
| a family distinguished by a colour with a name (asset type, entity kind, node category, agent state) | `ui::Hue` (18 hues) through `ui::hueColor` (lines, icons, text on the theme background) or `ui::hueFill` (a fill under `Role::OnFill` text: a node header, a state in the Animator, a banner) | `hueColor` darkens and saturates in light themes; `hueFill` is muted in both |
| what lies on the game image (gizmos in the scene view, the skeleton in the preview, colliders, the terrain brush) | `ui::overlayColor(Hue)`, `ui::overlaySeriesColor(n)`, the roles `PictureMark`, `PictureShade`, `Stage` / `StageDeep` (a mock game background in the UI Builder), `Checker` / `CheckerAlt` (a checkerboard under a transparent colour) | deliberately does not react: the game image does not depend on the editor theme |
| a graph port's data type, a code token | `ui::portColor(Port)`, `ui::syntaxColor(Syntax)` | ports darken in light themes; syntax has a separate table for light ones |

`ui::assetColor(type)` stayed and returns the `hueColor` of the hue assigned to the asset type, so the icons in the Project window, in asset fields and the chips in the Inspector change together.

**What changed the look in the dark theme** (the rest is within a few RGB units; deliberate unifications, not mistakes):

- The Animation window and the Action window: the playhead is red (`Role::Playhead`), the loop range orange (`Role::Loop`), the selection rectangle in the accent colour, the ruler has the table header background. This is what the audio editor's shared timeline (`Timeline.cpp`) looks like; previously both windows had their own colours (an amber playhead, a blue loop).
- Secondary text drawn by hand (node option labels, ruler captions, hints on canvases) takes `Role::TextDim`, i.e. the theme's `TextDisabled` colour: it is a shade darker than the old greys 150–180.
- The icon colours of asset types and entity kinds are snapped to the 18 hues (e.g. folders are a bit more saturated); types previously distinguished only by a shade of the same colour may now have the same one.
- The curve editor in VFX: the curve in the accent colour, keys in `Role::Handle`, like the audio editor's `CurveEditor`.
- The Action window: server events stayed red, client ones blue (as the caption in the window says).
- `ContentBrowser.cpp` had a table of 25 tile colours that nothing drew (tiles take `ui::assetColor`): removed.

**What the light theme changes.** Before the change, graph canvases, the code editor, timelines, curve previews and preview cards were dark in every theme, and part of the text drawn with the theme's (dark) colour landed on a dark background ("Main Preview" in Shader Graph). Now the canvas, nodes, grid, rulers and the code background follow the theme; node headers stay coloured with a light title, and the game image and what lies on it stay unchanged.

Screenshots (the editor in the background on a copy of the MultiShowcase project, 1920 × 1080; "before" is commit `d8373d5`):

| Window | Dark before | Dark after | Light before | Light after |
|---|---|---|---|---|
| Editor: Hierarchy, Scene, Project, Inspector | [before](architecture-audit/stage6b-editor-before-dark.png) | [after](architecture-audit/stage6b-editor-after-dark.png) | [before](architecture-audit/stage6b-editor-before-light.png) | [after](architecture-audit/stage6b-editor-after-light.png) |
| Shader Graph (`NodeCanvas`) | [before](architecture-audit/stage6b-shadergraph-before-dark.png) | [after](architecture-audit/stage6b-shadergraph-after-dark.png) | [before](architecture-audit/stage6b-shadergraph-before-light.png) | [after](architecture-audit/stage6b-shadergraph-after-light.png) |
| VFX Graph | [before](architecture-audit/stage6b-vfx-before-dark.png) | [after](architecture-audit/stage6b-vfx-after-dark.png) | [before](architecture-audit/stage6b-vfx-before-light.png) | [after](architecture-audit/stage6b-vfx-after-light.png) |
| Animation (in the "after" screenshots the tracks are expanded) | [before](architecture-audit/stage6b-animation-theme-before-dark.png) | [after](architecture-audit/stage6b-animation-theme-after-dark.png) | [before](architecture-audit/stage6b-animation-theme-before-light.png) | [after](architecture-audit/stage6b-animation-theme-after-light.png) |
| Code editor | | [after](architecture-audit/stage6b-code-after-dark.png) | | [after](architecture-audit/stage6b-code-after-light.png) |
| UI Builder | | [after](architecture-audit/stage6b-uibuilder-after-dark.png) | | [after](architecture-audit/stage6b-uibuilder-after-light.png) |
| Action | | [after](architecture-audit/stage6b-action-theme-after-dark.png) | | [after](architecture-audit/stage6b-action-theme-after-light.png) |

There is no "before" screenshot for the code editor, the UI Builder in the light theme and the Action window (the screenshot script missed those windows then); before the change they had a dark background in both themes, like the canvases in the neighbouring screenshots.

**Looked at in the running editor in the Dark and Light themes:** the main windows (Hierarchy with entity kind icons, the scene view with light and camera icons and colliders, Project, the Inspector with chips, Console), the code editor with a C# file, Shader Graph, Terrain Graph, VFX Graph with a preview, Animator, a 2D blend tree in the Inspector, Animation (the dopesheet with keys and the curve view), Animation Preview, Retarget, Pose Library, Action, UI Builder, the Profiler with a recording, Frame Debugger, Events, Maps, Input Actions, AI Assistants, Version control; in the light theme also the Modeler mesh in edge mode in the scene. Package overlays in the scene were looked at on objects added to the Hub scene in a copy of the project: the navigation mesh after baking (polygons, tiles to rebuild, a `NavLink` connection, a `NavModifier` volume), terrain volumes (a hill, a road; the selected one in the accent colour), the water surface, local fog and a local rendering volume, colliders. **Not looked at with data** (built and tested, the change is the same `overlayColor` calls as in the overlays that were looked at): the terrain brush ring, markers of moving navigation agents, projectile paths and interaction groups in play mode; the Interaction Debugger was looked at empty (it fills in play mode).

**The other themes.** The editor, Shader Graph, VFX Graph, the code editor, Animation and the UI Builder were also looked at in the High Contrast, Graphite, Midnight and Classic themes: roles computed from the background, text and accent give readable canvases and timelines in them without separate tables. One fix came from this review: in High Contrast the background is almost black, so the "darker than the background" edge (`Role::Outline`: node frames, key outlines) disappeared; on such a background `Outline` is now lighter than the background, as in light themes.

### 4.3 `EditorApp` services (6d)

`EditorApp` kept the state of the whole editor in one class (a header of over 1000 lines), and the files in `editor/src` read and changed its fields directly. The state moves out of it service by service: a class in `editor/src/<Name>Service.h` owns the fields and is the only place that changes them, and the rest of the editor calls its methods. A service does not draw and does not know `EditorApp`; what it does not have itself (the open project, dialogs, package events) it gets through a small set of functions set in the `EditorApp` constructor (`setHost`). The package interface (`EditorContext`) did not change, so `kPackageAbiVersion` stayed.

| Service | What it took over from `EditorApp` | How it is used |
|---|---|---|
| `SelectionService` | `selected_`, `selection_`, `selectionAnchor_`, `selectedAsset_`, `inspectAsset_` (about 250 uses in 16 files) | `hasEntity()`, `isPrimary(e)`, `entity()`, `entities()`, `select(e)`, `selectAll(list)`, `click(e, ctrl, shift, order)`, `selectFile(path)`, `hasFile()`, `dropDead(world)`, `sync(world, play)` |
| `SceneService` | `EditScene` (the scene model), the autosave counter, the action waiting for an answer in the "Unsaved changes" dialog, the recovery candidate; the functions `newScene`, `openScene`, `reloadScene`, `saveScene`, `runOrAskToSave`, `autosave`, `writeRecoveryCopy`, `checkRecovery` | `scenes_.newScene()`, `open(file)`, `reload()`, `save()`, `runOrAskToSave(action)`, `continueAfterSave()`, `restoreRecovery()`; it asks for a dialog through `Host::ask(Prompt)`, reports events through `Host::opened` / `saved` |
| `PlayService` | the play session (`session_`, about 240 uses in 24 files), `playSettings_`, pause, step and time scale, the number of the viewed world and the server map instance; the functions `playWorld`, `playClient`, `playWorldName`, `playWorldCount`, `viewedInstance` | `play_.running()`, `session()`, `settings()`, `start(module, packages)`, `stop()`, `advance(dt)`, `paused()` / `togglePause()` / `stepOnce()` / `setTimeScale()`, `world(i)`, `client(i)`, `viewed()` / `view(i)` / `viewInstance(id)`, `viewedWorld()`, `viewedClient()` |
| `BuildService` | three "thread + atomic state" pairs (C# scripts, the game, native packages) as `BuildJob`; the script build's messages and error count, what is waiting for the build (tool calls, play mode, the game build), the Build Settings window options, the list of running games with the clients' automation files | `build_.startScripts(project)`, `build_.scripts.job.running()`, `build_.game.job.start(work)`, `job.takeResult()` once per frame, `build_.scripts.messages()`, `scripts.notify(ok)` / `game.notify(ok)`, `addRunning(game)`, `stopRunning()`, `reapExited(...)`, `clientEndpoints()` |
| `AgentService` | the agent mode state: background frame rates and the unfocused limit, the frame limiter's wait with waking by a tool call, the list of things that were not opened (dialogs, the browser), `UiRecorder`, the `editor_screenshot` / `editor_wait` / `editor_ui_action` queues, the virtual mouse | `agent_.configure(...)`, `framesWanted()`, `frameStarted()` / `waitForWork(ms)` / `wake()`, `blocked(what)` / `takeBlocked()`, `resolveShotWindows()`, `finishShots(window, background, encodePng)`, `actionRunning()`, the fields `muted`, `activeFps`, `idleFps`, `recorder`, `shots`, `waits`, `actions` |

Two decisions worth knowing:

- **The selection has one definition.** Conditions like `selected_ != kInvalidEntity && !inspectAsset_` were repeated in dozens of places with small differences; now they are `hasEntity()` / `isPrimary(e)` / `entity()`. The service does not know the scene: its owner tells it about dead entities (`dropDead` after undo, a script rebuild and the end of play mode; `sync` once per frame).
- **`edit_` stayed as a reference to the scene model** (`EditScene& edit_ = scenes_.scene()`). `EditScene` was already a separate class with its own interface (the world, entities, undo steps), used about 350 times in 17 files; the service took over what was smeared across `EditorApp`: file operations and the recovery copy.

- **`PlayService` holds the session, not the whole play mode.** `EditorApp::startPlay` / `stopPlay` still assemble what around the session belongs to other parts of the editor: saving the prefab and an undo step before the start, the server and client settings from the project, the game view's shader warm-up with saving pipelines and prefabs created from code, the game view's input, network charts, package events. Game code that throws an exception stops play mode through a `Guard` given to the service (`EditorApp::guard`). The "play mode is running" condition is `play_.running()` everywhere.

- **`BuildJob` replaced the hand-written `0 idle, 1 running, 2 ok, 3 failed`.** Each of the three builds had its own `std::thread`, its own `std::atomic<int>` and its own copy of the sequence "join the old thread, set 1, run, at the end set 2 or 3, in `update()` check 2 / 3, reset, join". Now it is `job.start(work)` (the work returns whether it succeeded) and `job.takeResult()`; `wait()` when the editor closes, `discard()` when the project closes. What goes into the game and package builds and what follows them (loading new scripts, starting the game) stayed in `EditorApp`: those functions read half of the editor.

- **`AgentService` has the state and what does not need the rest of the editor.** The agent tools (`AgentTools.cpp`, `AgentInput.cpp`) and the frame plan (`AgentMode.cpp`) read the whole editor (the scene, play mode, builds, windows), so they stayed `EditorApp` methods; the service took over their state, thread synchronization (the mutex and the condition variable were fields of a structure in `EditorApp`) and the frame readback for `editor_screenshot`.

**Panels as classes.** A panel is a class derived from `Panel` (`editor/src/PanelContext.h`) with its own state and one `draw()` method that draws the whole window. Instead of `EditorApp` it gets a `PanelContext`: references to the services and what the panel asks the editor for that no service has (three things today: the open project, opening a file in the code editor, the "window open" flag). Three panels that have their own state and little in common with the rest were moved:

| Panel | What it took from `EditorApp` | What it needs from `PanelContext` |
|---|---|---|
| `ConsolePanel` | the level filter, auto-scroll | the open project, `openScript` (double-clicking a compile error) |
| `NetworkPanel` | the kB/s history (120 samples), counters, the instance they come from; `sampleStats` is now `sample(dt)`, resetting at the start of play mode is `reset()` | `PlayService` |
| `PrefsPanel` (formerly `PrefsWindow.cpp`) | nine `prefs…_` fields, its own `SnapshotUndo` (it was created in `EditorUndo.cpp`), restoring values on undo | the open project, the window flag |

Four more followed:

| Panel | What it took from `EditorApp` | What it needs from `PanelContext` |
|---|---|---|
| `EventsPanel` | twelve `events…_` fields; `updateEventTracing` is now `update()`, forgetting the records at the end of play mode is `reset()` | `PlayService`, `componentFields` (the Inspector's fields for an event's values), the window flag |
| `InputActionsPanel` | the selected map, action and binding, "Listen" (`EditorApp::onSdlEvent` hands it the control that was pressed) | `projectSettings`, `saveProjectSettings`, `PlayService`; undo is the shared `projectSettings` stack |
| `InstancesPanel` | the connection to a dedicated server; `runServerCommand` is now `runCommand`, which the server tools of the MCP server call | `PlayService`, the window flag |
| `HistoryPanel` | nothing (it reads the undo service) | the window flag |

Checked in the running editor, the first three: Console (the level filter 14 → 2 rows, double-clicking the `QaBroken.cs(3,13)` error opens the file in the code editor, Clear), Network (empty outside play mode, in play mode charts and the client table), Prefs (adding a value saves the file, Ctrl+Z / Ctrl+Y, a second file has its own history, the cross closes the window). The next four: Input Actions (a slider saves `Input.json`, Ctrl+Z restores it), History (follows the window focused before it: the step appears and turns grey after the undo), Events (the event types and the log of a client in play mode) and Instances (empty outside play mode; in play mode the players of a map, "+ instance" starts a second one). The undo self-test passes for all 43 windows.

Then the settings windows and the Package Manager. `PanelContext` now carries the `EditorContext` the packages' editor libraries already get (windows, the project and its settings, assets, the renderer, tools), so the window flag and the project settings functions of the earlier panels went away; next to it the user's `EditorSettings`, the `EditorOptions` and a sixth service, `MapService`. What several panels ask for stays a function of `PanelContext`; what only one needs is that panel's own `Host` (`setHost`, as the services have), and `PanelHosts.cpp` fills them all in. Each panel owns its undo stack; `EditorApp::setupUndo` registers the two shared ones (`projectSettings`, `preferences`).

| Class | What it took from `EditorApp` |
|---|---|
| `MapService` (`ProjectMaps.cpp`) | the project's map registry, the startup scene, play mode's maps, saving maps, opening / filling the cells of streaming maps, HLODs. `revision()` and `cellsRevision()` tell the page when to read again, so nobody resets the page's fields from outside |
| `MapsPanel` (`ProjectMaps.cpp`) | the maps being edited and the cell map; one page for Window > Server > Maps and Project Settings > Maps |
| `ProjectSettingsPanel` (`ProjectSettingsWindow.cpp`, `RendererFeaturesUi.cpp`, `ShaderWarmupUi.cpp`) | the selected page, the unsaved flag, the `projectSettings` undo stack, "Warm up now" |
| `PreferencesPanel` (`PreferencesPanel.cpp`, `ThemeEditor.cpp`) | themes, fonts, the monitor's scale, the `preferences` undo stack |
| `AiAssistantsPanel` (`McpWindow.cpp`) | the MCP server, its options and discovery files |
| `PackageManagerPanel` (`PackageManager.cpp`) | the registry's index and downloads with their threads, revoked keys, installing and samples. Loading packages into the editor stayed in `EditorPackages.cpp` |
| `BuildSettingsPanel` (`BuildAndRun.cpp`), `PlaySettingsPanel` | their undo stacks; the streaming overlay flag and the client that gets the input went to `PlayService` |
| `ProjectLayoutPanel` | the found issues and the check on a worker |

The last five are the windows the others work through. What they shared went into two more services first; `EditorApp.h` went from 1120 lines, before the settings windows, to under 800.

| Class | What it took from `EditorApp` |
|---|---|
| `SceneEditing` (service) | what is done with the selected entities (click, delete, duplicate, folders, Static, attaching, Convert to Foliage), the folder new entities go into, and two requests from one window to another: the Scene view's camera goes to the selection, the Inspector's name field gets the keyboard |
| `PrefabService` (`PrefabEditing.cpp`) | the library of resolved prefabs, instances that follow a changed prefab in the open scene and in files, reverting, applying and unpacking overrides |
| `HierarchyPanel` | the search, the grouping, the folder being renamed |
| `InspectorPanel` (`Inspector.cpp`, `InspectorPrefab.cpp`) | the fields of components (also for the Events window, through `PanelContext::componentFields`), the component clipboard, the selected prefab file with its small world, the bar of a prefab instance |
| `ContentBrowserPanel` (the Project window) | the open folder, search, view options, inline renaming |
| `AssetPicker` | the asset field with its picker, shared by the Inspector and C# windows; not a window |
| `SceneViewPanel` (`SceneView.cpp`, formerly `EditorViewport.cpp`) | the camera, the gizmo and snapping, picking and box selection, icons, what is drawn this frame (`collect`, `render`) |
| `GameViewPanel` | the client shown, the aspect ratio, the target and its texture, the game's input (`updateInput` before the step, `applyRequests` after it) |

`EditorApp::renderScene` is now the order of a frame: the project's quality, `collect`, package previews and thumbnails, the two views. The Project window's shared undo stack is `bindShared("files")`, next to `scene`, `projectSettings` and `preferences`.

**What stays in `EditorApp`.** Project file operations (move, rename, delete, import, with their undo steps) and the modal dialogs: the panels ask for them through their `Host`. Play mode's shader warm-up and assembling a game build, as said above for `PlayService` and `BuildJob`.

Checking each service: a full `build.bat test` before the commit (16 C++ suites, 41 C# tests, undo in windows, agent mode, documentation samples) and scenarios in the running editor through agent mode. Selection: a click in the Hierarchy, Ctrl+A, Ctrl+D, Delete, Ctrl+Z, a file in the Project window and back to an entity. Scene: Ctrl+N with unsaved changes (Cancel, Don't save), Ctrl+S without a file ("Save scene as"), opening, saving, undo after saving. Play: a start with two clients, time passing, pause (time stands still), a step (exactly 1/60 s), the time scale, switching the Hierarchy to the server world and back to the client, F6, stop (the scene comes back unchanged). Builds: a successful script build, one with a compile error (the message goes back to the tool, `lastBuildFailed`) and one after the fix; `play_start` with stale scripts (play mode starts after the build); `game_build` with a launch in the background (a server and two clients), `build_client_status`, `game_log`, an error for a nonexistent client, `game_stop`. Agent: the agent mode test from `build.bat test` (the background frame limit, screenshots, the UI tree, UI actions, blocking system windows) and the same tools used for all the scenarios above.

### 4.4 The Action window on the shared timeline (6b) and `AssetDocument` (6c)

`packages/me.actions/editor/ActionWindow.cpp` had its own timeline: a "Zoom" slider, a hand-drawn ruler, moving ranges by the mouse movement from frame to frame and scrolling with the child window's scroll bar. Now the timeline is `TimelineView` (`me/editor/Timeline.h`), the same one as in the Audio Designer.

Shortcuts and scenarios written down **before** the change (the old window, a walk-through in agent mode) and the result **after** it:

| Scenario | Before | After |
|---|---|---|
| A click on the ruler | the playhead to that place | unchanged (with snapping to a 0.05 s grid; Shift: exact) |
| Dragging along the ruler | **moved the whole window** (the ruler was empty window space, not a widget), the playhead stood still | moves the playhead |
| Dragging the middle of a range | moves the range by the mouse movement | moves it; with "Snap" it snaps to the grid, to the ends of other ranges, events and the playhead; Shift: freely |
| Dragging the end of a range | changes the start / end | unchanged (with snapping as above) |
| A right click on a range | removes the range | unchanged |
| A double click on an empty row | a new 0.1 s range in that place | unchanged (the start on the grid) |
| A double click on the event row | a new event, selected; the name and "Server" fields | unchanged |
| Dragging an event, "Remove event" | moves / removes | unchanged; **Delete** removes the selected event |
| "+ track", "x" next to a track | adds / removes a track | unchanged |
| Ctrl+Z / Ctrl+Y, Ctrl+S, "Save" | undoing the window's steps, saving | unchanged (through `AssetDocument`, below) |
| Play / Pause in the menu | plays from the playhead | unchanged; **space** does the same, **Home** goes back to the start |
| Zoom | a "Zoom" slider 0.25x–8x | **Ctrl + wheel** at the cursor, **F** and the "Fit" button show the whole action |
| Scrolling in time | the child window's scroll bar | the middle mouse button, Shift + wheel, the timeline bar under the rows |

Visible changes: the "Zoom" slider is gone (replaced by "Snap" and "Fit"), rows and markers take theme colours (in the light theme the tracks were black with a yellow playhead on a white background), past the end of the action the background is dimmed. Screenshots: [dark before](architecture-audit/stage6b-action-before-dark.png), [dark after](architecture-audit/stage6b-action-after-dark.png), [light before](architecture-audit/stage6b-action-before-light.png), [light after](architecture-audit/stage6b-action-after-light.png).

**`AssetDocument`.** The window had its own undo stack (`SnapshotUndo`), its own saved version marker and its own Ctrl+S, and when another file was opened it **silently saved** the current one. Now the document is an `AssetDocument` as in the Animator and the Audio Designer: an asterisk in the window title, Ctrl+S and undo through the shared service, and before losing changes a Save / Don't save / Cancel question. A file saved by a tool (`action_edit`) is reloaded only when the window has no unsaved changes (previously the window overwrote the tool's save with its own state). A fix along the way: the source file is closed before the importer starts reading it.

### 4.5 The Animation window timeline (6b)

`AnimationWindow` kept its own timeline (`pxPerSecond_`, `scroll_`), handled zooming and scrolling next to the rows and drew the ruler by hand. The timeline is now `TimelineView`; the window's `timeToX` / `xToTime` call `axis_.x()` / `axis_.time()`, so keys, events, markers, rectangle selection and the curve view compute positions from the same timeline as before. `TimelineView` got `frameRate`: the ruler and the grid then count frames (the window's "The ruler in frames" toggle). Time 0 lies 12 px to the right of the names, so that keys at the start of the clip are whole (the old timeline started at -0.1 s for the same reason).

| Scenario | Before | After |
|---|---|---|
| Clicking and dragging along the ruler | the playhead, with snapping to frames | unchanged |
| Home, End, `,` / `.`, space | start, end, a frame back / forward, playback | unchanged |
| Ctrl + wheel over the keys | zoom x1.15 per notch, at the cursor | x1.2 per notch (like every timeline), at the cursor |
| The wheel alone over the ruler | zoomed | **nothing** (only Ctrl + wheel zooms) |
| Shift + wheel | nothing | **scrolls in time** |
| The middle button | scrolls | unchanged |
| F | fitted only the values in the curve view | fits time too: the whole clip in the window; likewise after opening a clip (previously a fixed 160 px/s) |
| Dragging an event and a marker | moves, to frames | unchanged |
| Dragging a key, rectangle selection and dragging a group, Alt + drag (scaling), K, Delete, Ctrl+Z | work | unchanged |
| The ruler in frames, the curve view (Tab) | work | unchanged (the ruler drawn by `TimelineView`) |

A bug from before this round came out along the way: **the Animation window's toolbar was invisible** apart from the clip list. The list is a plain `ImGui::BeginCombo`, so the first `ui::toolbarButton` after it started a new line, and the bar is one line high: New Clip, Save Copy, Tools, the playback buttons, the time field, Record, Key, Dopesheet / Curves and the snapping and frame toggles were cut off. The fix is one `ui::toolbarNextItem()` before the list. It is visible in the screenshots: [dark before](architecture-audit/stage6b-animation-before-dark.png), [dark after](architecture-audit/stage6b-animation-after-dark.png), [light before](architecture-audit/stage6b-animation-before-light.png), [light after](architecture-audit/stage6b-animation-after-light.png), [the ruler in frames](architecture-audit/stage6b-animation-after-frames.png).

The screenshots in this section were taken before the merge with the theme colours (4.2): rows, keys and curves are still dark in the light theme in them; today they take theme colours like the ruler, the loop bar and the playhead.

### 4.6 `AssetDocument` in Shader Graph, Terrain Graph, VFX Graph and the UI Builder (6c)

The three graph editors had three copies of the same code: `SnapshotUndo`, a `revision_` counter with `savedRevision_` as the "unsaved" marker, their own Ctrl+S and their own "Save the changes to …?" window on closing. The UI Builder had a fourth variant: a `dirty_` flag and a silent save when opening another file. All four now use `AssetDocument`, like the Action window (4.4), the Animator and the Audio Designer:

| What | Before | After |
|---|---|---|
| The unsaved changes marker | `revision_ != savedRevision_` (graphs), `dirty_` (UI Builder); undoing back to the saved state left the asterisk | `document_.dirty()`: the asterisk also disappears after undoing back to the saved state |
| Ctrl+S | the canvas (`NodeCanvas::requestSave`), the VFX canvas's own code, the UI Builder's own code: only when the canvas had focus | `AssetDocument::handleShortcuts`: in the whole editor window, when no text is being typed |
| Closing a graph window with unsaved changes | its own modal window in every editor | `document_.guard` / `drawGuard`: the same Save / Don't save / Cancel question as in the other asset editors |
| Opening another file in the UI Builder with unsaved changes | the current file was saved without asking | a Save / Don't save / Cancel question |
| Saving | `save()` with a copy: commit the undo step, save, remember the version | `save()` calls `document_.save()`, and `write()` contains what the editor does after saving (importing the shader or effect, refreshing the terrain, reloading the UI views) |

The `revision_` counter in the graph editors stayed: it says which graph version the preview was compiled from, and no longer has anything to do with saving. `NodeCanvasHost::requestSave` in Shader Graph and Terrain Graph is empty (the shortcut belongs to the document), and it was not removed from the canvas interface so as not to change a header that packages use.

A walk-through in the running editor (agent mode), in each of the four windows: an edit (a checkbox in the graph settings, the noise type in a node, "Arrange" and "Note" in VFX, "Clip children" / "Visible" of a UI element) enables Undo, Ctrl+Z and Ctrl+Y restore and redo the value, Ctrl+S changes the file on disk, closing right after saving does not ask, closing (in the UI Builder: opening another file) with an unsaved change shows Save / Don't save / Cancel, Cancel keeps the window, Don't save closes it (opens the second file) and does not touch the file on disk.

### 4.7 After merging the branches (colours, particles, editor)

Three pieces of work from this round were created in parallel on separate branches from `d8373d5` and were joined on `audyt-dokonczenie`: the theme colours (4.2) directly on it, particles (3.2) through the merge `4b5bf3f`, services and timelines (4.3–4.5) through `81149bd`, `AssetDocument` in the graph editors (4.6) through `f8811fd` (conflicts resolved there in `ActionWindow.cpp`, `AnimationWindow.cpp`, `EditorPanels.cpp`, `EditorViewport.cpp`, `Menus.cpp`, `ProjectSettingsWindow.cpp` and in the style lock) and the merge of both. During the merge `kPackageAbiVersion` rose to 14, because `TimelineView` got a `frameRate` field, and the packages' editor libraries see it.

After the merge the full `build.bat test` passed, and the Action and Animation windows, where the colours and the new timeline met, were looked at in an editor built from the merged code (fitting the view, setting the playhead, ranges, events, markers): [Action, dark](architecture-audit/stage6-merge-action-dark.png), [Action, light](architecture-audit/stage6-merge-action-light.png), [Animation, dark](architecture-audit/stage6-merge-animation-dark.png), [Animation, light](architecture-audit/stage6-merge-animation-light.png). The dark theme in these screenshots is the user's own theme set in the editor, not the built-in "Dark".

The rest of stage 6 is in section 6.

## 5. Stage 7: ECS

Description and measurements: [ecs.md](ecs.md). In short: the component pool index and the entity table are now a paged sparse array (without hashing), `registry.id<T>()` reads an array instead of a map by `typeid`, lookup by name does not allocate, C++ got `ComponentHandle<T>` and `World::view<A, B>()`.

### 5.1 Handles instead of `idOf` every frame (completion)

Code that asked the registry for a component by name every frame or every tick now resolves handles once per registry.

- `ComponentRegistry::stamp()`: a number given at `finalize()`, different for every registry in the process. After `finalize()` the ids do not change, so the pair (registry address, number) is enough to know whether remembered handles are current (a new project or rebuilt scripts make a registry with a different number).
- `resolvedComponents<Set>(registry)`: a set of handles (a `struct` with `ComponentHandle<T>`, created from the registry) resolved once per registry; a thread remembers the sets of the last four registries. For free functions and code without an object in which handles could be kept; systems keep the ids as fields from the constructor (this was already the case in `AnimationSystem`, `AudioSystem`, `NavigationSystem`, `MapInstance`, `ClientHost`).

| File | What ran every frame / tick |
|---|---|
| `me.render.universal/src/WorldView.cpp` | 20 calls: objects to draw, lights, local fog, volumes, the camera |
| `me.physics/src/JoltPhysicsWorld.cpp` | 8: synchronizing the physics world before and after the step |
| `me.ui/src/UiSystem.cpp`, `UiRender.cpp` | 5: the world's UI documents |
| `me.water` (`sampleWater`, `BuoyancySystem`, the renderer extension) | 6; `sampleWater` is called for every floating body every tick |
| `me.terrain` (`terrainsIn`, the renderer extension) | 4; `terrainsIn` is behind every game query about terrain |
| `me.vfx/render/VfxExtension.cpp` | 2 |
| `me.audio` (`AudioEmitterClock`), `me.animation` (`AttachmentIndex`), `me.navigation` (links, modifiers) | 5 |

72 `idOf` calls remain in runtime code (out of 114): in system constructors, at component registration and in code run on demand (exports for C#, scene loading), i.e. not every frame.

`World::view` replaced the manual joining of pools in `BuoyancySystem` (three components; the entities' forces do not depend on each other). Elsewhere the loops stayed: the order in which `collectDrawItems` and `collectLighting` hand out objects and lights is the order of drawing and shadow assignment, and `view` walks the smallest pool, so it could change it (image tests).

Measurements (Release, the same machine):

| What | Before | After |
|---|---|---|
| `ecs_bench`: `get(id, entity)` random / `get<T>` / `alive` / `view` over two components | 5.92 / 8.04 / 1.54 / 2.73 ns | 5.81 / 8.23 / 1.62 / 2.82 ns (unchanged: this code was not touched) |
| `ecs_bench`: a component by name (`idOf`) | 11.7 ns per component | 0.21 ns per component from a set of three handles (`resolvedComponents`) |
| `realtime_bench`: the base server tick, 500 entities, 20 Hz / 60 Hz | 0.892 / 0.858 ms | 0.866 / 0.897 ms |
| `realtime_bench`: 2000 / 10,000 projectiles in flight, projectile ms per tick | 0.230 / 1.136 | 0.228 / 1.159 (three runs: 0.225–0.245 / 1.127–1.159) |

Conclusion: at the scale of a whole tick the gain is below the measurement noise (a dozen or so lookups of 12 ns per tick); the change removes lookup by name from hot paths and the single place where it grew with the number of entities (`sampleWater` for every floating body).

## 6. What was not done

This list exists so that nobody assumes the audit plan is complete. The state after the second round (the `audyt-dokonczenie` branch): stages 4 and 7 are closed apart from the points below, stage 5 has the class split and particles in `me.vfx` (3.2), from stage 6 the buttons and theme colours are done (4.1, 4.2). The third round (the `audyt-etap6-edytor` branch) added from stage 6 the `EditorApp` services (4.3), the Action window on the shared timeline and `AssetDocument` (4.4), the Animation window timeline (4.5) and `AssetDocument` in the graph editors and the UI Builder (4.6).

**Stage 4**

- **A pack format in the build was not created** (memory budgets and the map preload exist: 2.2). The task's condition was "without changing asset file formats", and the formats really do not need to change, but all readers (`readMesh`, `readTexture`, `readClips`, `readAudioEvent`, the miniaudio decoders, Jolt shapes…) take a path and open the file themselves. A pack requires them to read from a byte stream, i.e. a change in every reader and in the build tools, and without measuring the load time of a built game on the target disk there is no way to judge the gain. A design to be done separately:
  1. `AssetSource` in the core: `open(file) → bytes` (a memory range or a stream). By default a file; in a build an index `Content/assets.pak` (a table: id + extension → offset, size, optionally LZ4 per entry), entries laid out in the map's load order.
  2. `AssetManager::read` gives the loader a source instead of a path; a loader with a path stays as an adapter (an asset outside the pack).
  3. `GameBuild` writes a pack per map (the set from `mapAssetReferences`, the same one `GameWarmup` preloads) and a shared pack.
  4. Readers move to streams one by one, starting from the largest (meshes, textures, clips). The sound banks from [audio-engine.md](audio-engine.md) are the same mechanism.
- Animation sampling and posing run in parallel only on the client (the server does not pose); the local light atlas tiles in shadow culling stayed serial (2.1).
- `ClientFrame` (2.3) does not cover window events, input or the session: they stayed with the loop owners, because the client uses SDL and `GameSession`, and the editor ImGui and `PlaySession`. The editor's scene view builds its object list itself (highlights, `ServerOnly` markers, hidden entities).

**Stage 5**

- The `SceneRenderer` layers (3.1) are classes joined by inheritance, not independent objects: they cannot be created or tested separately. The next step is replacing inheritance with fields (`gpu_`, `pipelines_`, `materials_`, `visibility_`), which requires changing several hundred references, also in `me.terrain` and `me.water`.
- **The particle shaders moved to `me.vfx` (done).** The kernels are `packages/me.vfx/shaders/vfx.slang`, compiled by `me_add_package_rendering(... SHADERS ...)` into the same shader folder as before, so the extension, game builds (`Shaders.mepak`) and the deploy layout find `vfx.cs*.spv` unchanged. The contract between the kernels and compiled effects (particle buffers, counters, `VfxPush`) is the VFX shader library, and it moved whole with them: `packages/me.vfx/shaders/lib/me_vfx.slang`, `me_vfx_sim.slang`, `me_vfx_output.slang`, next to the C++ that must match it (`Vfx.cpp`). It can, because the dependency only ran one way: the VFX library includes `me_core`, `me_lighting` and `me_fog`, while `me_lighting.slang` never included `me_vfx.slang`, it only read bindings 18 and 19. `me_add_shaders` now puts a package's `shaders/lib` on slangc's include path before the renderer's (and, without Ninja, among the dependencies); the VFX Graph compiler passes both folders (`vfxShaderLibraryDirs()`: `ME_VFX_SHADER_LIB_DIR`, or `packages/me.vfx/shaders/lib` of an installed engine, which `Sdk.cmake` already copies) and recompiles effects when either changes; `vfx_graph_tests` takes the VFX folder as a fourth argument. In the renderer, bindings 18 and 19 became generic **extension lights**: `meExtensionLights`, `meExtensionLightBins`, `meExtensionLight*()` in `me_lighting.slang`, `meFrame.extensionLights` / `FrameData::extensionLights` (same offset, so compiled materials and effects keep working), and the bin stride now comes from `ExtensionLights::binStride` through the frame instead of a constant 32 that had to match `Vfx::kBinStride`. Kept on purpose: `ShaderVertexSource::Particle*` (values stored in compiled `.shader` / `.vfxc` assets; the layout comes from the extension), `particlePipelineLayout()`, `SceneLighting::effects`, `AssetLoader::effect` and the "visual effects are unavailable" error (the renderer's effect API, generic data), and the VFX cases in `render_tests`, `frame_capture_tests` and `pipeline_cache_tests` (they test the whole frame with every extension, like terrain and water). Not verified here: slangc was not available, so neither the moved kernels nor the renamed lighting were compiled; run `build.bat test` (`vfx_graph_tests`, `render_tests --gpu --vfx`).
- **`TerrainRenderer` is still a friend of `SceneRenderer`**, and terrain and water of `PostProcess`; `me_add_package_rendering` adds the renderer's `src/` directory to their header paths. The public functions added for particles (3.2) are enough for `me.vfx`, which no longer includes any private renderer header; terrain and water need the same transition (their helpers from `PostProcess`: shader modules, frame parameter buffers).
- The `RendererExtension` interface now has two groups of hooks (scene geometry and effects) in one class; a second extension with its own effects will show whether the split is right (merging the transparent draws of several extensions is written, but only `me.vfx` uses it).

**Stage 6**

- **Colours come from the theme (4.2); five `IM_COL32` remain, all of them data.** What this change does not cover:
  - The palette of hues (`ui::Hue`), ports and syntax is a table in `Colors.cpp` with a variant for light themes (the theme's `light` flag) and is not in the theme's JSON file: a user's own theme changes the background, text, accent and everything computed from them, but will not change e.g. the keyword colour. Adding a `palette` section (hues, ports, syntax) to `Theme` with editing in Settings is separate work: the theme file format, the Appearance window, migrating saved themes.
  - In the Graphite, Midnight, High Contrast and Classic themes six main windows were looked at (4.2), not every one. In High Contrast the canvas grid and track lanes (`Grid`, `Lane`) are barely visible on the almost black background: the shared formulas give too little contrast there, and the high contrast theme should get its own multipliers.
  - The terrain brush ring, markers of moving navigation agents, projectile paths and interaction groups were not looked at with data (4.2).
  - The profiler zone colours computed from the name (`ProfilerWindow.cpp`, HSV with its own variant for the light theme) stayed as they were: they are not a hard-coded value, but they do not go through `Colors.h` either.
- **Buttons: 17 of 391 remain** (4.1): they need a decision about the look (an icon instead of a letter, a button with its own height), not a mechanical replacement.
- **The Animation window's curves are not on the shared `CurveEditor` (6b, partly).** The timeline of the Action and Animation windows is shared (4.4, 4.5). The Animation window's curve view has tangents (clamped / auto / free / broken), many curves at once, rectangle selection, moving and scaling groups of keys, normalization and its own value zoom; `ui::curveEditor` is a polyline of points in one field (audio automation, VFX curves). Swapping today would take features away, so the order is the reverse: first the shared widget gets tangents, many curves and selection (with a test on the audio editor, which already uses it), then the Animation window moves to it. The window's key shortcuts (K, Tab, `,` / `.`, End, Ctrl+C / V / D, Esc, Alt + drag) stayed unchanged; one behaviour disappeared from the timeline: the wheel alone over the ruler no longer zooms (Ctrl + wheel zooms, as everywhere).
- **The VFX canvas is on `NodeCanvas` (6c, done).** `NodeCanvas` got container nodes, added at the ends of its structs so Shader Graph and Terrain Graph did not change: a `CanvasNode` may have a form layout (`labelColumn`: labels in a column, widgets from it, input pins on the left edge), `rows` (blocks: each a `CanvasNode` with its own id, options, input pins on the container's edge and outputs on the right of its title), an add-row button (`addRowLabel`), and `CanvasPort::flow` ports on the top and bottom edges whose links run top to bottom (a flow input keeps all its links). `NodeCanvasHost` got default-implemented `addRowClicked`, `canDropRow` / `dropRow` (a row dragged by its title within its container or into another one; the index is `canvasRowDropIndex`, tested in `editor_tools_tests`), `drawBackground` / `backgroundClicked` / `extendBounds` (the host's own things on the canvas: VFX sticky notes) and `coveredRight` (frame around the preview). Rows are selected, given the node menu, copied and deleted on their own through the same calls as nodes. `VfxGraphEditor` is a `NodeCanvasHost` (`VfxGraphCanvas.cpp` went from 1261 to about 720 lines, the rest being widgets, notes, the node search on `NodeSearch` and the block menu), with its document, undo, clipboard (`copyGraphClipboard`) and file format unchanged; `kPackageAbiVersion` rose to 15. What changed for users: the VFX canvas now behaves like the other graph windows (its zoom range, the node search's categories start closed unless a link is pending, the canvas's own node menu with the VFX block items in it), and contexts are drawn by the shared code (border widths and shadows of the other nodes). Open: it was only compiled, not run; it needs the manual walk through every operation (adding, moving and reordering blocks, data and flow links, copy / paste of contexts and of blocks alone, notes, framing, previews, errors) in both themes. The Animator's state graph is on `NodeCanvas` too (`AnimatorWindow` is a `NodeCanvasHost`): the canvas gained, additively, nodes without ports linked node to node (`CanvasEdge`: arrows border to border, side by side when several, selected and deleted like nodes), an edge handle and a "link from" mode (`beginEdge`) for making them, and a play-mode ring and progress bar on a node; the Animator thereby got zoom, box select, multi-select move, F, Delete and copy / paste of states.
- **Some of `EditorApp` has no service (6d).** Eight services and every window are classes (4.3). Project file operations, the modal dialogs, play mode's shader warm-up and assembling the game build stayed in `EditorApp`.

**Stage 7**

- System fields hold raw `ComponentId`s resolved in the constructor, not typed `ComponentHandle<T>`s (no effect on the cost). `collectDrawItems` and `collectLighting` join pools by hand to keep the order of objects and lights (5.1).
- The order of `forEachEntity` stayed as before (a map), so the entity table has two indices: the map (order, record ownership) and the sparse array (lookup).

**General**

- **The CI workflow (`.github/workflows/ci.yml`) has still never run on GitHub** (it needs the branch to be pushed). Reviewed dry and fixed: `call build.bat test` (without `call`, a batch file that calls another batch file does not return to the rest of the step), a 240 min time limit (a cold run also compiles third-party libraries), the error pattern catches Ninja's `FAILED:` and `error C… / LNK…` errors, a test cut off halfway is detected by a `[ RUN  ]` without a later `[  OK  ]`, the Linux server built through `bash ./build.sh`. Linux builds only the server in it.
- **The second round's code was not compiled on Linux or with Emscripten.** On the machine where it was written the WSL distribution is broken (missing disk), and there is no Emscripten. The code sticks to the C++20 standard and to what the rest of the engine already uses, but the first CI run (`linux-server`) is the first check; the most likely places for GCC errors are the templates in `AssetManager.h`, `ComponentRegistry.h` (`resolvedComponents`) and the renderer layer headers (the latter do not go into the server).
- The web trial (`build.bat web`, `packages/me.graphics.webgpu/web/CMakeLists.txt`) had a source list from before the first audit round. The list was fixed (files from the renderer split, `JobSystem.cpp`, `AssetManager.cpp`, `WorldHost.cpp`, `RenderingAssets.cpp`, `VfxEffect.cpp` in its new place), and `JobSystem` in a build without threads runs jobs when they are submitted. It was not built or run.
- `render_tests --gpu` (outside `build.bat test`) has two failures that have been in the logs since at least 2026-11-16 and did not change in this round: ambient occlusion at a contact (`lum(ao, contact) < lum(plain, contact) - 0.01`) and SSGI in a closed room (`ssgi_test.inl:182`). To be investigated separately.
- The "documentation samples" step (`TutorialSnippets`) failed in one of the six full runs of this round on restoring the NuGet packages of a temporary project (`NETSDK1004`, the `me.interactions` samples) and passed when run again on the same files; in the other runs it was green. It looks like a race with `dotnet` processes left over from the script build in the editor, not a bug in the code.
- Server performance after moving `WorkerPool` to the shared pool was measured once (Release, the same machine, the tree of commit `a0757dc` next to the current one): `navigation_bench --scene open1k --agents 1000,2000,5000 --threads 1,8 --ticks 600` gives e.g. 5000 agents / 8 threads 2.08 → 2.02 ms per tick, 1000 / 8 threads 0.50 → 0.41 ms; `realtime_bench` stays within ±8% in all sections (e.g. 500 + 500 entities in groups at 60 Hz: 2.61 → 2.39 ms; 10,000 projectiles: 1.17 → 1.19 ms), and network traffic (B/s per client) is identical. No regression is visible; the measurement was not repeated on another machine or under the load of many map instances.
