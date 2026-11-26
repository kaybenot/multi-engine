using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>
/// Network time: integer microseconds since the map instance started, the same scale on the server and on every
/// client (docs/design/realtime-interactions.md). The server's time is the time of its ticks (a pause stops it, the
/// time scale does not change it); a client estimates it by synchronizing its clock with the server, so an input
/// recorded at <see cref="Now"/> on a client and an event at the same value on the server happened at the same moment.
/// Integers, so windows, phases of actions and trajectories compare the same way on both sides.
/// </summary>
/// <remarks>A client starts synchronizing the first time something asks for the time (or a package that needs it is
/// on, or Project Settings &gt; Network &gt; Network time is always on). Until then <see cref="Now"/> is the time of
/// the newest state it received.</remarks>
/// <example>
/// <code>
/// long now = NetTime.Now;
/// long inHalfASecond = now + NetTime.FromSeconds(0.5);
/// uint tick = NetTime.TimeToTick(now);
/// </code>
/// </example>
public static unsafe class NetTime
{
    [DllImport("me.netcode", EntryPoint = "meNetNow")]
    private static extern long NativeNow(nint host, int isServer);
    [DllImport("me.netcode", EntryPoint = "meNetTickRate")]
    private static extern uint NativeTickRate(nint host, int isServer);
    [DllImport("me.netcode", EntryPoint = "meNetClock")]
    private static extern int NativeClock(nint host, float* out4);

    /// <summary>Microseconds in a second.</summary>
    public const long Second = 1_000_000;
    /// <summary>Microseconds in a millisecond.</summary>
    public const long Millisecond = 1_000;
    /// <summary>No time (an input buffer that has received nothing yet).</summary>
    public const long None = long.MinValue;

    /// <summary>The network time now. Server: the time of the tick being simulated. Client: the estimate of the
    /// server's time (the own, predicted entity lives at this time; others are shown somewhat behind it).</summary>
    public static long Now => CurrentWorld.NativeHost == 0 ? 0 : NativeNow(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0);

    /// <summary>The server's ticks per second (the instance this world is, or the client is in).</summary>
    public static uint TickRate => CurrentWorld.NativeHost == 0 ? 0 : NativeTickRate(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0);

    /// <summary>The time of a tick (the state numbered <paramref name="tick"/> describes this moment).</summary>
    /// <param name="tick">A server tick.</param>
    public static long TickToTime(uint tick)
    {
        uint rate = Math.Max(1u, TickRate);
        return (long)tick * Second / rate;
    }

    /// <summary>The tick whose time is at or before <paramref name="time"/>.</summary>
    /// <param name="time">A network time.</param>
    public static uint TimeToTick(long time)
    {
        if (time <= 0) return 0;
        uint rate = Math.Max(1u, TickRate);
        return (uint)(time * rate / Second);
    }

    /// <summary>Seconds as network time (rounded to a microsecond).</summary>
    /// <param name="seconds">Seconds.</param>
    public static long FromSeconds(double seconds) => (long)Math.Round(seconds * Second);
    /// <summary>Milliseconds as network time.</summary>
    /// <param name="milliseconds">Milliseconds.</param>
    public static long FromMilliseconds(double milliseconds) => (long)Math.Round(milliseconds * Millisecond);
    /// <summary>Network time (or a difference of two) as seconds.</summary>
    /// <param name="time">Microseconds.</param>
    public static double ToSeconds(long time) => time / (double)Second;

    /// <summary>Client: true once the clock is synchronized with the server's.</summary>
    public static bool Synced => Clock(out _, out _, out _);
    /// <summary>Client: the round trip to the server measured by the clock synchronization, in ms (smoothed).</summary>
    public static float RoundTripMs
    {
        get
        {
            Clock(out float rtt, out _, out _);
            return rtt;
        }
    }
    /// <summary>Client: how much the round trip varies, in ms.</summary>
    public static float JitterMs
    {
        get
        {
            Clock(out _, out _, out float jitter);
            return jitter;
        }
    }

    private static bool Clock(out float rtt, out float best, out float jitter)
    {
        rtt = best = jitter = 0;
        if (CurrentWorld.NativeHost == 0 || CurrentWorld.IsServer) return false;
        float* v = stackalloc float[4];
        int synced = NativeClock(CurrentWorld.NativeHost, v);
        rtt = v[0];
        best = v[1];
        jitter = v[2];
        return synced != 0;
    }
}

/// <summary>
/// One input of a player with its exact time, as the server has it (<see cref="Inputs"/>): an input action marked
/// Network in Project Settings &gt; Input changed (pressed, released, a new value), or something the engine or a
/// package recorded on a channel of its own.
/// </summary>
[StructLayout(LayoutKind.Sequential, Size = 32)]
public unsafe struct InputEvent
{
    /// <summary>The client's network time when it read its devices (moved into the plausible range by the server:
    /// <see cref="Clamped"/>).</summary>
    public long Time;
    /// <summary>Numbered by the client without gaps.</summary>
    public uint Sequence;
    /// <summary>The channel: an input action's number (<see cref="Inputs.Channel"/>), or the engine's / a package's.</summary>
    public ushort Channel;
    /// <summary>Bits: 1 = the time was moved into the plausible range, 2 = inputs before this one were lost for good.</summary>
    public byte Flags;
    /// <summary>Bytes of <see cref="Data"/> used.</summary>
    public byte Size;
    /// <summary>The payload (an input action: x, y as floats, then a byte of edges: 1 pressed, 2 released).</summary>
    public fixed byte Data[16];

    /// <summary>The server moved the time into the plausible range (a clock running fast, packets held back).</summary>
    public readonly bool Clamped => (Flags & 1) != 0;
    /// <summary>Inputs before this one were lost for good (the client could not repeat them any more).</summary>
    public readonly bool AfterGap => (Flags & 2) != 0;
    /// <summary>An input action: its value (a button: 1 pressed, 0 released; an axis; x of a vector).</summary>
    public readonly float X
    {
        get
        {
            fixed (byte* d = Data) return *(float*)d;
        }
    }
    /// <summary>An input action: y of a vector.</summary>
    public readonly float Y
    {
        get
        {
            fixed (byte* d = Data) return *(float*)(d + 4);
        }
    }
    /// <summary>An input action: it went down at this moment.</summary>
    public readonly bool Pressed
    {
        get
        {
            fixed (byte* d = Data) return Size > 8 && (d[8] & 1) != 0;
        }
    }
    /// <summary>An input action: it went up at this moment.</summary>
    public readonly bool Released
    {
        get
        {
            fixed (byte* d = Data) return Size > 8 && (d[8] & 2) != 0;
        }
    }
    /// <summary>A 32-bit word of the payload (channels of packages).</summary>
    /// <param name="index">0..3.</param>
    public readonly uint Word(int index)
    {
        if ((uint)index > 3) throw new ArgumentOutOfRangeException(nameof(index));
        fixed (byte* d = Data) return *(uint*)(d + index * 4);
    }
}

/// <summary>
/// The input stream: a player's inputs with exact times. On the client, input actions marked Network in
/// Project Settings &gt; Input are sent by the engine (every press, release and change of value, at the moment the
/// devices were read), many times over against loss. On the server, every input of a player is here up to its
/// <see cref="Watermark"/>: game code reads what arrived in this tick (<see cref="ThisTick"/>), interaction resolvers
/// read the inputs around a moment (<see cref="Range"/>).
/// </summary>
/// <example>
/// <code>
/// // server: a block pressed 40 ms ago on the player's screen counts from that moment
/// int block = Inputs.Channel(InputActions.Player.Block);   // once, in OnStart
/// foreach (var e in Inputs.ThisTick(player))
///     if (e.Channel == block &amp;&amp; e.Pressed) Actions.Start(hero, blockAction, at: e.Time);
/// </code>
/// </example>
public static unsafe class Inputs
{
    [DllImport("me.netcode", EntryPoint = "meNetRecordInput")]
    private static extern int NativeRecord(nint host, uint channel, byte* data, uint size);
    [DllImport("me.netcode", EntryPoint = "meNetInputWatermark")]
    private static extern long NativeWatermark(nint host, uint client);
    [DllImport("me.netcode", EntryPoint = "meNetInputNew")]
    private static extern uint NativeNew(nint host, uint client, InputEvent* outEvents, uint max);
    [DllImport("me.netcode", EntryPoint = "meNetInputRange")]
    private static extern uint NativeRange(nint host, uint client, long from, long to, InputEvent* outEvents, uint max);
    [DllImport("me.netcode", EntryPoint = "meNetInputRate")]
    private static extern void NativeRate(nint host, uint channel, float perSecond, float burst);
    [DllImport("me.netcode", EntryPoint = "meNetInputLag")]
    private static extern void NativeLag(nint host, uint client, float* out3);

    /// <summary>The first channel of the engine and packages: input actions use 0 up to this.</summary>
    public const int EngineChannels = 0xFF00;

    [ThreadStatic] private static InputEvent[]? t_buffer;

    /// <summary>
    /// The channel of an input action marked Network ("Player/Block" or "Block"): its number among the network actions
    /// in Project Settings &gt; Input, the same on the server and the client. -1: no such network action. Look it up
    /// once (OnStart), not every tick.
    /// </summary>
    /// <param name="action">The action's name (<c>InputActions.Player.Block</c>).</param>
    public static int Channel(string action) => NetworkActions.ChannelOf(action);

    /// <summary>Client: records an input on a channel of your own (the engine already sends network actions). Use
    /// channels below <see cref="EngineChannels"/> that no network action uses (above their count).</summary>
    /// <param name="channel">The channel.</param>
    /// <param name="data">Up to 16 bytes of payload.</param>
    /// <returns>False when the oldest unconfirmed input had to be dropped (the server will see a gap).</returns>
    public static bool Record(int channel, ReadOnlySpan<byte> data)
    {
        if (CurrentWorld.IsServer) throw new InvalidOperationException("Inputs.Record is for clients");
        if ((uint)channel >= EngineChannels) throw new ArgumentOutOfRangeException(nameof(channel));
        fixed (byte* d = data) return NativeRecord(CurrentWorld.NativeHost, (uint)channel, d, (uint)Math.Min(16, data.Length)) != 0;
    }

    internal static void RecordNative(nint client, int channel, float x, float y, byte edges)
    {
        byte* d = stackalloc byte[9];
        *(float*)d = x;
        *(float*)(d + 4) = y;
        d[8] = edges;
        NativeRecord(client, (uint)channel, d, 9);
    }

    /// <summary>Server: every input of the player up to this time is here (or lost for good in a gap);
    /// <see cref="NetTime.None"/> before the first.</summary>
    /// <param name="player">The player.</param>
    public static long Watermark(Player player) => NativeWatermark(ServerHost, player.Id);

    /// <summary>Server: the player's inputs that arrived for this tick, in order. Valid until the next call on this
    /// thread.</summary>
    /// <param name="player">The player.</param>
    public static ReadOnlySpan<InputEvent> ThisTick(Player player)
    {
        nint host = ServerHost;
        var buffer = t_buffer ??= new InputEvent[64];
        fixed (InputEvent* b = buffer)
        {
            uint n = NativeNew(host, player.Id, b, (uint)buffer.Length);
            if (n > buffer.Length)
            {
                t_buffer = buffer = new InputEvent[(int)n];
                fixed (InputEvent* b2 = buffer) n = NativeNew(host, player.Id, b2, (uint)buffer.Length);
            }
            return new ReadOnlySpan<InputEvent>(buffer, 0, (int)n);
        }
    }

    /// <summary>Server: the player's inputs still kept with a time in [<paramref name="from"/>, <paramref name="to"/>],
    /// in order, copied into <paramref name="output"/>.</summary>
    /// <param name="player">The player.</param>
    /// <param name="from">Network time.</param>
    /// <param name="to">Network time.</param>
    /// <param name="output">Where to copy them.</param>
    /// <returns>How many matched (may be more than fit into <paramref name="output"/>).</returns>
    public static int Range(Player player, long from, long to, Span<InputEvent> output)
    {
        fixed (InputEvent* o = output) return (int)NativeRange(ServerHost, player.Id, from, to, o, (uint)output.Length);
    }

    /// <summary>Server: the most events of a channel a second for every player of this map instance (measured on the
    /// events' own times; more are not used and are counted in <see cref="NetTelemetry"/>). Replaces Project Settings &gt;
    /// Network &gt; Input events per second for this channel.</summary>
    /// <param name="channel">The channel (<see cref="Channel"/>).</param>
    /// <param name="perSecond">Events per second (0: no limit).</param>
    /// <param name="burst">How many may come at once.</param>
    public static void SetRate(int channel, float perSecond, float burst = 8f)
    {
        if ((uint)channel >= EngineChannels) throw new ArgumentOutOfRangeException(nameof(channel));
        NativeRate(ServerHost, (uint)channel, perSecond, burst);
    }

    /// <summary>Server: how late the player's inputs arrive (the server's time minus the time they cover, smoothed),
    /// how much that varies, and how many times inputs were lost for good.</summary>
    /// <param name="player">The player.</param>
    public static (float LagMs, float JitterMs, int Gaps) Lag(Player player)
    {
        float* v = stackalloc float[3];
        NativeLag(ServerHost, player.Id, v);
        return (v[0], v[1], (int)v[2]);
    }

    private static nint ServerHost
    {
        get
        {
            if (!CurrentWorld.IsServer || CurrentWorld.IsGlobal) throw new InvalidOperationException("the input buffer is on the server, in a map instance");
            return CurrentWorld.NativeHost;
        }
    }
}

// The input actions marked Network, numbered in the order of Project Settings > Input (maps, then actions): the
// channels of the input stream, the same on both sides because both read the same settings.
internal static class NetworkActions
{
    private static System.Text.Json.Nodes.JsonObject? s_section;
    private static Dictionary<string, int> s_channels = new(StringComparer.Ordinal);

    public static int ChannelOf(string action)
    {
        Refresh();
        lock (s_channels) return s_channels.TryGetValue(action, out int c) ? c : -1;
    }

    private static void Refresh()
    {
        var section = Runtime.EngineEnvironment.Section("Input");
        if (ReferenceEquals(section, s_section)) return;
        var channels = new Dictionary<string, int>(StringComparer.Ordinal);
        var maps = new HashSet<string>(StringComparer.Ordinal);
        int next = 0;
        // the same maps and actions the input settings reader keeps (named, the first of a name)
        if (section?["maps"] is System.Text.Json.Nodes.JsonArray mapList)
            foreach (var map in mapList.OfType<System.Text.Json.Nodes.JsonObject>())
            {
                string mapName = Runtime.EngineEnvironment.Text(map["name"]) ?? "";
                if (mapName.Length == 0 || !maps.Add(mapName)) continue;
                if (map["actions"] is not System.Text.Json.Nodes.JsonArray actions) continue;
                var names = new HashSet<string>(StringComparer.Ordinal);
                foreach (var a in actions.OfType<System.Text.Json.Nodes.JsonObject>())
                {
                    string name = Runtime.EngineEnvironment.Text(a["name"]) ?? "";
                    if (name.Length == 0 || !names.Add(name)) continue;
                    if (a["network"] is not System.Text.Json.Nodes.JsonValue v || !v.TryGetValue(out bool on) || !on) continue;
                    int channel = next++;
                    channels.TryAdd($"{mapName}/{name}", channel);
                    channels.TryAdd(name, channel);  // "Block": the first map that has it
                }
            }
        lock (s_channels) s_channels = channels;
        s_section = section;
    }
}
