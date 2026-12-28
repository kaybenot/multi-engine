using System.Diagnostics;
using System.Text;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>What a metric's values are: shown with them and written to CSV headers.</summary>
public enum Unit
{
    /// <summary>A number of things: draw calls, entities, enemies.</summary>
    Count,
    /// <summary>Milliseconds.</summary>
    Milliseconds,
    /// <summary>Bytes (memory, data).</summary>
    Bytes,
    /// <summary>0 to 100.</summary>
    Percent,
    /// <summary>A rate: frames, ticks per second.</summary>
    PerSecond,
    /// <summary>Bytes per second (network traffic).</summary>
    BytesPerSecond,
}

/// <summary>How a metric's value for one frame is made.</summary>
public enum MetricKind
{
    /// <summary>The last value set, kept until set again (enemies alive, gold).</summary>
    Value,
    /// <summary>The sum of <see cref="Metric.Add"/> during the frame, 0 when nothing was added (enemies spawned).</summary>
    PerFrame,
    /// <summary>Milliseconds summed during the frame (<see cref="Metric.Measure"/>): also a zone in the profiler.</summary>
    Time,
}

/// <summary>The engine's built-in statistics (<see cref="Performance"/>). Values the process does not have stay 0:
/// a dedicated server has no GPU, a client that is not connected no ping.</summary>
public enum Stat
{
    /// <summary>Milliseconds between the starts of two frames.</summary>
    FrameTime,
    /// <summary>Frames per second (1000 / FrameTime).</summary>
    Fps,
    /// <summary>Milliseconds the main thread worked: the frame without the waits.</summary>
    CpuMain,
    /// <summary>Milliseconds recording and submitting the frame's rendering (part of CpuMain).</summary>
    CpuRender,
    /// <summary>Milliseconds waiting for the GPU to finish an earlier frame.</summary>
    WaitGpu,
    /// <summary>Milliseconds waiting for an image of the window (with vsync: often the display).</summary>
    WaitSwapchain,
    /// <summary>Milliseconds presenting the frame (with vsync: may wait for the display).</summary>
    WaitPresent,
    /// <summary>Milliseconds the frame rate limit held the next frame back (DisplaySettings.FrameRateLimit).</summary>
    WaitFrameLimit,
    /// <summary>GPU milliseconds of the frame's rendering (a few frames old; 0 when not measured).</summary>
    GpuFrame,
    /// <summary>Draw calls of the frame.</summary>
    DrawCalls,
    /// <summary>Triangles drawn.</summary>
    Triangles,
    /// <summary>Render graph passes executed.</summary>
    RenderPasses,
    /// <summary>Entities of the client's world.</summary>
    Entities,
    /// <summary>Bytes of the C# heap.</summary>
    ManagedHeap,
    /// <summary>Garbage collections in this frame.</summary>
    GcCount,
    /// <summary>Milliseconds the garbage collector paused the game in this frame.</summary>
    GcPause,
    /// <summary>Bytes of GPU memory the game uses.</summary>
    GpuMemory,
    /// <summary>Bytes of GPU memory the driver lets the game use (0 = unknown).</summary>
    GpuBudget,
    /// <summary>Bytes of memory of the process.</summary>
    ProcessMemory,
    /// <summary>Round trip to the server in milliseconds.</summary>
    Ping,
    /// <summary>How much the round trip varies (milliseconds).</summary>
    Jitter,
    /// <summary>Packets lost, in percent.</summary>
    PacketLoss,
    /// <summary>Bytes received per second.</summary>
    BytesIn,
    /// <summary>Bytes sent per second.</summary>
    BytesOut,
    /// <summary>Milliseconds since the newest state from the server arrived.</summary>
    SnapshotAge,
    /// <summary>Milliseconds the client shows the world behind the newest state (interpolation).</summary>
    InterpolationDelay,
    /// <summary>Milliseconds of the server's last tick (the local server, or a remote one that sends its statistics: <see cref="Performance.SendServerStats"/>).</summary>
    ServerTickTime,
    /// <summary>Ticks the server made in the last second.</summary>
    ServerTickRate,
    /// <summary>Ticks per second the server should make.</summary>
    ServerTargetRate,
    /// <summary>Entities of the server's maps.</summary>
    ServerEntities,
    /// <summary>Players on the server.</summary>
    ServerPlayers,
    /// <summary>Bytes per second the server sends to a player (average).</summary>
    ServerBytesPerClient,
    /// <summary>
    /// Pictures sent to the display per second, over the last half second. With frame generation it counts the generated
    /// ones too, so it is higher than <see cref="Fps"/>, the frames the game draws; without, they are the same.
    /// </summary>
    ShownFps,
    /// <summary>
    /// GPU milliseconds of everything the frame sent: the scene, the game's UI and the window's image (<see cref="GpuFrame"/>
    /// counts the scene's passes only). 0 when not measured (WebGPU). Like the other GPU times below it is known a few
    /// frames late and then written to the frame it belongs to.
    /// </summary>
    GpuTotal,
    /// <summary>GPU milliseconds of the pass on the window's image: the game's UI and overlays (part of <see cref="GpuTotal"/>).</summary>
    GpuUi,
    /// <summary>Milliseconds between the ends of two frames in which the GPU did nothing for the game: it had no work yet, waited
    /// for the display, or worked for other programs.</summary>
    GpuIdle,
    /// <summary>Milliseconds from the GPU's end of the frame before to its end of this one: <see cref="GpuTotal"/> and
    /// <see cref="GpuIdle"/> together.</summary>
    GpuInterval,
    /// <summary>Milliseconds the game moved on by in the frame: its delta time.</summary>
    TimeStep,
    /// <summary>
    /// <see cref="GpuInterval"/> minus <see cref="TimeStep"/>: how far the movement in a picture is from the time that really
    /// passed until the GPU finished it. Near 0 when a movement looks even; it can be negative.
    /// </summary>
    MotionError,
    /// <summary>Milliseconds from handing the picture before to the display to handing over this one. Even frames whose pictures
    /// are handed over in pairs do not look smooth.</summary>
    PresentInterval,
}

/// <summary>Average, extremes and percentiles of a metric over a window of frames (<see cref="Metric.Stats"/>).</summary>
public readonly struct MetricStats
{
    /// <summary>The average. Of <see cref="Stat.Fps"/>: the frames over the time they took together, so a few very short
    /// frames among long ones do not raise it.</summary>
    public float Average { get; init; }
    /// <summary>The smallest value.</summary>
    public float Min { get; init; }
    /// <summary>The largest value.</summary>
    public float Max { get; init; }
    /// <summary>Half the values are below it.</summary>
    public float Median { get; init; }
    /// <summary>95% of the values are below it.</summary>
    public float P95 { get; init; }
    /// <summary>99% of the values are below it.</summary>
    public float P99 { get; init; }
    /// <summary>The average of the lowest 1% of values: the "1% low" of <see cref="Stat.Fps"/>.</summary>
    public float Low1Percent { get; init; }
    /// <summary>The average of the highest 1%: the slowest 1% of <see cref="Stat.FrameTime"/>.</summary>
    public float High1Percent { get; init; }
    /// <summary>How many frames these come from (0: no values yet).</summary>
    public int Samples { get; init; }

    /// <summary>A short text: "avg 6.98 min 6.10 max 12.4 p95 8.10 p99 11.9".</summary>
    /// <returns>The text.</returns>
    public override string ToString() => $"avg {Average:0.##} min {Min:0.##} max {Max:0.##} p95 {P95:0.##} p99 {P99:0.##}";
}

/// <summary>A value the game (or a package) tracks every frame: it goes into the same ring as the built-in
/// statistics, into the profiler while it records, and can be drawn by a <c>Chart</c> bound to its name.</summary>
/// <example>
/// <code>
/// static readonly Metric Enemies = Performance.Metric("Enemies");
/// static readonly Metric Ai = Performance.Metric("AI", Unit.Milliseconds);
///
/// public override void OnTick(float dt)
/// {
///     Enemies.Set(enemies.Count);
///     using (Ai.Measure())
///         UpdateAgents();
///     if (Ai.Stats(300).P99 > 4) Log.Warn("AI is slow");
/// }
/// </code>
/// </example>
public readonly unsafe struct Metric : IEquatable<Metric>
{
    internal readonly int _id;
    internal Metric(int id) => _id = id;

    /// <summary>The metric's id (built-in statistics: the <see cref="Stat"/> number); -1 for none.</summary>
    public int Id => _id;
    /// <summary>False for a metric that could not be registered (too many metrics) or was not found.</summary>
    public bool IsValid => _id >= 0;
    /// <summary>The name it was registered with.</summary>
    public string Name => Performance.NameOf(_id);
    /// <summary>The module it belongs to ("Frame", "Rendering", "Network", "Game", ...).</summary>
    public string Group => Performance.GroupOf(_id);
    /// <summary>What its values are.</summary>
    public Unit Unit => IsValid && Native.Api != null ? (Unit)(Native.Api->PerfInfo(_id) & 0xFF) : Unit.Count;
    /// <summary>How a frame's value is made.</summary>
    public MetricKind Kind => IsValid && Native.Api != null ? (MetricKind)((Native.Api->PerfInfo(_id) >> 8) & 0xFF) : MetricKind.Value;

    /// <summary>Sets the value for this frame (any thread).</summary>
    /// <param name="value">The value.</param>
    public void Set(double value)
    {
        if (IsValid && Native.Api != null) Native.Api->PerfSet(_id, value);
    }

    /// <summary>Adds to the value of this frame (any thread): <see cref="MetricKind.PerFrame"/> and <see cref="MetricKind.Time"/> metrics.</summary>
    /// <param name="value">How much.</param>
    public void Add(double value)
    {
        if (IsValid && Native.Api != null) Native.Api->PerfAdd(_id, value);
    }

    /// <summary>Times a block of code into this metric (milliseconds); while the profiler records it is a zone too. Does not allocate.</summary>
    /// <returns>The measurement: dispose it (<c>using</c>) at the end of the block.</returns>
    /// <example><code>using (ai.Measure()) UpdateAgents();</code></example>
    public MetricScope Measure() => new(this);

    /// <summary>The value of the last complete frame.</summary>
    public float Value => IsValid && Native.Api != null ? Native.Api->PerfValue(_id) : 0;
    /// <summary>The value being collected for the frame now running.</summary>
    public double Current => IsValid && Native.Api != null ? Native.Api->PerfCurrent(_id) : 0;

    /// <summary>Average, extremes and percentiles over the last frames. Does not allocate.</summary>
    /// <param name="frames">How many of the newest frames (0: all the ring keeps, 1024).</param>
    /// <returns>The statistics (<see cref="MetricStats.Samples"/> 0: no values yet).</returns>
    public MetricStats Stats(int frames = 0)
    {
        if (!IsValid || Native.Api == null) return default;
        float* v = stackalloc float[9];
        Native.Api->PerfStats(_id, (uint)Math.Max(frames, 0), v);
        return new MetricStats { Average = v[0], Min = v[1], Max = v[2], Median = v[3], P95 = v[4], P99 = v[5], Low1Percent = v[6], High1Percent = v[7], Samples = (int)v[8] };
    }

    /// <summary>Statistics over the last seconds.</summary>
    /// <param name="seconds">How far back.</param>
    /// <returns>The statistics.</returns>
    public MetricStats StatsOver(double seconds) => Stats(Performance.FramesIn(seconds));

    /// <summary>Copies the newest values (oldest first, the newest last) into <paramref name="destination"/>. Does not allocate.</summary>
    /// <param name="destination">Where to: up to its length (at most 1024 frames are kept).</param>
    /// <returns>How many values were copied.</returns>
    public int History(Span<float> destination)
    {
        if (!IsValid || Native.Api == null || destination.IsEmpty) return 0;
        fixed (float* p = destination) return (int)Native.Api->PerfHistory(_id, p, (uint)destination.Length);
    }

    /// <summary>A built-in statistic as a metric.</summary>
    /// <param name="stat">The statistic.</param>
    public static implicit operator Metric(Stat stat) => new((int)stat);

    /// <inheritdoc/>
    public bool Equals(Metric other) => _id == other._id;
    /// <inheritdoc/>
    public override bool Equals(object? obj) => obj is Metric m && Equals(m);
    /// <inheritdoc/>
    public override int GetHashCode() => _id;
    /// <summary>The same metric.</summary>
    /// <param name="a">One.</param>
    /// <param name="b">The other.</param>
    /// <returns>True when both are the same metric.</returns>
    public static bool operator ==(Metric a, Metric b) => a._id == b._id;
    /// <summary>Different metrics.</summary>
    /// <param name="a">One.</param>
    /// <param name="b">The other.</param>
    /// <returns>True when they differ.</returns>
    public static bool operator !=(Metric a, Metric b) => a._id != b._id;
    /// <summary>The metric's name.</summary>
    /// <returns>The name.</returns>
    public override string ToString() => IsValid ? Name : "(no metric)";
}

/// <summary>A measurement started by <see cref="Metric.Measure"/>: adds the elapsed milliseconds when disposed.</summary>
public readonly unsafe struct MetricScope : IDisposable
{
    private readonly int _id;
    private readonly long _start;
    private readonly bool _zone;

    internal MetricScope(Metric metric)
    {
        _id = metric._id;
        _zone = false;
        if (_id >= 0 && Native.Api != null && Native.Api->ProfileActive() != 0)
        {
            Native.Api->ProfileBegin(Native.Api->PerfName(_id));  // a zone named after the metric
            _zone = true;
        }
        _start = Stopwatch.GetTimestamp();
    }

    /// <summary>Ends the measurement.</summary>
    public void Dispose()
    {
        if (_id < 0 || Native.Api == null) return;
        Native.Api->PerfAdd(_id, (Stopwatch.GetTimestamp() - _start) * 1000.0 / Stopwatch.Frequency);
        if (_zone) Native.Api->ProfileEnd();
    }
}

/// <summary>A zone or a time metric that took long in a <see cref="Spike"/>.</summary>
public readonly struct SpikeCause
{
    /// <summary>The watched zone (<see cref="Performance.Watch"/>) or the time metric.</summary>
    public Metric Metric { get; init; }
    /// <summary>Its milliseconds in that frame.</summary>
    public float Milliseconds { get; init; }
}

/// <summary>A frame much longer than the ones before it (<see cref="Performance.SpikeDetected"/>), with what took long in it.</summary>
public readonly struct Spike
{
    internal readonly NativeSpike _native;
    internal Spike(in NativeSpike native) => _native = native;

    /// <summary>The frame's number (<see cref="Performance.Frame"/>).</summary>
    public long Frame => (long)_native.Frame;
    /// <summary>How long the frame took.</summary>
    public float FrameMs => _native.FrameMs;
    /// <summary>The threshold it went over.</summary>
    public float ThresholdMs => _native.ThresholdMs;
    /// <summary>How many causes there are (at most 8).</summary>
    public int CauseCount => (int)_native.ZoneCount;
    /// <summary>One of the longest watched zones and time metrics of that frame, longest first.</summary>
    /// <param name="index">0 .. CauseCount - 1.</param>
    /// <returns>The zone or metric and its time.</returns>
    public SpikeCause Cause(int index) => (uint)index < _native.ZoneCount
        ? new SpikeCause { Metric = new Metric(_native.Zones[index].Metric), Milliseconds = _native.Zones[index].Ms }
        : default;

    /// <summary>"Frame 1234: 48.2 ms (Physics 31.0 ms, AI 9.5 ms)".</summary>
    /// <returns>The text.</returns>
    public override string ToString()
    {
        var sb = new StringBuilder($"Frame {Frame}: {FrameMs:0.0} ms");
        for (int i = 0; i < CauseCount; i++)
            sb.Append(i == 0 ? " (" : ", ").Append(Cause(i).Metric.Name).Append(' ').Append(Cause(i).Milliseconds.ToString("0.0")).Append(" ms");
        if (CauseCount > 0) sb.Append(')');
        return sb.ToString();
    }
}

/// <summary>
/// Performance statistics of the running game, in every build (the editor, game clients, dedicated servers),
/// always on and cheap: frame time, FPS, CPU, GPU and waits, draw calls, memory, network, server ticks
/// (<see cref="Stat"/>), and metrics of the game and of packages (<see cref="Metric(string, Unit, MetricKind?, string)"/>).
/// The last 1024 frames are kept; reading them never allocates.
/// </summary>
/// <example>
/// A frame counter in a game's HUD:
/// <code>
/// var fps = Performance.Stats(Stat.Fps, 60);
/// label.Text = $"{fps.Average:0} FPS (1% low {fps.Low1Percent:0})";
/// </code>
/// What makes frames stutter:
/// <code>
/// Performance.Watch("Physics: step");
/// Performance.SpikeDetected += spike => Log.Warn(spike.ToString());
/// </code>
/// </example>
public static unsafe class Performance
{
    private static readonly string?[] s_names = new string?[512];
    private static readonly string?[] s_groups = new string?[512];
    private static ulong s_spikesSeen = ulong.MaxValue;

    /// <summary>Registers a metric of the game (or finds the one with this name). Call it once and keep the result.</summary>
    /// <param name="name">Shown in charts, the profiler and CSV files; also what a <c>Chart</c> binds to.</param>
    /// <param name="unit">What its values are.</param>
    /// <param name="kind">How a frame's value is made; default: <see cref="MetricKind.Time"/> for milliseconds, else <see cref="MetricKind.Value"/>.</param>
    /// <param name="group">The module it shows under in the profiler.</param>
    /// <returns>The metric (<see cref="Metric.IsValid"/> false when 512 metrics are used).</returns>
    public static Metric Metric(string name, Unit unit = Unit.Count, MetricKind? kind = null, string group = "Game")
    {
        if (Native.Api == null) return new Metric(-1);
        var k = kind ?? (unit == Unit.Milliseconds ? MetricKind.Time : MetricKind.Value);
        Span<byte> n = stackalloc byte[256], g = stackalloc byte[128];
        fixed (byte* pn = Utf8(name, n), pg = Utf8(group, g))
            return new Metric(Native.Api->PerfMetric(pn, (int)unit, (int)k, pg));
    }

    /// <summary>The metric with this name (a built-in statistic, a package's or the game's), or an invalid one.</summary>
    /// <param name="name">Its name, e.g. "Frame time" or "Ping".</param>
    /// <returns>The metric.</returns>
    public static Metric Find(string name)
    {
        if (Native.Api == null) return new Metric(-1);
        Span<byte> n = stackalloc byte[256];
        fixed (byte* pn = Utf8(name, n)) return new Metric(Native.Api->PerfFind(pn));
    }

    /// <summary>How many metrics there are (ids 0 .. MetricCount - 1, the built-in statistics first).</summary>
    public static int MetricCount => Native.Api != null ? Native.Api->PerfCount() : 0;
    /// <summary>A metric by its id.</summary>
    /// <param name="id">0 .. MetricCount - 1.</param>
    /// <returns>The metric.</returns>
    public static Metric MetricAt(int id) => new(id >= 0 && id < MetricCount ? id : -1);

    /// <summary>The value of a statistic in the last complete frame.</summary>
    /// <param name="stat">The statistic.</param>
    /// <returns>Its value.</returns>
    public static float Value(Stat stat) => ((Metric)stat).Value;
    /// <summary>Statistics of a built-in value over the last frames. Does not allocate.</summary>
    /// <param name="stat">The statistic.</param>
    /// <param name="frames">How many of the newest frames (0: all kept).</param>
    /// <returns>Average, extremes, percentiles.</returns>
    public static MetricStats Stats(Stat stat, int frames = 0) => ((Metric)stat).Stats(frames);
    /// <summary>The newest values of a statistic (oldest first). Does not allocate.</summary>
    /// <param name="stat">The statistic.</param>
    /// <param name="destination">Where to.</param>
    /// <returns>How many were copied.</returns>
    public static int History(Stat stat, Span<float> destination) => ((Metric)stat).History(destination);
    /// <summary>How many of the newest frames together last this long.</summary>
    /// <param name="seconds">Seconds.</param>
    /// <returns>A number of frames (at least 1 once there are frames).</returns>
    public static int FramesIn(double seconds) => Native.Api != null ? (int)Native.Api->PerfFramesIn(seconds) : 0;
    /// <summary>Frames since the game started.</summary>
    public static long Frame => Native.Api != null ? (long)Native.Api->PerfFrames() : 0;

    /// <summary>Sums every frame the time of an existing profiler zone (all threads), without recording: e.g. "Physics: step",
    /// a system's name, a zone of your own <see cref="Profiler.Zone"/>. Its frames show in <see cref="Spike"/>s too.</summary>
    /// <param name="zone">The zone's name as the profiler shows it.</param>
    /// <returns>The zone's metric (milliseconds per frame, group "Zones").</returns>
    public static Metric Watch(string zone)
    {
        if (Native.Api == null) return new Metric(-1);
        Span<byte> n = stackalloc byte[256];
        fixed (byte* pn = Utf8(zone, n)) return new Metric(Native.Api->PerfWatch(pn));
    }

    /// <summary>Stops watching a zone.</summary>
    /// <param name="zone">The zone's name.</param>
    public static void Unwatch(string zone)
    {
        if (Native.Api == null) return;
        Span<byte> n = stackalloc byte[256];
        fixed (byte* pn = Utf8(zone, n)) Native.Api->PerfUnwatch(pn);
    }

    /// <summary>A frame longer than this (ms) is a spike; 0 (default): automatic, twice the recent average and at least 8 ms more.</summary>
    public static float SpikeThreshold
    {
        get => Native.Api != null ? Native.Api->PerfSpikeThreshold() : 0;
        set
        {
            if (Native.Api != null) Native.Api->PerfSetSpikeThreshold(value);
        }
    }

    /// <summary>A frame was much longer than the ones before (raised on the main thread, the frame after).</summary>
    public static event Action<Spike>? SpikeDetected;

    /// <summary>The newest spikes (newest last; up to 32 are kept). Does not allocate.</summary>
    /// <param name="destination">Where to.</param>
    /// <returns>How many were copied.</returns>
    public static int Spikes(Span<Spike> destination)
    {
        if (Native.Api == null || destination.IsEmpty) return 0;
        NativeSpike* tmp = stackalloc NativeSpike[32];
        int n = (int)Native.Api->PerfSpikes(tmp, (uint)Math.Min(destination.Length, 32));
        for (int i = 0; i < n; i++) destination[i] = new Spike(tmp[i]);
        return n;
    }

    /// <summary>A short line for a log, a console or a HUD: FPS and 1% low, frame time with p95 / p99, CPU, GPU, waits,
    /// draw calls, ping, memory.</summary>
    /// <param name="frames">Over how many of the newest frames (0: all kept).</param>
    /// <returns>The text.</returns>
    public static string Summary(int frames = 0)
    {
        if (Native.Api == null) return "";
        byte* buffer = stackalloc byte[512];
        uint n = Native.Api->PerfSummary(buffer, 512, (uint)Math.Max(frames, 0));
        return Encoding.UTF8.GetString(buffer, (int)Math.Min(n, 511u));
    }

    /// <summary>Writes the last frames of every statistic and metric as CSV (one row per frame).</summary>
    /// <param name="path">The file.</param>
    /// <param name="seconds">How far back (0: all kept).</param>
    /// <returns>False when it could not be written (logged).</returns>
    public static bool WriteCsv(string path, double seconds = 0)
    {
        if (Native.Api == null) return false;
        Span<byte> p = stackalloc byte[1024];
        fixed (byte* pp = Utf8(path, p)) return Native.Api->PerfWriteCsv(pp, seconds > 0 ? (uint)FramesIn(seconds) : 0) != 0;
    }

    /// <summary>Keeps every frame for <paramref name="seconds"/>, then writes them to <paramref name="path"/> (and each
    /// metric's statistics to <c>*.summary.csv</c>); the game client and the dedicated server then quit. The same as
    /// the command line option <c>--benchmark &lt;seconds&gt; &lt;file.csv&gt;</c>.</summary>
    /// <param name="seconds">How long.</param>
    /// <param name="path">The CSV file.</param>
    public static void StartBenchmark(double seconds, string path)
    {
        if (Native.Api == null) return;
        Span<byte> p = stackalloc byte[1024];
        fixed (byte* pp = Utf8(path, p)) Native.Api->PerfStartBenchmark(seconds, pp);
    }

    /// <summary>A benchmark (<see cref="StartBenchmark"/>, <c>--benchmark</c>) is collecting frames.</summary>
    public static bool BenchmarkRunning => Native.Api != null && Native.Api->PerfBenchmarkState() == 1;

    /// <summary>Server: sends the server's statistics (tick time, tick rate, entities, players) to a player every
    /// <paramref name="interval"/> seconds, or stops (0). The player's game reads them as <see cref="Stat.ServerTickTime"/>
    /// and the other server statistics. Nobody gets them unless the game asks (e.g. for administrators).</summary>
    /// <param name="player">Who.</param>
    /// <param name="interval">Seconds between two (at least 0.1), 0 to stop.</param>
    public static void SendServerStats(Player player, float interval = 1f)
    {
        void* process = WorldContext.Current switch
        {
            ServerContext s => s.Process,
            GlobalContext g => g.Process,
            _ => throw new InvalidOperationException("only server code sends the server's statistics"),
        };
        Native.Api->ProcessSendServerStats(process, player.Id, interval);
    }

    internal static string NameOf(int id)
    {
        if (id < 0 || id >= s_names.Length || Native.Api == null) return "";
        return s_names[id] ??= Utf8String(Native.Api->PerfName(id));
    }

    internal static string GroupOf(int id)
    {
        if (id < 0 || id >= s_groups.Length || Native.Api == null) return "";
        return s_groups[id] ??= Utf8String(Native.Api->PerfGroup(id));
    }

    // once per frame (Bootstrap.PerfSample): spikes found since the last frame
    internal static void RaiseSpikes()
    {
        ulong count = Native.Api->PerfSpikeCount();
        if (s_spikesSeen == ulong.MaxValue || SpikeDetected == null)
        {
            s_spikesSeen = count;
            return;
        }
        if (count == s_spikesSeen) return;
        ulong fresh = Math.Min(count - s_spikesSeen, 32);
        s_spikesSeen = count;
        NativeSpike* tmp = stackalloc NativeSpike[32];
        uint n = Native.Api->PerfSpikes(tmp, (uint)fresh);
        for (uint i = 0; i < n; i++)
        {
            try
            {
                SpikeDetected?.Invoke(new Spike(tmp[i]));
            }
            catch (Exception ex)
            {
                Log.Error($"Performance.SpikeDetected: {ex}");
            }
        }
    }

    private static string Utf8String(byte* p) => p == null ? "" : System.Runtime.InteropServices.Marshal.PtrToStringUTF8((IntPtr)p) ?? "";

    private static Span<byte> Utf8(string text, Span<byte> buffer)
    {
        int bytes = Encoding.UTF8.GetByteCount(text);
        if (bytes + 1 > buffer.Length) buffer = new byte[bytes + 1];
        int n = Encoding.UTF8.GetBytes(text, buffer);
        buffer[n] = 0;
        return buffer[..(n + 1)];
    }
}
