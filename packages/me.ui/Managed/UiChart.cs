using System.Runtime.InteropServices;
using System.Text;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>How a <see cref="UiChart"/> or a <see cref="DebugHud"/> graph draws its values.</summary>
public enum ChartKind
{
    /// <summary>One line per series.</summary>
    Line,
    /// <summary>Lines filled down to the axis.</summary>
    Area,
    /// <summary>A bar per value (frame times); colored by thresholds when the chart says so.</summary>
    Bars,
    /// <summary>The series on top of each other (CPU / GPU / waiting).</summary>
    StackedBars,
    /// <summary>How often each range of values occurs.</summary>
    Histogram,
    /// <summary>A small line without axes, next to a text.</summary>
    Sparkline,
}

/// <summary>
/// A <c>Chart</c> element of a UI document. Series bound in the UI Builder to a statistic or a metric fill
/// themselves; series without a source get their values here: one per frame with <see cref="ChartSeries.Push"/>,
/// or a whole array with <see cref="ChartSeries.SetData"/> (any data of the game: gold over the last hour, a
/// character's stats). Updating does not allocate.
/// </summary>
/// <example>
/// <code>
/// var chart = Ui.Chart(_hud, UiDocuments.Hud.EconomyChart);
/// var gold = chart.Series("Gold");          // found once, kept
/// // every frame or tick:
/// gold.Push(player.Gold);
/// // or a whole history:
/// chart.Series("Prices").SetData(prices);   // ReadOnlySpan&lt;float&gt;
/// </code>
/// </example>
public readonly unsafe struct UiChart
{
    private const string Lib = "me.ui";
    [DllImport(Lib, EntryPoint = "meUiChartSeries")] private static extern int NativeSeries(void* host, int isServer, uint doc, uint id, byte* name, int create);
    [DllImport(Lib, EntryPoint = "meUiChartPush")] internal static extern void NativePush(void* host, int isServer, uint doc, uint id, int series, float value);
    [DllImport(Lib, EntryPoint = "meUiChartSetData")] internal static extern void NativeSetData(void* host, int isServer, uint doc, uint id, int series, float* values, int count);
    [DllImport(Lib, EntryPoint = "meUiChartClear")] internal static extern void NativeClear(void* host, int isServer, uint doc, uint id, int series);
    [DllImport(Lib, EntryPoint = "meUiChartSetWindow")] private static extern void NativeSetWindow(void* host, int isServer, uint doc, uint id, int window);

    /// <summary>The document's entity.</summary>
    public EntityId Document { get; }
    /// <summary>The Chart element.</summary>
    public UiId Element { get; }

    internal UiChart(EntityId document, UiId element)
    {
        Document = document;
        Element = element;
    }

    /// <summary>A series by name: one of the document's, or a new one filled by code (up to 8 per chart). Does not allocate.</summary>
    /// <param name="name">The series' name (its legend).</param>
    /// <returns>The series (<see cref="ChartSeries.IsValid"/> false outside client code or when the element is not a chart).</returns>
    public ChartSeries Series(string name)
    {
        var h = Ui.Host;
        if (h == null) return default;
        Span<byte> buffer = stackalloc byte[328];
        int n = Encoding.UTF8.GetBytes(name.AsSpan(0, Math.Min(name.Length, 80)), buffer);  // 4 bytes per character at most
        buffer[n] = 0;
        fixed (byte* p = buffer) return new ChartSeries(this, NativeSeries(h, 0, Document.Value, Element.Value, p, 1));
    }

    /// <summary>A series by its position (0 = the first in the document).</summary>
    /// <param name="index">0..7.</param>
    /// <returns>The series.</returns>
    public ChartSeries Series(int index) => new(this, index);

    /// <summary>Empties every series (bound ones fill again next frame).</summary>
    public void Clear()
    {
        var h = Ui.Host;
        if (h != null) NativeClear(h, 0, Document.Value, Element.Value, -1);
    }

    /// <summary>How many values the chart shows (2..1024): the newest on the right. Its series start over.</summary>
    /// <param name="values">How many.</param>
    public void SetWindow(int values)
    {
        var h = Ui.Host;
        if (h != null) NativeSetWindow(h, 0, Document.Value, Element.Value, values);
    }
}

/// <summary>One series of a <see cref="UiChart"/>.</summary>
public readonly unsafe struct ChartSeries
{
    private readonly UiChart _chart;
    private readonly int _index;

    internal ChartSeries(UiChart chart, int index)
    {
        _chart = chart;
        _index = index;
    }

    /// <summary>False when the series could not be found or made.</summary>
    public bool IsValid => _index >= 0;

    /// <summary>Adds the newest value; the oldest slides out of the chart's window. Does not allocate.</summary>
    /// <param name="value">The value.</param>
    public void Push(float value)
    {
        var h = Ui.Host;
        if (h != null && _index >= 0) UiChart.NativePush(h, 0, _chart.Document.Value, _chart.Element.Value, _index, value);
    }

    /// <summary>Shows these values (the newest <c>window</c> of them, oldest first). Does not allocate.</summary>
    /// <param name="values">The values.</param>
    public void SetData(ReadOnlySpan<float> values)
    {
        var h = Ui.Host;
        if (h == null || _index < 0) return;
        fixed (float* p = values) UiChart.NativeSetData(h, 0, _chart.Document.Value, _chart.Element.Value, _index, p, values.Length);
    }

    /// <summary>Empties the series.</summary>
    public void Clear()
    {
        var h = Ui.Host;
        if (h != null && _index >= 0) UiChart.NativeClear(h, 0, _chart.Document.Value, _chart.Element.Value, _index);
    }
}

/// <summary>Where the <see cref="DebugHud"/> sits.</summary>
public enum HudCorner
{
    /// <summary>Top left.</summary>
    TopLeft,
    /// <summary>Top right.</summary>
    TopRight,
    /// <summary>Bottom left.</summary>
    BottomLeft,
    /// <summary>Bottom right.</summary>
    BottomRight,
}

/// <summary>
/// A debug overlay without a UI document, for quick checks while developing: call its methods every frame
/// from a client system (immediate mode) and they show in a corner of the game's view. Graphs are drawn like
/// <c>Chart</c> elements.
/// </summary>
/// <remarks>Always available in the editor. In a game build only when Project Settings &gt; Player &gt; Debug HUD
/// in builds is on, or the client was started with <c>--debug-hud</c>; otherwise every call does nothing
/// (<see cref="Available"/>).</remarks>
/// <example>
/// <code>
/// static readonly Metric Ai = Performance.Metric("AI", Unit.Milliseconds);
///
/// public override void OnTick(float dt)
/// {
///     DebugHud.Value("Enemies", enemies.Count);
///     DebugHud.Metric(Ai);                                   // AI 1.2 ms  avg 1.1  p99 2.4
///     DebugHud.Graph("Frame", Stat.FrameTime, ChartKind.Bars, max: 33.3f, warn: 16.7f, bad: 33.3f);
///     DebugHud.Graph("Ping", Stat.Ping);
/// }
/// </code>
/// </example>
public static unsafe class DebugHud
{
    private const string Lib = "me.ui";
    [DllImport(Lib, EntryPoint = "meUiHudText")] private static extern void NativeText(void* host, int isServer, byte* text);
    [DllImport(Lib, EntryPoint = "meUiHudValue")] private static extern void NativeValue(void* host, int isServer, byte* label, double value, byte* unit);
    [DllImport(Lib, EntryPoint = "meUiHudMetric")] private static extern void NativeMetric(void* host, int isServer, int metric);
    [DllImport(Lib, EntryPoint = "meUiHudGraph")] private static extern void NativeGraph(void* host, int isServer, byte* label, int metric, float* values, int count, int kind, float min, float max, float t1, float t2);
    [DllImport(Lib, EntryPoint = "meUiHudSettings")] private static extern void NativeSettings(void* host, int isServer, int corner, int visible);

    /// <summary>True in the editor, and in a game build when the project allows it or it runs with <c>--debug-hud</c>.</summary>
    public static bool Available =>
        EngineEnvironment.Role == EngineRole.Editor
        || EngineEnvironment.Bool(EngineEnvironment.Section("Player")?["debugHudInBuilds"]) == true
        || EngineEnvironment.Arg("debugHud") == "true";

    private static void* Host => Available ? Ui.Host : null;

    /// <summary>Shows or hides it (what game code adds keeps coming).</summary>
    /// <param name="visible">Shown.</param>
    public static void SetVisible(bool visible)
    {
        var h = Host;
        if (h != null) NativeSettings(h, 0, -1, visible ? 1 : 0);
    }

    /// <summary>Puts it into a corner of the view.</summary>
    /// <param name="corner">Where.</param>
    public static void SetCorner(HudCorner corner)
    {
        var h = Host;
        if (h != null) NativeSettings(h, 0, (int)corner, -1);
    }

    /// <summary>A line of text.</summary>
    /// <param name="text">The text.</param>
    public static void Text(string text)
    {
        var h = Host;
        if (h == null) return;
        Span<byte> buffer = stackalloc byte[512];
        fixed (byte* p = Utf8(text, buffer)) NativeText(h, 0, p);
    }

    /// <summary>"label: value unit" without building a string (does not allocate).</summary>
    /// <param name="label">A fixed text.</param>
    /// <param name="value">The value.</param>
    /// <param name="unit">"ms", "B" (shown as KB / MB), "%", or empty.</param>
    public static void Value(string label, double value, string unit = "")
    {
        var h = Host;
        if (h == null) return;
        Span<byte> l = stackalloc byte[256], u = stackalloc byte[32];
        fixed (byte* pl = Utf8(label, l), pu = Utf8(unit, u)) NativeValue(h, 0, pl, value, pu);
    }

    /// <summary>A metric or statistic with its last value, average and 99th percentile over the last 120 frames.</summary>
    /// <param name="metric">The metric (a <see cref="Stat"/> converts to one).</param>
    public static void Metric(Metric metric)
    {
        var h = Host;
        if (h != null && metric.IsValid) NativeMetric(h, 0, metric.Id);
    }

    /// <summary>A graph of a metric's or statistic's last 120 frames.</summary>
    /// <param name="label">Above the graph; also what keeps the graph between frames.</param>
    /// <param name="metric">The metric (a <see cref="Stat"/> converts to one).</param>
    /// <param name="kind">How it is drawn.</param>
    /// <param name="max">The top is at least this (0: automatic).</param>
    /// <param name="warn">Values over it are yellow (0: none).</param>
    /// <param name="bad">Values over it are red (0: none).</param>
    public static void Graph(string label, Metric metric, ChartKind kind = ChartKind.Line, float max = 0, float warn = 0, float bad = 0)
    {
        var h = Host;
        if (h == null || !metric.IsValid) return;
        Span<byte> l = stackalloc byte[256];
        fixed (byte* pl = Utf8(label, l)) NativeGraph(h, 0, pl, metric.Id, null, 0, (int)kind, 0, max, warn, bad);
    }

    /// <summary>A graph of values of the game.</summary>
    /// <param name="label">Above the graph; also what keeps the graph between frames.</param>
    /// <param name="values">The values, oldest first.</param>
    /// <param name="kind">How it is drawn.</param>
    /// <param name="max">The top is at least this (0: automatic).</param>
    public static void Graph(string label, ReadOnlySpan<float> values, ChartKind kind = ChartKind.Line, float max = 0)
    {
        var h = Host;
        if (h == null) return;
        Span<byte> l = stackalloc byte[256];
        fixed (byte* pl = Utf8(label, l))
        fixed (float* pv = values)
            NativeGraph(h, 0, pl, -1, pv, values.Length, (int)kind, 0, max, 0, 0);
    }

    private static Span<byte> Utf8(string text, Span<byte> buffer)
    {
        text ??= "";
        int max = buffer.Length - 1;
        int n = Encoding.UTF8.GetByteCount(text) <= max ? Encoding.UTF8.GetBytes(text, buffer) : Encoding.UTF8.GetBytes(text.AsSpan(0, Math.Min(text.Length, max / 4)), buffer);
        buffer[n] = 0;
        return buffer[..(n + 1)];
    }
}
