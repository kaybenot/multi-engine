using System;
using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>What a <see cref="SoftBody"/> is made of.</summary>
public enum SoftBodyForm : uint
{
    /// <summary>The entity's <c>Model</c>: jelly, a balloon, a flag or a cape made in a modeling program.</summary>
    Model = 0,
    /// <summary>A sheet of <see cref="SoftBody.Width"/> x <see cref="SoftBody.Height"/>, its middle at the Transform, facing +Z.</summary>
    Cloth = 1,
    /// <summary>A rope from the Transform down, or to <see cref="SoftBody.Attached"/>.</summary>
    Rope = 2,
}

/// <summary>Who simulates a <see cref="SoftBody"/>.</summary>
public enum SoftBodySimulate : uint
{
    /// <summary>Every client its own, for looks; nothing goes over the network.</summary>
    Clients = 0,
    /// <summary>The server too, in its physics: bodies rest on it, rays hit it, and its Transform follows it.</summary>
    Server = 1,
}

/// <summary>The parts of a cloth or rope that are held. Models are held where their .softbody file says.</summary>
[Flags]
public enum SoftBodyPins : uint
{
    /// <summary>Nothing: it falls.</summary>
    None = 0,
    /// <summary>Cloth: the top left corner.</summary>
    TopLeft = 1u << 0,
    /// <summary>Cloth: the top right corner.</summary>
    TopRight = 1u << 1,
    /// <summary>Cloth: the bottom left corner.</summary>
    BottomLeft = 1u << 2,
    /// <summary>Cloth: the bottom right corner.</summary>
    BottomRight = 1u << 3,
    /// <summary>Cloth: the whole top edge.</summary>
    Top = 1u << 4,
    /// <summary>Cloth: the whole bottom edge.</summary>
    Bottom = 1u << 5,
    /// <summary>Cloth: the whole left edge (a flag on its pole).</summary>
    Left = 1u << 6,
    /// <summary>Cloth: the whole right edge.</summary>
    Right = 1u << 7,
    /// <summary>Rope: its start.</summary>
    Start = 1u << 8,
    /// <summary>Rope: its end.</summary>
    End = 1u << 9,
}

/// <summary>
/// Cloth, a rope, or a model that is soft (C++: me::SoftBody, package me.softbody). It is drawn with the material of the
/// entity's <c>Model</c>. <see cref="Wind"/> entities blow on it, colliders push it, and characters walk through it.
/// </summary>
/// <remarks>Every number is a default to change: none of them has an upper limit in the engine. More points
/// (<see cref="Columns"/>, <see cref="Rows"/>, <see cref="Segments"/>) and more <see cref="Iterations"/> cost time.</remarks>
/// <example>
/// <code>
/// var flag = World.Create();
/// World.Add(flag, new Transform { Position = new Vector3(0, 5, 0) });
/// World.Add(flag, new Model { Tint = new Color32(200, 40, 40) });
/// World.Add(flag, SoftBody.Cloth(2f, 1.2f, SoftBodyPins.Left));
/// </code>
/// </example>
[Component("MultiEngine.SoftBody")]
public partial struct SoftBody : IComponent
{
    /// <summary>A .softbody file: which points are held and how far others may move (painted in the editor).</summary>
    [Sync(SyncMode.Reliable), AssetType(AssetKind.SoftBody)] public AssetRef Paint;
    /// <summary>Cloth, a rope, or the entity's Model.</summary>
    [Sync(SyncMode.Reliable)] public SoftBodyForm Form;
    /// <summary>Clients only (for looks), or the server too (a part of the game).</summary>
    [Sync(SyncMode.Reliable)] public SoftBodySimulate Simulate;
    /// <summary>Cloth: meters along the Transform's X.</summary>
    [Sync(SyncMode.Reliable)] public float Width;
    /// <summary>Cloth: meters along the Transform's Y.</summary>
    [Sync(SyncMode.Reliable)] public float Height;
    /// <summary>Cloth: squares along its width.</summary>
    [Sync(SyncMode.Reliable)] public uint Columns;
    /// <summary>Cloth: squares along its height.</summary>
    [Sync(SyncMode.Reliable)] public uint Rows;
    /// <summary>Rope: meters.</summary>
    [Sync(SyncMode.Reliable)] public float Length;
    /// <summary>Rope: meters from its middle to its surface.</summary>
    [Sync(SyncMode.Reliable)] public float Radius;
    /// <summary>Rope: pieces along its length.</summary>
    [Sync(SyncMode.Reliable)] public uint Segments;
    /// <summary>Rope: corners of the round section it is drawn with.</summary>
    [Sync(SyncMode.Reliable)] public uint Sides;
    /// <summary>What this entity holds.</summary>
    [Sync(SyncMode.Reliable)] public SoftBodyPins Pins;
    /// <summary>What <see cref="Attached"/> holds, when it is set.</summary>
    [Sync(SyncMode.Reliable)] public SoftBodyPins AttachedPins;
    /// <summary>Another entity that holds a part of it: the second post of a rope, the hand that pulls a curtain.</summary>
    [Sync(SyncMode.Reliable)] public EntityId Attached;
    /// <summary>Where on <see cref="Attached"/>: meters along its axes (its scale does not count), like the anchors of a <c>Joint</c>.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 AttachedOffset;
    /// <summary>kg, the whole of it.</summary>
    [Sync(SyncMode.Reliable)] public float Mass;
    /// <summary>0 = does not stretch, 1 = like a rubber band.</summary>
    [Sync(SyncMode.Reliable)] public float Stretch;
    /// <summary>0..1: how easily squares become diamonds.</summary>
    [Sync(SyncMode.Reliable)] public float Shear;
    /// <summary>0 = stiff like a sheet of metal, 1 = folds freely.</summary>
    [Sync(SyncMode.Reliable)] public float Bend;
    /// <summary>No point gets farther from what holds it than this many times its distance at rest; 0 = no limit.</summary>
    [Sync(SyncMode.Reliable)] public float MaxStretch;
    /// <summary>Closed models: how strongly they go back to their shape, 0 = a bag, 1 = hard rubber.</summary>
    [Sync(SyncMode.Reliable)] public float Firmness;
    /// <summary>Closed models: pascals inside at the size at rest (a balloon ~300, a ball ~5000).</summary>
    [Sync(SyncMode.Reliable)] public float Pressure;
    /// <summary>Closed models: about how many seconds they wobble after a hit; 0 = not at all.</summary>
    [Sync(SyncMode.Reliable)] public float Wobble;
    /// <summary>The part of its speed it loses per second.</summary>
    [Sync(SyncMode.Reliable)] public float Damping;
    /// <summary>On what it touches: 0 = ice, 1 = rubber.</summary>
    [Sync(SyncMode.Reliable)] public float Friction;
    /// <summary>0 = does not bounce, 1 = as fast as it came.</summary>
    [Sync(SyncMode.Reliable)] public float Restitution;
    /// <summary>Multiplier of the gravity; negative: it rises.</summary>
    [Sync(SyncMode.Reliable)] public float GravityScale;
    /// <summary>Meters its points keep from what they touch.</summary>
    [Sync(SyncMode.Reliable)] public float Thickness;
    /// <summary>How much the air and <see cref="Wind"/> move it, 0 = not at all.</summary>
    [Sync(SyncMode.Reliable)] public float AirDrag;
    /// <summary>Work of the solver per step: more = stiffer.</summary>
    [Sync(SyncMode.Reliable)] public uint Iterations;
    /// <summary>Collision layer (Project Settings &gt; Physics).</summary>
    [Sync(SyncMode.Reliable)] public uint Layer;
    /// <summary>Drawing options: <see cref="FlagOneSided"/>.</summary>
    [Sync(SyncMode.Reliable)] public uint Flags;
    /// <summary>Meters: when its holder jumps farther than this at once, it comes along instead of being dragged; 0 = never.</summary>
    [Sync(SyncMode.Reliable)] public float TeleportDistance;

    /// <summary>Flags bit: a cloth is drawn only from its front (for materials that draw both sides themselves).</summary>
    public const uint FlagOneSided = 1u << 0;

    /// <summary>A cloth of 2 x 1.5 m held at its left edge.</summary>
    public SoftBody()
    {
        Paint = AssetRef.None;
        Form = SoftBodyForm.Cloth;
        Simulate = SoftBodySimulate.Clients;
        Width = 2;
        Height = 1.5f;
        Columns = 20;
        Rows = 15;
        Length = 3;
        Radius = 0.02f;
        Segments = 24;
        Sides = 8;
        Pins = SoftBodyPins.Left | SoftBodyPins.Start;
        AttachedPins = SoftBodyPins.End;
        Attached = default;
        AttachedOffset = Vector3.Zero;
        Mass = 0.5f;
        Stretch = 0;
        Shear = 0.3f;
        Bend = 0.7f;
        MaxStretch = 1.05f;
        Firmness = 0.5f;
        Pressure = 0;
        Wobble = 0.3f;
        Damping = 0.1f;
        Friction = 0.4f;
        Restitution = 0;
        GravityScale = 1;
        Thickness = 0.02f;
        AirDrag = 1;
        Iterations = 5;
        Layer = 0;
        Flags = 0;
        TeleportDistance = 3;
    }

    /// <summary>A sheet of cloth, a square about every 8 cm.</summary>
    /// <param name="width">Meters along the Transform's X.</param>
    /// <param name="height">Meters along the Transform's Y.</param>
    /// <param name="pins">What the entity holds.</param>
    /// <returns>The component; change its fields for another material.</returns>
    public static SoftBody Cloth(float width, float height, SoftBodyPins pins) => new()
    {
        Width = width,
        Height = height,
        Columns = (uint)Math.Max(1, MathF.Ceiling(width / 0.08f)),
        Rows = (uint)Math.Max(1, MathF.Ceiling(height / 0.08f)),
        Pins = pins,
    };

    /// <summary>A rope held at its start by the entity, a piece about every 10 cm.</summary>
    /// <param name="length">Meters.</param>
    /// <param name="attached">What holds its end; none = it hangs free.</param>
    /// <param name="offset">Where on that entity: meters along its axes.</param>
    /// <returns>The component. A rope is for looks: a <c>Joint</c> of type Distance between the same two carries weight.</returns>
    public static SoftBody Rope(float length, EntityId attached = default, Vector3 offset = default) => new()
    {
        Form = SoftBodyForm.Rope,
        Length = length,
        Segments = (uint)Math.Max(1, MathF.Ceiling(length / 0.1f)),
        Pins = SoftBodyPins.Start,
        Attached = attached,
        AttachedOffset = offset,
        Mass = length * 0.2f,
    };

    /// <summary>Jelly: the entity's Model becomes soft and goes back to its shape. Simulated on the server.</summary>
    /// <param name="mass">kg.</param>
    /// <param name="firmness">0 = a bag, 0.5 = jelly, 1 = hard rubber.</param>
    /// <returns>The component. The Model has to be closed.</returns>
    public static SoftBody Jelly(float mass, float firmness = 0.5f) => new()
    {
        Form = SoftBodyForm.Model,
        Simulate = SoftBodySimulate.Server,
        Mass = mass,
        Firmness = firmness,
        Stretch = 0.4f,
        AirDrag = 0,
    };

    /// <summary>A balloon: the entity's Model with air inside. Simulated on the server.</summary>
    /// <param name="mass">kg.</param>
    /// <param name="pressure">Pascals inside.</param>
    /// <returns>The component. The Model has to be closed.</returns>
    public static SoftBody Balloon(float mass, float pressure = 300f) => new()
    {
        Form = SoftBodyForm.Model,
        Simulate = SoftBodySimulate.Server,
        Mass = mass,
        Pressure = pressure,
        Firmness = 0.1f,  // so that it unfolds when it is filled again
        Damping = 0.5f,   // so light that air alone brings it to rest
    };
}

/// <summary>
/// Air that moves along the entity's forward axis (-Z), everywhere or around it (C++: me::Wind). Soft bodies feel the
/// sum of the winds where they are; <see cref="SoftBodies.WindAt"/> gives it to game code (smoke, leaves, a sail).
/// </summary>
[Component("MultiEngine.Wind")]
public partial struct Wind : IComponent
{
    /// <summary>m/s: a breeze ~3, a strong wind ~12, a storm ~25.</summary>
    [Sync(SyncMode.Reliable)] public float Speed;
    /// <summary>How much gusts change it: 0 = steady, 1 = between calm and twice as strong.</summary>
    [Sync(SyncMode.Reliable)] public float Turbulence;
    /// <summary>Meters from one gust to the next.</summary>
    [Sync(SyncMode.Reliable)] public float GustSize;
    /// <summary>Meters around the entity, fading out towards the edge; 0 = the whole world.</summary>
    [Sync(SyncMode.Reliable)] public float Radius;

    /// <summary>6 m/s everywhere, with gusts.</summary>
    public Wind()
    {
        Speed = 6;
        Turbulence = 0.4f;
        GustSize = 6;
        Radius = 0;
    }
}

/// <summary>
/// Pushing soft bodies and reading where they are, for game code on the server and on clients. Acts on the world whose
/// code is running (<see cref="CurrentWorld"/>): a server has only those with <see cref="SoftBodySimulate.Server"/>, a
/// client has all it shows, so an explosion's effect on flags and curtains belongs into client code.
/// </summary>
public static unsafe class SoftBodies
{
    [DllImport("me.softbody", EntryPoint = "meSoftBodyAddImpulse")]
    private static extern void NativeAddImpulse(void* host, uint entity, float* impulse);

    [DllImport("me.softbody", EntryPoint = "meSoftBodyPush")]
    private static extern void NativePush(void* host, float* center, float radius, float speed);

    [DllImport("me.softbody", EntryPoint = "meSoftBodyParticles")]
    private static extern int NativeParticles(void* host, uint entity, float* result, int capacity);

    [DllImport("me.softbody", EntryPoint = "meWindAt")]
    private static extern void NativeWindAt(void* host, float* position, float* result);

    /// <summary>Pushes the whole of a soft body.</summary>
    /// <param name="entity">The entity with the <see cref="SoftBody"/>.</param>
    /// <param name="impulse">N·s, in world space.</param>
    public static void AddImpulse(EntityId entity, Vector3 impulse) =>
        NativeAddImpulse((void*)CurrentWorld.NativeHost, entity.Value, (float*)&impulse);

    /// <summary>A blast: pushes every point of every soft body around <paramref name="center"/> away from it.</summary>
    /// <param name="center">A point in world space.</param>
    /// <param name="radius">Meters; nothing is pushed at the edge.</param>
    /// <param name="speed">m/s that points in the middle get.</param>
    public static void Push(WorldPosition center, float radius, float speed) =>
        NativePush((void*)CurrentWorld.NativeHost, (float*)&center, radius, speed);

    /// <summary>How many points a soft body is simulated with (0: none is).</summary>
    /// <param name="entity">The entity with the <see cref="SoftBody"/>.</param>
    /// <returns>The number of points.</returns>
    public static int ParticleCount(EntityId entity) => NativeParticles((void*)CurrentWorld.NativeHost, entity.Value, null, 0);

    /// <summary>Where the points of a soft body are now, in world space: along a rope from its start, along a cloth row by row.</summary>
    /// <param name="entity">The entity with the <see cref="SoftBody"/>.</param>
    /// <param name="positions">Filled from the beginning, as far as it reaches.</param>
    /// <returns>How many were written.</returns>
    public static int GetParticles(EntityId entity, Span<WorldPosition> positions)
    {
        fixed (WorldPosition* p = positions)
            return Math.Min(NativeParticles((void*)CurrentWorld.NativeHost, entity.Value, (float*)p, positions.Length), positions.Length);
    }

    /// <summary>The same as plain vectors, whose steps grow with the distance from the origin (6 cm at 1000 km).</summary>
    /// <param name="entity">The entity with the <see cref="SoftBody"/>.</param>
    /// <param name="positions">Filled from the beginning, as far as it reaches.</param>
    /// <returns>How many were written.</returns>
    public static int GetParticles(EntityId entity, Span<Vector3> positions)
    {
        WorldPosition[] exact = System.Buffers.ArrayPool<WorldPosition>.Shared.Rent(positions.Length);
        int count = GetParticles(entity, exact.AsSpan(0, positions.Length));
        for (int i = 0; i < count; i++) positions[i] = exact[i];
        System.Buffers.ArrayPool<WorldPosition>.Shared.Return(exact);
        return count;
    }

    /// <summary>The wind at a point: the sum of every <see cref="Wind"/> there.</summary>
    /// <param name="position">A point in world space.</param>
    /// <returns>m/s.</returns>
    public static Vector3 WindAt(WorldPosition position)
    {
        Vector3 wind;
        NativeWindAt((void*)CurrentWorld.NativeHost, (float*)&position, (float*)&wind);
        return wind;
    }
}
