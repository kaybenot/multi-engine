# Profiler

Records what the engine does every frame - in the editor, in Play mode's server and clients, and in game builds - and shows where the time goes:

- **Timeline**: every frame as nested zones per thread (server tick, network, gameplay, each C# system, rendering passes...), zoomable;
- **Hierarchy**: the zones of one or several frames as a sortable table: calls, total, self, max, % of the frame;
- **Counters**: values recorded per frame (entities, bytes sent, events, draw calls, GPU time);
- **Frame Debugger** (separate window): the render graph of the last frame - passes in order, culled passes, textures, GPU time of each pass.

It costs nothing while not recording: every zone in the engine is one check of a global pointer until a recording starts.

## Usage example

**In the editor:** Window → Analysis → **Profiler** (Ctrl+7) → **Record**, use the editor or press Play, then **Stop**. Click a frame in the graph to inspect it. *Save...* keeps the capture as `.meprof`; *Export for Perfetto...* writes a Chrome trace for [ui.perfetto.dev](https://ui.perfetto.dev) or `chrome://tracing`.

**In game builds:** a client records with **F9** (press again to stop) into `Profiles/client-*.meprof`; a dedicated server with `--profile [seconds]` into `Profiles/server-*.meprof`. Open them in the editor's Profiler.

**Your own zones in C#** - every system's `OnTick`, handlers and events are timed already; time the parts inside them with [Profiler.Zone](api:Profiler.Zone):

```csharp
public sealed class AiSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        using (Profiler.Zone("AI: paths"))
            UpdatePaths();
        using (Profiler.Zone("AI: decisions"))
            Decide();
    }
}
```

**In C++** (packages, engine code), the macros of `me/core/Profiler.h` (part of the core, so every package can use them without depending on this one):

```cpp
#include "me/core/Profiler.h"

void Pathfinder::update() {
    ME_PROFILE_SCOPE("Pathfinding");                 // a zone until the end of the block
    ...
    ME_PROFILE_COUNTER("Paths searched", searched);  // a value shown under Counters
}
```

`ME_PROFILE_FRAME("Editor" / "Server" / "Client")` marks frames in each main loop; defining `ME_PROFILING=0` compiles all zones out.
