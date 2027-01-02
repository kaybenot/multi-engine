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
| *Wait: frame limit* large | the game's frame rate limit holds the frame (`DisplaySettings.FrameRateLimit`, Project Settings → Player): there is time to spare |
| *GPU frame* close to the frame time | the GPU is the limit: the GPU track and the Frame Debugger tell which pass |
| spikes, the average fine | `Performance.Watch("...")` on suspicious zones and `Performance.SpikeDetected`: every spike names the zones and time metrics that took long in that frame |

The ready-made overlay (Package Manager → UI → Samples → **Performance Overlay**, tutorial *Your own performance overlay*) shows all of this under a key, also to players of a build when the project allows it (Project Settings → Player → *Debug HUD in builds*, or `--debug-hud`).

Comparing versions: `--benchmark 30 results.csv` on the client or the dedicated server records every frame for 30 seconds, writes them and quits; `results.summary.csv` has the average, percentiles and 1% low of every statistic and metric.

## 2. The Profiler: where the time goes

Window → Analysis → **Profiler** (Ctrl+7) → **Record**, play, **Stop**. The toolbar: recording (Record / Stop, Clear, how many frames to keep), the **File** menu (Open, Save, Export for Perfetto, Remote…) and **Options** (C++ sampling, deep C# profiling, the C++ editor command).

- **Frame graph**: click picks a frame, **drag selects a range of frames** for the tables (*Clear range* goes back to one frame). *Frame time in parts* in the list above it splits every bar into the game's work, drawing and the waits. The tooltip splits a frame into main-thread CPU, GPU and waiting, with the GPU's idle time and the motion error; a triangle at the top is a C# garbage collection, a dot a spike (over twice the average). ← / → go to the previous and next frame.
- **Timeline**: zones per thread for the selected frame. **A click selects a zone** and shows its details under the timeline (time, % of the frame, thread, text or number, C# memory, file and line, callers and callees in this frame); the same zone is selected in the Functions tab. A double click zooms to the zone (on empty space: the whole frame), Ctrl+click opens the source (C# scripts in the code editor, C++ in the editor from the Options menu). A click on a thread's name collapses its lane to the top-level zones. Waiting (for the GPU, the swapchain, present) is grey. Under the threads, **GPU** tracks per render graph: the groups of passes (*Shadows*, *Post-processing* › *Bloom*…), the passes and the labelled groups inside passes, on the CPU's clock. A click on a GPU zone shows its details; capturing the frame in the Frame Debugger only happens from the button in the details or the context menu.
- **Functions**: the call **Tree** of the range of frames (a zone called from two places is two nodes; total and self time, calls, GC Alloc, max, % of the frame with a bar; sorting within each parent; *Expand the most expensive path*), the **List** (every zone once, with its callers and callees) and **Inverted** (from self time upwards). Source: *Zones* or *C++ samples*. **Search**, the *> X ms* threshold and **Next slowest** find what matters.
- **Compare**: two ranges of frames, or this recording against a saved one, zone by zone.
- **Modules**: the counters, grouped by the packages that register them (Rendering, Memory, Network, Physics, Navigation, Audio, Animation, Assets, UI, Scripts, and any package of yours), as charts over the frames; the times of a module stack up. The collapsible *Counters of the selected frame* section shows the values of the selected frame.
- **Memory**: **Take snapshot**: GPU heaps with their budgets, every texture and buffer with its name, size and the code that made it, totals by kind and by creator, the render graph's pool, the C# heap, the process. Take two to see what appeared, went or grew.
- **C++ sampling** (Windows, Options menu): while recording, the engine's threads' call stacks a thousand times a second; in Functions the *C++ samples* source lists every C++ function by self and total time and the zone it was in, even where nobody wrote a zone. Symbols come from the PDB files next to the engine.
- **Deep C# profiling** (Options menu, asks first): the game's scripts are rebuilt with a zone in every method, so the timeline shows all of your C# code. It slows the scripts down a lot while recording and never goes into a game build; turn it off for normal work.

Game builds: a client records with **F9** into `Profiles/client-*.meprof`, a dedicated server with `--profile [seconds]`; open the files with *Open...*. With `--remote-profiler` (or Project Settings → Player → *Remote profiler in builds*) the editor's **Remote...** records a running client or server on this computer and reads its statistics (the token is printed when the game starts).

**Input delay.** When the graphics card is the limit, a game client first waits until the card has caught up and only then reads the mouse, the keys and the gamepads, so that a picture shows input that is as new as possible. The time from reading the input until the card has finished the picture made from it is the metric *Input to picture* (`--benchmark`, Profiler); it has a value only while the card is the limit. `--low-latency 0` on the command line reads the input before the wait instead, to compare. With frame generation its library does the waiting.

On Windows a frame is also handed to the graphics card only when the card is done with the one before: otherwise the driver may show two pictures at once and then none for two frames, which looks like half the frame rate although the frame times are even. Meshes and textures that arrive while the game runs go to the card together with the next frame for the same reason. The driver needs the card for another moment to hand over the finished picture, so the next frame comes at least a millisecond after the end of the one before, with and without vertical sync. That costs a few FPS when the card is the limit (at most a sixth of a frame, in games with hundreds of FPS) and nothing otherwise. `--low-latency 3` leaves out that millisecond, `--low-latency 2` both, and `--low-latency-pause <microseconds>` sets another length, to compare on a card where pictures still come in pairs. With `--low-latency-key` **F8** goes through the modes (0 to 4) while the game runs, with the current one on the screen.

**F3** in a game build opens the client's debug overlay: the game's name, where it plays, the FPS (with [frame generation](upscaling.md) the drawn and the shown ones), and what draws it ([graphics hardware](graphics-hardware.md)). Otherwise the build shows none of it; Project Settings → Player → *Name and FPS in builds* keeps the line with the name and the FPS in the corner all the time.

**F3 again** adds graphs of the frames and says what the frame rate is limited by, and **a third press** [what every effect takes on the graphics card](#what-every-effect-takes-on-the-graphics-card). A fourth press hides everything. In the editor: Play Settings → *Frame time graphs (Game view)* and *Cost of every effect on the GPU (Game view)*; the graphs' frames are then the editor's.

| Graph | What it shows |
|---|---|
| **Frame time** | the last 1024 frames, the same ones the 1% low is made from. A bar is the longest of four frames, so no long frame is left out; the slowest 1% are red, and a line marks the 1% low |
| **CPU** | the last 256 frames, one bar each: the main thread's frame: the game's work, drawing, then the waits for the graphics card, for the display and for the frame rate limit |
| **GPU** | the same frames on the graphics card, from its end of the frame before to its end of this one: the scene, the UI, and the time it stood idle |
| **Motion error** | how far the movement in each picture is from the time that really passed. The game moves everything by its time step; when the card finishes the pictures at other intervals, an even movement looks jerky although the FPS are high. Bars near 0 are good |

Why a card that takes 16.6 ms does not always make 60 FPS: *GPU frame* counts the scene's passes only. The UI comes on top, and between two frames the card may stand idle, because the next frame came late, because it waits for the display, or because it works for other programs. The graph and the metrics `Stat.GpuTotal`, `Stat.GpuUi`, `Stat.GpuIdle` and `Stat.GpuInterval` have all of it: total + idle = interval, and on average that is the frame time. On WebGPU these times are not measured.

More metrics for recordings and `--benchmark`: `Stat.TimeStep`, `Stat.MotionError`, *GPU queue* (from sending a frame to the card's first work on it), *Camera turn (degrees)* and *Camera move (m)*, the camera's movement in each frame.

The lines over the graphs, with the numbers of the last second (the corner has the same ones):

- **The last second**: FPS, how much a frame's length differs from the one before (*neighbours differ*), and the same for the time between two *presents*, when a picture is handed to the display (`Stat.PresentInterval`). Even frames with uneven presents mean that the pictures come in pairs: the FPS are high and the game still does not look smooth. When the display really shows a picture is not measured; [PresentMon](https://github.com/GameTechDev/PresentMon) can tell on Windows.
- **Limit**: what keeps the frame rate from being higher, and *input to picture*, the input delay described above. A game can feel slow at 100 FPS because of it, and no graph of frame times shows that.
- **The camera stood still in N of M frames**, only when it does: the camera moves less often than the game draws, for example because it is moved in the server's ticks. The graphs are even and the FPS high, and the game still looks like one with a low frame rate. Move the camera in the client's `OnTick`, which runs every frame ([input and cameras](input-and-cameras.md)).
- **The last N s**: the 1% low and the longest frame of the frames in the first graph.
- **Red, the slowest 1%**: by how much those frames are longer than the others, and which part of the frame that is.

### What every effect takes on the graphics card

The third press of **F3** lists the stages of the picture in the order they are drawn, with the effects in each: the average of the last second in milliseconds per frame, and the longest time in it. The lines add up to the whole frame of the graph *GPU*:

- A pass counts from the end of the pass before it to its own end, with what the card had to wait for before it. Nothing is counted twice when the card works on two passes at once.
- **Shadows** are apart into the sun's cascades and the lamps' shadows. Other cameras (render textures, mirrors, reflection probes) have a line each.
- **Outside the passes**: copies and the game's UI drawn into textures. **UI on the screen**: the game's UI and this overlay itself.
- Uploads of meshes and textures while the game loads something run beside the frames and are part of the idle time.
- What a surface's shader works out while it draws is in *Surfaces and their light*: the light of lamps, reading shadows, light probes and lightmaps. The card cannot time these apart. To see what one of them takes, turn it off and compare.
- Effects under 0.04 ms are left out; their stage still counts them.

Measuring this costs next to nothing, and only while the list is shown. The same numbers are columns of `--benchmark` files (`GPU: Game / Post-processing / Bloom`), and code can read them with `Performance.Find` while the list is shown or a benchmark runs. On WebGPU the parts are measured only where the browser allows it, without the whole frame.

With V-Sync or another frame limit all of these times can be higher than without one, at the same FPS: a graphics card with time to spare lowers its clocks, and the same work takes longer. Compare times of the card with V-Sync off and no frame rate limit.

Your own zones: `using (Profiler.Zone("AI: paths")) { ... }` in C# (`.Arg(text)` / `.Arg(number)` adds a value), `ME_PROFILE_SCOPE("Name")` in C++. A metric of your own goes everywhere at once: `Performance.Metric("AI", Unit.Milliseconds)` is a zone in recordings, a counter in the Modules view, a value in the statistics and a series a `Chart` can bind to by name.

## 3. The Frame Debugger: the frame step by step

Window → Analysis → **Frame Debugger** → **Capture**: the next frame of the Scene or the Game view. Shortcuts: F11 in the window, **Ctrl+F11** anywhere in the editor, the camera button on the Scene view's toolbar.

- **The tree**: every graph (Scene view, Game view, previews) is a root, under it the groups of passes the renderer declares (*Prepare*, *Shadows*, *Opaque*, *Post-processing* › *Bloom*…, each renderer feature under the name of its entry), the passes (those the graph culled hidden or grey: the *Culled* box), labelled groups, render passes and every command: draws with the object, mesh and material they draw, dispatches, copies, clears. Passes of the same name in a row are collapsed ("Bloom Down ×5"). A row has the GPU time with a bar of its share of the frame, the number of draws and dispatches, the colour of the pass type and a warning sign (a skipped snapshot, native commands). Search matches groups too; the context menu: expand / collapse all, expand to the selection, copy the path. The path bar above the details ("Scene view › Post-processing › Bloom › Bloom Down #3") goes to any ancestor. Expanded nodes and the selection survive a new capture of the same scene. Selecting a group shows its summary (passes, time, the most expensive ones inside).
- **Navigation**: every texture and buffer in the details, the pipeline state and the resources has a **Show** link (a double click works too): it switches to the Textures or Buffers tab with that resource. A resource can be **pinned** (*Pin*) to stay in the preview while you step through commands; the strip under the preview steps through the passes that wrote the texture (Ctrl+← / Ctrl+→, Home / End). Preview keys: R / G / B / A channels, F fit, 1 one-to-one; hovering a thumbnail shows it larger.
- **Textures**: any texture of the frame before or after any step: channels, value range (automatic with a histogram, or your own), exposure, mip, layer, cube face, 3D slice, depth with its range, modes the texture declares (normals, motion vectors, shadow atlases as tiles, SH lighting), a checkerboard under transparency, the exact value under the cursor, zoom with a pixel grid, the difference of two moments or two textures, export as PNG or EXR.
- **Replay**: selecting any command shows the render targets exactly after it (Vulkan). Replay runs in the background (a moment after the last click), so stepping quickly with the arrow keys does not block the window. *Show what this draw drew* highlights its pixels. **Pixel history**: a click on a pixel starts a background job with progress and *Cancel*; the result lists every command that wrote the pixel, with its value after each and whether it changed.
- **Pipeline state**: shader (with a link to the Shader Graph or VFX Graph asset), vertex input, bindings per set with their names from the shaders and a preview of each resource, push constants and uniform buffers by field, blend (colour and alpha, operations) / depth / stencil / raster state, viewport, scissor, targets with format names; collapsible sections, *Copy as text*. **Buffers** as a table with their layout or raw.

The capture keeps copies of what each step wrote, so it can take a second and a lot of GPU memory. The memory limit and how many captures to keep are set in the Preferences (Profiler section) or in the window's "..." menu; larger textures are skipped with a note. The capture's warnings fit on one line under the toolbar and expand on a click. On WebGPU there is no replay (every step's snapshot is still there). When the editor runs under RenderDoc, *Capture in RenderDoc* records the same frame there, with the engine's pass and group labels and object names.

**Safe replay.** Replay works on copies, never on the game's resources. Buffers and textures whose contents the capture does not have (the memory limit) are zeroed; a pass that uses such a buffer as indices, vertices or the arguments of an indirect draw / dispatch is not replayed without asking: the window says why and lets you replay it with zeros (*Replay anyway*). Indirect arguments are checked on the CPU before a replay. If the driver still loses the device, the log names the tool's last action (and the `VK_EXT_device_fault` information when the driver has it), and the next time the window opens it shows a note with a *Turn automatic replay off* button.

## 4. AI assistants

The editor's MCP tools: `profiler_record` (a few seconds and a summary), `profiler_start` / `profiler_stop`, `performance_stats`, `frame_capture` and `frame_debugger_inspect`. An assistant can find the most expensive zones, GPU passes and functions and describe any pass of a captured frame.

## For authors of renderer features: make your pass readable in the Frame Debugger

The Frame Debugger and the GPU track know nothing about any feature: they read the render graph, the RHI command list and the names of RHI objects. A new pass appears by itself; these make it easy to read:

- **Name everything you create**: `RGTextureDesc` / `graph.createTexture("SSGI Trace", desc)`, `rhi::TextureDesc::name`, `rhi::BufferDesc::name`, pipelines (`name` in the pipeline description, and `asset` when it comes from a Shader Graph or VFX Graph asset: the window then links to it), pipeline layouts. The coverage test (`frame_capture_tests`, part of `build.bat test`) fails the build when a pass, resource or pipeline has no name.
- **Group your passes**: each renderer feature (an entry in the Project Settings) already has a group named after its entry; when you add several passes that do one thing, put them in a group of their own. A group is a node of the Frame Debugger's tree, a span on the profiler's GPU track (the time from the first to the last pass inside) and a label in RenderDoc. Groups nest and cost nothing in the frame (a name and an index). Passes of the same name in a row (`Blur` in a loop) are collapsed by the tree into "Blur ×4" with `#1`…`#4` inside: do not number the names yourself.

  ```cpp
  void record(RenderContext& ctx) override {
      RGGroup outline(ctx.graph(), "Outline");           // until the end of the block
      ctx.drawRenderers("Outline Mask", ...);
      for (int i = 0; i < 4; ++i) ctx.fullScreen("Outline Blur", ...);   // "Outline Blur ×4"
      ctx.fullScreen("Outline Composite", ...);
  }
  ```

  ```csharp
  public override void Record(RenderContext ctx)
  {
      using (ctx.Group("Outline"))
      {
          ctx.DrawRenderers("Outline Mask", mask);
          ctx.FullScreen("Outline Blur", blur, maskTexture, ctx.CameraColor);
      }
  }
  ```

  A group left open is an error: debug builds log it, and `compile()` closes it. The coverage test warns about a pass outside every group.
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
| C# systems take much longer than expected | the scripts may be compiled without optimizations: `dotnet build` does that by itself, the editor asks for optimized code (`Library/Engine.props`). Look for `<Optimize>false</Optimize>` in the project's files and build the scripts again. Without the editor: `dotnet build -c Release` |
| the capture skips large textures | the capture memory limit (Preferences → Profiler or the window's "..." menu; default 1.5 GB) |
| a pass "does not replay", the window offers *Replay anyway* | an index, vertex or indirect argument buffer did not fit in the memory limit: raise the limit or replay with zeros (the image may be empty) |
| a note about a lost device when the window opens | the previous session lost the GPU device while a tool was working; the note names the last action. Turn automatic replay off if it happens again, and report that description |
| a pass has no group, it sits right under the graph | a renderer feature adds passes outside `RGGroup` / `ctx.Group`; see *Group your passes* above |
| the overlay is not in a game build | Project Settings → Player → *Debug HUD in builds*, or start the game with `--debug-hud` |
