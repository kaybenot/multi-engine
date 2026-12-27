# Profiler

Records what the engine does every frame - in the editor, in Play mode's server and clients, and in game builds - and shows where the time and the memory go; the Frame Debugger shows a frame step by step. How to use both to find a problem: the manual's chapter *Finding performance and rendering problems*.

| View | What it shows |
|---|---|
| **Frame graph** | the frames as bars (time, time split into work and waits, or any counter); click picks a frame, dragging selects a range for the tables; the tooltip splits CPU / GPU / waiting and has the GPU's idle time and the motion error; marks for C# garbage collections and spikes |
| **Timeline** | every frame as nested zones per thread (server tick, network, gameplay, each C# system, rendering passes, waiting for the GPU / vsync), with their file and line, text or number and C# allocations; a click selects a zone and shows its details, a double click zooms to it; **GPU** tracks per render graph with the renderer's groups of passes, the passes and labelled groups on the CPU's clock (the details of a pass open it in the Frame Debugger) |
| **Functions** | the call tree of a range of frames (total, self, calls, GC Alloc, max, % of the frame), a flat list with callers and callees, or inverted; from zones or from *C++ sampling* (Windows: every C++ function of the engine's threads, symbols from the PDB files); search, threshold, the slowest frames |
| **Compare** | two ranges of frames, or two recordings, zone by zone |
| **Modules** | the groups packages register their metrics in (rendering, memory, network, physics, navigation, audio, animation, assets, UI, scripts, your packages), as charts; the counters of the selected frame |
| **Memory** | snapshots: GPU heaps and budgets, every texture and buffer by name, size, kind and creator, the render graph pool, the C# heap, the process; comparison of two |
| **Frame Debugger** (own window, Ctrl+F11) | a captured frame as a tree of graphs, groups of passes, passes, labelled groups and commands with GPU times; textures before and after each step (Show links, pinning), pipeline state, buffers, replay to any command in the background, pixel history; *Capture in RenderDoc* when the editor runs under it |

Zones cost one check of a global pointer while nothing records. The engine's [performance statistics](api:Performance) (frame time, CPU, GPU, waits, memory, network, metrics of packages and games) are always on, also without this package; a recording gets them as counters.

## Usage example

**In the editor:** Window → Analysis → **Profiler** (Ctrl+7) → **Record**, use the editor or press Play, then **Stop**. Click a frame in the graph to inspect it. *File → Save...* keeps the capture as `.meprof`; *Export for Perfetto...* writes a Chrome trace for [ui.perfetto.dev](https://ui.perfetto.dev) or `chrome://tracing` (with the GPU track as a process of its own). *C++ sampling* and *Deep C# profiling* in the *Options* menu add the call stacks of C++ code and a zone in every method of the game's scripts.

**In game builds:** a client records with **F9** (press again to stop) into `Profiles/client-*.meprof`; a dedicated server with `--profile [seconds]` into `Profiles/server-*.meprof`. With `--remote-profiler [port]` (or Project Settings → Player → *Remote profiler in builds*) the editor's **Remote...** records the running game and reads its statistics; it listens on this computer only and needs the token the game prints at start. `--benchmark <seconds> <file.csv>` writes every frame's statistics and quits.

**Your own zones in C#** - every system's `OnTick`, handlers and events are timed already (with the C# memory they allocate); time the parts inside them with [Profiler.Zone](api:Profiler.Zone):

```csharp
public sealed class AiSystem : ServerSystem
{
    static readonly Metric Decisions = Performance.Metric("AI: decisions", Unit.Milliseconds);

    public override void OnTick(float dt)
    {
        using (Profiler.Zone("AI: paths").Arg(agents.Count))   // a number shown with the zone
            UpdatePaths();
        using (Decisions.Measure())                             // a zone, and a metric in the statistics
            Decide();
    }
}
```

**In C++** (packages, engine code), the macros of `me/core/Profiler.h` and the metrics of `me/core/Performance.h` (part of the core, so every package can use them without depending on this one):

```cpp
#include "me/core/Performance.h"
#include "me/core/Profiler.h"

void Pathfinder::update() {
    ME_PROFILE_SCOPE("Pathfinding");                       // a zone until the end of the block (file, line)
    ME_PROFILE_SCOPE_TEXT("Load navmesh", file.string());  // with a text
    { ME_PROFILE_WAIT("Wait for jobs"); jobs.wait(); }     // shown as waiting
    static const perf::MetricId searched = perf::metric("Pathfinding: searched", perf::Unit::Count, perf::Kind::PerFrame, "Navigation");
    perf::add(searched, count);                            // the Modules view, the statistics, Chart bindings
}
```

**Groups of passes** for the Frame Debugger's tree and the GPU track: `RGGroup group(graph, "Outline");` in C++, `using (ctx.Group("Outline")) { ... }` in a C# renderer feature (the manual's chapter, *Group your passes*).

`ME_PROFILE_FRAME("Editor" / "Server" / "Client")` marks frames in each main loop; defining `ME_PROFILING=0` compiles all zones out.

**AI assistants (MCP):** `profiler_record`, `profiler_start` / `profiler_stop`, `performance_stats`, `frame_capture`, `frame_debugger_inspect`.
