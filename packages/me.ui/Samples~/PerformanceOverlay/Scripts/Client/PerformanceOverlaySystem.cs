using MultiEngine;

namespace Samples.PerformanceOverlay;

// A performance overlay for a game, meant to be copied and changed. A key cycles its levels:
//   off -> FPS -> compact (frame, network, memory lines) -> full (frame-time bars with thresholds, where the
//   frame goes, ping, the last spikes with what caused them) -> off.
//
// The charts need no code: in PerformancePanel.meui each Chart series is bound to a statistic by name
// ("Frame time", "CPU main thread", "Wait: GPU", "Ping") and fills itself every frame. This code switches
// levels and corners and writes the text lines (4 times a second: they are for reading, not for watching).
//
// The key: an input action "Debug/PerformanceOverlay" (Project Settings > Input; players can rebind it like any
// action). Without it, F2. In a game build the overlay is there when Project Settings > Player > Debug HUD in
// builds is on or the game runs with --debug-hud (DebugHud.Available): players can then open it and report a
// problem with numbers.
public sealed class PerformanceOverlaySystem : ClientSystem
{
    enum Level { Off, Fps, Compact, Full }

    Level _level = Level.Off;
    HudCorner _corner = HudCorner.TopRight;
    EntityId _doc;
    UiId _panel, _fps, _compact, _full, _frame, _network, _memory, _spikes;
    InputAction? _toggle;
    float _textTimer;
    readonly Spike[] _spikeBuffer = new Spike[3];

    public override void OnStart()
    {
        if (!DebugHud.Available) return;
        _doc = Ui.Open(UiDocuments.PerformanceOverlay.Asset, order: 1000, flags: UiFlags.PassThrough | UiFlags.Hidden);
        _toggle = Input.Map("Debug")?.Find("PerformanceOverlay");
        // what shows up as the cause of a spike, besides the engine's time metrics (rendering, waits, GC)
        Performance.Watch("Game update");
        Performance.Watch("Render");
        Build();
    }

    // The panel goes into the chosen corner (a template instance: the corners are four empty anchors).
    void Build()
    {
        UiId corner = _corner switch
        {
            HudCorner.TopLeft => UiDocuments.PerformanceOverlay.TopLeft,
            HudCorner.BottomLeft => UiDocuments.PerformanceOverlay.BottomLeft,
            HudCorner.BottomRight => UiDocuments.PerformanceOverlay.BottomRight,
            _ => UiDocuments.PerformanceOverlay.TopRight,
        };
        foreach (var c in new[] { UiDocuments.PerformanceOverlay.TopLeft, UiDocuments.PerformanceOverlay.TopRight,
                                  UiDocuments.PerformanceOverlay.BottomLeft, UiDocuments.PerformanceOverlay.BottomRight })
            Ui.ClearChildren(_doc, c);
        _panel = Ui.Instantiate(_doc, UiDocuments.PerformancePanel.Asset, corner);
        _fps = Ui.Find(_doc, _panel, "Fps");
        _compact = Ui.Find(_doc, _panel, "Compact");
        _full = Ui.Find(_doc, _panel, "Full");
        _frame = Ui.Find(_doc, _panel, "Frame");
        _network = Ui.Find(_doc, _panel, "Network");
        _memory = Ui.Find(_doc, _panel, "Memory");
        _spikes = Ui.Find(_doc, _panel, "Spikes");
        ApplyLevel();
    }

    void ApplyLevel()
    {
        if (_level == Level.Off)
        {
            Ui.Hide(_doc);
            return;
        }
        Ui.Show(_doc);
        Ui.SetVisible(_doc, _compact, _level >= Level.Compact);
        Ui.SetVisible(_doc, _full, _level == Level.Full);
        _textTimer = 0;
    }

    public override void OnTick(float dt)
    {
        if (_doc.Value == 0) return;
        bool pressed = _toggle?.WasPressed ?? (Input.HasFocus && Input.WasPressed(Key.F2));
        if (pressed)
        {
            if (Input.IsDown(Key.LeftShift))  // Shift + the key: the next corner
            {
                _corner = (HudCorner)(((int)_corner + 1) % 4);
                Build();
            }
            else
            {
                _level = (Level)(((int)_level + 1) % 4);
                ApplyLevel();
            }
        }
        if (_level == Level.Off) return;
        _textTimer -= dt;
        if (_textTimer > 0) return;
        _textTimer = 0.25f;
        UpdateTexts();
    }

    void UpdateTexts()
    {
        // averages over the last second; "1% low": the slowest frames
        int frames = Performance.FramesIn(1.0);
        var fps = Performance.Stats(Stat.Fps, frames);
        var frame = Performance.Stats(Stat.FrameTime, frames);
        Ui.SetText(_doc, _fps, $"{fps.Average:0} FPS  ({fps.Low1Percent:0} low)");
        if (_level < Level.Compact) return;
        var cpu = Performance.Stats(Stat.CpuMain, frames).Average;
        var gpu = Performance.Stats(Stat.GpuFrame, frames).Average;
        var wait = Performance.Stats(Stat.WaitGpu, frames).Average + Performance.Stats(Stat.WaitSwapchain, frames).Average
                 + Performance.Stats(Stat.WaitPresent, frames).Average + Performance.Stats(Stat.WaitFrameLimit, frames).Average;
        Ui.SetText(_doc, _frame, $"frame {frame.Average:0.0} ms (p99 {frame.P99:0.0})  CPU {cpu:0.0}  GPU {gpu:0.0}  wait {wait:0.0}");
        var ping = Performance.Stats(Stat.Ping, frames).Average;
        Ui.SetText(_doc, _network, ping > 0
            ? $"ping {ping:0} ms  jitter {Performance.Value(Stat.Jitter):0.0}  loss {Performance.Value(Stat.PacketLoss):0.0}%"
              + (Performance.Value(Stat.ServerTickTime) > 0 ? $"  server tick {Performance.Value(Stat.ServerTickTime):0.0} ms" : "")
            : "offline");
        Ui.SetText(_doc, _memory, $"C# {Performance.Value(Stat.ManagedHeap) / 1048576:0} MB  GPU {Performance.Value(Stat.GpuMemory) / 1048576:0} MB  " +
                                  $"process {Performance.Value(Stat.ProcessMemory) / 1048576:0} MB  draws {Performance.Value(Stat.DrawCalls):0}");
        if (_level < Level.Full) return;
        int n = Performance.Spikes(_spikeBuffer);
        if (n == 0) return;
        var text = "Last spikes:";
        for (int i = n - 1; i >= 0; i--) text += "\n" + _spikeBuffer[i];
        Ui.SetText(_doc, _spikes, text);
    }
}
