# Shader precompilation: a persistent pipeline cache and warm-up

Design note and work log. Package pages: `me.graphics` (RHI, the cache, compilation threads) and `me.render.universal` (warm-up, policies, C# API).

## 1. The problem (checked in the code)

- Engine, Shader Graph and VFX Graph shaders are compiled to SPIR-V / WGSL ahead of time (slangc at build time or in the editor). Slang does not run in the game and is not a source of hitches.
- Hitches come from the driver compiling SPIR-V into GPU machine code in `vkCreateGraphicsPipelines` / `vkCreateComputePipelines`:
  - pipelines are created lazily, while building a frame, on the renderer thread: `SceneRenderer::pipelineFor` (variants: color/depth format, depth test/write, cull, MSAA), `shadowPipelineFor`, `prepassPipelineFor`, `createShaderPipeline` (a shader's main pipeline on first use of a material), and modules with pipeline maps by format / key: `Sky` (`backgroundPipeline`, `compositePipeline`), `Fog::applyPipeline`, `Clouds::applyPipeline`, `PostProcess` (`graphicsPipeline(entry, format, depth, writeColor)`, `computePipeline(entry)`, also used by `Sky`, `ScreenEffects`, `ScreenSpaceGI`, terrain and water), `ScreenEffects::screenPipeline`, `ScreenSpaceGI::pipeline`, `Vfx` (kernels at startup, each effect's `init`/`update` when it is loaded), `TerrainRenderer::pipeline(kind, color, depth, samples, depthClamp)`, `Water::surfacePipeline` / `underwaterPipeline`, `TexturePreview` (profiler);
  - `VulkanContext` passed `VK_NULL_HANDLE` as the `VkPipelineCache`, so nothing survived between runs (the driver's own cache masked this).
- Open issue no. 2 in [editor-fixes-2026-11.md](editor-fixes-2026-11.md) (a 140 ms first frame) is about the same thing.

GPU machine code cannot be produced when the game is built (it depends on the player's GPU and driver), so "precompilation" means creating the needed pipelines on the player's machine before they are needed, on worker threads, plus a persistent record of the result.

## 2. What the investigation showed (differences from the plan)

1. **There already is a single creation point.** Every pipeline in the engine (all modules, terrain, water, VFX, previews) is created through the non-virtual `rhi::Device::createGraphicsPipeline` / `createComputePipeline` (`RhiDebug.cpp`), which maintain the debug registry. That is where the key, statistics, profiler zone, warnings and creation mode go, without changes to the modules. A new module is covered automatically. We do not add a separate `getOrCreate(key, desc)` with a second map: the modules' lazy maps stay (they give O(1) on the hot path), and their creation goes through that one point anyway.
2. **Modules destroy shader modules right after creating a pipeline** (`SceneRenderer::pipelineFor` etc.). So background compilation cannot get just the module handle: the backend holds on to the `VkShaderModule` and `VkPipelineLayout` while the compile job uses them (destruction is deferred until the job ends).
3. **A Vulkan pipeline handle used to be the native `VkPipeline`.** Now (like buffers and textures) it points to a record: status (ready / compiling / failed) + the native handle. That way a pipeline from background compilation has a handle at once (the module puts it in its map), and the native object arrives later. Hot-path cost: when translating `bindPipeline`, one atomic status read (O(1), no lock when the pipeline is ready); at draw/dispatch, a check of one flag (skipping draws of a pipeline whose compilation failed).
4. **There is no shared client thread pool.** `WorkerPool` belongs to `me.netcode` (server maps), `EditorTask` to the editor, and `me.graphics` cannot depend on either. Decision: `rhi::Device` has its own small pool of "pipeline threads" (by default the number of CPU threads − 2, 1..8, a project setting), started lazily on the first job and stopped with the device. The same threads write the cache file in the background. There are no other threads "on the side".
5. **WebGPU creates native pipelines only at the first draw** (`WebGpuDevice::variant`: a variant per combination of bind group layouts, which follow from the bound sets). `createGraphicsPipeline` only records the description. So warming up through module requests compiled nothing there; only the "warm-up render" (§6.3) did. Stage 6: they are warmed by the warm-up frames (with a predicted variant, §5) and the persistent Dawn cache; background compilation through Dawn turned out to be slower (§12 no. 1).
6. **A map has no asset list.** The client loads the map's scenes (`loadMapScenes`) and streaming cells (`CellStreamer`), and the renderer loads assets lazily at the first `materialFor`. We collect the map's materials from the map files (scenes + cells) by looking at asset ids and their type in the asset database (§6.2).
7. **The client loading screen** is an ImGui rectangle drawn while `ClientHost::mapReady()` is false (`runtime/client/main.cpp`). There is no "game start" event; we treat the moment the map is ready and warm-up has finished as the start of the game.
8. **There is no "development build" flag.** Warnings about pipelines created during gameplay: always in the editor; in the client when `debugHudInBuilds` is on or `--pipeline-warnings` is given.
9. **The player data folder** is today `%APPDATA%/<company>/<game>` (Windows) and `$XDG_CONFIG_HOME` / `~/.config` (Linux), computed in C# (`PrefsLocation.UserFolder`) and in the C++ client (`playerPrefsFile`). The pipeline cache is disposable data, so it goes into the cache folder: `%LOCALAPPDATA%/<company>/<game>/ShaderCache` (Windows), `$XDG_CACHE_HOME` / `~/.cache/<company>/<game>/ShaderCache` (Linux), `~/Library/Caches/<company>/<game>/ShaderCache` (macOS). `--user-data <dir>` and `prefsInGameFolder` move it to `<dir>/ShaderCache` / `Saved/ShaderCache`.

### 2.1. Decisions during the work

10. **Modules request pipelines by calling their own getters inside an `rhi::AsyncPipelines` scope.** There was no need to split module code into "describe" and "create": the getter puts the handle from background compilation into its map. `prewarm` exists in: `PostProcess`, `Sky`, `Fog`, `Clouds`, `ScreenEffects` (+ MSAA), the built-in materials and every loaded shader (MSAA, prepass, shadows), extensions (`RendererExtension::prewarm`: terrain, water). Kernels called in `init()` (`Fog`, `Clouds`, `ScreenSpaceGI`, `Vfx`, skinning, motion) compile side by side, because the whole of `SceneRenderer::init` is in an asynchronous scope.
11. **The `SkipUntilReady` policy lives in the renderer, not in command translation.** `SceneRenderer` skips the batch of a material whose pipeline is not ready (`rhi::pipelineReady`, only for materials with this policy), and VFX skips a whole effect until all its pipelines are ready. Translating the command list always waits for a compiling pipeline (the only correct semantics for passes that write intermediate targets), and skips draws only for a pipeline whose compilation failed.
12. **The key hashes fields, not structs.** `BlendState` has padding bytes; hashing raw memory gave different keys on every run (caught by the key stability test).
13. **The editor changes the cache folder on the fly** (`Device::setPipelineCacheDirectory`): the device is created before the project is opened; after opening, the cache so far is written to the old folder, and the project's file is loaded and merged (`vkMergePipelineCaches`).
14. **The C# API is in the `me.rendering` package** (it exists on the server too): the exports go through a bridge (`ShaderWarmupBridge`) filled in by the process with a renderer (`GameWarmup`). Without the bridge everything is a no-op. `WarmupScope` is a struct (`WarmupScope.Map("Crypt")` carries the map name), `Graphics.PipelineStats` returns `PipelineStatistics`.
15. **Map warm-up does not need a camera for the materials step**; the warm-up frame waits for the map's first state and a camera for at most 5 s, then it is skipped.
16. **WebGPU / Dawn is not built on Linux** (prebuilt Dawn binaries exist only for Windows). Checked on Windows (MSVC, RTX 3070): the WebGPU backend compiles without warnings, `pipeline_cache_tests --rhi=webgpu` passes.
17. **The bind group layout can be predicted for most draws.** On WebGPU the native variant depends on what is bound: non-filterable textures (depth, `R32F` without `float32-filterable`), non-filtering samplers, a read-only buffer that the same pipeline writes. When none of these applies, the layout follows from the WGSL reflection alone (`groupLayout(p, g, nullptr, 0)`, `predictedLayouts`). The first frame after loading often binds something different from the following ones (e.g. a dummy instead of a history buffer), so a warm-up frame builds the predicted variant in addition to the one it used.
18. **No background compilation on WebGPU: the measurement.** It was built and measured: a pipeline from an `rhi::AsyncPipelines` scope computed the predicted layouts, and a pipeline thread handed it to `wgpuDeviceCreate*PipelineAsync` (a device with `ImplicitDeviceSynchronization`) and waited for the result. Coverage was full, but Dawn (7daf3b0) compiles this way several times slower than synchronously, on D3D12 and on Vulkan, regardless of how it waits (`WaitAny`, spontaneous callbacks) and how many pipelines it gets at once (numbers: §12 no. 1). Removed; what proved useful stayed: the shared native description (`describe`, `nativeLayout`) and the predicted variant.
19. **Warm-up renders two frames.** The first after a camera cut, the second continues it: passes that need the previous frame (object motion vectors, TAA history) run only in the second (on WebGPU without it the crowd scene's `object motion` was created during gameplay).
20. **The persistent Dawn cache is key → data blobs, not one driver object.** Dawn asks for the size (an empty buffer), then for the data; it writes from any thread. The file has a header like Vulkan's (backend 1; "driver" = a hash of the driver description from `WGPUAdapterInfo`, because WebGPU gives no version number; the Dawn version is in the engine hash). Unlike `VkPipelineCache`, blobs can be dropped individually: over the limit, the ones unused in this run go first.
21. **Prefabs spawned from code are recorded by the server, not the client.** `scene::instantiatePrefab` (C#: `World.Instantiate`) tells an observer (`setPrefabSpawnObserver`) about every spawn; `MapInstance` registers its world under the map name (`mapOfWorld`). The client does not know which prefab a replicated entity came from. Recording the prefab (rather than the materials that appeared in Play) is robust to prefab changes: a new material of the prefab gets warmed up without another Play session.
22. **Renderer feature variants are declared by the feature, not by recorded keys.** `RendererFeature::prewarm` gets the same calls as `RenderContext` (formats instead of frame textures). A variant without an override material depends on materials that do not exist yet (the map loads later), so the renderer keeps a list of feature variants and adds them in `prewarmShader` to every material of the queue that gets warmed up.

## 3. Architecture

```
renderer modules (creation unchanged)           ShaderWarmup (me.render.universal)
   pipelineFor / Sky / Fog / Vfx / ...             steps: engine, map materials, recorded keys,
          │ createGraphicsPipeline(desc)            "always warm up", warm-up render
          ▼                                              │ rhi::AsyncPipelines (scope)
rhi::Device (me.graphics) ── key from contents, statistics, profiler zone, log,
          │                  phase (Loading / Gameplay / Editing), warnings
          ├─ Immediate: compile now (as before)
          └─ Background: a "compiling" record + a job on the pipeline threads
                         │
VulkanContext ── one VkPipelineCache from a file (header validation) ── atomic write
```

### 3.1. The pipeline key

`Device::pipelineKey(desc)`: a 64-bit hash (FNV-1a) of everything that determines the compiled code: shader code hashes (computed once in `createShader`), entry point names, the layout hash (sets: bindings, types, counts, stages; push constant ranges), the graphics state (vertices, topology, cull, depth, bias, MSAA, formats, blending, masks), the Full/Compat tier. Stable between runs; visible in logs, the profiler and the MCP tool. The identity of an immutable sampler in the layout is not part of the key (it does not change the code).

### 3.2. Creation modes

`GraphicsPipelineDesc::mode` / `ComputePipelineDesc::mode` (`rhi::PipelineMode`):

- `Default`: `Immediate`, and inside an `rhi::AsyncPipelines` scope `Background`;
- `Immediate`: compiled in the call (as before);
- `Background`: a record in the "compiling" state, a job on the pipeline threads. `rhi::pipelineReady(p)` (one atomic read) says when it is ready. A frame that binds it earlier waits at submission (translating `bindPipeline`): if the job has not started yet, it runs on the frame's thread; if it is running, the thread waits (zone "Pipeline compile (waiting)"). A failed background compilation: draws with that pipeline are skipped (like an empty handle today).

Destroying a compiling pipeline: the job destroys the result itself. Shader modules and layouts used by the job are destroyed after it ends, samplers once nothing compiles (a layout may have them as immutable samplers).

### 3.3. Phases, statistics, warnings

`Device::setPipelinePhase(Loading | Gameplay | Editing)`. A pipeline compiled on the frame thread (or one the frame waited for) in the `Gameplay` phase is a "pipeline during gameplay": the counter `PipelineStats::duringGameplay`, an entry in the log of the last 64 (`Device::recentPipelines(true)`) with the name, key, time, frame and code location (`std::source_location` of the call), and a warning:

```
pipeline 'Rock (variant)' (3f2a…) created during gameplay (23.4 ms) at SceneRenderer.cpp:753: add it to the shader warm-up
```

Per frame: the performance metrics "Pipelines created", "Pipeline compile time", "Pipelines compiling" (Rendering group), the profiler counter "Pipelines created", the "Pipeline compile" zone with the pipeline's name (also on the "Pipelines N" threads). Cache hits: `VkPipelineCreationFeedback` (Vulkan 1.3, the `APPLICATION_PIPELINE_CACHE_HIT` bit), otherwise "unknown".

## 4. The persistent cache (Vulkan)

- At startup `VulkanContext` creates one `VkPipelineCache` (loaded from a file) and passes it to every `vkCreate*Pipelines`. Internally synchronized (no `EXTERNALLY_SYNCHRONIZED`), so the pipeline threads and the frame thread use it concurrently.
- File: `ContextSettings::pipelineCache.directory / vulkan-<vendor>-<device>-<uuid>-<full|compat>.pcache`: separate per GPU and tier (a laptop with two cards has two files).
- Format (`me/rhi/PipelineCacheFile.h`): our own 80 B header (magic, format version, backend + tier, vendorID, deviceID, driverVersion, pipelineCacheUUID, engine hash, game content hash, the size and FNV hash of the data), then the `vkGetPipelineCacheData` data. On load we check our header and Vulkan's header in the data (`VkPipelineCacheHeaderVersionOne`). A missing file, a different GPU, driver, game/engine version, corruption or the driver refusing it → an empty cache without an error (`PipelineCacheInfo::firstLaunch`), and the next write replaces the file.
- Writing: atomic (a `.tmp` file + a swap), after warm-up (`Device::savePipelineCache`), in the background (a job on the pipeline threads) at most every 30 s when pipelines were added, and when the device shuts down.
- Size limit (`maxBytes`, a project setting): a `VkPipelineCache` cannot be trimmed, so when the data exceeds it, the file is deleted and the next run starts a new cache (containing only what it uses).
- `Device::clearPipelineCache()`: deletes the file and from then on uses an empty cache (what was compiled earlier in this session does not go back to disk): "Clear shader cache" in the game's settings and "Simulate first launch" in the editor.
- Game: the player's cache folder (§2 no. 9), never the installation folder. Editor: `Library/ShaderCache/`.
- Game content hash: the game version (`PlayerSettings::version`, if set, and the build date): a new game version is a "first launch" (old entries do not pile up forever).

## 5. WebGPU

- Natively (Dawn): a pipeline variant per combination of bind group layouts (§2 no. 5, 17). Variants made at draw time are counted as created on the frame thread (`Device::noteLatePipeline`, with cache hits from Dawn's blob counters), so statistics, warnings and the coverage test work the same.
- **Warm-up** through warm-up frames (§6.3): they compile variants of what they draw, and inside an `rhi::AsyncPipelines` scope also the predicted variant of each (§2.1 no. 17). The coverage test on WebGPU: a warm-up frame may create native variants of pipelines requested earlier (without a key, `noteLatePipeline`), never a pipeline nobody asked for before; 0 during gameplay.
- **No background compilation** (`Caps::backgroundPipelines` = false): measured and rejected (§2.1 no. 18, §12 no. 1).
- **The persistent Dawn cache** (`WebGpuPipelineCache.cpp`): `WGPUDawnCacheDeviceDescriptor` in the `WGPUDeviceDescriptor` chain; isolation key = engine version + `contentVersion` + vendor:device + API. The file `webgpu-<vendor>-<device>-<adapter>-compat.pcache` in the Vulkan cache folder: a header from `PipelineCacheFile.h` (backend 1) + a `u32` count, then `u32` key size, `u32` data size, key, data. Loaded before `wgpuAdapterRequestDevice` (Dawn may ask already while creating the device), written atomically after warm-up, in the background at most every 30 s when Dawn has written new blobs, and on shutdown. `clearPipelineCache` deletes the file and the blobs in memory (what Dawn keeps in memory this session does not go back to disk); `setPipelineCacheDirectory` writes the old folder and merges the new one's file. What Dawn keeps there: on D3D12 shaders translated from WGSL and compiled by FXC (the most expensive part), on Vulkan `VkPipelineCache` data.
- Browser: the pipeline cache belongs to the browser (its shader cache); the engine writes nothing (the cache and background compilation code is outside `__EMSCRIPTEN__`).

## 6. Warm-up (`ShaderWarmup`, me.render.universal)

Warm-up is a series of steps on the main thread within a per-frame time budget; the compilations themselves go to the pipeline threads (an `rhi::AsyncPipelines` scope). Progress = completed steps + compiled pipelines / all.

### 6.1. Engine pipelines

`SceneRenderer::prewarmEngine()` asks every module for the pipelines needed with the current quality settings (MSAA, effects, shadows, clouds, fog, water, SSGI, VFX): the modules call their lazy getters (`backgroundPipeline(kHdr, kDepth)`, `computePipeline("post.csTaa")`, ...) inside the asynchronous scope: the module's map gets the handle at once, and compilation goes into the background. Renderer extensions (`RendererExtension`: terrain, water) have `prewarm()`.

### 6.2. Map materials

`mapAssetReferences(map)` (client and editor): the map's scenes and streaming cells (including the prefabs they refer to) → ids of assets of type Material / ShaderGraph / VisualEffect. Plus the prefabs the game spawns from code on this map (`SpawnedPrefabs.txt`, §6.4): `prefabAssetReferences`. `SceneRenderer::prewarmMaterial(asset)`: loads the material (the main pipeline), the prepass for the current MSAA (when there is a prepass), the shadow pipeline (when shadows are on), the renderer feature variants (§6.7); a VFX effect: its shaders and kernels.

### 6.3. The warm-up render

At the end, two scene frames inside the asynchronous scope (`ShaderWarmup::kWarmupFrames`; client: the player's camera after the map loads): the first after a camera cut, the second continues it (passes with the previous frame: motion vectors, TAA history). They catch everything that cannot be determined statically (view-dependent variants, native WebGPU pipelines). The frame waits at submission for its pipelines, which is why we do it after steps 6.1/6.2, when little is left.

### 6.4. Recorded keys

In the editor's Play mode (and in the client with `--record-pipelines`) `SceneRenderer` appends "recipes" of material pipelines created during gameplay to `ProjectSettings/PipelineKeys.txt` (a line: the shader asset, the kind main/variant/prepass/shadow, formats, depth test/write, cull, MSAA). The game build copies the file into `Content/`. Warm-up replays them through `pipelineFor` / `prepassPipelineFor` / `shadowPipelineFor`. Stale ones (a deleted shader) are skipped without an error.

With the same switch (Record Keys), Play records prefabs spawned from code (`scene::setPrefabSpawnObserver` on the server threads, the map from `mapOfWorld`) into `ProjectSettings/SpawnedPrefabs.txt` (a line `<prefab> <map>`, can be appended by hand); the build copies the file into `Content/`, and `GameWarmup::mapRequest` adds those prefabs' assets to their map's warm-up. A client in a build with a remote server does not record prefabs (the server is not in its process): the source is Play sessions.

### 6.5. Modes (Project Settings > Rendering > Shader Warmup)

- `FirstLaunch`: with an empty / invalid cache, a "Preparing shaders" screen at startup (engine + recorded keys + "always warm up"), then the cache is written.
- `OnMapLoad`: under each map's loading screen: the map's materials + the warm-up render.
- `Background`: after startup, in the background (the game runs; a pipeline needed earlier is compiled at once).
- `Off`.

Default: `FirstLaunch` + `OnMapLoad`. Plus: the missing pipeline policy, key recording, the "Always warm up" list, the number of threads, the cache size limit, the built-in preparation screen (or the game's own screen through the C# API).

### 6.6. Changing quality settings

`SceneRenderer::setQuality` compares what changes pipelines (MSAA, effects); on a change it sets "warm up the new variants", and `ShaderWarmup` runs the engine step and the step for the materials loaded in the renderer (an event for the game: `ShaderWarmup.Started`).

### 6.7. Renderer features

`RendererFeature::prewarm(FeaturePrewarm&)` (C#: `RendererFeature.Prewarm(PrewarmContext)`), called from `prewarmEngine` after `create()`: the feature declares what `record()` draws with: `drawRenderers(settings[, formats])` and `fullScreen(material[, format])`. With an override material: its variant right away. Without one: the variant (queue, formats, depth test / write, cull) goes into `featureVariants_`, and every material of the queue gets it: those loaded now and those warmed up later (`prewarmShader`). The camera formats seen by features: `kHdrFormat` / `kDepthFormat`, 1 sample (MSAA is resolved before them). `fullScreen` also warms up the source copy (the built-in Copy). Full Screen Pass and Render Objects have `prewarm`; the coverage test has a "Full Screen, Render Objects" variant.

### 6.8. Progress

`ShaderWarmup::progress(id)` = (steps + compiled) / (steps + queued), but the maximum so far is shown: a step that adds pipelines grows the denominator, and the bar waits until the work catches up. `progress()` counts a "series" of requests from the moment the queue was empty (completed ones in full, the current one by its progress, those added meanwhile grow the denominator), also with a maximum. Test: two requests in the queue, both progress values non-decreasing in every frame.

## 7. A missing pipeline during gameplay

Policy (`MissingPipelinePolicy`): a project setting, C# (`Graphics.MissingPipelinePolicy`), per material (`.mat`: `"missingPipeline": "wait" | "skip"`):

- `Wait` (default): as before: compile at once, a correct image, a possible hitch (after warm-up it should not happen);
- `SkipUntilReady`: the material's pipeline compiles in the background, and its objects are not drawn until it is ready (a few frames).

Per-module defaults: materials: the project policy; VFX: `SkipUntilReady` (an effect is neither simulated nor drawn until all its pipelines are ready: there is no half-state of particles); the other engine modules (sky, fog, clouds, post-process, SSGI, shadows, terrain, water): `Wait`: skipping a pass that writes an intermediate target would leave garbage on screen, and after warm-up those pipelines exist.

## 8. C# API

`MultiEngine.Rendering.ShaderWarmup` (state, progress, `Begin`, `Prewarm`, `ClearCache`, `IsFirstLaunch`, events), `Graphics.MissingPipelinePolicy`, `Graphics.PipelineStats`. On a server without a GPU everything is safe (no-op, `IsRunning == false`, `Progress == 1`). Details in the documentation of the `me.render.universal` package.

## 9. Editor

- The cache in `Library/ShaderCache/`; the `Editing` phase outside Play, `Gameplay` in Play.
- Project Settings > Rendering > Shader Warmup: settings, the number of recorded keys, the cache size, "Clear cache", "Warm up now", "Simulate first launch".
- The MCP tool `shader_warmup_status`: state, statistics, the last pipelines created during gameplay.
- Profiler: "Pipeline compile" zones (with the name), "Pipelines N" threads, a counter and per-frame metrics.

## 10. Stages and progress

| stage | scope | state |
|---|---|---|
| 0 | investigation, this document, the starting measurement | done (measurement: §11) |
| 1 | persistent `VkPipelineCache`, file format, game and editor folders, file test | done (Dawn: stage 6) |
| 2 | keys, registry, statistics, warnings, profiler zone, background compilation | done |
| 3 | warm-up: modules, map materials, warm-up frame, modes, screen, quality change | done |
| 4 | missing pipeline policies (global, per material, VFX), recording keys in Play and `--record-pipelines`, `Content/PipelineKeys.txt` | done |
| 5 | C# API, Project Settings, the material inspector, Frame Debugger, MCP, coverage test, documentation | done |
| 6 | Windows / real GPUs: MSVC build, tests (Vulkan, Vulkan compat, WebGPU), §11 measurements; the persistent Dawn cache, prefabs from code, `RendererFeature::prewarm`, progress without going backwards, two warm-up frames; background compilation on WebGPU measured and rejected (§12 no. 1) | done |

Tests: `pipeline_cache_tests` (in `build.bat test` / `build.sh test`; on Windows it also passes with `--tier=compat` and `--rhi=webgpu`): the cache file (valid, corrupted, truncated, another GPU / driver / version / tier), atomic writes, recipes, the file of prefabs spawned from code, settings; with a GPU: the cache between runs (first launch, loading, a corrupted file, another driver, clearing), key stability, background compilation and destruction meanwhile, `ShaderWarmup` steps (progress, the warm-up frame, cancellation), **coverage**: the scenes simple, many, outdoor, interior, crowd × default quality, MSAA 4x, FXAA without post-processing, SMAA + GI + contact shadows, Full Screen Pass + Render Objects: after warm-up, 12 game frames without a single pipeline, and explicit warm-up alone (without warm-up frames) covers everything on Vulkan (a module without `prewarm` fails the test); on WebGPU the warm-up frames create native variants, but only of pipelines requested earlier, plus a control: without warm-up the same frames create pipelines.

## 11. Measurements

### 11.1. Environment

Windows 11 Pro 10.0.26200, NVIDIA GeForce RTX 3070, NVIDIA driver 616.92, Vulkan 1.3 (Full tier; Compat: `--tier=compat`), WebGPU: Dawn 7daf3b0 on D3D12. Release (MSVC). `pipeline_cache_tests`: a 320×180 window, vsync off, wall time per frame (including waiting for the GPU at presentation), pipeline threads: automatic (6).

A cold NVIDIA driver cache: `__GL_SHADER_DISK_CACHE=0` and an empty folder in `__GL_SHADER_DISK_CACHE_PATH` (works for Vulkan too: the first `outdoor` frame 1.5 s instead of 0.09 s). AMD: no such variable; clear `%LOCALAPPDATA%\AMD\VkCache`. The driver also keeps compiled shaders in process memory (with the disk cache off), so a cold measurement is one scene and one mode per process: `pipeline_cache_tests --measure-mode no-warmup|warmup --scenes <scene>`; the tables show two such processes per row (both results).

### 11.2. Cold and warm start, with and without warm-up (Vulkan)

"Renderer start" is `SceneRenderer::init` (~110 built-in pipelines and kernels, side by side on the pipeline threads); "warm-up" is `prewarmEngine` + two warm-up frames; "ms / pipeline" is the compile time of one pipeline on a pipeline thread; then 60 game frames.

Cold driver cache:

| scene | warm-up | renderer start (ms) | warm-up (ms) | pipelines | ms / pipeline | first frame (ms) | longest frame (ms) | pipelines during gameplay |
|---|---|---|---|---|---|---|---|---|
| simple | no | 470 / 470 | — | — | — | 305 / 302 | 305 / 302 | 15 |
| simple | yes | 470 / 459 | 985 / 875 | 35 | 56 / 49 | 3.9 / 3.0 | 4.4 / 4.3 | 0 |
| many | no | 494 / 437 | — | — | — | 383 / 411 | 383 / 411 | 17 |
| many | yes | 499 / 445 | 966 / 957 | 35 | 53 / 51 | 3.8 / 4.4 | 18.2 / 17.8 | 0 |
| outdoor | no | 490 / 471 | — | — | — | 1517 / 1557 | 1517 / 1557 | 27 |
| outdoor | yes | 436 / 471 | 919 / 920 | 35 | 50 / 51 | 4.2 / 4.2 | 4.3 / 4.3 | 0 |
| interior | no | 448 / 438 | — | — | — | 398 / 384 | 398 / 384 | 17 |
| interior | yes | 513 / 468 | 890 / 1131 | 35 | 49 / 58 | 4.8 / 3.5 | 4.8 / 4.4 | 0 |
| crowd | no | 473 / 477 | — | — | — | 385 / 451 | 385 / 451 | 17 |
| crowd | yes | 499 / 488 | 917 / 1018 | 35 | 52 / 55 | 2.4 / 1.8 | 13.4 / 6.2 | 0 |

Warm driver cache:

| scene | warm-up | renderer start (ms) | warm-up (ms) | ms / pipeline | first frame (ms) | longest frame (ms) | pipelines during gameplay |
|---|---|---|---|---|---|---|---|
| simple | no | 44 / 43 | — | — | 40 / 44 | 40 / 44 | 15 |
| simple | yes | 52 / 43 | 56 / 52 | 6.9 / 6.5 | 3.2 / 3.7 | 4.6 / 4.3 | 0 |
| many | no | 45 / 46 | — | — | 56 / 51 | 56 / 51 | 17 |
| many | yes | 38 / 42 | 115 / 73 | 11.5 / 6.7 | 5.0 / 4.0 | 17.3 / 14.3 | 0 |
| outdoor | no | 46 / 54 | — | — | 86 / 91 | 86 / 91 | 27 |
| outdoor | yes | 47 / 40 | 66 / 73 | 7.0 / 7.2 | 4.1 / 4.2 | 4.4 / 4.4 | 0 |
| interior | no | 43 / 41 | — | — | 47 / 47 | 47 / 47 | 17 |
| interior | yes | 41 / 43 | 55 / 60 | 6.6 / 7.0 | 3.6 / 3.2 | 4.5 / 4.4 | 0 |
| crowd | no | 42 / 41 | — | — | 45 / 47 | 45 / 47 | 17 |
| crowd | yes | 41 / 46 | 56 / 55 | 6.1 / 6.0 | 2.0 / 3.5 | 9.0 / 8.2 | 0 |

Without warm-up the first game frame compiles 15–27 pipelines on the frame thread: 0.3–1.6 s with a cold driver cache, 40–90 ms with a warm one; that is the hitch the player sees. Warm-up moves it under the loading screen (0.9–1.1 s cold, 50–115 ms warm, 35 pipelines side by side on 6 threads), and the first game frame costs as much as the following ones (2–5 ms; the longest frames of `many` and `crowd` are the scene's cost, not a single pipeline in them).

### 11.3. Second start: cold driver cache, warm own cache (Vulkan)

The persistent cache test (`pipeline_cache_tests --scenes <scene>`: two renderer runs with 3 scene frames, in one process, the cache file in a temporary folder); in the "cold driver" columns both runs have the driver cache off, so the second one benefits only from our file.

| scene | cold driver: 1st start (ms) | 2nd start with our cache (ms) | warm driver: 1st start | 2nd start | pipelines | hits in the 2nd start |
|---|---|---|---|---|---|---|
| simple | 615 | 86 | 96 | 84 | 52 | 52 / 52 |
| many | 712 | 120 | 156 | 134 | 54 | 54 / 54 |
| outdoor | 2160 | 271 | 285 | 232 | 64 | 64 / 64 |
| interior | 722 | 87 | 109 | 84 | 54 | 54 / 54 |
| crowd | 675 | 86 | 128 | 89 | 54 | 54 / 54 |

The `vulkan-….pcache` file is 1.1–1.5 MB. A second start with our own cache and a cold driver cache is as fast as a start with a warm driver cache: a player after a driver update or after its cache was cleared (or on a driver without a disk cache) does not compile a second time. `VkPipelineCreationFeedback` reports a hit for every pipeline.

### 11.4. WebGPU (Dawn, D3D12)

| scene | warm-up | renderer start (ms) | warm-up (ms) | pipelines in warm-up | first frame (ms) | pipelines during gameplay |
|---|---|---|---|---|---|---|
| simple | no | 882 | — | — | 4357 | 35 |
| simple | yes | 884 | 4407 | 55 | 13.7 | 0 |
| outdoor | no | 867 | — | — | 11030 | 53 |
| outdoor | yes | 888 | 10824 | 68 | 3.9 | 0 |

Native pipelines are created at draw time, so on WebGPU the warm-up frames compile them (synchronously, under the loading screen; with the predicted variant, §5); the cost is translating WGSL → HLSL and compiling with FXC. The persistent Dawn cache (the persistent cache test): `simple` 5.1–5.7 s → 0.10–0.13 s (114 blobs, 1.3 MB), `outdoor` 12.1–14.6 s → 0.33–0.40 s (152–199 blobs, 2.3–2.9 MB).

### 11.5. MSAA variants (evaluating `VK_EXT_graphics_pipeline_library`)

The last `--measure` columns: after warm-up, switching to MSAA 4x (`prewarmEngine` + all loaded materials): 9 new pipelines (MSAA variants of materials, prepass, shadows, MSAA resolve). Cold driver cache: 8–12 ms in total, **2.4–3.6 ms per pipeline**, against **49–58 ms** for a pipeline compiled from scratch (§11.2). Warm: 2–3 ms in total, 0.6–0.8 ms per pipeline. The NVIDIA driver itself keeps compiled shader modules and for a state variant compiles only the rest: what a pipeline library would provide (§12 no. 2).

### 11.6. Frame time: A/B

`render_bench --scene all --runs 3 --frames 300 --vfx <MultiShowcase>/Library/Imported --no-images` (1920×1080, 120 warm-up frames + 300 measured, 3 runs), versions alternating A, B in three rounds; the table shows the median over rounds of the p10 values (as in [profiler-benchmark.md](profiler-benchmark.md)). A: `main` (820ece1, `build/prof-baseline`), B: this branch (without warm-up and without a disk cache, the way `render_bench` creates the device). CPU = frame recording + command list translation.

| scene | CPU p10 A (ms) | CPU p10 B | Δ CPU | GPU p10 A (ms) | GPU p10 B | Δ GPU | rounds |
|---|---|---|---|---|---|---|---|
| simple | 0.211 | 0.201 | -4.7% | 0.759 | 0.762 | +0.4% | 3 / 3 |
| many | 3.322 | 3.352 | +0.9% | 6.171 | 6.119 | -0.8% | 3 / 3 |
| outdoor | 0.621 | 0.625 | +0.6% | 3.166 | 3.192 | +0.8% | 3 / 3 |
| vfx | 0.647 | 0.663 | +2.5% | 1.357 | 1.360 | +0.2% | 3 / 3 |
| interior | 0.359 | 0.360 | +0.3% | 1.294 | 1.296 | +0.2% | 3 / 3 |
| forest | 5.427 | 5.533 | +2.0% | 2.507 | 2.536 | +1.2% | 3 / 3 |
| crowd | 0.934 | 0.941 | +0.7% | 2.525 | 2.545 | +0.8% | 3 / 3 |

No regression: CPU p10 from −4.7% to +2.5%, GPU p10 from −0.8% to +1.2% (the condition is ±3% / ±2%). The hot path gained only a status read when translating `bindPipeline`, a flag at draw / dispatch and a material policy check (only for `SkipUntilReady` materials); on WebGPU nothing (variants are looked up at draw time anyway).

### 11.7. Editor and game

- **Editor** (a MultiShowcase copy, Release, warm driver cache): opening the project 1664 ms, the "Preparing shaders" step 48 ms (the longest chunk on the main thread 20.6 ms), the file `Library/ShaderCache/vulkan-10de-2488-…-full.pcache` 1.6 MB. Play (2 clients, the Hub map): "shader warm-up (map Hub): done after 0.46 s, 16 pipelines", 0 pipelines during gameplay (`shader_warmup_status` through MCP); after Stop, `ProjectSettings/SpawnedPrefabs.txt` with the hero prefab spawned by the server (`PipelineKeys.txt` was not created: nothing was created during gameplay). Project Settings > Shader Warmup: "Warm up now" (0 pipelines: everything is already there), "Simulate first launch" (deletes the file, warms up; this session's pipelines are not made a second time, as the tooltip says), "Clear cache" (deletes the file).
- **Game** (a build of that copy through `game_build`, Windows client, cold driver cache): first start: "pipeline cache: no file (%LOCALAPPDATA%\MultiShowcase\ShaderCache\vulkan-…-full.pcache)", the preparation screen: "shader warm-up (first launch): done after 1.13 s, 37 pipelines", a 1.8 MB file; second start (also a cold driver): "pipeline cache: loaded (1.7 MB)", no first-launch warm-up and no screen. The build copies `SpawnedPrefabs.txt` into `Content/`.

### 11.8. llvmpipe (stages 0–5)

Measurements from a Linux container without a graphics card (Mesa 25.2.8 llvmpipe, LLVM 20.1.2, 4 cores, Vulkan 1.3, Release, Xvfb, `MESA_SHADER_CACHE_DISABLE=true` for a cold start), 60 frames per scene in one process. On llvmpipe the "GPU" is the CPU too, and compiling a pipeline is LLVM JIT (~150 ms); the proportions are as above.

| scene | warm-up | warm-up (ms) | first frame cold (ms) | longest frame cold (ms) | first frame warm (ms) | pipelines during gameplay |
|---|---|---|---|---|---|---|
| simple | no | — | 2479 | 2479 | 240 | 15 |
| simple | yes | 2270 | 45 | 59 | 49 | 0 |
| many | no | — | 5296 | 5296 | 2937 | 17 |
| many | yes | 4867 | 2370 | 2678 | 2481 | 0 |
| outdoor | no | — | 6358 | 6358 | 734 | 27 |
| outdoor | yes | 5772 | 330 | 330 | 201 | 0 |
| interior | no | — | 2211 | 2211 | 243 | 17 |
| interior | yes | 2419 | 70 | 70 | 83 | 0 |
| crowd | no | — | 2715 | 2715 | 677 | 17 |
| crowd | yes | 2919 | 453 | 732 | 580 | 0 |

llvmpipe stores only a 32-byte header in `VkPipelineCache` (it keeps the code in Mesa's disk cache), so our own cache changes nothing there; on NVIDIA see §11.3. The editor on llvmpipe: the "Preparing shaders" step 511 ms, 146 editor pipelines in the background, 0 during Play.

## 12. Open issues

Settled in stage 6 (and removed from this list): the persistent Dawn cache (§5), prefabs spawned from code (§6.4), renderer feature variants (§6.7), progress that went backwards (§6.8), a measurement on a real card (§11), the build and tests on Windows.

1. **WebGPU: background compilation: built, measured and removed.** `wgpuDeviceCreate*PipelineAsync` for the predicted variant, issued from a pipeline thread (a device with `ImplicitDeviceSynchronization`), with the frame waiting as on Vulkan; coverage was full. But Dawn 7daf3b0 compiles this way several times slower than with a synchronous call (RTX 3070, the simple scene, no Dawn cache, one process per measurement):

   | | renderer start (ms) | warm-up (ms) | per pipeline (ms) | MSAA 4x: 9 pipelines (ms) |
   |---|---|---|---|---|
   | D3D12, async (issued at creation, `WaitAny`) | 3775 / 3892 | 7251 / 7668 | 994 / 1024 | 6930 / 6514 |
   | D3D12, async (spontaneous callbacks) | 3744 / 3939 | 7720 / 6910 | 1048 / 992 | 6419 / 6278 |
   | D3D12, async (issued by a thread, at most 6 at once) | 3448 / 3558 | 8087 / 6916 | 606 / 585 | 6168 / 5589 |
   | D3D12, synchronous | 888 / 877 | 4431 / 4905 | 78 / 87 | (at draw time) |
   | Vulkan (Dawn), async | 957 | 1610 | 135 | 148 |
   | Vulkan (Dawn), synchronous | 125 | 467 | 2.6 | (at draw time) |

   In a full run (start + scene frames) both modes came out similar (`outdoor`: 12.1–14.6 s async, 13.0 s synchronous), because async also compiles what the scene does not draw, while synchronous compiles only what is drawn. The gain (the loading screen frame does not stall during compilation) does not outweigh the longer loading. To re-evaluate with a newer Dawn: `pipeline_cache_tests --rhi=webgpu --measure-mode warmup --scenes simple`; the code was in commit 80f591e (`startBackground`).
2. **`VK_EXT_graphics_pipeline_library`: not done, because the measurement shows no gain.** A library assembles a variant (different MSAA, formats, cull, depth) from ready parts in a fraction of a full compilation. Measurement (§11.5): an MSAA variant costs 2.4–3.6 ms with a cold driver cache (0.6–0.8 ms with a warm one), a pipeline from scratch 49–58 ms: the NVIDIA driver itself keeps compiled shader modules and for a state variant compiles only the rest, and variants go into the background anyway (warm-up after a quality change). A second pipeline creation path in the backend (parts, linking, separate cache keys) would have nothing to shorten here. To re-evaluate when a card / driver appears on which a variant costs as much as a full compilation (the "MSAA 4x" columns in `--measure-mode warmup` with a cold driver cache).
3. **`VK_EXT_shader_object`: out of scope.** No pipelines (all state dynamic), so state variants disappear, but: different binding across the whole backend (render graph, Frame Debugger, capturing and replaying passes), weaker driver support (missing on some mobile and older cards), slower GPU on some cards, and a pipeline path is needed anyway for devices without the extension and for WebGPU. The problem it would solve (hitches from variants) is solved by warm-up: after it, 0 pipelines during gameplay in all scenes and variants of the coverage test, on Vulkan, Vulkan Compat and WebGPU.
4. **Prebuilt caches for popular GPUs in the game package: out of scope.** `VkPipelineCache` data is valid only for exactly the same driver (`pipelineCacheUUID`, checked in the header), and drivers change every few weeks: a file from the package would stop working after the first update. A first launch with warm-up costs about 1.1 s (MultiShowcase, cold driver cache, RTX 3070; the preparation screen), the second nothing (§11.3, §11.7). Dawn blobs have the same problem (the key includes the adapter and driver).
5. **WebGPU: variants for other group layouts** (non-filterable textures and samplers, buffers promoted to writable) are created at the first draw; the warm-up frames catch them (with the predicted variant), 0 during gameplay in the coverage test. A game that binds something different during play than during warm-up will create a variant in a frame; the layouts encountered could be recorded together with the pipeline key (like `PipelineKeys.txt`). The persistent Dawn cache shortens such a variant at the next start.
6. **Prefabs spawned by a remote server** in a game build are not recorded (the server does not run in the client's process): the source of `SpawnedPrefabs.txt` is Play sessions in the editor and manual entries. A dedicated server could write the file the same way (`setPrefabSpawnObserver` + `mapOfWorld`), but the file would have to travel from the server into the client package; to be done when there is a need.
