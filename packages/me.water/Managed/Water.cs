using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>What kind of water a <see cref="WaterSurface"/> is.</summary>
public enum WaterType : uint
{
    /// <summary>Everywhere, at the Transform's height (open sea).</summary>
    Ocean = 0,
    /// <summary>A box of water that flows along the Transform's forward axis (-Z).</summary>
    River = 1,
    /// <summary>A box of still water with small waves.</summary>
    Lake = 2,
}

/// <summary>
/// An ocean, a lake or a river (C++: me::WaterSurface, package me.water). The waves are a
/// deterministic FFT simulation of a wind-driven spectrum: the dedicated server computes the
/// same waves every client draws, so <see cref="Water.Sample"/> and <see cref="Buoyancy"/> float
/// things exactly where players see the water.
/// </summary>
/// <remarks>Usually a server entity (replicated to everyone, wherever they are); change the wind
/// on the server for a storm every player sees.</remarks>
[Component("MultiEngine.WaterSurface")]
public partial struct WaterSurface : IComponent
{
    /// <summary>Ocean, river or lake.</summary>
    [Sync(SyncMode.Reliable)] public WaterType Type;
    /// <summary>Lake / river: width (X), depth below the surface (Y) and length (Z) in meters.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>Wind speed in m/s: longer, higher waves (open sea ~5..20).</summary>
    [Sync(SyncMode.Reliable)] public float WindSpeed;
    /// <summary>Where the wind blows, in degrees (0 = towards +X, 90 = towards +Z).</summary>
    [Sync(SyncMode.Reliable)] public float WindDirection;
    /// <summary>Multiplier of the wave height (0 = flat).</summary>
    [Sync(SyncMode.Reliable)] public float Amplitude;
    /// <summary>0..2: sharper crests.</summary>
    [Sync(SyncMode.Reliable)] public float Choppiness;
    /// <summary>River: m/s along the Transform's forward axis (-Z).</summary>
    [Sync(SyncMode.Reliable)] public float CurrentSpeed;
    /// <summary>Another pattern of the same waves.</summary>
    [Sync(SyncMode.Reliable)] public uint Seed;
    /// <summary>The color of deep water (sRGB, packed as 0xAABBGGRR).</summary>
    [Sync(SyncMode.Reliable)] public Color32 ScatteringColor;
    /// <summary>Meters you can see into the water.</summary>
    [Sync(SyncMode.Reliable)] public float AbsorptionDistance;
    /// <summary>0..1: how mirror-like the surface is.</summary>
    [Sync(SyncMode.Reliable)] public float Smoothness;
    /// <summary>0..1: how much the waves bend what is seen through them.</summary>
    [Sync(SyncMode.Reliable)] public float Refraction;
    /// <summary>0..1: foam on breaking crests.</summary>
    [Sync(SyncMode.Reliable)] public float Foam;
    /// <summary>Meters of foam where the water touches objects.</summary>
    [Sync(SyncMode.Reliable)] public float ShoreFoam;
    /// <summary>0..1: light patterns on what is under water.</summary>
    [Sync(SyncMode.Reliable)] public float Caustics;

    /// <summary>An ocean in an 8 m/s wind.</summary>
    public WaterSurface()
    {
        Type = WaterType.Ocean;
        Size = new Vector3(50, 10, 50);
        WindSpeed = 8;
        WindDirection = 30;
        Amplitude = 1;
        Choppiness = 1;
        CurrentSpeed = 0;
        Seed = 1;
        ScatteringColor = 0xFF8C5A1A;
        AbsorptionDistance = 6;
        Smoothness = 0.96f;
        Refraction = 0.15f;
        Foam = 0.5f;
        ShoreFoam = 1;
        Caustics = 0.6f;
    }
}

/// <summary>
/// Floats a <c>RigidBody</c> (server): an upward force ρ·g·<see cref="Volume"/> times how
/// much of <see cref="Height"/> is under water, and drag relative to the current.
/// </summary>
[Component("MultiEngine.Buoyancy")]
public partial struct Buoyancy : IComponent
{
    /// <summary>m³ of water displaced when fully submerged (1000 kg of lift per m³).</summary>
    public float Volume;
    /// <summary>How tall the body is, in meters.</summary>
    public float Height;
    /// <summary>Where the force acts, from the Transform's position (world axes).</summary>
    public Vector3 Offset;
    /// <summary>kg/s: how strongly the water slows the body.</summary>
    public float Drag;

    /// <summary>1 m³, 1 m tall, 200 kg/s of drag.</summary>
    public Buoyancy()
    {
        Volume = 1;
        Height = 1;
        Offset = Vector3.Zero;
        Drag = 200;
    }
}

/// <summary>The water at a point (<see cref="Water.Sample"/>).</summary>
/// <param name="Height">World Y of the water surface above (or below) the point.</param>
/// <param name="Normal">The surface normal there.</param>
/// <param name="Current">The water's velocity (rivers), m/s.</param>
/// <param name="Depth">How far the point is under the surface (negative: above it).</param>
/// <param name="Surface">The entity with the <see cref="WaterSurface"/>.</param>
public readonly record struct WaterSample(float Height, Vector3 Normal, Vector3 Current, float Depth, EntityId Surface);

/// <summary>
/// Water queries for game code, on the server and on clients (the same waves): wave height,
/// normal, current. Acts on the world whose code is running (<see cref="CurrentWorld"/>).
/// </summary>
/// <example>
/// <code>
/// // server: a buoy that bobs on the waves
/// ref var t = ref World.Get&lt;Transform&gt;(buoy);
/// if (Water.Sample(t.Position, out var water))
///     t.Position.Y = water.Height;
/// </code>
/// </example>
public static unsafe class Water
{
    [DllImport("me.water", EntryPoint = "meWaterSample")]
    private static extern int NativeSample(void* host, int isServer, float* position, double time, float* result, uint* entity);

    [DllImport("me.water", EntryPoint = "meWaterTime")]
    private static extern double NativeTime(void* host, int isServer);

    /// <summary>The water's clock in seconds: the server's time (on clients: at the interpolated render tick, in step with what is shown).</summary>
    public static double Time => NativeTime((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0);

    /// <summary>The water at a world position: lakes and rivers that contain it, else the ocean.</summary>
    /// <param name="position">A point in world space.</param>
    /// <param name="sample">The water there, when the method returns true.</param>
    /// <returns>False where there is no water.</returns>
    public static bool Sample(Vector3 position, out WaterSample sample)
    {
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        float* r = stackalloc float[8];
        uint entity = 0;
        if (NativeSample((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, p, -1.0, r, &entity) == 0)
        {
            sample = default;
            return false;
        }
        sample = new WaterSample(r[0], new Vector3(r[1], r[2], r[3]), new Vector3(r[4], r[5], r[6]), r[7], new EntityId(entity));
        return true;
    }

    /// <summary>Height of the water surface at a point (world Y), or <paramref name="fallback"/> where there is none.</summary>
    /// <param name="position">A point in world space (its Y does not matter).</param>
    /// <param name="fallback">What to return without water.</param>
    /// <returns>The water surface's world Y.</returns>
    public static float SampleHeight(Vector3 position, float fallback = float.NegativeInfinity) =>
        Sample(position, out var s) ? s.Height : fallback;
}
