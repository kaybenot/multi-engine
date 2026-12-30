# Frame Debugger, profiler and an in-game performance API

Status: **stages 0–9** (investigation and design; names, labels and metadata in the RHI and the graph; frame capture; the Frame Debugger window; replay to an event and pixel history; a CPU profiler with zone sources, arguments and allocations; the GPU timeline, modules and memory in the profiler; C++ sampling and deep C# profiling; a remote game profiler, MCP tools, capture in RenderDoc; an in-game performance API, the `Chart` element, a debug overlay and a performance overlay sample). Affects: `me.graphics` (RHI, render graph, Vulkan and WebGPU backends), `me.render.universal`, `me.terrain`, `me.water`, `me.vfx`, `me.profiler`, `me.ui`, `me.netcode`, `me.net.enet`, the core (`core/`), `Engine.Managed`, the editor. Measurements: [profiler-benchmark.md](profiler-benchmark.md).

## 1. Goal

1. **Frame Debugger**: the whole frame step by step (graph passes, render passes inside `Custom` passes, every draw / dispatch / copy / clear), textures before and after each step, pipeline state, buffers, GPU times, replay to any event, pixel history.
2. **Automatic**: a new pass, renderer feature (C++ or C#), package or a change of pass order appears in the debugger without changes to its code.
3. **Profiler**: zone sources, arguments, C# allocations, an inverted view, comparisons, a GPU timeline in sync with the CPU, modules with counters registered by packages, deep C# profiling, C++ sampling.
4. **In-game performance API**: always on, lightweight statistics in the core (C++ and C#), custom metrics, history, percentiles, a `Chart` element in `me.ui`, an immediate-mode debug overlay, a ready-made performance overlay.

## 2. The overriding rule

The debugger and the GPU profiler read only from three sources that all rendering code uses anyway:

| Source | What it gives |
|---|---|
| the render graph (`RenderGraph`) | passes, types, resources, reads / writes, barriers, culling, GPU times |
| the RHI command list (`rhi::CommandList`, `cmd::Op`) | every draw, dispatch, copy, clear, `BeginRendering` with attachments, bindings, push constants, labels |
| RHI object metadata | names of textures, buffers, pipelines, shaders; SPIR-V reflection (binding names and struct field names) |

Renderer features can add names and labels (`cmd.beginLabel`, `ScopedLabel`), but the debugger works without them. The only opaque event is `Op::Native`. Special resource views (atlas, cascades, motion vectors, SH) are driven by a **visualization hint** declared when a texture is created (`rhi::VisualizeHint`, `RGTextureDesc::visualize`), not by code in the debugger. The same goes for in-game statistics: packages register their metrics, and the API and charts do not know them by name.

## 3. Current state (investigation, checked in the code)

### 3.1. Graph passes

All passes are added by `RenderGraph::addPass` (73 calls in `packages/`; apart from tests, no code records a frame's GPU work outside the graph). The "everything on" configuration (shadows, SSGI, SSR, GTAO, contact shadows, TAA, MSAA, volumetric fog, clouds, water, terrain, VFX, skinning, post-processing, the editor grid):

| Group | Passes (type) | File |
|---|---|---|
| Preparation | Skinning (Custom), Terrain Upload (Custom), VFX Simulation (Custom), VFX Lights & Sort (Custom) | `SceneRenderer.cpp`, `TerrainRenderer.cpp`, `me.vfx/render/Vfx.cpp` |
| Shadows | Shadows (Custom: sun cascades as array layers, local light atlas tiles, each as a separate `beginRendering`) | `SceneRenderer.cpp` |
| Sky and atmosphere | Sky Transmittance, Sky Multiple Scattering, Sky View, Sky Cubemap, Sky Harmonics, Aerial Perspective (Compute); Sky, Aerial Perspective (apply) (Raster) | `Sky.cpp` |
| Clouds, fog | Cloud Shadows, Cloud Ambient, Clouds (Compute), Clouds (apply) (Raster); Fog Inject, Fog Integrate (Compute), Fog (Raster) | `Clouds.cpp`, `Fog.cpp` |
| Water | Water Spectrum, Water Waves, Water Slopes (Compute), Water Background (Transfer), Water, Underwater (Raster) | `WaterRenderer.cpp` |
| Depth and screen | Object Motion, Depth Prepass (Raster), MSAA Resolve (prepass), MSAA Far Depth (Raster), Depth Pyramid, Depth Range (Compute), Depth Range Clear / Readback (Transfer), Contact Shadows, GTAO, GTAO Blur, SSR, SSGI Surfaces / Trace / Temporal / Filter / Stabilize, Color History (Compute) | `SceneRenderer.cpp`, `ScreenEffects.cpp`, `ScreenSpaceGI.cpp` |
| Scene | Opaque / Opaque (MSAA), Grid, Transparent, Clear (Raster), VFX Depth / VFX Scene Color (Transfer), MSAA Resolve (Raster) | `SceneRenderer.cpp`, `me.vfx/render/Vfx.cpp`, `ScreenEffects.cpp` |
| Post-processing | Camera Motion, TAA History Clear, TAA Resolve, Exposure Reset / Histogram Clear / Histogram / Exposure / Readback, Bloom Prefilter / Down / Up, Color Grading LUT, Uber Post, Encode sRGB, DoF Prepare / Spread / Gaussian or Bokeh, Depth Of Field, DoF Focus, Blur Velocity, Blur Spread, Motion Blur | `PostProcess.cpp`, `DepthOfField.cpp`, `MotionBlur.cpp`, `ScreenEffects.cpp` |
| Renderer features | any names (`drawRenderers`, `fullScreen`, `blit`, C++ and C# passes through `RenderContext`) | `RendererFeatures.cpp`, `ManagedFeatures.cpp` |

`Custom` passes with no visible inside: **Skinning**, **Shadows**, **VFX Simulation**, **VFX Lights & Sort**, **Terrain Upload**. There are no others (C# renderer features go through `RenderContext` as Raster passes).

**Graphs per frame.** One `SceneRenderer` has one `RenderGraph`, but `render()` called several times per frame rebuilds it each time. Editor: the scene view and the game view with the same renderer (`EditorApp::renderScene`: `scene_->render` twice, the game with `setTarget(gameTarget_)`), plus separate preview renderers (Shader Graph `Preview`, `VfxPreview`, `Thumbnails`: several thumbnails per frame). Game client: one renderer, one graph. Today GPU times are measured only for the frame's first graph (`timedFrame_`), up to 64 passes (`kMaxTimedPasses`).

**What bypasses the graph.** Uploads when creating resources (`Device::immediate`: meshes, textures, shadow maps on a size change): outside the frame, they do not belong to it. `Op::Native`: only the ImGui UI in `AppWindow` (after all graphs, on the swapchain). Manual barriers in `Custom` passes (Skinning: a `MemoryBarrier` between compute and vertex input) are in the pass's command list, so the debugger sees them.

### 3.2. RHI objects and names

- `BufferDesc::name`, `TextureDesc::name`, `GraphicsPipelineDesc::name`, `ComputePipelineDesc::name`, `createShader(code, name)` exist, but the Vulkan backend does not pass them to the driver (`VK_EXT_debug_utils` only for the validation messenger, `VulkanDevice.cpp` clears `desc.name`, because the pointer does not live longer than the call). Renderers call `createTexture` 44 times, `createBuffer` 45 times, `create*Pipeline` 19 times (outside the backends); about 35 of them have a name. The graph's transient textures get a `TextureDesc` without a name (the name is only in the graph). Layouts (`ResourceSetLayout`, `PipelineLayout`) have no name field.
- **Reflection**: Slang does not save reflection today (`me_add_shaders` in `cmake/Packages.cmake`). SPIR-V from `slangc` has `OpName` / `OpMemberName` (variable and struct field names) and `DescriptorSet` / `Binding` / `Offset` decorations, so the backend can read them at `createShader` (one pass over the SPIR-V words, only at creation). The same for Shader Graph and VFX Graph shaders (compiled assets are SPIR-V). WGSL (WebGPU): `WgslFixup` already parses `@group/@binding` declarations.

### 3.3. The frame data ring and descriptor pools

- `SceneRenderer::FrameRing` (per frame in flight): an `Upload` buffer with frame data, material blocks, lights, instances; set pools (`pools`, `inputPools`, `skinPools`) and the skinning output buffer. `beginRingFrame` resets everything when the slot comes back (every 2 frames).
- `Clouds`, `Fog`, `PostProcess`, `ScreenEffects`, `TerrainRenderer`, `WaterRenderer` also have separate per-frame pools (reset in their `beginFrame`), and `Vfx` and materials have persistent pools (`freeable`).
- Conclusion for replay: sets from per-frame pools are invalid after the reset (2 frames later), and `Upload` memory is overwritten. "Freezing" the frame in eight pool owners would be scattered across the renderer. Instead (§5.5), in a capture frame the backend records a description of every set (layout + writes) and the contents of `Upload` memory, and replay recreates the sets in its own pool. The renderer does not change.

### 3.4. Formats and copying

| Case | Snapshot | Preview |
|---|---|---|
| colour 8 / 16 / 32-bit, R11G11B10 | `copyTexture` to a texture of the same format | a preview shader (§5.7) |
| depth (D32F, D24S8, D16), stencil | `copyTexture` (Vulkan: allowed for the same format) | depth with range mapping; stencil separately (aspect) |
| MSAA | a multisampled copy (the same sample count) | the average of samples or a chosen sample in the preview shader |
| arrays, cubes, mipmaps, 3D | the whole texture | layer / face / mip / slice |
| compressed formats | they are not render targets; asset textures are shown without snapshots (they do not change during the frame) | |
| WebGPU, depth | `copyTextureToTexture` of depth is allowed only for the whole texture and some formats (`depth24plus` cannot be copied) | a `depth24plus` depth snapshot skipped with a note |

A necessary condition: the texture has the `TransferSrc` usage. Transient ones get it in the graph in capture mode. For persistent (imported) ones, a device with `ContextSettings::frameCapture` enabled adds `TransferSrc` to every texture at creation (the editor always; the game client on demand, stage 9). Cost: on desktop cards `TransferSrc` does not disable compression (measured in stage 1).

### 3.5. Profiler

- 71 zones in C++ (`ME_PROFILE_SCOPE`); most in networking (`MapInstance`, `ServerHost`, `ClientHost`) and the renderer. Without zones: physics (Jolt), audio, navigation outside `NavigationSystem`, asset loading, UI (2 zones), C# scripts apart from the automatic ones (systems, handlers, events), command list translation (measured separately as `lastTranslateMs`), submit / present / waiting on the fence. **Waiting for the GPU is not visible**: `beginFrame` waits on the fence of the frame from two frames ago without a zone.
- Threads: names only in the recording, as "Thread N" (the order in which the buffer was created); no thread has a system name (`SetThreadDescription` is not used).
- One global `Sink` (`profiling::sink()`), only while recording.

### 3.6. For stage 8

- **Network**: the client has `ClientHost::Stats` (snapshots, bytes received), `PredictionStats::roundTripMs` (RTT from command acknowledgements, smoothed), `renderTick` vs `latestServerTick` (the interpolation buffer); the server: `MapInstance::Stats` (reliable / unreliable bytes, snapshots, `tickMs`, `tickMsAverage`). ENet natively has RTT, RTT variance (jitter) and packet loss per peer, but `ITransport` does not expose them. Missing: packet loss, jitter and bandwidth per client in the API.
- **GPU timestamps**: already permanently on today for the first graph (2 queries per pass). Cost measured in stage 1; on WebGPU only with `timestamp-query`, D3D11 without queries.
- **Game UI** draws through `ImDrawList` (rounded rectangles, images, text, clipping): ImGui merges everything into a few draw calls per list. A chart is `AddPolyline` (anti-aliased lines), `AddRectFilled` (bars), `AddConvexPolyFilled` (areas) in the same buffer: zero extra passes.

## 4. Baseline measurement

Commit 37db309, Release, `render_bench` (the simple, many, outdoor, vfx scenes from MultiShowcase), 1920×1080. Results and method: [profiler-benchmark.md](profiler-benchmark.md). A copy of the baseline binaries: `build\prof-baseline` (for alternating A/B measurements in one session, as in [rhi-benchmark.md](rhi-benchmark.md)).

## 5. Design: the Frame Debugger

### 5.1. The chosen approach

Capturing one frame in capture mode, with snapshots after each step and replay to an event:

1. "Capture" arms the `FrameCaptureHub` (`me/render/FrameCapture.h`, one per process). The device's next frame (`Device::frameNumber`) records every graph whose label matches the filter (scene view, game view, all).
2. A graph in capture mode compiles **without aliasing**: each transient texture and buffer has its own image with `TransferSrc` added, handed over to the capture's ownership (freed together with it, it does not return to the pool). Nothing is overwritten.
3. Each pass records into a separate list (the graph's barriers, the pass label, `beginRendering`, the pass's commands, `endRendering`). The graph copies it into the frame's list and adds snapshot commands:
   - before the pass: a snapshot of each imported texture the pass reads that does not exist yet (the "start of frame" state),
   - after each `EndRendering` inside the pass: a snapshot of that render pass's attachments (a cascade, an atlas tile),
   - after the pass: a snapshot of each texture and buffer the pass wrote.
   A snapshot = a barrier to `TransferSrc`, `copyTexture` / `copyBuffer` to a capture resource, a barrier back. A resource's "before the step" state is the last snapshot before it.
4. The capture keeps each pass's command bytes. The state of each event (pipeline, sets, offsets, push constants, vertex / index buffers, viewport, scissor, render targets) is computed by `CaptureState` by walking the stream from the start of the pass: zero GPU work.
5. Replay (§5.5) and pixel history work on copies owned by the capture.

**Alternatives considered**:

- *Re-rendering the frame with a breakpoint* (simpler): frames are not repeatable (TAA, SSR / SSGI histories, the shadow cache, game time, VFX simulation), so stopping at pass N would show a different frame from the one the user is looking at. Rejected as the basis.
- *An external tool only* (a graphics debugger capturing the process): it does not work inside the editor as a window, and it does not know entities, materials or the graph. It stays as an addition (stage 9: the labels and names from stage 1 reach it by themselves).

### 5.2. New RHI commands and cost

| Command | Why | Cost outside capture |
|---|---|---|
| `beginLabel(text, color)` / `endLabel()` / `marker(text)` (`Op::BeginLabel`, `EndLabel`, `Marker`; the text copied into the list) | groups in the debugger tree, labels in external tools | graph: 2 commands per pass (writing ~32–64 B); backend: `vkCmdBeginDebugUtilsLabelEXT` only when `VK_EXT_debug_utils` is enabled, otherwise a `break` in the `switch` |
| `ScopedLabel` (RAII) | groups in renderer code | as above |
| `objectTag(ObjectTag)` (`Op::ObjectTag`: entity, mesh asset, material, layer) | "who" draws (highlighting, filtering by entity) | **none**: the method returns at once when the list is not in capture mode (`CommandList::capturing()`); in capture, one command before the draw |

Labels and markers have no effect on the GPU. The per-draw cost measurement: [profiler-benchmark.md](profiler-benchmark.md), stage 1.

### 5.3. Names, metadata, reflection

- `Device::setDebugName` is not needed: names go in the descriptions (`TextureDesc::name`, ...), the backend copies them into its own record (they live as long as the object) and passes them to the driver (`vkSetDebugUtilsObjectNameEXT`, `label` in WebGPU) when debug tools are enabled.
- `PipelineLayoutDesc::name`, `createSetLayout(bindings, name)`: layout names.
- The graph's transient textures get the name from the graph.
- `Device::describe(handle)` (virtual, not per draw): the name, the description, for a view: the texture and range; for a pipeline: the shaders and their reflection; for a set (in capture): the layout and writes.
- SPIR-V reflection at `createShader` (Vulkan): bindings (set, binding, type, name), push constant and UBO blocks as a field list (name, offset, type). WebGPU: bindings from WGSL declarations.
- In Debug builds: a missing name at `createTexture` / `createBuffer` / `create*Pipeline` = a log warning with the call site (`std::source_location` in the default `name` argument). A coverage test (§5.8) breaks `build.bat test`.

### 5.4. The capture model

```
FrameCapture
  frame (device number), backend, tier, time, warnings (memory limit, skipped snapshots)
  graphs[]           (label: "Scene view", "Game view", "Preview: ...")
    passes[]         (name, type, culled, GPU time, accesses with resource handles, barriers)
      commands       (the pass list's bytes: RHI commands)
      events[]       (command index, kind, parent: label / render pass, render pass number)
      snapshots      (resource -> the "after the pass" snapshot; render pass -> attachment snapshots)
  resources[]        (name, description, imported?, first / last pass, size, visualization hint,
                      snapshots: start of frame, after each write)
  device data        (sets with a description, the contents of Upload memory, object names, pipeline reflection)
```

The tree in the window: frame → graph → pass → labels (from the list) → render pass (`BeginRendering`…`EndRendering`) → events. A pass without labels and render passes shows its events flat. Saving to a file (stage 9): `.mecap` = JSON (structure, states, names) + raw snapshot data (mip 0, colour converted to RGBA16F / depth R32F), without replay.

### 5.5. Replay to an event

Pass P, event N. One immediate list (`Device::immediate`, outside the frame, after `waitIdle`):

1. imported resources that P touches: a copy of the current (live) contents to temporary textures,
2. restoring the "before P" state from snapshots: into imported resources and into the temporary copies owned by the capture,
3. sets from per-frame pools: recreated from the recorded descriptions in the capture's pool; `BindSets` commands remapped,
4. `Upload` memory: the contents from the moment of capture substituted for the replay (the CPU does not write meanwhile: replay happens between frames),
5. P's commands from the start up to N (the graph's barriers included), closing the open render pass and labels,
6. copies of the render targets (and written resources) to result textures,
7. restoring the live contents of imported resources (step 1) and `Upload` memory.

**How it was done (stage 4).** Instead of restoring and saving live resources (steps 1 and 7), replay works entirely on copies owned by the capture (`FrameCaptureReplay.cpp`), which is simpler and safer: the graph's textures and buffers touched by the pass's commands up to event N get copies filled with the "before P" snapshots and put in the layout the pass expects at its start (`CapturePass::layoutsBefore`, computed from the graph's barrier plan; for resources outside the graph: the old layout of the pass's first barrier); `Upload` memory buffers get copies with the bytes the captured frame wrote; resource sets are created anew from the recorded contents and point to the copies; the pass's commands (including barriers, render passes, copies, clears, indirect draws / dispatches) are rewritten to use the copies. Objects the frame does not change (material textures, meshes, pipelines, samplers) are used unchanged, as long as they still exist. The result: copies of the textures the pass writes in the state after event N. Two slots (the event and the previous event) give a "before / after the command" view and a difference ("what this draw drew").

Test (`frame_capture_tests`, a scene with every effect): replaying each pass to its last command gives the snapshot after the pass bit for bit (42 passes, 42 textures on Vulkan Full; 41 on Compat, also `ME_VULKAN_MAX_API=1.1`), and replaying to the barrier opening the pass (textures that keep their contents) gives the snapshot before the pass (9 textures). Non-deterministic operations (atomics with a GPU-dependent order, e.g. sorting VFX particles with equal keys) can give differences; there were none in the test scene.

Limitations (described in the window):

- a resource outside the graph that the pass writes (e.g. VFX particle buffers, if they are not declared in the graph) is in its current state, not from the moment of capture,
- an object destroyed since the capture (a window resize, a reloaded material) disables replay of that pass with a note,
- WebGPU: snapshots only (no replay): sets are mutable records created at draw time, and substituting `Upload` memory needs a separate write path. `Caps::frameCaptureReplay = false`.

Replay replaced `SceneRenderer::setDrawLimit` and the `RenderStats::calls` list (removed in stage 4).

### 5.6. Pixel history (simplified)

For a pixel (x, y) of a render target T: the list of events of passes that write to T (draw / clear / dispatch / copy), from the tree. For each: a replay to the event and reading one pixel (a 1×1 copy to a `Readback` buffer), the value and whether it changed. Depth test: the depth value before and after and a comparison with the pipeline setting; rejection by blend / write mask: from the pipeline. The full reasons for rejecting a fragment (a per-fragment stencil test, discard in the shader) → "Open issues".

### 5.7. Resource preview

A shared preview shader (`frame_debug_view.slang`, compute) turns a snapshot of any format into RGBA8 for display: R / G / B / A channels separately, range (min / max), exposure, gamma, mip / layer / face / slice, MSAA (average or a sample), depth with range mapping (also reversed), modes from the visualization hint:

| `VisualizeHint` | View |
|---|---|
| `None` | colour / value |
| `DepthReversed` | depth 1 = near |
| `NormalsView` | `n * 0.5 + 0.5` |
| `MotionVectors` | direction as hue, length as brightness |
| `ShYCoCg` | L1 SH in YCoCg: hue and direction |
| `TileAtlas` | a tile grid over the image |
| `HdrColor` | exposure + ACES |

The value under the cursor: reading one texel from the snapshot (the exact value, not from the preview image). Histogram: a compute pass on the snapshot (64 bins over the range). Export: PNG (from the preview) and EXR (raw float, uncompressed).

### 5.8. Coverage test

`render_tests --gpu` (the "frame capture coverage" part): scenes with every feature, captured, checked:

- every command of the graph's list lies in a pass (the graph records everything in passes; commands between passes are only its barriers),
- every graph resource, every texture / buffer / pipeline used in commands has a name,
- every pass has a GPU time (when the device has timestamps),
- every `BeginRendering` has attachments recognized as views of known textures,
- `Op::Native` appears only in places from the allow list (in the graph: none).

### 5.9. Tiers and backends

| | Vulkan Full | Vulkan Compat | WebGPU |
|---|---|---|---|
| labels in tools | yes (`VK_EXT_debug_utils`) | yes | `pushDebugGroup` |
| capture, snapshots | yes | yes | yes (without `depth24plus` snapshots) |
| event state, reflection | SPIR-V | SPIR-V 1.3 | WGSL (bindings) |
| replay, pixel history | yes | yes | no (`Caps::frameCaptureReplay`) |
| GPU times | yes | yes | with `timestamp-query` (D3D11: none) |

### 5.10. Managing snapshot memory

A limit (Preferences → Profiler → "Capture memory", default 1.5 GB). Before a snapshot the graph computes its size; after the limit is exceeded: snapshots of textures larger than 1/16 of the limit taken from mip 1 (half resolution, through `blit`... which the RHI lacks, so skipped), the rest skipped; each skipped one has an entry in the window ("skipped: memory limit"). Never a crash.

## 6. Design: the profiler

- **A zone descriptor** (`profiling::ZoneDesc`: name, file, line, function, colour, a "waiting" flag): a static object in the macro, passed as a pointer (the cost as today: one pointer). `ME_PROFILE_SCOPE_TEXT(name, text)`, `ME_PROFILE_SCOPE_VALUE(name, value)`, `ME_PROFILE_WAIT(name)`.
- **Several receivers**: `Sink` stays a single pointer (a recorder or a multiplexer); `Performance.Watch` installs a lightweight receiver that sums the time of chosen descriptors (a pointer comparison), so unwatched zones without recording still cost one pointer check.
- **C#**: `Profiler.Zone(name, [CallerFilePath], [CallerLineNumber])`, allocations (`GC.GetAllocatedBytesForCurrentThread`) at zone entry and exit, garbage collections as zones (`GC.RegisterForFullGCNotification` does not work in concurrent mode; instead the `GC.CollectionCount` counter and `GC.GetTotalPauseDuration` read every frame).
- **The `.meprof` format**: new optional fields (`zoneInfo`: file, line, function; `args`; `alloc`; `gpu`: GPU track zones; `modules`; `samples`); old files without them load unchanged.
- **The GPU timeline**: pass and label zones from the graph (timestamps), calibration with the CPU through `VK_EXT_calibrated_timestamps` (when available), otherwise by measuring a timestamp at the start of the frame and the `submit` time (an approximation described in the window).
- **Modules**: `profiling::registerCounter(module, name, unit)`: packages register their own; the profiler shows groups without knowing the names.
- **C++ sampling** (Windows): a sampling thread with `SuspendThread` + `GetThreadContext` + `RtlVirtualUnwind` / `StackWalk64` on the engine's registered threads, symbols from PDB (`SymFromAddr`, DbgHelp), 1 kHz.
- **Deep C# profiling**: a source generator or IL rewriting after compilation (a decision after measuring in stage 7).

### 6.1. Implementation (stage 6)

- **The GPU timeline**: `profiling::GpuZone` (name, track = the graph's label, depth, start and end on the `steady_clock` clock) and `Sink::gpu`; the recorder enables `profiling::gpuTimeline()` while recording. `RenderGraph::readTimings` (results from `kFramesInFlight` frames ago) then sends every measured pass of every graph execution. Label groups inside non-Raster passes (cascades, atlas tiles, VFX systems, sorting, terrain upload) get their own timestamps: the pass is recorded into a separate list and copied into the frame's list with a `WriteTimestamp` after `BeginLabel` and before `EndLabel` (`spliceTimedLabels`), only on Vulkan (WebGPU allows timestamps only at pass boundaries) and only while the profiler is recording: without recording nothing changes.
- **Calibration**: `Device::calibrateTimestamps`: Vulkan with `VK_KHR_calibrated_timestamps` (or EXT), the DEVICE and QPC / CLOCK_MONOTONIC domains (QPC converted the same way as `steady_clock` in MSVC); without them (WebGPU, drivers without the extension) an approximation: the frame's first pass starts at the moment of that frame's `submit` (`Device::submitTime`), so with a busy GPU zones can land a little too early. The method is saved in the recording (`gpuClock`) and shown in the zone tooltip.
- **Window**: "GPU: <graph>" tracks under the threads in the Timeline (zones overlapping the chosen CPU frame: usually the work of previous frames), a tooltip with the graph, the pass and the clock method; a click opens the Frame Debugger with a new capture of that graph and selects the pass (`FrameDebuggerView::selectPass`). `profiler_record` (MCP) gives the most expensive GPU passes and groups.
- **Modules**: the recording's counters are the `perf` metrics (stage 8) with a group and a unit, saved in `.meprof` (`counterInfo`). The "Modules" view shows the groups (Frame, Rendering, Memory, Network, Server, Physics, Navigation, Audio, Animation, Assets, UI, Scripts and every package group) with a chart per counter; the times of one module are stacked. Packages register metrics themselves: physics (simulation, bodies, active bodies), navigation (agents, paths, A* nodes, the queue, time), audio (events, sounds, 3D voices), animation (skinned meshes and vertices), assets (upload, streamed cells and bytes), networking (reliable / unreliable bytes sent and received, messages, snapshots), UI (documents, update and layout time), scripts (C# system time, client and server events). The window knows none of these names.
- **Memory**: the "Memory" view: the current state (statistics) and snapshots on demand: GPU heaps (`Device::memoryHeaps`: VMA budgets per heap), every texture and buffer from the RHI object registry (name, kind by usage: textures, render targets, meshes, buffers, upload / readback; size; the file and line of creation), totals by kind and by the file that created them (a "who" category without lists in the profiler's code), the render graph pool, Frame Debugger snapshots, the C# heap, process memory; comparing two snapshots (changes by category and resource: new, gone, changed).
- **`.meprof` version 3**: `gpu`, `gpuClock`, `counterInfo`: optional, version 1 and 2 files load unchanged.

### 6.2. Implementation (stage 7)

- **C++ sampling** (Windows x64, `Sampler.cpp`): a sampling thread every 1 ms (`timeBeginPeriod(1)`) suspends the engine's named threads in turn (`profiling::setThreadName` registers the thread handle), reads the context, **copies the top of the stack** (48 KB, bounded by the TEB), resumes the thread and only then unwinds the copy (`RtlLookupFunctionEntry` / `RtlVirtualUnwind`, registers pointing into the stack moved to the copy, SEH in case of a read outside it). While a thread is suspended nothing takes a lock (the heap, the loader, the JIT's dynamic function tables), so there are no deadlocks with a thread that held it. Up to 30 frames per sample, a ring of 120 thousand samples (~30 MB). Symbols when turning the recording into a `Capture` (DbgHelp: `SymFromAddr`, `SymGetLineFromAddr64`, the module), an address cache; code without symbols (C# from the JIT, drivers) as `[module]`. The Release build now has separate PDBs (`/Zi /FS`, `/DEBUG /OPT:REF /OPT:ICF`: the code is unchanged).
- **The "Functions (samples)" view**: the self and total time of functions in the chosen frames (samples × interval), the zone in which the function spent the most samples (`zoneAt`: the thread's deepest open zone at the moment of the sample), the callers and callees of the chosen function from the stacks. Samples go to `.meprof` (`samples`, `sampleStacks`, `functions`). Live, the view waits for the end of the recording (resolving symbols 4 times per second would be too expensive).
- **Deep C# profiling**: the decision: rewriting the **sources** before compilation (Roslyn, `Engine.Tools instrument`), not IL after compilation: Roslyn is already in the engine's tools (the same copy that builds scripts), no extra IL rewriting library is needed, and the rewritten sources go through the same generators and analyzers. A zone (`Profiler.Deep(ref site, "Type.Method", file, line)`, a static site field per method) goes at the start of every method, constructor and accessor with a body, on the line of the first statement, and the copy starts with `#line 1 "<original>"`: errors, the debugger and stack traces point to the real code. Skipped: `async` methods and iterators (the zone would end on another thread), lambdas and local functions (in their method's zone), `[UnmanagedCallersOnly]`. Enabling: a toggle in the profiler window writes `Library/DeepProfile.props` (imported by `Library/Engine.props`, which knows the `managed/DeepProfile.targets` target) and builds the scripts; a game build never has it (the file is only in the editor's `Library/`), `Game.Editor` stays unchanged. The cost without recording: one check per method call; with recording: a zone on every call (measured in [profiler-benchmark.md](profiler-benchmark.md)).
- **Tests**: `engine_tests` "C++ sampling" (a hot function in a zone: ≥ 100 samples, the name and file from the PDB, attribution to the zone, saving and reading), `TutorialSnippets` (package samples after `instrument` compile as a game project with warnings as errors); manually: MultiShowcase scripts (157 methods) build with the MSBuild target.

## 7. Design: the in-game performance API

- **The core** (`core/include/me/core/Performance.h`, `me.core`): `perf::Ring`: 1024 frames × N metrics (`float`), writing without allocations; built-in statistics (frame time, main thread CPU, GPU / present waiting, frame GPU, draw calls, triangles, entities, memory, network) and metrics registered by packages and the game (`perf::metric(name, unit, kind)`). Each process (the editor: the play mode client and server separately through the world context) has its own set. Independent of `me.profiler`.
- **C#** (`MultiEngine.Performance`): `Performance.Stat(Stat.FrameTime)`, `Performance.Metric("AI", Unit.Milliseconds)`, `metric.Measure()`, `Performance.Average/Percentile/Low1Percent(...)`, `Performance.History(stat, Span<float>)`, `Performance.Spike` (an event), `Performance.Summary()`, `Performance.WriteCsv(...)`, `--benchmark <s> <file.csv>`.
- **`Chart` in `me.ui`**: a new `ElementType::Chart` (line, area, bars, stacked bars, histogram, sparkline), series with a binding to a statistic / metric by name or with data from C# (`chart.Series("Ping").Push(v)`, `SetData`), thresholds and colour by threshold, a grid, axes, a legend, drawn through `ImDrawList` in the same buffer as the rest of the UI.
- **`DebugHud`**: immediate mode on the same chart drawing.
- **The overlay**: `Samples~/PerformanceOverlay` in `me.ui`.

### 7.1. Implementation (stage 8)

- **The core** (`core/include/me/core/Performance.h`): metrics in a fixed array of pointers (up to 512, registration under a lock, reading and writing without locks), the current value as a `std::atomic<double>` (`set` / `add` from any thread), a `float[1024]` ring per metric. `perf::frame()` (the editor loop, the client, the dedicated server: every tick) writes the values of all metrics to the ring, resets the `PerFrame` / `Time` metrics, computes the frame time, FPS and the main thread's CPU (the frame without waiting), looks for a spike and, only when the profiler is recording, sends the metrics as counters to the recording (one registration feeds both the ring and the recording). Process memory every 16 frames (`K32GetProcessMemoryInfo` / `/proc/self/statm`), the heap and GC from C# through `perf::Sampler` (one C# call per frame).
- **Metric kinds**: `Value` (the last one set), `PerFrame` (the sum of `add` in the frame), `Time` (ms in the frame; `perf::Measure` / `Metric.Measure()` adds the time and, when the profiler is recording, opens a zone named after the metric). A metric's group is the profiler module (Frame, Rendering, World, Memory, Network, Server, Zones, Game or any package name).
- **Watched zones** (`perf::watch`): a second zone receiver (`profiling::addReceiver`), added at the first watch and removed at the last, so without watches zones still cost one pointer check. With watches: the zone descriptor (or the name pointer) → the watch number through a lock-free table of 4096 slots (an entry valid for a "generation" of the watch list), a stack per thread; the clock read only for watched zones, nested ones with the same name counted once, all threads summed.
- **Spikes**: a fixed threshold or an automatic one (2 × the moving average and at least +8 ms, the first 30 frames learn the average); a spike remembers the frame's 8 longest `Time` metrics (watched zones, waiting, rendering, GC, game metrics), the last 32 spikes in a ring; C# gets the `Performance.SpikeDetected` event in the next frame.
- **Statistics** computed on demand from a copy of the window in a thread buffer (`nth_element`, percentiles with linear interpolation between the two nearest values, 1% low / high: the average of the lowest / highest 1% of values): without allocations.
- **Sources**: `AppWindow::endFrame` (waiting for the GPU / swapchain / present from `Device::frameTimes()`, recording and translating commands, GPU memory every 30 frames from `Device::memoryInfo()`: VMA budgets from `VK_EXT_memory_budget`, on WebGPU the sum of created objects), `SceneRenderer::reportPerformance` (draw calls, triangles, passes, the GPU time of all graph executions, barriers, transient textures, the graph pool, shadows), `ClientHost` (ping from command acknowledgements or the transport, jitter, packet loss and bytes from `ITransport::stats`: ENet and loopback, state age, the interpolation buffer, entities), `ServerHost` (tick time, the actual and the target rate, entities, players, bytes per client) and `ManagedModule` (the C# heap, the number and time of garbage collections).
- **Server statistics at the client**: `IInstanceHost::sendServerStats(client, interval)` (C#: `Performance.SendServerStats(player, s)`), a reliable `ServerStats` message (24 B) at most 10 times per second, only to players chosen by the game; the client writes them into the same `Server*` statistics.
- **Process = one set**: in the editor the play mode client and server write to the same metrics (server and client statistics have separate ids); with several clients in the editor the client statistics come from the first one.
- **`Chart`** (`me.ui`): `ElementType::Chart` with a `ChartDesc` (kind, series with a `source`, range, thresholds, colour by threshold, window, bins, grid, labels, legend, the value under the cursor, unit). Data in the node's `ChartData` (a ring per series; series with a source copy the metric's history in `UiInstance::update`, a metric registered later is looked up). Drawing (`UiChartDraw.cpp`) into the same ImGui list as the rest of the UI: `AddPolyline` (anti-aliased), quads, rectangles, text; zero textures and passes. The UI Builder: the palette, the inspector, a preview with sample data.
- **`DebugHud`**: a list of items on the client's `UiWorld` (text, a value, a metric with an average and p99, a chart bound to a metric or to data), replaced by the first entry of a new frame (no flicker with a different game and draw rate), charts kept by label (memory reused). Availability: the editor always; a game build with the project setting `Player.debugHudInBuilds` or with `--debug-hud`.

## 7a. Stage 9: game builds, remote connection, MCP, external tools

- **The remote profiler** (`me/runtime/RemoteProfiler.h`, me.netcode): the game client and the dedicated server listen on HTTP (`/profiler`) only when the project allows it (*Player → Remote profiler in builds*, port 7790 by default) or with `--remote-profiler [port]`; only `127.0.0.1` by default (`--remote-profiler-bind` for the network), every request with a token (random at startup, printed to the log and saved in `Saved/remote-profiler.token`). Commands: `status`, `stats` (statistics from stage 8), `start`, `stop` (a `.meprof` recording in the response). In the editor *Profiler → Remote...*: address, port, token, statistics and an N-second recording opened in the window.
- **MCP tools**: `profiler_start` / `profiler_stop` (a summary: frames, the most expensive zones, GPU passes and groups, counters with modules, functions from sampling), `profiler_record` (N seconds), `performance_stats` (the always-on statistics, a module filter), `frame_capture` and `frame_debugger_inspect` (stage 3).
- **RenderDoc**: when the editor or the game runs under RenderDoc (its in-app API is in the process), the Frame Debugger has *Capture in RenderDoc* and *Open RenderDoc*; the pass labels and object names from stage 1 are visible there.
- **Capturing a frame in a client build to a file**: not done, see Open issues.

## 7b. Frame Debugger stability

### Stage 0: reproduction and measurement

**The stress test**: `frame_capture_tests --stress` (a sample of events: up to 24 per pass, 20 captures in a row), `--stress-full` (every event, 100 captures), `--stress-only` (without the rest of the coverage tests); with `--validation`, and synchronization and GPU-assisted validation through the `VK_LAYER_ENABLES` variable (e.g. `VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT`). It does what the window does, on every pass of a scene with every effect (`FrameCaptureStress.inl`):

- replaying every (sampled) event and the event before it (two slots, like the "before / after" view), previewing every saved texture and replay copy in successive preview modes (`TexturePreview`, all 11 modes over the test, the last mip and the last layer), reading a pixel (`readTexel`) and the preview probe,
- pixel history for colour, depth, the cascade array and a small texture of the bloom chain,
- resizing the view while looking at a replay, abandoning a capture during replay,
- captures in series (every other one "Every graph" with two views in the frame), cancelling a pending capture and a capture halfway through its frame,
- exceeding the snapshot memory limit (8 MB) and replaying despite skipped snapshots,
- RHI object counters (textures, buffers, views) before and after and the number of preview views pointing to destroyed textures (`TexturePreview::staleViews`).

**The result on the starting code** (`262d639`, Vulkan, llvmpipe with the validation layer, 640×360): the test **crashes the process** (SIGSEGV in the driver) already in the first walk over the passes. Before the crash 67 `staleViews() == 0` checks fail, and then validation reports:

```
UNASSIGNED-VkDescriptorImageInfo-BoundResourceFreedMemoryAccess: vkUpdateDescriptorSets():
pDescriptorWrites[0].pImageInfo[0].image (VkImage [Replay: Shadow Cascades]) used with no memory
bound and previously bound memory was freed.
```

This is exactly the mechanism from point A.1: `TexturePreview` keeps views in a map keyed by the texture handle value, `FrameCapture::replay` destroys the previous replay's copies on every replay (`releaseReplay`), nobody calls `forget`, and a texture handle on Vulkan is the address of the backend record (`new` in `VulkanDevice.cpp`), which the allocator hands to the next copy. The preview gets a view of a destroyed image from the cache and samples freed memory; on a real GPU that is a read from an unallocated address, i.e. a device loss or a crash in the driver. The same problem affects the "before / after" comparison and the difference (slot 1, on every click in the tree) and pixel history (up to 256 replays in slot 1).

Confirmed in the code without a separate reproduction (further points from A):

- `reg.alive(type, value)` in `FrameCaptureReplay.cpp` (pipelines, textures and buffers outside the graph, views, sets, set layouts): a new object with the same handle looks alive; pipeline layouts (`BindSets` / `PushConstants`) and samplers in sets are not checked at all,
- `main_.live` (a texture outside the graph shown with the "Show" button in the pipeline state) read every frame through `device.debug().texture(...)`: after the handle is destroyed and reused, the preview shows another object, and the cached view points to a destroyed one,
- a buffer without a snapshot before the pass gets a copy without contents in the replay (only a note); a texture without a snapshot gets a copy in the target layout without clearing (garbage); indirect draw / dispatch arguments are not checked,
- synchronous work on the UI thread: a replay on every selection change (also a held arrow key), `snapshotBytes` and `readTexels` (automatic range, histogram, EXR export) with `waitIdle` while drawing the window, pixel history up to 256 replays with a wait for the GPU after each,
- texel reading / automatic range for textures outside the graph (`main_.live`) assumes the `ShaderReadOnly` layout, which such an object need not have (e.g. a storage texture in `General`),
- no information about what the tool was doing when the device died.

**Reference measurement** (the same environment, `frame_capture_tests --validation`, the simple scene with every effect, 42 passes): replaying a pass to its last command took **32.5 ms** on average, **145 ms** at most (with waiting for the GPU on the UI thread); pixel history of `Camera Color` (8 steps) **309 ms**. Frame time without capturing and the window's response time: [profiler-benchmark.md](profiler-benchmark.md), section "Stability and windows".

### Stage 1: implementation

- **RHI object identity.** `rhi::DebugRegistry` gives every record (buffer, texture, view, shader, layouts, pipeline, set) a serial number: 64 bits, increasing, never reused (one increment under the existing lock at object creation; sets from per-frame pools are registered only in the capture frame, so a frame without tools pays nothing). `alive(type, handle, serial)` is false for a newer object that got a destroyed one's handle; `serial(type, handle)` gives the current object's number. The capture saves the numbers together with the descriptions (`TextureInfo::serial`, ..., `CaptureResource::serial`), replay and the window compare pairs (handle, number): pipelines, pipeline layouts (a new check), textures and buffers outside the graph, views, persistent sets, set layouts, and also the buffers and views the replayed set points to.
- **The preview cache.** `TexturePreview` keys views by the pair (handle, number) and kind; a texture without a number (destroyed) is not shown at all, and views of textures that disappeared without `forget` are destroyed at the first recording in a frame. The window additionally calls `forget` for every replay copy before it is destroyed (`FrameCapture::onRelease`) and `forgetAll` when the capture changes / closes. A texture outside the graph shown with the "Show" button (`main_.live`) has its number remembered; another object under that handle gives "(destroyed since the capture)".
- **Safe replay** (`FrameCaptureReplay.cpp`): every copy has defined contents: the snapshot before the pass, the `Upload` memory bytes from the frame, the current contents of a buffer outside the graph (with a note) or zero (`clearColor` / `clearDepth` / `fillBuffer 0`), never uninitialized memory. A buffer with unknown contents used as indices, vertices or indirect arguments blocks replay of the pass with a description ("... a replay could hang the GPU. Raise the capture memory limit, or declare the buffer in the render graph."); another one (storage / uniform) blocks with a "Replay anyway" button (zeros, `ReplayOptions::allowUnknownContent`). A transient graph buffer used for the first time in this pass is zeroed without blocking (it had no contents in the frame either). Indirect draw / dispatch arguments readable by the CPU (`Upload` memory, a snapshot, a buffer outside the graph: only the needed range) are checked before submission: the range in the buffer, ≤ 2^28 vertices × instances, ≤ 65535 groups per dimension and ≤ 2^24 groups per dispatch; the index range of `DrawIndexed` in the index buffer and the vertex count of `Draw` likewise. Arguments computed earlier in the same pass (e.g. GPU culling) get a "not checked on the CPU" note.
- **Background work.** `rhi::Device::submitAsync` / `finished` / `wait` (Vulkan: a separate command buffer and fence per submission, fences reused; other backends: immediately, synchronously). `FrameCapture::replayAsync` + `poll`; `replay` waits (tests, MCP). The window starts a replay only once the selection has stayed for 150 ms, does not wait for the GPU, and until it finishes shows the snapshot after the pass with "Replaying..."; the "before" slot starts after the "after" slot finishes. Copies are made once per pass and slot (for all commands of the pass), and later replays of that pass only refresh them from snapshots: changing the selection within a pass creates no GPU objects. Pixel history is a `PixelHistoryJob`: candidates from the tree without replay, one replay per submission (a small piece of work, far from the TDR limit), the texel read in the same submission, results appended as they come, a progress bar and "Cancel", memory = the copies of one pass. Range and histogram reads, PNG / EXR export and buffer bytes go through `submitAsync` (the result after 1–2 frames), without `waitIdle` while drawing the window.
- **Device loss.** The Vulkan backend checks for `VK_ERROR_DEVICE_LOST` at submissions and fence waits and reports it once through `rhi::diagnostics::deviceLost` (a log with the tool's current action, e.g. "Frame Debugger: replay of 'Bloom Down' up to command 12"), with `VK_EXT_device_fault` information (description, addresses, vendor codes) when the driver has the extension (enabled at device creation, queried only after a crash). If the action belonged to the Frame Debugger, `Library/FrameDebugger/device-lost.txt` is written, and after the next start the window shows once "The previous session ended with a GPU device loss during: ..." with the buttons "Disable automatic replay" (remembered in the settings) and "Close".
- **Guards in the window.** Event, pass, resource and snapshot indices from the capture are checked before access (the tree, details, pixel history, MCP tools); an object from outside the capture is used only after an identity check.
- **Synchronization.** Filling copies (copies, clears, `fillBuffer`) has barriers at the `AllTransfer` stage (clears are not the `Copy` stage in synchronization2), and the preview probe and replay buffer has a barrier before being written again.

**The stress test result after stage 1** (the same environment): `--stress` passes: 160 replays (0 failed), 452 previews, 165 texel reads, 0 validation errors, RHI object counters without leaks (textures 75 → 74, buffers 142 → 139, views 104 → 103), with an 8 MB memory limit and with a 1 B buffer limit (18 passes blocked with the "Replay anyway" option, all 18 replayed with zeros without errors). A replay within a pass (copies already exist): 15.7 ms on average; the first replay of a pass (copies for all its commands): 35.9 ms on average (it was 32.5 ms for copies up to the event), but in the window no longer with waiting on the UI thread.

## 7c. Pass groups and the frame tree

**Data, not the window's knowledge.** `RenderGraph::beginGroup(name)` / `endGroup()` and RAII `RGGroup scope(graph, "Bloom")` (nesting allowed at any depth) assign every pass added inside to the nearest group. A group is just a name and a parent index in the graph's array (`RGGroupInfo`; names kept between frames, so zero allocations after warm-up); a pass gets the group index and an occurrence number (`occurrence`: earlier passes with the same name in the same group). The data goes to `RGPassInfo` / `RGExecutionInfo::groups`, `CapturePass::group` / `CaptureGraph::groups`, to the profiler's GPU track (`profiling::GpuZoneKind::Group`: the span of the group's passes, without its own timestamps) and to debug labels in the frame's list (the group's `beginLabel` before the first pass that has it, `endLabel` after the last; RenderDoc and other tools see the same structure). A group open at `compile()` is a graph error (a log in debug builds), and so is `endGroup` without a group.

**Declarations in the renderer** (the only changes in renderer features, groups only): the frame phases in `SceneRenderer::renderView`: *Prepare* (skinning, VFX simulation, terrain upload), *Shadows*, *Environment* (sky, clouds, volumetric fog, water computations), *Depth and Screen Effects* (prepass, motion vectors, depth pyramid, SSGI, GTAO, SSR, contact shadows, VFX lights), *Opaque* (opaque, MSAA, sky background, clouds, colour history), *Atmosphere* (aerial perspective, fog, underwater, depth range), *Debug Views*, *Editor* (grid), *Transparent* (VFX copies, transparent), *Post-processing* (TAA, depth of field, motion blur, exposure, bloom, LUT, uber), *Output*; effect groups inside the features: *Sky*, *Clouds*, *Volumetric Fog*, *SSGI*, *GTAO*, *Depth Range*, *Motion Vectors*, *TAA*, *Exposure*, *Bloom*, *VFX*, *Water*, *Terrain*. Every renderer feature (C++ and C#) automatically gets a group named after its entry in the project settings (`SceneRenderer::runFeatures`); inside it can declare its own (`RGGroup` in C++, `using (ctx.Group("Outline"))` in C#). Group names, like pass names, are in English in the code and are not translated in the window.

**The tree model** (`me/render/CaptureTree.h`, without UI, tested in `frame_capture_tests`): capture graphs as roots → groups → passes → labels → render passes → commands. Consecutive passes with the same name under the same parent are collapsed into one node "Bloom Down ×5" with children "Bloom Down #1 … #5" (a comparison of names from the data: works the same way for every feature, also without declared groups). The label the graph puts around every pass is not a separate level. Group and repetition nodes sum the GPU time, the number of passes, draws and dispatches, and warnings (skipped snapshots, `Native`). Every node has a stable path key (`Scene view/Post-processing/Bloom/Bloom Down#2`), by which the window remembers expansion and selection between captures (previously the selection carried over only by pass name, which with repetitions landed on the first occurrence).

**The window** (`FrameDebuggerTree.cpp`): several graphs are the tree's roots (instead of a drop-down list above it); next to a node: the GPU time, a bar of its share in the frame's GPU time, the draw / dispatch count, the pass type letter in a theme colour and "!" for warnings; culled passes hidden (a "Culled" toggle), state commands behind a "State" toggle; "Expand all" / "Collapse all" / "Expand to selection"; a row context menu (show the render target, filter by resource, select entities, open in the profiler, copy the name / path, expand everything inside); a path bar above the details ("Scene view > Post-processing > Bloom > Bloom Down #3 > Dispatch 60x34", every element clickable); search also matches groups and outlines matches; a selected group shows a summary (time, share, the most expensive elements inside). Arrows: up / down through rows, right / left expands / collapses or goes to the parent.

**The GPU profiler**: the GPU track has groups as levels above the passes (`depth` = the row level, `kind` = pass / label / group; `.meprof` saves the kinds in the optional `gpuKinds`, older files load unchanged), and `profiler_record` (MCP) marks entries as `pass` / `label` / `group`.

## 7d. Navigation, tabs and preview

- **"Show" always leads to the target.** One navigation (`showTexture(resource, moment)`, `showBuffer(resource, buffer, offset)`, `showLiveTexture`) for the "Show" buttons in Resources, Pass, Pipeline state (set textures and buffers, render targets), the tree's context menu and double-clicking a resource name. It switches the tab (`ImGuiTabItemFlags_SetSelected`, also when "Show" was clicked in another tab in the same frame), sets the moment and the resource, briefly outlines the preview. Without a selected pass it chooses the last pass that wrote the resource (the "after the pass" moment), selects it in the tree and expands the way to it; a resource only from the start of the frame gets the "start of frame" moment. A texture read by a command (the button next to the binding) is shown "before the pass", a render target "after the command".
- **Tabs always available** (Textures, Pipeline state, Buffers, Pass, Resources, Pixel history); without a meaningful selection they show a short instruction instead of emptiness; Textures without a pass shows the state at the end of the frame.
- **Pinning** ("Pin" next to the texture choice): a pinned texture does not change when clicking in the tree, an unpinned one follows the selection as before; an explicit "Show" replaces even a pinned one.
- **Resource history**: above the preview, a bar of write moments (the start of the frame and every pass that wrote the texture; the current one highlighted; a tooltip with the full path) and a "movie-like" slider over those passes; readers and writers in Resources are clickable links to passes; hovering over a resource name (Resources, Pass, the texture list, bindings and render targets in Pipeline state) shows a tooltip with the size, format, kind and a thumbnail (a separate 160 px `TexturePreview`, recorded in the next frame).
- **Keys**: over the preview ← / → the previous / next command visible in the tree, Ctrl+← / → the previous / next pass that wrote the texture, Home / End the first / last; R / G / B / A channels, F fit, 1 one texel per pixel. In the tree ↑ / ↓ through rows, ← / → collapses / expands or goes to the parent. F11 in the window and **Ctrl+F11 in the whole editor** (opens the window and captures; no collision: Ctrl+0…9, Ctrl+P / B / R, F2 / F5 / F6 / F7 and the client's F9 are taken), a **Capture** button in the scene view toolbar (`EditorPackage::drawSceneToolbar`).
- **Preview**: options in two rows (texture choice, pinning, moment, replay, comparison; a collapsible "View" header: channels, mode, sRGB, mip / layer / sample, range, automatic range, exposure, "Fit", "1:1", PNG, EXR, histogram); a checkerboard under the image when the alpha channel is shown; both comparison previews share zoom and pan; tooltips explain "Moment", "Replay", comparison and difference.
- **Pipeline state**: format names (targets, depth, vertex attributes) instead of numbers, colour and alpha blending with the operation, collapsible sections (pipeline, resources, push constants, rasterization / depth / blending, vertex input, render targets), "Copy as text" (the path in the tree and the whole command state to the clipboard), a pipeline destroyed since the capture marked.
- **Capture warnings** in one line with a count ("warnings: N, skipped snapshots: M"), expandable to a list of reasons with counters. The capture memory limit moved from the bar to **Edit > Preferences > Profiler** (a new extension point `EditorPackage::drawPreferences`) with quick access in the window's "..." menu.
- **The empty state**: a large "Capture frame" button, three "how to start" steps, shortcuts; below, as before, the graph of the last frame.
- **Window settings** remembered in the editor settings (`packageSettings("me.profiler").frameDebugger`): moment, comparison, the view to capture, state commands, culled passes, object selection, the "View" collapse, the tree width; replay: `frameDebuggerReplay`.
- **Translations**: all window texts through `tr` / `trf`, including command descriptions in the tree ("Draw … vertices x …", "Render pass …", "Barrier …"), preview modes and the pipeline state (topology, comparisons, culling, load / store, binding kinds): `packages/me.profiler/locales/pl.json`. Pass, group, resource and pipeline names come from the code and are not translated.

## 7e. Window performance

The display model is built once per capture (and when "State" / "Culled" change): the tree (`render::CaptureTree`), the text of every row (command descriptions computed in one walk over each pass with the state carried forward, instead of `stateAt` from the start of the pass for every command) and state checkpoints every 64 commands in every pass (`FrameDebuggerView::stateAt` computes from the nearest checkpoint: the Pipeline state tab, selection, menus). Search and filters (draw, dispatch, entity, resource) are recomputed only on change (search after a 150 ms pause in typing), the list of visible rows only when expansion, search or filters change; the tree is drawn with `ImGuiListClipper` (only rows in view). The editor's frame cost no longer depends on the capture size; measurements: [profiler-benchmark.md](profiler-benchmark.md), "Stage 4".

## 7f. Profiler: call tree, selection, toolbar

- **Functions** (replaces the "Hierarchy", "Inverted" and "Functions (samples)" tabs): a source toggle *Zones* / *C++ samples* and a mode toggle *Tree* / *List* / *Inverted*. The tree (`profiler::callTree`: a root per thread, zones merged by name path, so the same zone called from two places is two nodes; times summed over the frame range, self = total − children) has the same columns as before (calls, total, self, GC Alloc, max, % of frame with a share bar, source), sorting within a parent, "Expand the most expensive path"; recomputed only when the range changes (or on new recording frames). The list and the inverted view work as before.
- **The timeline**: clicking a zone = selection (an outline) and a details panel under the timeline (time, % of frame, thread, argument, GC Alloc, source, callers and callees in this frame) and selecting the same zone in Functions; double-click = zoom to the zone (on empty space: the whole frame); Ctrl+click = source; clicking a thread name collapses the track to top-level zones; empty threads have no track; ← / → the previous / next frame. GPU zones: a click selects and shows details (graph, the pass the label lies in, the clock method); a capture in the Frame Debugger only from the "Open in Frame Debugger (captures a new frame)" button in the details or from the context menu, not on a plain click. Pass groups are levels above the passes on the GPU track (lighter).
- **The frame chart**: a click chooses a frame, dragging selects a frame range for the tables (instead of a slider; the number of frames "back" remains as a number field when there is no range; "Clear range"); a tooltip with a breakdown: main thread CPU, frame GPU, waiting (GPU, swapchain, present); markers for C# garbage collections (a triangle at the top) and spikes (a dot: over 2 × the average and +8 ms).
- **The toolbar**: recording (Record / Stop, Clear, the number of kept frames), the *File* menu (Open, Save, Export for Perfetto, Remote…), the *Options* menu (C++ sampling, deep C# profiling, the C++ editor command). Enabling deep C# profiling asks for confirmation (a script rebuild, a slowdown while recording); disabling rebuilds without asking.
- **Tabs**: Timeline, Functions, Comparison, Modules (with the selected frame's counters in a collapsible section instead of a separate "Counters" tab), Memory; an empty state with a "Record" button and a short instruction.
- **Theme colours**: track, chart and grid line backgrounds, texts, the waiting and selection colours from the editor theme's ImGui colours; zone hues still from the name, but with brightness and saturation chosen for the theme (light / dark), state colours (good / warning / bad) in versions for both themes.

## 7g. Tests and documentation (stage 6)

- `build.bat test` runs `frame_capture_tests --stress`: coverage (names, labels, no native commands, GPU times), pass groups (`testCaptureGroups`: every pass has a group, "Bloom Down" collapsed into a repetition, the GPU track has group zones), the tree model on a synthetic capture (`testCaptureTree`: keys, repetitions, sums, an unclosed group as an error in debug) and the stress test in sampled mode (up to 24 events per pass; `--stress-full`: every command and 100 captures). On llvmpipe in Debug the stress test alone takes about 5 min 20 s, on a GPU in Release a few seconds. `engine_tests` checks `profiler::callTree` (merging by path, self time, threads as roots) and saving / reading `gpuKinds` in `.meprof`.
- There are no tests clicking through the windows ("Show" navigation, selection on the timeline): the editor has no UI test driver today besides `--self-test undo`. Checked manually in the editor under Xvfb (capture, the tree with groups, "Show" switching the tab, group search, a profiler recording, the Functions tab). A proposal is in the open issues.
- The manual (chapter 13): the new parts of the windows, replay safety, common problems (a replay with zeros, the device loss note, a pass without a group) and, for renderer feature authors, "Group passes" with a C++ (`RGGroup`) and C# (`ctx.Group`) example. The `me.profiler` package page: the view table by the new tabs, pass groups.

## 8. Open issues

- **Existing `render_tests --gpu` failures** (checked on a clean HEAD before this work, the same values): the GTAO test at a solid's edge (contact 0.176 vs 0.175 without AO, known from [rhi.md](rhi.md)) and the SSGI "sealed room" test (`ssgi_test.inl`: floor 0.481 vs 0.463 for the sky alone, the test expects < 0.75 ×). `build.bat test` does not run `render_tests --gpu`.
- **Snapshot memory with shadow maps.** The cascades (4 × 2048²) and the atlas (4096²) are 64 MB per snapshot each; in a scene with shadows they are copied at the start of the frame, after each cascade (a layer) and after the pass. At 1080p with every effect a capture exceeds 1 GB. The limit works (snapshots over it are skipped with a note), but better would be: copies per cascade instead of copying the whole array after the pass (assembled in the preview) and snapshots of large textures at a lower resolution (a downsampling shader, shared with the preview). Proposal: a shared "downsample" compute in `TexturePreview` used by `FrameCapture::snapshotTexture` after half the limit is exceeded.
- **The difference of two textures** works for 2D textures / arrays of the same size and format (`csDiffArray`); for 3D, MSAA and integer formats the comparison is side by side only.
- **Contact shadows on WebGPU**: the `csContactShadows` pipeline fails Dawn validation (texture `binding 2` declared as filterable, a non-filtering sampler); the error also exists in the baseline (`render_bench --rhi=webgpu --contact`). `frame_capture_tests` on WebGPU does not enable contact shadows. To be fixed in the effect (reading through `ME_LOAD`, as described for GTAO in [rhi.md](rhi.md)).
- **Pixel history**: the depth test, stencil and blend are described heuristically (the value did not change + the pipeline state), without per-fragment information (which triangle covered the pixel, whether the depth test rejected it). An exact answer needs a replay with an occlusion query on a 1×1 rectangle (`vkCmdBeginQuery` with a `scissor` on the pixel) or a shader that writes the primitive id; proposal: an RHI command for occlusion queries and a replay variant with a 1×1 scissor.
- **An object's wireframe** when previewing a draw call: needs a pipeline with `PolygonMode::Line` from the same shaders, and shader modules are destroyed right after the pipeline is created. Proposal: the registry keeps the shader code (SPIR-V) on devices with `Caps::frameCapture`, replay creates a pipeline variant with `polygonMode = Line` and a highlight colour. Today there is the before / after difference of a command instead (in red: what the draw drew).
- **Resources outside the graph without a snapshot before the pass** (e.g. VFX particle buffers written in "VFX Simulation" in previous frames): since stability stage 1 their copy in a replay gets the buffer's **current** contents (a note in the window), not the contents from the moment of capture; buffers without any known contents are zeroed or block the replay (indices, vertices, indirect arguments). Declaring them in the graph (`RGBuilder::readWrite` on an imported buffer) gives a full replay.
- **Samplers and query pools** have no records in `rhi::DebugRegistry` (created through the virtual `createSampler` / `createTimestampPool` without a wrapper), so replay does not check whether a set's sampler still exists. Renderers create samplers once at startup, so it does not happen today. Proposal: wrap `createSampler` in `rhi::Device` like the other objects (a record with a serial number) and check it in `prepareCopies`.
- **Textures outside the capture in the preview** (the "Show" button next to a material texture in the pipeline state): their layout is not known to the RHI, so the preview assumes `ShaderReadOnly`, and range reads / export are disabled for them. Proposal: tracking the last layout of persistent textures in the backend (a cost at barriers) or a copy through the graph in the capture frame for textures used by commands.
- **Synchronization hazards outside the Frame Debugger**: synchronization validation (`VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT`) reports in ordinary renderer frames (without a capture), among others, `WRITE_AFTER_READ` at layout transitions of `Normals`, `TAA History`, `Target Depth`, `Shadow Cascades`, `PRESENT_AFTER_WRITE` on the swapchain image and `WRITE_AFTER_WRITE` when readback buffers are written again (`Exposure Readback`, `Depth Range Readback`: a barrier only to `Host`). These are not tool errors (those were removed in stage 1), but errors of the graph's and the backend's barrier plan. Proposal: a separate task "synchronization validation in `render_tests --gpu`" with a fix of the barrier plan (read stages in the transitions' `srcStages`) and a `Copy → Copy` barrier before readback buffers are written again.
- **Thumbnails in the resource history bar**: the bar shows the moments' names, and a thumbnail appears in a tooltip on hover (one extra preview). Thumbnails of all moments at once would need a `TexturePreview` with many outputs (an output atlas or a pool of small textures); proposal: `TexturePreview::recordThumbnail(slot)` with an 8 × 128 px atlas.
- **A capture button in the game view toolbar**: the game view has no extension point for packages (`drawSceneToolbar` is only in the scene view); there is Ctrl+F11 and the button in the scene view toolbar (with a "Game view" choice in the window). Proposal: `EditorPackage::drawGameToolbar`.
- **The `frame_capture` MCP tool after starting with `--project`**: in a trial in the container a capture made through MCP was visible to `frame_debugger_inspect`, but not in the window (the window's button worked). To check whether the package's tools keep an instance from before the project was opened (`ToolRegistry`, `ProfilerEditor::registerTools`).
- **A GPU table with the group tree** in the profiler: the GPU track shows groups on the timeline, but there is no separate table of GPU times (passes / groups summed over the frame range) in the window (it is in the `profiler_record` MCP response). Proposal: a "GPU" mode in the Functions tab, a tree from `GpuZone::kind` and `depth`.
- **The cost of pass groups in Release on the reference machine**: the measurement in the container (Debug, llvmpipe) does not settle the ±3% CPU criterion (noise larger than the effect; p10 about +0.04 ms, [profiler-benchmark.md](profiler-benchmark.md), "Stage 6"). To be repeated: `render_bench` A/B alternating in Release (with groups and with `beginGroup` / `endGroup` disabled for the measurement). If the cost were visible: copying the group description to `RGExecutionInfo` only on change (a graph version counter) instead of on every execution.
- **Window interaction tests**: "Show" navigation, selection on the timeline and in Functions, dragging a range on the chart are checked manually. Proposal: a `--self-test frame-debugger` / `profiler` mode modelled on `--self-test undo`: the editor opens a test project, captures a frame, calls the window's actions through its methods (`showTexture`, `selectNode`, choosing a zone) and checks the state (the active tab, the selection, the path), without simulating the mouse.
- **The stress test as an MCP tool** (a manual run in the editor on the current scene): not done; the test is in `frame_capture_tests --stress`. Proposal: a `frame_debugger_stress` tool in `FrameDebuggerTools.cpp` that does the same on the window's current capture (replays in the background, successive events every frame) and returns a summary.
- **Development and release builds**: the engine does not distinguish game build kinds today. Instead of "on by default in development builds" the debug overlay has a project setting (*Debug HUD in builds*, off by default) and the `--debug-hud` option. Proposal: a build kind in the Build window (Development / Release) saved in `game.json`, on which the diagnostics defaults depend (the overlay, the remote profiler connection from stage 9, `--debug-markers`).
- **Statistics of several clients in the editor**: one metric set per process; with several clients in play mode the ping and entities show the first one. Proposal: a metric space per world (`perf::Scope` passed through `ClientHost`), with a client choice in the overlay.
- **Sampling on Linux** (the dedicated server): not done. Proposal: `perf_event_open` with stack sampling (`PERF_SAMPLE_CALLCHAIN`) or a `SIGPROF` signal to named threads and `_Unwind_Backtrace` in the signal handler (without allocations), symbols from `.debug` through `libdw` / `addr2line` when saving the recording.
- **C# code samples**: frames from the JIT are visible as `[unknown]` (DbgHelp does not know JIT code). Names would come from reading method maps from `DiagnosticsClient` (EventPipe, `MethodLoad` events) or `ICorProfiler`; today C# code is shown by deep profiling and zones.
- **Capturing a frame in a client build (F10, a file)**: the capture model holds handles to RHI objects of the process that made it (commands, pipelines, sets, snapshots as GPU textures), and the Frame Debugger window reads them live. A file needs an "offline" mode: saving the event tree, the pipeline state already resolved to names and values (reflection, object descriptions from the registry), snapshots read back on the CPU (with a size limit and downscaling of large textures) and a preview that loads this data into new textures in the editor; without replay. Proposal: `FrameCapture::serialize()` → `.mecap` (JSON + texture blocks), F10 and `--capture-frame N` in the client (a device with `frameCapture`), in the editor `FrameDebuggerView` with `CaptureSource::File`.
- **A "future feature" test in C#**: the stage 10 test adds a renderer feature in C++ (`frame_capture_tests`); C# features (`MultiEngine.Rendering.RendererFeature`) describe passes through the same `RenderContext` and the same graph, but an automatic test needs a .NET host with a GPU in one process (today only the editor and the client have one). Proposal: `frame_capture_tests --managed` loading `Engine.Managed` and a small test assembly with a C# feature (the same code as `ManagedModule` in the client).

## 9. The whole frame on the GPU, and even movement

`Stat::GpuFrame` spans the passes of the render graph, so the UI and the time between two frames were in no number: a game with "GPU 16.6 ms, CPU 1.2 ms" ran at less than 60 FPS and nothing said why. The Vulkan backend now writes four timestamps per frame: around the frame's commands and around the pass on the window's image. Between them lies the wait for that image, so it counts as idle and not as work. The first timestamp waits for everything before it, so frames do not overlap and *GPU whole frame* + *GPU idle* = *GPU frame to frame*, exactly.

- **Late values.** The times are read when the frame's slot comes around again, two frames later. `perf::setPast` writes them to the frame they belong to, in the ring and in a running benchmark, so a row of the CSV is one frame. A profiler recording keeps its counters as they come; the frame graph's tooltip looks two frames ahead.
- **Motion error** is *GPU frame to frame* minus the time step the game moved on by in that frame. It is not the time on the display: that would need `VK_KHR_present_wait` or a tool such as PresentMon. With V-Sync the display evens out small errors, without it they are what the player sees.
- **Presents.** `Stat::PresentInterval` is the time between the starts of two present calls, and the overlay's first line says how much neighbours differ, beside the same number for the frames. A run on a real card had even frames whose presents came in pairs (20 ms, then 4 ms), which no number of the engine showed. A driver may still present later than the call.
- **In words.** `perf::frameReport` (`me/core/FrameReport.h`) names the limit: the card, the processor, the display, the frame rate limit, or neither, when the card stands idle while the main thread waits.
- **Not measured**: WebGPU (its timestamps belong to passes), and what other programs or the driver do on the card between two frames; that is part of the idle time.

## 10. What every effect takes on the GPU

The client's third F3 view (`drawGpuCosts`, `me/render/FrameGraphs.h`) and metrics named `GPU: <view> / <stage> / <effect>` (`me/render/GpuCosts.h`), made from the render graph's pass times. The stages are the outermost pass groups and the effects the groups inside them, so a package's renderer feature is in the list without any code.

- **Times that add up.** A pass used to count from its own first timestamp (top of pipe) to its last (all commands). The first one is written while the passes before it still run, so work that overlapped was in two passes and their sum was more than the frame; and the wait for a pass's barriers was in none. Now a pass takes the time from the end of the pass before it in the same execution to its own end. `frame_capture_tests` checks that the parts, the UI and what is outside the passes are together the whole frame's own time (*GPU whole frame*). The Frame Debugger and the Profiler show the same times. What two passes did at once goes to the first one: the later one is only charged for what it made the frame longer.
- **Inside a pass** only where it asks for it (`RGBuilder::costPerLabel`: the shadow pass, cascades and lamps). Timestamps at every label would stop the card from overlapping the work between them, so the passes of the opaque surfaces are not split, and what one shader works out (lamps, shadow reading, probes) cannot be told apart by time at all.
- **Late values** go to their frame with `perf::setPast`, as the whole frame's. A part that a frame did not draw is 0 in it: a metric keeps its last value, so a camera that draws every fourth frame, or is gone, would have cost the same in all of them.
- **Costs nothing when nobody looks**: the parts are kept only while `GpuCosts::want()` is called every frame or a benchmark runs.
- **Not measured**: uploads that are submitted beside the frame (part of the idle time), and on WebGPU the whole frame.

What else was misleading in the overlay, found with it: the corner, the headline and the legend averaged over 60, 256 and 1024 frames and showed three frame rates at once (now the last second everywhere); the wait of a frame generator's library counted as the game's work; two executions of a graph with the same label in one frame had the first one's times. Two things a player feels were in no number of it: the input delay, and a camera that moves less often than the game draws. Both are in the lines over the graphs now.
