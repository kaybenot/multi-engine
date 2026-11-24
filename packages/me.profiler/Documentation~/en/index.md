# Profiler

Records what the engine does every frame - in the editor, in Play mode's server and clients, and in game builds - and shows where the time and the memory go; the Frame Debugger shows a frame step by step. How to use both to find a problem: the manual's chapter *Finding performance and rendering problems*.

| View | What it shows |
|---|---|
| **Timeline** | every frame as nested zones per thread (server tick, network, gameplay, each C# system, rendering passes, waiting for the GPU / vsync), with their file and line, text or number and C# allocations; **GPU** tracks per render graph with passes and labelled groups on the CPU's clock (a click opens the pass in the Frame Debugger) |
| **Hierarchy**, **Inverted** | the zones of a range of frames by total or self time, GC Alloc, max, % of the frame; callers and callees of a zone; search, threshold, the slowest frames |
| **Compare** | two ranges of frames, or two recordings, zone by zone |
| **Counters**, **Modules** | values per frame; the modules are the groups packages register their metrics in (rendering, memory, network, physics, navigation, audio, animation, assets, UI, scripts, your packages), as charts |
| **Memory** | snapshots: GPU heaps and budgets, every texture and buffer by name, size, kind and creator, the render graph pool, the C# heap, the process; comparison of two |
| **Functions (samples)** | with *C++ sampling* (Windows): every C++ function of the engine's threads by self and total time, the zone it was in, callers and callees (symbols from the PDB files) |
| **Frame Debugger** (own window) | a captured frame: every pass, labelled group and command with textures before and after each step, pipeline state, buffers, replay to any command, pixel history; *Capture in RenderDoc* when the editor runs under it |

Zones cost one check of a global pointer while nothing records. The engine's [performance statistics](api:Performance) (frame time, CPU, GPU, waits, memory, network, metrics of packages and games) are always on, also without this package; a recording gets them as counters.

## Usage example

**In the editor:** Window → Analysis → **Profiler** (Ctrl+7) → **Record**, use the editor or press Play, then **Stop**. Click a frame in the graph to inspect it. *Save...* keeps the capture as `.meprof`; *Export for Perfetto...* writes a Chrome trace for [ui.perfetto.dev](https://ui.perfetto.dev) or `chrome://tracing` (with the GPU track as a process of its own). *C++ sampling* and *Deep C# profiling* in the toolbar add the call stacks of C++ code and a zone in every method of the game's scripts.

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

`ME_PROFILE_FRAME("Editor" / "Server" / "Client")` marks frames in each main loop; defining `ME_PROFILING=0` compiles all zones out.

**AI assistants (MCP):** `profiler_record`, `profiler_start` / `profiler_stop`, `performance_stats`, `frame_capture`, `frame_debugger_inspect`.
