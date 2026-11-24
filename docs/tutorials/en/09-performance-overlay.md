# 8. Your own performance overlay

A frame counter in a corner, a chart of frame times with colored bars, the ping, and a chart of a value of your game: first with a few lines of C#, then as a UI document a player can open with a key. Everything reads the engine's [performance statistics](api:Performance), which every game has all the time (no profiler needed, also in game builds and on the dedicated server).

| Term | What it is |
|---|---|
| **statistic** | a value the engine measures every frame: `Stat.FrameTime`, `Stat.Fps`, `Stat.Ping`, `Stat.GpuFrame`, ... |
| **metric** | a value of your game, measured the same way: `Performance.Metric("Enemies")` |
| **DebugHud** | text and charts in a corner of the game's view without a UI document: for quick checks |
| **Chart** | an element of UI documents (`.meui`): lines, bars, histograms, bound to a statistic or filled from code |

## A frame counter in a few lines

Create a client system (Project → Create → C# Script → Client System) and call `DebugHud` every frame:

```csharp
using MultiEngine;

namespace Game;

public sealed class FpsCounter : ClientSystem
{
    public override void OnTick(float dt)
    {
        var fps = Performance.Stats(Stat.Fps, 60);             // the last 60 frames
        DebugHud.Value("FPS", fps.Average);
        DebugHud.Value("1% low", fps.Low1Percent);
        DebugHud.Graph("Frame time", Stat.FrameTime, ChartKind.Bars, max: 33.3f, warn: 16.7f, bad: 33.3f);
        DebugHud.Value("Ping", Performance.Value(Stat.Ping), "ms");
    }
}
```

Press Play: the corner shows the average FPS, the "1% low" (the slowest frames: what the player feels as stutter), one bar per frame, green under 16.7 ms (60 FPS), yellow up to 33.3 ms, red above, and the ping to the server. Reading the statistics allocates nothing, so this can run every frame.

## A chart of your own value

A metric is registered once and set (or measured) every frame. Here: how many enemies are alive and how long the enemies' AI takes.

```csharp
using MultiEngine;

namespace Game;

public sealed class EnemyStats : ClientSystem
{
    static readonly Metric Enemies = Performance.Metric("Enemies");
    static readonly Metric Ai = Performance.Metric("Enemy AI", Unit.Milliseconds);

    public override void OnTick(float dt)
    {
        Enemies.Set(World.Query<Enemy>().Length);
        using (Ai.Measure())
            ThinkAboutEnemies();

        DebugHud.Graph("Enemies", Enemies);
        DebugHud.Metric(Ai);                                    // Enemy AI 0.4 ms  avg 0.38  p99 0.9
    }

    void ThinkAboutEnemies() { /* the game's AI */ }
}

[Component]
public partial struct Enemy : IComponent
{
    public int Hp;
}
```

The same metric is also a zone in the Profiler's recordings, a counter in its Modules view (group *Game*) and a series any `Chart` can show by its name "Enemy AI".

## An overlay as a UI document

For something players see, make a UI document (Project → Create → UI Document) and open it in the UI Builder:

1. Add a **Text** named `Fps` in the top right corner (anchor preset top right).
2. Add a **Chart** under it (Add → Chart). A new chart is already a frame-time chart: kind *Bars*, one series with the source *Frame time*, the range *Automatic, at least* 33.3, thresholds at 16.7 (60 FPS) and 33.3 (30 FPS), *Color by threshold*. In the UI Builder it shows the editor's own frame times.
3. Add a second **Chart**, kind *Line*, series *Ping* with the source *Ping*, *Legend* on.

The charts need no code: series with a source fill themselves every frame. The text and the key are a few lines:

```csharp
// the document's generated constants: UiDocuments.PerfOverlay.Asset, UiDocuments.PerfOverlay.Fps
public sealed class PerfOverlaySystem : ClientSystem
{
    EntityId _overlay;
    bool _shown;

    public override void OnStart() =>
        _overlay = Ui.Open(UiDocuments.PerfOverlay.Asset, order: 100, flags: UiFlags.PassThrough | UiFlags.Hidden);

    public override void OnTick(float dt)
    {
        if (Input.Action("Debug/PerformanceOverlay").WasPressed)
        {
            _shown = !_shown;
            Ui.Show(_overlay, _shown);
        }
        if (_shown)
            Ui.SetText(_overlay, UiDocuments.PerfOverlay.Fps, $"{Performance.Stats(Stat.Fps, 60).Average:0} FPS");
    }
}
```

Add the action `PerformanceOverlay` to an action map `Debug` in Project Settings → Input and bind it to a key (players can rebind it like any action).

Values of your game in a chart without a metric: give the series no source and push values from code:

```csharp
var chart = Ui.Chart(_overlay, UiDocuments.PerfOverlay.Economy);
chart.Series("Gold").Push(player.Gold);          // one value per frame or tick
chart.Series("Prices").SetData(lastHourPrices);   // or a whole array
```

## The ready-made overlay

Package Manager → UI → Samples → **Performance Overlay** imports a complete one to change as you like: levels (off, FPS, compact, full), the key, the corner (Shift + the key), frame-time bars, where the frame goes (CPU and waiting stacked), ping and packet loss, memory, and the last spikes with what caused them.

## In game builds

`DebugHud` and the sample overlay work in the editor. In a game build only when Project Settings → Player → **Debug HUD in builds** is on, or the game runs with `--debug-hud`: you decide whether players can open it (for example to report a problem with numbers). `Performance` itself is always there.

Comparing two versions of the game: `MyGame.exe --benchmark 30 results.csv` plays for 30 seconds, writes every frame's statistics and quits; `results.summary.csv` has the averages and percentiles.
