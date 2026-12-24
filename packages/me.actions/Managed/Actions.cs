using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// The action an entity runs (package me.actions): which .action, when it started and ends (network time), with which
/// seed and parameter. Replicated as one reliable change when an action starts or is interrupted; every machine
/// evaluates the action from its start. Set through <see cref="Actions.Start"/> / <see cref="Actions.Interrupt"/>.
/// C++: me::actions::ActionState, same name and layout.
/// </summary>
[Component("MultiEngine.ActionState")]
public partial struct ActionState : IComponent
{
    /// <summary>The .action asset (none: no action).</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Action;
    /// <summary>Network time it started (<see cref="NetTime"/>).</summary>
    [Sync(SyncMode.Reliable)] public long Start;
    /// <summary>Network time it ends: start + length, or when it was interrupted.</summary>
    [Sync(SyncMode.Reliable)] public long End;
    /// <summary>Where the entity was at the start (volumes and root motion are relative to it).</summary>
    [Sync(SyncMode.Reliable)] public WorldPosition Origin;
    /// <summary>The entity's rotation around +Y at the start (radians).</summary>
    [Sync(SyncMode.Reliable)] public float Yaw;
    /// <summary>The seed given to the start (randomness both sides agree on).</summary>
    [Sync(SyncMode.Reliable)] public uint Seed;
    /// <summary>Game data given to the start.</summary>
    [Sync(SyncMode.Reliable)] public uint Param;
    /// <summary>The start's aim (<see cref="Actions.Aim"/>) for an action with <c>"aim"</c>; 0: none.</summary>
    [Sync(SyncMode.Reliable)] public uint Aim;
    /// <summary>Grows with every start.</summary>
    [Sync(SyncMode.Reliable)] public ushort Sequence;
    /// <summary>0: runs to its end; else the reason it was interrupted (game codes, 1 by default).</summary>
    [Sync(SyncMode.Reliable)] public byte Interrupted;
    /// <summary>Reserved.</summary>
    [Sync(SyncMode.Reliable)] public byte Flags;
}

/// <summary>
/// An event of an action (its events track in the Action window) as the action's time passes it. The server emits the
/// events marked server (gameplay); clients emit every event, on the time they show the entity at (cosmetic: sounds,
/// particles). Handle it like any event: <c>[Handler] void OnAction(in ActionEvent e)</c>.
/// </summary>
[Event("MultiEngine.ActionEvent")]
public partial struct ActionEvent : IEvent
{
    /// <summary>The entity running the action.</summary>
    public EntityId Entity;
    /// <summary>The .action.</summary>
    public AssetRef Action;
    /// <summary>Hash of <see cref="Name"/> (FNV-1a 32).</summary>
    public uint NameHash;
    /// <summary>The event's name.</summary>
    public FixedString64 Name;
    /// <summary>Network time of the event (the action's start + the event's place in it).</summary>
    public long Time;
    /// <summary>The seed of the run.</summary>
    public uint Seed;
    /// <summary>The parameter of the run.</summary>
    public uint Param;
    /// <summary>1: a gameplay event (the server emits it).</summary>
    public byte Server;
    /// <summary>1: emitted by the owner's client for a start the server has not confirmed yet.</summary>
    public byte Predicted;
}

/// <summary>One run of an action on an entity, as the timeline keeps it (<see cref="Actions.RunAt"/>).</summary>
[StructLayout(LayoutKind.Sequential, Size = 72)]
public struct ActionRun
{
    /// <summary>The .action.</summary>
    public AssetRef Action;
    /// <summary>Network time it started.</summary>
    public long Start;
    /// <summary>Network time it ends (or ended: interrupted).</summary>
    public long End;
    /// <summary>Where the entity was at the start.</summary>
    public WorldPosition Origin;
    /// <summary>Its rotation around +Y at the start (radians).</summary>
    public float Yaw;
    /// <summary>The seed.</summary>
    public uint Seed;
    /// <summary>The parameter.</summary>
    public uint Param;
    /// <summary>The start's number.</summary>
    public ushort Sequence;
    /// <summary>0: runs to its end; else why it was interrupted.</summary>
    public byte Interrupted;
    private byte _pad;
    /// <summary>The start's aim (<see cref="Actions.Aim"/>; 0: none).</summary>
    public uint Aim;
    /// <summary>The phase (time since the start) at <paramref name="time"/>.</summary>
    /// <param name="time">Network time.</param>
    public readonly long PhaseAt(long time) => time - Start;
}

/// <summary>A capsule (segment a-b with a radius) of a swept volume (<see cref="Actions.Sweep"/>).</summary>
/// <param name="A">One end.</param>
/// <param name="B">The other end.</param>
/// <param name="Radius">Radius.</param>
public readonly record struct ActionCapsule(WorldPosition A, WorldPosition B, float Radius);

/// <summary>
/// Timed actions (package me.actions): .action assets with a length, ranges of the project's tags (Project Settings &gt;
/// Actions, <c>ActionTags.*</c>), events, root motion and swept volumes, evaluated from the action's start time the
/// same way on the server and on every client. An action is sent once when it starts (and when it is interrupted),
/// not every tick.
/// </summary>
/// <remarks>
/// <para>Start actions on the server from the input that caused them, at that input's time
/// (<c>Actions.Start(e, a, at: input.Time)</c>): the start is back-dated to the moment the player pressed (at most
/// Project Settings &gt; Actions &gt; Max back-dating). On the owner's client the same call predicts the start at once
/// (call it with the time of the input it records); the server's start confirms it, or it goes back after a round trip.</para>
/// <para>Ask the time a client shows an entity at with <see cref="ViewTime"/>: its own entities now, the others somewhat
/// behind. <see cref="IsInWindow(EntityId, int, long)"/> at that time is what the player sees.</para>
/// </remarks>
/// <example>
/// <code>
/// // shared: is the defender's block window open at the moment the attack lands (in the defender's view)?
/// bool blocked = Actions.IsInWindow(defender, ActionTags.Block, contactTime);
///
/// // server: start the attack from the input, at the time it was pressed
/// foreach (var e in Inputs.ThisTick(player))
///     if (e.Channel == _attack &amp;&amp; e.Pressed) Actions.Start(hero, World.Get&lt;Hero&gt;(hero).Slash, at: e.Time);
/// </code>
/// </example>
public static unsafe class Actions
{
    [DllImport("me.actions", EntryPoint = "meActionsStart")]
    private static extern long NativeStart(nint host, int isServer, uint entity, ulong action, long at, uint seed, uint param, uint aim);
    [DllImport("me.actions", EntryPoint = "meActionsInterrupt")]
    private static extern int NativeInterrupt(nint host, int isServer, uint entity, uint reason, long at);
    [DllImport("me.actions", EntryPoint = "meActionsRunAt")]
    private static extern int NativeRunAt(nint host, int isServer, uint entity, long time, ActionRun* run);
    [DllImport("me.actions", EntryPoint = "meActionsIsInWindow")]
    private static extern int NativeIsInWindow(nint host, int isServer, uint entity, int tag, long time);
    [DllImport("me.actions", EntryPoint = "meActionsViewTime")]
    private static extern long NativeViewTime(nint host, int isServer, uint entity);
    [DllImport("me.actions", EntryPoint = "meActionsTagIndex")]
    private static extern int NativeTagIndex(byte* name);
    [DllImport("me.actions", EntryPoint = "meActionsLength")]
    private static extern long NativeLength(ulong action);
    [DllImport("me.actions", EntryPoint = "meActionsInWindowAt")]
    private static extern int NativeInWindowAt(ulong action, int tag, long phase);
    [DllImport("me.actions", EntryPoint = "meActionsNextWindow")]
    private static extern int NativeNextWindow(ulong action, int tag, long phase, long* out2);
    [DllImport("me.actions", EntryPoint = "meActionsRootMotion")]
    private static extern int NativeRootMotion(ulong action, long p0, long p1, float* out4);
    [DllImport("me.actions", EntryPoint = "meActionsSweep")]
    private static extern uint NativeSweep(ulong action, byte* volume, long p0, long p1, float* out7, uint max, uint aim);
    [DllImport("me.actions", EntryPoint = "meActionsSweepAt")]
    private static extern uint NativeSweepAt(nint host, int isServer, uint entity, long start, byte* volume, long p0, long p1, float* out7,
                                             long* phases, uint max, long* knownTo);
    [DllImport("me.actions", EntryPoint = "meActionsPackAim")]
    private static extern uint NativePackAim(float pitch, float yaw);
    [DllImport("me.actions", EntryPoint = "meActionsUnpackAim")]
    private static extern void NativeUnpackAim(uint aim, float* out2);
    [DllImport("me.actions", EntryPoint = "meActionsAimLimits")]
    private static extern int NativeAimLimits(ulong action, float* out4);
    [DllImport("me.actions", EntryPoint = "meActionsHasDrive")]
    private static extern int NativeHasDrive(ulong action);
    [DllImport("me.actions", EntryPoint = "meActionsDirectionParam")]
    private static extern uint NativeDirectionParam(float yaw, uint extra);
    [DllImport("me.actions", EntryPoint = "meActionsParamDirection")]
    private static extern float NativeParamDirection(uint param);

    private static nint Host => CurrentWorld.NativeHost;
    private static int Side => CurrentWorld.IsServer ? 1 : 0;

    /// <summary>Starts an action. Server: at <paramref name="at"/> (the time of the input that caused it; omitted: now),
    /// back-dated at most by the project's limit. Owner's client: predicted at once (the server's start confirms it).
    /// Other clients: nothing.</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="action">The .action asset.</param>
    /// <param name="at">Network time of the start (<see cref="NetTime.None"/>: now).</param>
    /// <param name="seed">Randomness both sides agree on.</param>
    /// <param name="param">Game data.</param>
    /// <param name="aim">For an action with <c>"aim"</c>: where it aims (<see cref="Aim"/>; the same value on the client and
    /// the server: record it with the input). Its chain of bones turns on every client and its volumes turn the same way
    /// in <see cref="Sweep"/>.</param>
    /// <returns>The start time used, or <see cref="NetTime.None"/> (no such action, not the owner).</returns>
    public static long Start(EntityId entity, AssetRef action, long at = NetTime.None, uint seed = 0, uint param = 0, uint aim = 0) =>
        Host == 0 ? NetTime.None : NativeStart(Host, Side, entity.Value, action.Id, at, seed, param, aim);

    /// <summary>A start's aim (<see cref="Start"/>'s <c>aim</c>): pitch around the entity's right axis (positive: up), then
    /// yaw around +Y (positive: to the left), radians, packed in one word (steps of 0.0001 rad). The action clamps it to the
    /// limits of its <c>"aim"</c>.</summary>
    /// <param name="pitch">Radians, up positive.</param>
    /// <param name="yaw">Radians, left positive.</param>
    /// <example>
    /// <code>
    /// // client: the attack in the air tilts down at the enemy's chest (the same aim goes to the server with the input)
    /// var to = enemyChest - myChest;
    /// float pitch = MathF.Atan2(to.Y, new Vector2(to.X, to.Z).Length());
    /// uint aim = Actions.Aim(pitch, 0);
    /// Inputs.Record(AttackChannel, BitConverter.GetBytes(aim));
    /// Actions.Start(hero, AirSlash, at: NetTime.Now, aim: aim);
    /// // server: Actions.Start(hero, AirSlash, at: input.Time, aim: input.Word(0));
    /// </code>
    /// </example>
    public static uint Aim(float pitch, float yaw = 0f) => NativePackAim(pitch, yaw);

    /// <summary>The pitch and yaw (radians) an <see cref="Aim"/> value carries.</summary>
    /// <param name="aim">A start's aim.</param>
    /// <param name="pitch">Radians, up positive.</param>
    /// <param name="yaw">Radians, left positive.</param>
    public static void AimAngles(uint aim, out float pitch, out float yaw)
    {
        float* v = stackalloc float[2];
        NativeUnpackAim(aim, v);
        pitch = v[0];
        yaw = v[1];
    }

    /// <summary>The limits of an action's <c>"aim"</c> (radians); false: it has none.</summary>
    /// <param name="action">The .action.</param>
    /// <param name="pitchMin">Lowest pitch.</param>
    /// <param name="pitchMax">Highest pitch.</param>
    /// <param name="yawMin">Most to the right.</param>
    /// <param name="yawMax">Most to the left.</param>
    public static bool AimLimits(AssetRef action, out float pitchMin, out float pitchMax, out float yawMin, out float yawMax)
    {
        float* v = stackalloc float[4];
        bool has = NativeAimLimits(action.Id, v) != 0;
        pitchMin = v[0];
        pitchMax = v[1];
        yawMin = v[2];
        yawMax = v[3];
        if (!has) pitchMin = pitchMax = yawMin = yawMax = 0;
        return has;
    }

    /// <summary>Interrupts the entity's action at <paramref name="at"/> (omitted: now). Server: authoritative; owner's
    /// client: predicted.</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="reason">Game code: why (1..255).</param>
    /// <param name="at">Network time (<see cref="NetTime.None"/>: now).</param>
    /// <returns>False when nothing runs.</returns>
    public static bool Interrupt(EntityId entity, byte reason = 1, long at = NetTime.None) =>
        Host != 0 && NativeInterrupt(Host, Side, entity.Value, reason, at) != 0;

    /// <summary>The run active on the entity at <paramref name="time"/> (also in the recent past: the timeline keeps the
    /// last runs).</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="time">Network time.</param>
    /// <param name="run">The run.</param>
    /// <returns>False: no action ran at that time.</returns>
    public static bool RunAt(EntityId entity, long time, out ActionRun run)
    {
        run = default;
        if (Host == 0) return false;
        fixed (ActionRun* r = &run) return NativeRunAt(Host, Side, entity.Value, time, r) != 0;
    }

    /// <summary>Is the entity's action at <paramref name="time"/> in a range of the tag?</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="tag">The tag's number (<c>ActionTags.*</c>).</param>
    /// <param name="time">Network time (<see cref="ViewTime"/> for what a client shows now).</param>
    public static bool IsInWindow(EntityId entity, int tag, long time) => Host != 0 && NativeIsInWindow(Host, Side, entity.Value, tag, time) != 0;

    /// <summary>The time a client shows the entity at: its own entities now, others behind (server: now).</summary>
    /// <param name="entity">The entity.</param>
    public static long ViewTime(EntityId entity) => Host == 0 ? 0 : NativeViewTime(Host, Side, entity.Value);

    /// <summary>A tag's number by name (<c>ActionTags.*</c> is the same without a lookup); -1: no such tag.</summary>
    /// <param name="name">The tag's name in Project Settings &gt; Actions.</param>
    public static int Tag(string name)
    {
        var bytes = Encoding.UTF8.GetBytes(name + "\0");
        fixed (byte* p = bytes) return NativeTagIndex(p);
    }

    /// <summary>The action's length in network time (microseconds); -1: no such action.</summary>
    /// <param name="action">The .action.</param>
    public static long Length(AssetRef action) => NativeLength(action.Id);

    /// <summary>Is the action, <paramref name="phase"/> microseconds after its start, in a range of the tag?</summary>
    /// <param name="action">The .action.</param>
    /// <param name="tag">The tag's number.</param>
    /// <param name="phase">Time since the action's start.</param>
    public static bool IsInWindowAt(AssetRef action, int tag, long phase) => NativeInWindowAt(action.Id, tag, phase) != 0;

    /// <summary>The next range of a tag that ends after <paramref name="phase"/> (phases: time since the start).</summary>
    /// <param name="action">The .action.</param>
    /// <param name="tag">The tag's number.</param>
    /// <param name="phase">Time since the start.</param>
    /// <param name="begin">Where the range starts.</param>
    /// <param name="end">Where it ends (exclusive).</param>
    public static bool NextWindow(AssetRef action, int tag, long phase, out long begin, out long end)
    {
        long* r = stackalloc long[2];
        bool found = NativeNextWindow(action.Id, tag, phase, r) != 0;
        begin = r[0];
        end = r[1];
        return found;
    }

    /// <summary>How the action moves the entity from phase <paramref name="from"/> to <paramref name="to"/>: position and
    /// yaw, in the entity's space at the start (rotate by <see cref="ActionRun.Yaw"/> for world space).</summary>
    /// <param name="action">The .action.</param>
    /// <param name="from">Phase.</param>
    /// <param name="to">Phase.</param>
    /// <param name="yaw">Radians around +Y.</param>
    public static Vector3 RootMotion(AssetRef action, long from, long to, out float yaw)
    {
        float* v = stackalloc float[4];
        if (NativeRootMotion(action.Id, from, to, v) == 0)
        {
            yaw = 0;
            return Vector3.Zero;
        }
        yaw = v[3];
        return new Vector3(v[0], v[1], v[2]);
    }

    /// <summary>Whether the action's root motion moves the entity's CharacterController (<c>rootMotion.drive</c> in the
    /// .action): a dash, a launch, a knockback. The owner's client predicts that movement and the server moves the same, so
    /// start such an action on the client and on the server at the time of the same input (see <see cref="DirectionParam"/>).</summary>
    /// <param name="action">The .action.</param>
    public static bool HasDrive(AssetRef action) => NativeHasDrive(action.Id) != 0;

    /// <summary>The <c>param</c> of a start that carries a direction (a drive with <c>"direction": "param"</c>: a dodge to
    /// where the stick points): the yaw (radians around +Y, the engine's forward is -Z) in the low 16 bits, quantized the
    /// way movement commands quantize a facing, and game data in the high 16 bits. Give the same value to the client's and
    /// the server's <see cref="Start"/> (record it with the input).</summary>
    /// <param name="yaw">Direction (radians).</param>
    /// <param name="extra">Game data (0..65535).</param>
    /// <example>
    /// <code>
    /// // client: dodge to where the stick points, relative to the camera
    /// float yaw = MathF.Atan2(-move.X, -move.Z);
    /// uint param = Actions.DirectionParam(yaw);
    /// long at = NetTime.Now;                                  // the input's time (Inputs.Record stamps it with now)
    /// Inputs.Record(DodgeChannel, BitConverter.GetBytes(param));
    /// Actions.Start(hero, Dodge, at, param: param);
    /// // server: from the input, at its time, with its param
    /// Actions.Start(hero, Dodge, at: input.Time, param: input.Word(0));
    /// </code>
    /// </example>
    public static uint DirectionParam(float yaw, ushort extra = 0) => NativeDirectionParam(yaw, extra);

    /// <summary>The yaw a <see cref="DirectionParam"/> carries (radians, -pi..pi).</summary>
    /// <param name="param">A start's param.</param>
    public static float ParamDirection(uint param) => NativeParamDirection(param);

    /// <summary>The capsules a volume of the action sweeps from phase <paramref name="from"/> to <paramref name="to"/>, in the
    /// entity's space at the start (consecutive capsules form the swept volume). Baked from the clip: no poses needed.</summary>
    /// <param name="action">The .action.</param>
    /// <param name="volume">The volume's name.</param>
    /// <param name="from">Phase.</param>
    /// <param name="to">Phase.</param>
    /// <param name="output">Where to write them.</param>
    /// <param name="aim">The run's aim (<see cref="ActionRun.Aim"/>): the volumes turn with the action's chain of bones, as
    /// every client shows it.</param>
    /// <returns>How many there are (may be more than fit).</returns>
    public static int Sweep(AssetRef action, string volume, long from, long to, Span<ActionCapsule> output, uint aim = 0)
    {
        var name = Encoding.UTF8.GetBytes(volume + "\0");
        float* values = stackalloc float[7 * 32];
        uint max = (uint)Math.Min(output.Length, 32);
        uint n;
        fixed (byte* v = name) n = NativeSweep(action.Id, v, from, to, values, max, aim);
        for (int i = 0; i < Math.Min((int)n, (int)max); i++)
        {
            float* c = values + i * 7;
            output[i] = new ActionCapsule(new Vector3(c[0], c[1], c[2]), new Vector3(c[3], c[4], c[5]), c[6]);
        }
        return (int)n;
    }

    /// <summary>The capsules a volume of an entity's run sweeps from phase <paramref name="from"/> to
    /// <paramref name="to"/>, in world space, each placed where the entity really was at its phase: the server takes the
    /// entity's history on its owner's axis (what the player did with it; package me.netcode, members of high-fidelity
    /// groups), a client where it showed the entity. <see cref="Sweep"/> knows only the baked root motion: an action whose
    /// drive leaves movement to the physics (gravity, impulses, the player's control) is elsewhere, and so is an entity
    /// that walks during it. The run's aim turns them as in Sweep.</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="run">Its run (<see cref="RunAt"/>).</param>
    /// <param name="volume">The volume's name.</param>
    /// <param name="from">Phase.</param>
    /// <param name="to">Phase.</param>
    /// <param name="output">Where to write them (consecutive capsules form the swept volume).</param>
    /// <param name="phases">The phase of each capsule (as long as output, or empty).</param>
    /// <param name="knownTo">The phase of the last capsule written. On the server the owner's commands may not have
    /// arrived for the rest yet (a client: it has not shown that yet), and more than fit are left for a next call: sweep
    /// from there again. An entity the history does not keep is placed by the baked root motion (as Sweep).</param>
    /// <returns>How many were placed (more than fit when output or 64 is too few: knownTo stops at the last written).</returns>
    /// <example><code>
    /// long known;
    /// int n = Actions.SweepAt(e, run, "blade", sweptTo, now - run.Start, capsules, phases, out known);
    /// // test capsules[0..n) against the targets where they were at run.Start + phases[i], then sweptTo = known
    /// </code></example>
    public static int SweepAt(EntityId entity, in ActionRun run, string volume, long from, long to, Span<ActionCapsule> output,
                              Span<long> phases, out long knownTo)
    {
        knownTo = from - 1;
        if (Host == 0) return 0;
        var name = Encoding.UTF8.GetBytes(volume + "\0");
        float* values = stackalloc float[13 * 64];
        long* times = stackalloc long[64];
        uint max = (uint)Math.Min(output.Length, 64);
        uint n;
        long known;
        fixed (byte* v = name) n = NativeSweepAt(Host, Side, entity.Value, run.Start, v, from, to, values, times, max, &known);
        knownTo = known;
        for (int i = 0; i < Math.Min((int)n, (int)max); i++)
        {
            float* c = values + i * 13;
            output[i] = new ActionCapsule(*(WorldPosition*)c, *(WorldPosition*)(c + 6), c[12]);
            if (i < phases.Length) phases[i] = times[i];
        }
        return (int)n;
    }
}
