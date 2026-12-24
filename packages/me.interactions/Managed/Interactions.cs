using System.Numerics;
using System.Reflection;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>How an interaction type is judged (Project Settings &gt; Interactions).</summary>
public enum JudgePolicy : byte
{
    /// <summary>As the target saw it: its delay of the group, its inputs up to the moment it saw the contact.</summary>
    TargetView = 0,
    /// <summary>As the source saw it (aiming a shot).</summary>
    SourceView = 1,
    /// <summary>On the server's time, without compensation (AI, the environment; a party without a client).</summary>
    ServerTime = 2,
}

/// <summary>
/// A static method of shared game code (Scripts/Shared) that decides an interaction type:
/// <c>static InteractionResult Resolve(in InteractionContext ctx)</c>. A pure function: it reads the context (the
/// parties as the judge saw them, the judge's inputs, the actions' windows at the right times) and returns the outcome;
/// it changes nothing (the game applies results in an <see cref="InteractionResolved"/> handler). The server runs it
/// for the result; the judge's client runs the same one to show the result at once.
/// </summary>
/// <example>
/// <code>
/// [InteractionResolver(InteractionTypes.Hit)]
/// static InteractionResult Hit(in InteractionContext ctx)
/// {
///     long seen = ctx.JudgeTime;   // the target's own time when it saw the blow land
///     if (Actions.IsInWindow(ctx.Target, ActionTags.Parry, seen)) return InteractionResult.Of(Outcomes.Parried);
///     if (Actions.IsInWindow(ctx.Target, ActionTags.Block, seen)) return InteractionResult.Of(Outcomes.Blocked);
///     return InteractionResult.Of(Outcomes.Hit);
/// }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Method, Inherited = false)]
public sealed class InteractionResolverAttribute : Attribute
{
    /// <summary>The type it decides (<c>InteractionTypes.*</c>).</summary>
    public int Type { get; }
    /// <summary>A resolver of an interaction type.</summary>
    /// <param name="type">The type (<c>InteractionTypes.*</c>).</param>
    public InteractionResolverAttribute(int type) => Type = type;
}

/// <summary>What a resolver gets: the interaction and the parties as the judge saw them. C++:
/// me::interactions::InteractionContext.</summary>
[StructLayout(LayoutKind.Sequential, Size = 184)]
public unsafe struct InteractionContext
{
    /// <summary>The interaction's number.</summary>
    public ulong Id;
    /// <summary>The moment of contact on the server's axis (the time of the source's action).</summary>
    public long Contact;
    /// <summary>When the judge saw the contact, on its own clock: its own entity's time at that moment.</summary>
    public long JudgeTime;
    /// <summary>The delay it showed the other party with (<c>JudgeTime - JudgeDelay = Contact</c>).</summary>
    public long JudgeDelay;
    /// <summary>When the source's action was interrupted (<see cref="SourceInterrupted"/>).</summary>
    public long SourceInterruptedAt;
    /// <summary>The type (<c>InteractionTypes.*</c>).</summary>
    public uint Type;
    private uint _source, _target, _judge;
    /// <summary>The group the judge saw the other party in.</summary>
    public uint Group;
    private byte _policy, _inputsComplete, _hasSource, _hasTarget, _sourceInterrupted, _afterView, _serverSide, _payloadSize;
    /// <summary>The source's position as the judge saw it.</summary>
    public WorldPosition SourcePosition;
    /// <summary>The source's rotation as the judge saw it.</summary>
    public Quaternion SourceRotation;
    /// <summary>The target's position as the judge saw it.</summary>
    public WorldPosition TargetPosition;
    /// <summary>The target's rotation as the judge saw it.</summary>
    public Quaternion TargetRotation;
    private fixed byte _payload[32];

    /// <summary>The source.</summary>
    public readonly EntityId Source => new(_source);
    /// <summary>The target.</summary>
    public readonly EntityId Target => new(_target);
    /// <summary>The player whose view counts (none: the server's time).</summary>
    public readonly Player Judge => new(_judge);
    /// <summary>How it is judged (an AI party: ServerTime).</summary>
    public readonly JudgePolicy Policy => (JudgePolicy)_policy;
    /// <summary>The judge's inputs up to <see cref="JudgeTime"/> were all there (false: resolved at the compensation limit).</summary>
    public readonly bool InputsComplete => _inputsComplete != 0;
    /// <summary>The source's state is known (<see cref="SourcePosition"/>).</summary>
    public readonly bool HasSourceState => _hasSource != 0;
    /// <summary>The target's state is known (<see cref="TargetPosition"/>).</summary>
    public readonly bool HasTargetState => _hasTarget != 0;
    /// <summary>The source's action (package me.actions) was interrupted.</summary>
    public readonly bool SourceInterrupted => _sourceInterrupted != 0;
    /// <summary>...after the judge saw the contact (a trade of blows: the game decides); false with
    /// <see cref="SourceInterrupted"/>: before it, the blow never landed in the judge's view.</summary>
    public readonly bool SourceInterruptedAfterView => _afterView != 0;
    /// <summary>True on the server (the result that counts); false on the judge's client (a prediction).</summary>
    public readonly bool IsServer => _serverSide != 0;
    /// <summary>The payload given to the request.</summary>
    public readonly ReadOnlySpan<byte> Payload
    {
        get
        {
            fixed (byte* p = _payload) return new ReadOnlySpan<byte>(p, _payloadSize).ToArray();
        }
    }

    /// <summary>The judge's inputs from <paramref name="from"/> to <paramref name="to"/> (its network time) into
    /// <paramref name="output"/>: the server's copy on the server, the client's own on the judge's client — the same.</summary>
    /// <param name="from">Network time.</param>
    /// <param name="to">Network time.</param>
    /// <param name="output">Where to write them.</param>
    /// <returns>How many there are.</returns>
    public readonly int Inputs(long from, long to, Span<InputEvent> output) => Interactions.JudgeInputs(this, from, to, output);
    /// <summary>The judge's inputs of the last <paramref name="milliseconds"/> before it saw the contact.</summary>
    /// <param name="milliseconds">How far back.</param>
    /// <param name="output">Where to write them.</param>
    public readonly int InputsBefore(double milliseconds, Span<InputEvent> output) =>
        Inputs(JudgeTime - NetTime.FromMilliseconds(milliseconds), JudgeTime, output);
}

/// <summary>Up to 32 bytes of the game's data (a request's payload, a result's details); index it or use it as a span.</summary>
[System.Runtime.CompilerServices.InlineArray(32)]
public struct InteractionData
{
    private byte _first;
}

/// <summary>What a resolver decided.</summary>
public struct InteractionResult
{
    /// <summary>The game's outcome (0: nothing happened).</summary>
    public uint Outcome;
    /// <summary>The game's reason code (the log, the Interaction Debugger).</summary>
    public uint Reason;
    /// <summary>Bytes of <see cref="Data"/> used.</summary>
    public byte Size;
    /// <summary>The game's details (damage, a direction), up to 32 bytes (<see cref="Size"/> used).</summary>
    public InteractionData Data;

    /// <summary>An outcome (and a reason).</summary>
    /// <param name="outcome">The game's outcome.</param>
    /// <param name="reason">The game's reason code.</param>
    public static InteractionResult Of(uint outcome, uint reason = 0) => new() { Outcome = outcome, Reason = reason };
}

/// <summary>
/// An interaction resolved by the server: on the server for its game code (apply the result: damage, a stagger), on
/// every client that sees a party (effects). <see cref="Corrected"/>: the judge's client had predicted otherwise.
/// </summary>
[Event("MultiEngine.InteractionResolved")]
public partial struct InteractionResolved : IEvent
{
    /// <summary>The interaction's number.</summary>
    public ulong Id;
    /// <summary>The type.</summary>
    public uint Type;
    /// <summary>The source.</summary>
    public EntityId Source;
    /// <summary>The target.</summary>
    public EntityId Target;
    /// <summary>The moment of contact (server's axis).</summary>
    public long Contact;
    /// <summary>When the judge saw it.</summary>
    public long JudgeTime;
    /// <summary>The judge.</summary>
    public Player Judge;
    /// <summary>The outcome.</summary>
    public uint Outcome;
    /// <summary>The reason code.</summary>
    public uint Reason;
    /// <summary>How it was judged.</summary>
    public byte Policy;
    /// <summary>1: the judge's inputs were complete.</summary>
    public byte InputsComplete;
    /// <summary>1: this is the judge's own prediction (only in <see cref="InteractionPredicted"/>).</summary>
    public byte Predicted;
    /// <summary>1: the judge's client had predicted another outcome.</summary>
    public byte Corrected;
    /// <summary>Bytes of <see cref="Data"/> used.</summary>
    public byte DataSize;
    /// <summary>The result's details.</summary>
    public InteractionData Data;
    /// <summary>Bytes of <see cref="Payload"/> used.</summary>
    public byte PayloadSize;
    /// <summary>The request's payload (a projectile's number, the attack).</summary>
    public InteractionData Payload;
}

/// <summary>
/// The contact of an interaction shows on this client's screen now: its view of the source reached the moment of contact
/// (the judge: the moment it saw it). The time for a neutral contact effect and an elastic stop until the result
/// (<see cref="Presentation.HitStop"/>); <see cref="InteractionResolved"/> brings the variant the game chose.
/// </summary>
[Event("MultiEngine.InteractionContact")]
public partial struct InteractionContact : IEvent
{
    /// <summary>The interaction's number.</summary>
    public ulong Id;
    /// <summary>The type.</summary>
    public uint Type;
    /// <summary>The source.</summary>
    public EntityId Source;
    /// <summary>The target.</summary>
    public EntityId Target;
    /// <summary>The moment of contact (server's axis).</summary>
    public long Contact;
    /// <summary>1: this client judges it (it predicts the result now: <see cref="InteractionPredicted"/>).</summary>
    public byte Judge;
    /// <summary>How it is judged.</summary>
    public byte Policy;
}

/// <summary>The judge's client predicted an interaction's result the moment it saw the contact (shown at once; the
/// server's <see cref="InteractionResolved"/> follows, with <c>Corrected</c> when it decided otherwise).</summary>
[Event("MultiEngine.InteractionPredicted")]
public partial struct InteractionPredicted : IEvent
{
    /// <summary>The interaction's number.</summary>
    public ulong Id;
    /// <summary>The type.</summary>
    public uint Type;
    /// <summary>The source.</summary>
    public EntityId Source;
    /// <summary>The target.</summary>
    public EntityId Target;
    /// <summary>The moment of contact.</summary>
    public long Contact;
    /// <summary>When this client saw it.</summary>
    public long JudgeTime;
    /// <summary>The judge (this client's player).</summary>
    public Player Judge;
    /// <summary>The predicted outcome.</summary>
    public uint Outcome;
    /// <summary>The reason code.</summary>
    public uint Reason;
    /// <summary>How it is judged.</summary>
    public byte Policy;
    /// <summary>Always 1.</summary>
    public byte InputsComplete;
    /// <summary>Always 1.</summary>
    public byte Predicted;
    /// <summary>0.</summary>
    public byte Corrected;
    /// <summary>Bytes of <see cref="Data"/> used.</summary>
    public byte DataSize;
    /// <summary>The result's details.</summary>
    public InteractionData Data;
    /// <summary>Bytes of <see cref="Payload"/> used.</summary>
    public byte PayloadSize;
    /// <summary>The request's payload (a projectile's number, the attack).</summary>
    public InteractionData Payload;
}

/// <summary>
/// Judging interactions (package me.interactions): game code requests one (source, target, type, the moment of
/// contact) when it detects a contact (a sweep of an action's volume, a projectile); the engine waits until the judge's
/// inputs cover the moment it saw the contact (or the type's compensation limit), runs the type's
/// <see cref="InteractionResolverAttribute">resolver</see>, and sends <see cref="InteractionResolved"/> to the server's
/// game code and everyone who sees a party.
/// </summary>
public static unsafe class Interactions
{
    [DllImport("me.interactions", EntryPoint = "meInteractionsRequest")]
    private static extern ulong NativeRequest(nint host, uint source, uint target, uint type, long contact, byte* payload, uint size);
    [DllImport("me.interactions", EntryPoint = "meInteractionsBegin")]
    private static extern uint NativeBegin(nint host, int isServer);
    [DllImport("me.interactions", EntryPoint = "meInteractionsGet")]
    private static extern uint NativeGet(InteractionContext* outContexts, uint max);
    [DllImport("me.interactions", EntryPoint = "meInteractionsSubmit")]
    private static extern void NativeSubmit(nint host, int isServer, ulong id, uint outcome, uint reason, byte* data, uint size);
    [DllImport("me.interactions", EntryPoint = "meInteractionsClientStats")]
    private static extern void NativeClientStats(nint host, ulong* out6);
    [DllImport("me.netcode", EntryPoint = "meNetPredictionInputs")]
    private static extern uint NativeInputs(nint host, int isServer, uint owner, long from, long to, InputEvent* outEvents, uint max);

    /// <summary>Server: an interaction to judge (when game code detects a contact).</summary>
    /// <param name="source">Who acts (the attacker, the shooter).</param>
    /// <param name="target">Who it happens to.</param>
    /// <param name="type">The type (<c>InteractionTypes.*</c>).</param>
    /// <param name="contact">The moment of contact on the server's axis (the time in the source's action).</param>
    /// <param name="payload">Up to 32 bytes the resolver gets (the attack's id, a direction).</param>
    /// <returns>Its number (0: unknown type or entity).</returns>
    public static ulong Request(EntityId source, EntityId target, int type, long contact, ReadOnlySpan<byte> payload = default)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException("Interactions.Request is for the server");
        fixed (byte* p = payload) return NativeRequest(CurrentWorld.NativeHost, source.Value, target.Value, (uint)type, contact, p, (uint)payload.Length);
    }

    /// <summary>Client: how this client's predictions of interactions it judged went: judged, predicted, matched,
    /// corrected, late (the server's result came first), results received.</summary>
    public static (ulong Judged, ulong Predicted, ulong Matched, ulong Corrected, ulong Late, ulong Resolved) PredictionStats
    {
        get
        {
            ulong* v = stackalloc ulong[6];
            for (int i = 0; i < 6; i++) v[i] = 0;
            if (!CurrentWorld.IsServer) NativeClientStats(CurrentWorld.NativeHost, v);
            return (v[0], v[1], v[2], v[3], v[4], v[5]);
        }
    }

    internal static int JudgeInputs(in InteractionContext ctx, long from, long to, Span<InputEvent> output)
    {
        nint host = CurrentWorld.NativeHost;
        if (host == 0 || ctx.Judge.Id == 0) return 0;
        fixed (InputEvent* o = output) return (int)NativeInputs(host, CurrentWorld.IsServer ? 1 : 0, ctx.Judge.Id, from, to, o, (uint)output.Length);
    }

    // ---------------------------------------------------------------- the runner of resolvers

    internal delegate InteractionResult ResolverMethod(in InteractionContext ctx);

    internal sealed class Runner
    {
        private readonly Dictionary<uint, ResolverMethod> _resolvers = new();
        private InteractionContext[] _ready = new InteractionContext[16];

        public void Find(IReadOnlyList<Type> types)
        {
            _resolvers.Clear();
            foreach (var type in types)
                foreach (var m in type.GetMethods(BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
                {
                    var attr = m.GetCustomAttribute<InteractionResolverAttribute>();
                    if (attr is null) continue;
                    var p = m.GetParameters();
                    if (m.ReturnType != typeof(InteractionResult) || p.Length != 1 || p[0].ParameterType != typeof(InteractionContext).MakeByRefType())
                    {
                        Log.Error($"[InteractionResolver] {type.FullName}.{m.Name}: the method must be 'static InteractionResult {m.Name}(in InteractionContext ctx)'");
                        continue;
                    }
                    if (!_resolvers.TryAdd((uint)attr.Type, m.CreateDelegate<ResolverMethod>()))
                        Log.Error($"[InteractionResolver] two resolvers of type {attr.Type}: {type.FullName}.{m.Name} is not used");
                }
        }

        public void Run()
        {
            nint host = CurrentWorld.NativeHost;
            int side = CurrentWorld.IsServer ? 1 : 0;
            if (host == 0 || _resolvers.Count == 0) return;
            uint n = NativeBegin(host, side);
            if (n == 0) return;
            if (n > _ready.Length) _ready = new InteractionContext[(int)n];
            fixed (InteractionContext* r = _ready) n = NativeGet(r, (uint)_ready.Length);
            for (int i = 0; i < n; i++)
            {
                ref var ctx = ref _ready[i];
                if (!_resolvers.TryGetValue(ctx.Type, out var resolve)) continue;  // a C++ resolver, or none
                InteractionResult result;
                try { result = resolve(in ctx); }
                catch (Exception e)
                {
                    Log.Error($"[InteractionResolver] type {ctx.Type}: {e}");
                    result = default;
                }
                Span<byte> data = result.Data;
                fixed (byte* d = data) NativeSubmit(host, side, ctx.Id, result.Outcome, result.Reason, d, Math.Min((uint)32, result.Size));
            }
        }
    }
}

/// <summary>Runs the game's interaction resolvers on the server (after the game's systems, so requests of this tick
/// that are ready at once are resolved in it).</summary>
[UpdateOrder(int.MaxValue - 100)]
public sealed class InteractionResolveServerSystem : ServerSystem
{
    private readonly Interactions.Runner _runner = new();
    /// <inheritdoc/>
    public override void OnStart() => _runner.Find(CurrentWorld.GameTypes);
    /// <inheritdoc/>
    public override void OnReload() => _runner.Find(CurrentWorld.GameTypes);
    /// <inheritdoc/>
    public override void OnTick(float dt) => _runner.Run();
}

/// <summary>Runs the game's interaction resolvers on the judge's client: the prediction of a result the moment this
/// client sees the contact.</summary>
[UpdateOrder(int.MinValue + 100)]
public sealed class InteractionResolveClientSystem : ClientSystem
{
    private readonly Interactions.Runner _runner = new();
    /// <inheritdoc/>
    public override void OnStart() => _runner.Find(CurrentWorld.GameTypes);
    /// <inheritdoc/>
    public override void OnReload() => _runner.Find(CurrentWorld.GameTypes);
    /// <inheritdoc/>
    public override void OnTick(float dt) => _runner.Run();
}
