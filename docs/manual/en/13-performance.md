# Finding performance and rendering problems

What makes a frame slow, what the GPU draws and in which order, why a pixel has the wrong color. The tools, from the quickest look to the deepest: the performance statistics and overlays in the game, the Profiler (CPU, GPU, modules, memory, sampling), the Frame Debugger (a frame step by step). Technical details and measurements: `docs/design/profiler-frame-debugger.md` and `docs/design/profiler-benchmark.md` in the engine's repository.

## 1. A quick look: is it the CPU, the GPU, or waiting?

Every process (the editor, a game client, a dedicated server) keeps the last 1024 frames of its [performance statistics](api:Performance) all the time, at about 0.1 µs per frame: frame time, FPS, CPU of the main thread, GPU of the frame, waiting for the GPU / the swapchain / present, draw calls, triangles, memory (C#, GPU, the process), garbage collections, ping, jitter, packet loss, the server's tick time and rate.

Show them in the game with a few lines (a [debug HUD](package:me.ui) needs no UI document):

```csharp
DebugHud.Value("FPS", Performance.Stats(Stat.Fps, 60).Average);
DebugHud.Graph("Frame", Stat.FrameTime, ChartKind.Bars, max: 33.3f, warn: 16.7f, bad: 33.3f);
DebugHud.Metric(Stat.CpuMain);
DebugHud.Metric(Stat.GpuFrame);
DebugHud.Metric(Stat.WaitGpu);
```

| What you see | What it means |
|---|---|
| *CPU main thread* close to the frame time, *Wait: GPU* near 0 | the CPU is the limit: the Profiler's timeline tells which part |
| *Wait: GPU* or *Wait: swapchain* large | the CPU waits: the GPU is the limit, or vsync holds the frame (frame time = the display's refresh) |
| *GPU frame* close to the frame time | the GPU is the limit: the GPU track and the Frame Debugger tell which pass |
| spikes, the average fine | `Performance.Watch("...")` on suspicious zones and `Performance.SpikeDetected`: every spike names the zones and time metrics that took long in that frame |

The ready-made overlay (Package Manager → UI → Samples → **Performance Overlay**, tutorial *Your own performance overlay*) shows all of this under a key, also to players of a build when the project allows it (Project Settings → Player → *Debug HUD in builds*, or `--debug-hud`).

Comparing versions: `--benchmark 30 results.csv` on the client or the dedicated server records every frame for 30 seconds, writes them and quits; `results.summary.csv` has the average, percentiles and 1% low of every statistic and metric.

## 2. The Profiler: where the time goes

Window → Analysis → **Profiler** (Ctrl+7) → **Record**, play, **Stop**.

- **Timeline**: zones per thread for the selected frame. A zone shows its file and line (Ctrl+click opens the source: C# scripts in the code editor, C++ in the editor set in the preferences), its text or number (the asset being loaded, how many entities a query matched) and the C# memory allocated in it. Waiting (for the GPU, the swapchain, present) is grey. Under the threads, **GPU** tracks per render graph: every pass and the labelled groups inside passes (shadow cascades, atlas tiles, VFX systems) on the CPU's clock; click one to open that pass in the Frame Debugger.
- **Hierarchy** and **Inverted**: the zones of a range of frames by total or self time, with GC Alloc; a selected zone lists its callers and callees. **Search**, the *> X ms* threshold and **Next slowest** find what matters. **Compare**: two ranges of frames, or this recording against a saved one, zone by zone.
- **Modules**: the counters, grouped by the packages that register them (Rendering, Memory, Network, Physics, Navigation, Audio, Animation, Assets, UI, Scripts, and any package of yours), as charts over the frames; the times of a module stack up.
- **Memory**: **Take snapshot**: GPU heaps with their budgets, every texture and buffer with its name, size and the code that made it, totals by kind and by creator, the render graph's pool, the C# heap, the process. Take two to see what appeared, went or grew.
- **C++ sampling** (Windows): while recording, the engine's threads' call stacks a thousand times a second; **Functions (samples)** lists every C++ function by self and total time and the zone it was in, even where nobody wrote a zone. Symbols come from the PDB files next to the engine.
- **Deep C# profiling**: the game's scripts are rebuilt with a zone in every method, so the timeline shows all of your C# code. It slows the scripts down a lot while recording and never goes into a game build; turn it off for normal work.

Game builds: a client records with **F9** into `Profiles/client-*.meprof`, a dedicated server with `--profile [seconds]`; open the files with *Open...*. With `--remote-profiler` (or Project Settings → Player → *Remote profiler in builds*) the editor's **Remote...** records a running client or server on this computer and reads its statistics (the token is printed when the game starts).

Your own zones: `using (Profiler.Zone("AI: paths")) { ... }` in C# (`.Arg(text)` / `.Arg(number)` adds a value), `ME_PROFILE_SCOPE("Name")` in C++. A metric of your own goes everywhere at once: `Performance.Metric("AI", Unit.Milliseconds)` is a zone in recordings, a counter in the Modules view, a value in the statistics and a series a `Chart` can bind to by name.

## 3. The Frame Debugger: the frame step by step

Window → Analysis → **Frame Debugger** → **Capture** (F11 in the window): the next frame of the Scene or the Game view.

- **The tree**: graphs (Scene view, Game view, previews), their passes in order (culled ones grey) with GPU times, labelled groups (cascades, atlas tiles, VFX systems, terrain uploads), render passes and every command: draws with the object, mesh and material they draw, dispatches, copies, clears. Filters: draws only, dispatches only, a resource, a material or the entity selected in the Hierarchy; arrow keys move through it. Selecting a draw selects its entity.
- **Textures**: any texture of the frame before or after any step: channels, value range (automatic with a histogram, or your own), exposure, mip, layer, cube face, 3D slice, depth with its range, modes the texture declares (normals, motion vectors, shadow atlases as tiles, SH lighting), the exact value under the cursor, zoom with a pixel grid, the difference of two moments or two textures, export as PNG or EXR.
- **Replay**: selecting any command shows the render targets exactly after it (Vulkan); *Show what this draw drew* highlights its pixels. **Pixel history**: click a pixel to list every command that wrote it, with its value after each and whether it changed.
- **Pipeline state**: shader (with a link to the Shader Graph or VFX Graph asset), vertex input, bindings per set with their names from the shaders and a preview of each resource, push constants and uniform buffers by field, blend / depth / stencil / raster state, viewport, scissor, targets; **Buffers** as a table with their layout or raw.

The capture keeps copies of what each step wrote, so it can take a second and a lot of GPU memory; *MB limit* caps it (larger textures are skipped with a note). On WebGPU there is no replay (every step's snapshot is still there). When the editor runs under RenderDoc, *Capture in RenderDoc* records the same frame there, with the engine's pass labels and object names.

## 4. AI assistants

The editor's MCP tools: `profiler_record` (a few seconds and a summary), `profiler_start` / `profiler_stop`, `performance_stats`, `frame_capture` and `frame_debugger_inspect`. An assistant can find the most expensive zones, GPU passes and functions and describe any pass of a captured frame.

## For authors of renderer features: make your pass readable in the Frame Debugger

The Frame Debugger and the GPU track know nothing about any feature: they read the render graph, the RHI command list and the names of RHI objects. A new pass appears by itself; these make it easy to read:

- **Name everything you create**: `RGTextureDesc` / `graph.createTexture("SSGI Trace", desc)`, `rhi::TextureDesc::name`, `rhi::BufferDesc::name`, pipelines (`name` in the pipeline description, and `asset` when it comes from a Shader Graph or VFX Graph asset: the window then links to it), pipeline layouts. The coverage test (`frame_capture_tests`, part of `build.bat test`) fails the build when a pass, resource or pipeline has no name.
- **Group commands with labels** in passes that do several things: `cmd.beginLabel("Cascade", i, color)` / `cmd.endLabel()` or `rhi::ScopedLabel`. Each group is a node of the tree, a zone on the GPU track (timed on its own while the profiler records) and an event group in RenderDoc. Labels cost nothing when no tool listens.
- **Say how to show a texture**: `TextureDesc::visualize` / `RGTextureDesc::visualize` (`HdrColor`, `Depth`, `DepthReversed`, `NormalsView`, `NormalsWorld`, `MotionVectors`, `ShYCoCg`, `TileAtlas`, `Mask`, `Integer`). The preview then shows it that way with no code in the debugger.
- **Tag draws with what they draw**: `if (cmd.capturing()) cmd.objectTag(mesh, material, entities, text)` before a draw: the tree shows names and selecting the draw selects the entity. Outside a capture the call returns at once.
- **Declare what you use** in the graph (`RGBuilder::read` / `write`, imported resources), also for buffers kept between frames: the capture copies them before your pass, so replaying it starts from the right contents.
- **Avoid `Op::Native`** (a raw Vulkan callback): its inside is invisible to the debugger and to WebGPU. Only the places listed in the coverage test may use it.

A metric of your feature (`perf::metric("MyFeature: probes", ...)`, group = your package) shows in the Modules view, the statistics and `Chart` bindings without anything else.

## Common problems

| Problem | Cause and what to do |
|---|---|
| no GPU track | the device has no timestamp queries (some WebGPU adapters, D3D11); the tooltip of an empty timeline says so |
| GPU zones a little early | without calibrated timestamps (WebGPU, drivers without `VK_EXT_calibrated_timestamps`) GPU times are placed from the moment of submit; the tooltip names the method |
| *Functions (samples)* lists `[unknown]` | code without symbols: C# compiled by the JIT, drivers. C# code shows with deep profiling |
| the capture skips large textures | the *MB limit* of the Frame Debugger (default 1.5 GB) |
| the overlay is not in a game build | Project Settings → Player → *Debug HUD in builds*, or start the game with `--debug-hud` |
