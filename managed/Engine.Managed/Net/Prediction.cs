using System.Reflection;
using System.Runtime.InteropServices;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// A component computed by predicted game code (<see cref="PredictedStepAttribute"/>) on both sides: the client of
/// the player who owns the entity computes it at once from the player's inputs, the server computes the same from the
/// same inputs and confirms; a difference is corrected (the client goes back to the server's state and computes
/// the steps after it again, the visible jump is blended out). The owner gets the component only through these
/// confirmations; other players get it replicated as usual.
/// </summary>
/// <example>
/// <code>
/// [Component, Predicted] public partial struct Stamina { [Sync] public float Value; }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Struct, Inherited = false)]
public sealed class PredictedAttribute : Attribute { }

/// <summary>
/// A static method of shared game code (Scripts/Shared) that computes predicted components of one entity for one
/// step: <c>static void Step(in PredictStep step)</c>. Steps are fixed (60 a second) on the network time axis; the
/// server runs every step of a player's entity once all of the player's inputs of that step are there, the
/// owner's client runs it at once (and again after a correction). The method must only read the world and the
/// step's inputs and write the entity's predicted components (and its Transform): it may run several times for the
/// same step on the client. Events go through <see cref="PredictStep.Emit{T}"/>, which sends each one once.
/// </summary>
/// <example>
/// <code>
/// public static class StaminaRules
/// {
///     static int _sprint = -1;
///     [PredictedStep]
///     static void Step(in PredictStep step)
///     {
///         if (_sprint &lt; 0) _sprint = Inputs.Channel(InputActions.Player.Sprint);
///         ref var stamina = ref step.World.Get&lt;Stamina&gt;(step.Entity);
///         foreach (var e in step.Inputs)
///             if (e.Channel == _sprint &amp;&amp; e.Pressed &amp;&amp; stamina.Value &gt;= 10) { stamina.Value -= 10; step.Emit(new Sprinted()); }
///         stamina.Value = MathF.Min(100, stamina.Value + 5 * step.Dt);
///     }
/// }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Method, Inherited = false)]
public sealed class PredictedStepAttribute : Attribute
{
    /// <summary>Lower runs first (several predicted step methods).</summary>
    public int Order { get; set; }
}

/// <summary>Who a predicted event is: the entity, the step that emitted it, its type and its number among the
/// events of that type in the step. The client tracks effects by it (<see cref="Presentation"/>).</summary>
/// <param name="Entity">The predicted entity.</param>
/// <param name="Step">The step that emitted the event.</param>
/// <param name="Type">The event type's id.</param>
/// <param name="Ordinal">Its number among events of that type in the step.</param>
public readonly record struct PredictionKey(EntityId Entity, long Step, int Type, int Ordinal);

/// <summary>An event emitted by predicted game code that wants to know its <see cref="PredictionKey"/> (to tie a
/// predicted effect to it with <see cref="Presentation.Predicted"/>). The engine sets the key when emitting it.</summary>
public interface IPredictedEvent : IEvent
{
    /// <summary>Set by the engine.</summary>
    PredictionKey Key { get; set; }
}

/// <summary>One step of predicted game code for one entity (<see cref="PredictedStepAttribute"/>).</summary>
public readonly ref struct PredictStep
{
    internal PredictStep(World world, EntityId entity, Player owner, long index, long start, long end, bool replay, bool provisional,
                         ReadOnlySpan<InputEvent> inputs, PredictionRunner runner)
    {
        World = world;
        Entity = entity;
        Owner = owner;
        Index = index;
        Start = start;
        End = end;
        Replay = replay;
        Provisional = provisional;
        Inputs = inputs;
        _runner = runner;
    }

    private readonly PredictionRunner _runner;
    /// <summary>The world (the server's or the owner's client's).</summary>
    public World World { get; }
    /// <summary>The predicted entity.</summary>
    public EntityId Entity { get; }
    /// <summary>The player who owns it.</summary>
    public Player Owner { get; }
    /// <summary>The step's number: it covers network time [<see cref="Start"/>, <see cref="End"/>).</summary>
    public long Index { get; }
    /// <summary>Network time the step starts at.</summary>
    public long Start { get; }
    /// <summary>Network time it ends at (exclusive).</summary>
    public long End { get; }
    /// <summary>The step's length in seconds (1/60).</summary>
    public float Dt => (End - Start) / (float)NetTime.Second;
    /// <summary>Client: running again after a correction (its events were already sent once).</summary>
    public bool Replay { get; }
    /// <summary>Client: the step now in progress, run with the inputs so far (it runs again next frame).</summary>
    public bool Provisional { get; }
    /// <summary>The owner's inputs in the step, in order.</summary>
    public ReadOnlySpan<InputEvent> Inputs { get; }
    /// <summary>True on the server (the authoritative run).</summary>
    public bool IsServer => _runner.IsServer;

    /// <summary>Emits an event once: on the server every time, on the client the first time this step emits it
    /// (a run again after a correction or of a provisional step does not repeat it; one the final run no longer
    /// emits is rejected: <see cref="Presentation"/>, <see cref="PredictionRejected"/>).</summary>
    /// <typeparam name="T">The event type.</typeparam>
    /// <param name="e">The event.</param>
    public void Emit<T>(T e) where T : unmanaged, IEvent => _runner.Emit(Index, Entity, e);
}

/// <summary>A predicted event the server's run did not emit: its effects (sounds, particles, animations) should go
/// back (<see cref="Presentation.Predicted"/> does that for the ones tied to it).</summary>
[Event("MultiEngine.PredictionRejected")]
public partial struct PredictionRejected : IEvent
{
    /// <summary>The predicted entity.</summary>
    public EntityId Entity;
    /// <summary>The step that had emitted it.</summary>
    public long Step;
    /// <summary>The event type's id.</summary>
    public int Type;
}

// Runs the [PredictedStep] methods of a world's game code for the steps the native host asks for.
internal sealed unsafe class PredictionRunner
{
    [DllImport("me.netcode", EntryPoint = "meNetPredictionBegin")]
    private static extern uint NativeBegin(nint host, int isServer);
    [DllImport("me.netcode", EntryPoint = "meNetPredictionGet")]
    private static extern uint NativeGet(NativePredictionStep* outSteps, uint max);
    [DllImport("me.netcode", EntryPoint = "meNetPredictionStepDone")]
    private static extern void NativeStepDone(nint host, int isServer, NativePredictionStep* step);
    [DllImport("me.netcode", EntryPoint = "meNetPredictionInputs")]
    private static extern uint NativeInputs(nint host, int isServer, uint owner, long from, long to, InputEvent* outEvents, uint max);
    [DllImport("me.netcode", EntryPoint = "meNetPredictionEvent")]
    private static extern int NativeEvent(nint host, uint entity, long step, uint type, uint ordinal);
    [DllImport("me.netcode", EntryPoint = "meNetPredictionEffects")]
    private static extern uint NativeEffects(nint host, NativeKey* outKeys, uint max);

    [StructLayout(LayoutKind.Sequential)]
    private struct NativeKey
    {
        public long Step;
        public uint Entity;
        public uint Type;
        public uint Ordinal;
        public uint Confirmed;
    }
    private NativeKey[] _keys = new NativeKey[16];

    [StructLayout(LayoutKind.Sequential)]
    internal struct NativePredictionStep
    {
        public long Index;
        public long Start;
        public long End;
        public uint Entity;
        public uint Owner;
        public int Replay;
        public int Provisional;
    }

    private delegate void StepMethod(in PredictStep step);
    private readonly StepMethod[] _methods;
    private readonly nint _host;
    private readonly World _world;
    private readonly WorldContext _context;
    private NativePredictionStep[] _steps = new NativePredictionStep[64];
    private InputEvent[] _inputs = new InputEvent[64];
    public bool IsServer { get; }

    // client: the number of each event type emitted in the current run of a step
    private readonly Dictionary<int, int> _ordinals = new();

    private PredictionRunner(nint host, bool isServer, World world, WorldContext context, StepMethod[] methods)
    {
        _host = host;
        IsServer = isServer;
        _world = world;
        _context = context;
        _methods = methods;
    }

    // The [PredictedStep] methods of the game's assemblies; null when there are none (nothing to run, nothing to pay).
    public static PredictionRunner? Create(nint host, bool isServer, World world, WorldContext context, IReadOnlyList<Type> types)
    {
        var found = new List<(int Order, string Name, StepMethod Method)>();
        {
            foreach (var type in types)
                foreach (var m in type.GetMethods(BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
                {
                    var attr = m.GetCustomAttribute<PredictedStepAttribute>();
                    if (attr is null) continue;
                    var p = m.GetParameters();
                    if (m.ReturnType != typeof(void) || p.Length != 1 || p[0].ParameterType != typeof(PredictStep).MakeByRefType())
                    {
                        Log.Error($"[PredictedStep] {type.FullName}.{m.Name}: the method must be 'static void {m.Name}(in PredictStep step)'");
                        continue;
                    }
                    found.Add((attr.Order, $"{type.FullName}.{m.Name}", m.CreateDelegate<StepMethod>()));
                }
        }
        if (found.Count == 0 || host == 0) return null;
        var methods = found.OrderBy(f => f.Order).ThenBy(f => f.Name, StringComparer.Ordinal).Select(f => f.Method).ToArray();
        return new PredictionRunner(host, isServer, world, context, methods);
    }

    // Once per server tick / client frame, before the game's systems.
    public void Run()
    {
        int isServer = IsServer ? 1 : 0;
        uint n = NativeBegin(_host, isServer);
        if (n == 0)
        {
            if (!IsServer) TakeEffects();
            return;
        }
        if (n > _steps.Length) _steps = new NativePredictionStep[(int)n];
        fixed (NativePredictionStep* s = _steps) n = NativeGet(s, (uint)_steps.Length);
        for (int i = 0; i < n; i++)
        {
            ref var step = ref _steps[i];
            uint count;
            fixed (InputEvent* e = _inputs) count = NativeInputs(_host, isServer, step.Owner, step.Start, step.End - 1, e, (uint)_inputs.Length);
            if (count > _inputs.Length)
            {
                _inputs = new InputEvent[(int)count];
                fixed (InputEvent* e = _inputs) count = NativeInputs(_host, isServer, step.Owner, step.Start, step.End - 1, e, (uint)_inputs.Length);
            }
            var ctx = new PredictStep(_world, new EntityId(step.Entity), new Player(step.Owner), step.Index, step.Start, step.End, step.Replay != 0,
                                      step.Provisional != 0, new ReadOnlySpan<InputEvent>(_inputs, 0, (int)count), this);
            _ordinals.Clear();
            foreach (var method in _methods)
            {
                try { method(in ctx); }
                catch (Exception ex) { Log.Error($"[PredictedStep]: {ex}"); }
            }
            fixed (NativePredictionStep* s = &step) NativeStepDone(_host, isServer, s);
        }
        if (!IsServer) TakeEffects();
    }

    internal void Emit<T>(long step, EntityId entity, T e) where T : unmanaged, IEvent
    {
        if (IsServer)
        {
            _context.Events.Emit(e);
            return;
        }
        int type = EventTypeId<T>.Id;
        _ordinals.TryGetValue(type, out int ordinal);
        _ordinals[type] = ordinal + 1;
        if (NativeEvent(_host, entity.Value, step, (uint)type, (uint)ordinal) == 0) return;  // an earlier run sent it
        if (e is IPredictedEvent)
        {
            object boxed = e;  // the key goes into the event (once per emitted event, not per run)
            ((IPredictedEvent)boxed).Key = new PredictionKey(entity, step, type, ordinal);
            e = (T)boxed;
        }
        _context.Events.Emit(e);
    }

    // Predicted events the server's run did not emit (their effects go back) and ones it confirmed.
    private void TakeEffects()
    {
        uint n;
        fixed (NativeKey* k = _keys) n = NativeEffects(_host, k, (uint)_keys.Length);
        if (n > _keys.Length)
        {
            _keys = new NativeKey[(int)n];
            fixed (NativeKey* k = _keys) n = NativeEffects(_host, k, (uint)_keys.Length);
        }
        for (int i = 0; i < n; i++)
        {
            ref var k = ref _keys[i];
            var key = new PredictionKey(new EntityId(k.Entity), k.Step, (int)k.Type, (int)k.Ordinal);
            if (k.Confirmed != 0)
            {
                Presentation.Confirm(_context, key);
                continue;
            }
            Presentation.Reject(_context, key);
            _context.Events.Emit(new PredictionRejected { Entity = key.Entity, Step = key.Step, Type = key.Type });
        }
    }

    private static class EventTypeId<T>
    {
        public static readonly int Id = typeof(T).FullName!.GetHashCode(StringComparison.Ordinal);
    }
}

/// <summary>
/// Effects of predicted events (sounds, particles, animations of reactions): the client shows them at once and they
/// stay when the server confirms the step, or go back when the server's run did not emit the event. Game code only
/// ties the effect to the event's key.
/// </summary>
/// <example>
/// <code>
/// [Handler] void OnSwing(in Swing e)    // Swing : IPredictedEvent, emitted by a [PredictedStep]
/// {
///     var fx = VisualEffects.PlayOneShot(SwingTrail, position);
///     Presentation.Predicted(e.Key, onRejected: () =&gt; fx.Stop());
/// }
/// </code>
/// </example>
public static unsafe class Presentation
{
    [DllImport("me.netcode", EntryPoint = "meNetHold")]
    private static extern void NativeHold(nint host, uint entity, long minimum, long maximum, ulong token);

    /// <summary>
    /// An elastic stop (hit-stop) of entities on this client's screen: they stand still for at least
    /// <paramref name="minMs"/>, at most <paramref name="maxMs"/>, and with <paramref name="untilResolved"/> (an
    /// interaction's number, package me.interactions) until its result arrives after the minimum; then they catch up
    /// by playing faster. It absorbs the wait for a result at the source and for watchers. The own entities are not
    /// stopped (they show the present). On the server nothing happens.
    /// </summary>
    /// <param name="entities">What stops (the attacker, the target).</param>
    /// <param name="minMs">At least this long.</param>
    /// <param name="maxMs">At most this long.</param>
    /// <param name="untilResolved">The interaction whose result ends it (0: stops for maxMs).</param>
    /// <example>
    /// <code>
    /// [Handler] void OnContact(in InteractionContact c) =&gt; Presentation.HitStop(new[] { c.Source, c.Target }, 60, 250, c.Id);
    /// </code>
    /// </example>
    public static void HitStop(ReadOnlySpan<EntityId> entities, float minMs, float maxMs, ulong untilResolved = 0)
    {
        if (CurrentWorld.IsServer || CurrentWorld.NativeHost == 0) return;
        foreach (var e in entities)
            NativeHold(CurrentWorld.NativeHost, e.Value, NetTime.FromMilliseconds(minMs), NetTime.FromMilliseconds(maxMs), untilResolved);
    }

    private sealed class Tracked
    {
        public readonly Dictionary<PredictionKey, (Action? Rejected, Action? Confirmed)> Effects = new();
        public readonly HashSet<PredictionKey> Rejected = new();
    }

    /// <summary>Ties an effect to a predicted event: <paramref name="onRejected"/> runs if the server's run did not
    /// emit it (stop the sound, fade the particles, blend the animation back), <paramref name="onConfirmed"/> once the
    /// server confirmed it. On the server (no prediction) nothing happens.</summary>
    /// <param name="key">The event's key (<see cref="IPredictedEvent.Key"/>).</param>
    /// <param name="onRejected">Undoes the effect.</param>
    /// <param name="onConfirmed">Optional: the effect is final.</param>
    public static void Predicted(PredictionKey key, Action? onRejected, Action? onConfirmed = null)
    {
        if (CurrentWorld.IsServer) return;
        var t = CurrentWorld.Service<Tracked>();
        if (t.Rejected.Remove(key))  // rejected before the effect was tied to it (same frame)
        {
            onRejected?.Invoke();
            return;
        }
        t.Effects[key] = (onRejected, onConfirmed);
    }

    internal static void Reject(WorldContext context, PredictionKey key)
    {
        var t = context.Service<Tracked>();
        if (t.Effects.Remove(key, out var fx))
        {
            try { fx.Rejected?.Invoke(); }
            catch (Exception e) { Log.Error($"Presentation: {e}"); }
        }
        else if (t.Rejected.Count < 256) t.Rejected.Add(key);
    }

    internal static void Confirm(WorldContext context, PredictionKey key)
    {
        var t = context.Service<Tracked>();
        t.Rejected.Remove(key);
        if (!t.Effects.Remove(key, out var fx)) return;
        try { fx.Confirmed?.Invoke(); }
        catch (Exception e) { Log.Error($"Presentation: {e}"); }
    }
}
