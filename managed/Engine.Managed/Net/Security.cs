using System.Reflection;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>
/// Marks a static method that checks the inputs of players on the server before game code, predicted steps and
/// interaction judges see them: <c>static bool Validate(Player player, in InputEvent e)</c>. Returning false refuses
/// the input (it is not in <see cref="Inputs.ThisTick"/>, <see cref="Inputs.Range"/>, nor in what a judge pressed)
/// and is counted in the player's <see cref="NetTelemetry"/>. With an action's name it sees only that channel.
/// It runs for every input that arrives: keep it a few comparisons, without allocations.
/// </summary>
/// <example>
/// <code>
/// // an aim direction must be a unit vector
/// [InputValidator("Player/Aim")]
/// static bool Aim(Player p, in InputEvent e) =&gt; MathF.Abs(e.X * e.X + e.Y * e.Y - 1f) &lt; 0.01f;
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Method, Inherited = false)]
public sealed class InputValidatorAttribute : Attribute
{
    /// <summary>The input action it checks ("Player/Block"); null: every game channel.</summary>
    public string? Action { get; }
    /// <summary>Checks every game channel.</summary>
    public InputValidatorAttribute() { }
    /// <summary>Checks one network input action.</summary>
    /// <param name="action">Its name (<c>InputActions.Player.Block</c>).</param>
    public InputValidatorAttribute(string action) => Action = action;
}

/// <summary>What the server measured of a player (<see cref="NetTelemetry.Of"/>).</summary>
[StructLayout(LayoutKind.Sequential, Size = 128)]
public struct PlayerTelemetry
{
    /// <summary>The player.</summary>
    public uint Client;
    /// <summary>Round trip the transport measured (0: not known).</summary>
    public float RttMs;
    /// <summary>Its variation.</summary>
    public float RttJitterMs;
    /// <summary>Packets lost, 0..100.</summary>
    public float LossPercent;
    /// <summary>How late its inputs arrive (the server's time minus the time they cover, smoothed).</summary>
    public float InputLagMs;
    /// <summary>How much that varies.</summary>
    public float InputJitterMs;
    /// <summary>Inputs received.</summary>
    public ulong Inputs;
    /// <summary>Inputs that came again (the redundancy against loss).</summary>
    public ulong Duplicates;
    /// <summary>Times inputs were lost for good.</summary>
    public ulong Gaps;
    /// <summary>Inputs lost in those gaps.</summary>
    public ulong LostInputs;
    /// <summary>Input times moved into the plausible range (held back too long, or from the future).</summary>
    public ulong Clamped;
    /// <summary>Inputs over their channel's rate (not used).</summary>
    public ulong RateLimited;
    /// <summary>Inputs refused by the game's <see cref="InputValidatorAttribute">validators</see>.</summary>
    public ulong Rejected;
    /// <summary>View delays it reported that were bigger than its lag allows (cut down).</summary>
    public ulong OffsetsLimited;
    /// <summary>Its clock against the server's in the last window (1: the same; 1.3: 30 % fast).</summary>
    public double ClockRate;
    /// <summary>Windows in which its clock ran more than 3 % fast.</summary>
    public uint FastClockWindows;
    private int _fastClock;
    /// <summary>The furthest its inputs claimed to be ahead of the server's time.</summary>
    public float MaxAheadMs;
    private uint _pad;
    /// <summary>Interactions it judged (its view counted).</summary>
    public ulong Judged;
    /// <summary>...of them resolved at the limit without its inputs (it held them back, or a bad connection).</summary>
    public ulong JudgedAtLimit;
    /// <summary>Its clock is suspected of running fast (two windows in a row). Its inputs are clamped anyway.</summary>
    public readonly bool FastClock => _fastClock != 0;
}

/// <summary>
/// What the server measures of every player of a map instance (connection, inputs, clock, judging) and the
/// instance's aggregates. The engine only measures and reports: what to do with a suspect is the game's decision.
/// </summary>
/// <example>
/// <code>
/// var t = NetTelemetry.Of(player);
/// if (t.FastClock || t.OffsetsLimited &gt; 100) Log.Warn($"player {player.Id}: clock {t.ClockRate:F2}x");
/// File.WriteAllText("telemetry.json", NetTelemetry.ExportJson());
/// </code>
/// </example>
public static unsafe class NetTelemetry
{
    [DllImport("me.netcode", EntryPoint = "meNetTelemetry")]
    private static extern int NativeOf(nint host, uint client, PlayerTelemetry* output);
    [DllImport("me.netcode", EntryPoint = "meNetTelemetryJson")]
    private static extern uint NativeJson(nint host, byte* buffer, uint capacity);

    /// <summary>Server (a map instance): what it measured of a player (all zero: not in this instance).</summary>
    /// <param name="player">The player.</param>
    public static PlayerTelemetry Of(Player player)
    {
        PlayerTelemetry t;
        if (NativeOf(Host, player.Id, &t) == 0) t = default;
        return t;
    }

    /// <summary>Server (a map instance): every player and the aggregates (means, 95th percentiles, sums, suspects)
    /// as JSON, to log or export.</summary>
    public static string ExportJson()
    {
        nint host = Host;
        uint need = NativeJson(host, null, 0);
        if (need == 0) return "{}";
        var bytes = new byte[need];
        fixed (byte* b = bytes) need = NativeJson(host, b, (uint)bytes.Length);
        return System.Text.Encoding.UTF8.GetString(bytes, 0, (int)Math.Min(need, (uint)bytes.Length) - 1);
    }

    private static nint Host
    {
        get
        {
            if (!CurrentWorld.IsServer || CurrentWorld.IsGlobal) throw new InvalidOperationException("telemetry is on the server, in a map instance");
            return CurrentWorld.NativeHost;
        }
    }
}

// Runs the game's [InputValidator] methods on a map instance's inputs of the tick, before anything reads them.
internal sealed unsafe class InputValidatorRunner
{
    [DllImport("me.netcode", EntryPoint = "meNetInputPlayers")]
    private static extern uint NativePlayers(nint host, uint* output, uint max);
    [DllImport("me.netcode", EntryPoint = "meNetInputReject")]
    private static extern int NativeReject(nint host, uint client, uint seq);

    internal delegate bool Validator(Player player, in InputEvent e);

    private readonly List<(string? Action, int Channel, Validator Check)> _validators = new();
    private uint[] _players = new uint[16];
    private uint[] _refused = new uint[16];

    public static InputValidatorRunner? Create(IReadOnlyList<Type> types)
    {
        var runner = new InputValidatorRunner();
        foreach (var type in types)
            foreach (var m in type.GetMethods(BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
            {
                var attr = m.GetCustomAttribute<InputValidatorAttribute>();
                if (attr is null) continue;
                var p = m.GetParameters();
                if (m.ReturnType != typeof(bool) || p.Length != 2 || p[0].ParameterType != typeof(Player) || p[1].ParameterType != typeof(InputEvent).MakeByRefType())
                {
                    Log.Error($"[InputValidator] {type.FullName}.{m.Name}: the method must be 'static bool {m.Name}(Player player, in InputEvent e)'");
                    continue;
                }
                runner._validators.Add((attr.Action, -2, m.CreateDelegate<Validator>()));
            }
        return runner._validators.Count > 0 ? runner : null;
    }

    public void Run()
    {
        if (CurrentWorld.IsGlobal) return;
        nint host = CurrentWorld.NativeHost;
        if (host == 0) return;
        // channels of actions: looked up once (the input settings are read by then)
        for (int i = 0; i < _validators.Count; i++)
            if (_validators[i].Channel == -2)
            {
                var v = _validators[i];
                _validators[i] = (v.Action, v.Action is null ? -1 : Inputs.Channel(v.Action), v.Check);
                if (v.Action is not null && _validators[i].Channel < 0) Log.Warn($"[InputValidator] no network input action '{v.Action}'");
            }
        uint n;
        fixed (uint* p = _players) n = NativePlayers(host, p, (uint)_players.Length);
        if (n > _players.Length)
        {
            _players = new uint[(int)n];
            fixed (uint* p = _players) n = NativePlayers(host, p, (uint)_players.Length);
        }
        for (int i = 0; i < n; i++)
        {
            var player = new Player(_players[i]);
            var inputs = Inputs.ThisTick(player);
            int refused = 0;
            foreach (ref readonly var e in inputs)
            {
                if (e.Channel >= Inputs.EngineChannels) continue;
                bool ok = true;
                foreach (var (_, channel, check) in _validators)
                {
                    if (channel != -1 && channel != e.Channel) continue;
                    try { ok = check(player, in e); }
                    catch (Exception ex)
                    {
                        Log.Error($"[InputValidator] {ex}");
                        ok = false;
                    }
                    if (!ok) break;
                }
                if (ok) continue;
                if (refused == _refused.Length) Array.Resize(ref _refused, refused * 2);
                _refused[refused++] = e.Sequence;
            }
            for (int r = 0; r < refused; r++) NativeReject(host, player.Id, _refused[r]);
        }
    }
}
