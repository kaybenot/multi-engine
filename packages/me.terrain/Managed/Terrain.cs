using System;
using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// A heightmap terrain (C++: me::Terrain, package me.terrain). Its corner (not its center) is at
/// the entity's Transform position; rotation and scale are ignored, so terrains tile side by side.
/// The heights, painted layers and holes are in a .terrain file, the look in a .terrainmat file.
/// Terrains draw with level of detail and collide (a height field) by themselves; sculpt and
/// paint them in the editor (Terrain inspector) and shape them with Terrain Volumes.
/// </summary>
/// <remarks>
/// <see cref="Sample"/> and <see cref="SampleHeight"/> answer the same on the server and on
/// clients: put things on the ground, pick footstep sounds by <see cref="TerrainSample.Layer"/>.
/// </remarks>
/// <example>
/// <code>
/// // server: drop loot onto the ground under a position
/// var p = new Vector3(120, 0, -40);
/// p.Y = Terrain.SampleHeight(p, fallback: 0);
///
/// // client: footstep sound from the surface
/// if (Terrain.Sample(t.Position, out var ground))
///     PlayStep(Terrain.LayerName(ground.Entity, ground.Layer));   // "Grass", "Rock", ...
/// </code>
/// </example>
[Component("MultiEngine.Terrain")]
public unsafe partial struct Terrain : IComponent
{
    /// <summary>The .terrain file (heights, painted layers, holes).</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Data;
    /// <summary>The .terrainmat file (layers and their rules); none = grass, dirt, rock and snow.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Material;
    /// <summary>Level of detail: 1 = the default, 2 = full detail twice as far.</summary>
    [Sync(SyncMode.Reliable)] public float Detail;
    /// <summary>1 = casts shadows of the sun.</summary>
    [Sync(SyncMode.Reliable)] public uint CastShadows;
    /// <summary>1 = a height field collider (package Physics) on the server and the clients.</summary>
    [Sync(SyncMode.Reliable)] public uint Collision;
    /// <summary>Friction of the collider (0..1).</summary>
    [Sync(SyncMode.Reliable)] public float Friction;
    /// <summary>Rendering layers (a bit mask, layer 0 = 1).</summary>
    [Sync(SyncMode.Reliable)] public uint Layers;
    /// <summary>Editor only: the type of generator that makes the heights (e.g. "me.terrain.graph"); empty: none.</summary>
    public FixedString64 Generator;
    /// <summary>Editor only: the generator's source (e.g. a .terraingraph file).</summary>
    public AssetRef GeneratorAsset;
    /// <summary>Editor only: the generator's seed.</summary>
    public uint GeneratorSeed;
    /// <summary>Editor only: 1 = generated again whenever the generator's source is saved.</summary>
    public uint GeneratorAuto;

    /// <summary>Default detail, shadows and collision on.</summary>
    public Terrain()
    {
        Data = default;
        Material = default;
        Detail = 1;
        CastShadows = 1;
        Collision = 1;
        Friction = 0.6f;
        Layers = 1;
        Generator = default;
        GeneratorAsset = default;
        GeneratorSeed = 1;
        GeneratorAuto = 0;
    }

    [DllImport("me.terrain", EntryPoint = "meTerrainSample")]
    private static extern int NativeSample(void* host, int isServer, float* position, int withLayers, float* result, uint* info);

    [DllImport("me.terrain", EntryPoint = "meTerrainLoad")]
    private static extern int NativeLoad(void* host, int isServer, float* position, float reach);

    [DllImport("me.terrain", EntryPoint = "meTerrainWeights")]
    private static extern int NativeWeights(void* host, int isServer, float* position, float* weights);

    [DllImport("me.terrain", EntryPoint = "meTerrainLayerName")]
    private static extern int NativeLayerName(void* host, int isServer, uint entity, int layer, byte* buffer, int capacity);

    [DllImport("me.terrain", EntryPoint = "meTerrainRaycast")]
    private static extern int NativeRaycast(void* host, int isServer, float* origin, float* direction, float maxDistance, float* result, uint* entity);

    /// <summary>The terrain under (or over) a point: ground height, normal, slope and the strongest layer.</summary>
    /// <param name="position">A world point (its Y does not matter).</param>
    /// <param name="sample">The ground there, when the method returns true.</param>
    /// <param name="layers">False: skip the layer weights (a little faster when only the height is needed).</param>
    /// <returns>False where no terrain is under the point.</returns>
    public static bool Sample(Vector3 position, out TerrainSample sample, bool layers = true)
    {
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        float* r = stackalloc float[8];
        uint* info = stackalloc uint[2];
        if (NativeSample((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, p, layers ? 1 : 0, r, info) == 0)
        {
            sample = default;
            return false;
        }
        sample = new TerrainSample(r[0], new Vector3(r[1], r[2], r[3]), r[4], (int)info[1], r[5], r[6] > 0.5f, new EntityId(info[0]));
        return true;
    }

    /// <summary>World Y of the ground under a point, or <paramref name="fallback"/> where there is no terrain.</summary>
    /// <param name="position">A world point (its Y does not matter).</param>
    /// <param name="fallback">What to return without a terrain.</param>
    /// <returns>The ground's world Y.</returns>
    public static float SampleHeight(Vector3 position, float fallback = float.NegativeInfinity) =>
        Sample(position, out var s, layers: false) ? s.Height : fallback;

    /// <summary>
    /// Starts loading the ground around a point in the background, several terrains at a time. In a large world the first
    /// question about a terrain that is not in memory waits until it is read: ask for a place before code there needs it
    /// (a spawn point, a teleport target, an area that is filled with objects).
    /// </summary>
    /// <param name="position">A world point (its Y does not matter).</param>
    /// <param name="reach">How far around it, in meters (along the ground).</param>
    /// <returns>True when all of it is in memory: call it every tick until then.</returns>
    public static bool Load(Vector3 position, float reach)
    {
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        return NativeLoad((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, p, reach) != 0;
    }

    /// <summary>The weight (0..1) of every layer of the terrain's material at a point: blend footstep or tire sounds by them.</summary>
    /// <param name="position">A world point (its Y does not matter).</param>
    /// <param name="weights">At least 16 values; layer i gets index i.</param>
    /// <returns>False where no terrain is under the point.</returns>
    public static bool LayerWeights(Vector3 position, Span<float> weights)
    {
        if (weights.Length < 16) throw new ArgumentException("LayerWeights needs room for 16 layers.", nameof(weights));
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        fixed (float* w = weights)
            return NativeWeights((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, p, w) != 0;
    }

    /// <summary>The name of a layer of a terrain's material ("Grass", "Rock", ...), or null.</summary>
    /// <param name="terrain">The terrain entity (<see cref="TerrainSample.Entity"/>).</param>
    /// <param name="layer">The layer's index (<see cref="TerrainSample.Layer"/>).</param>
    /// <returns>The name given in the material.</returns>
    public static string? LayerName(EntityId terrain, int layer)
    {
        byte* buffer = stackalloc byte[128];
        int n = NativeLayerName((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, terrain.Value, layer, buffer, 128);
        return n < 0 ? null : Encoding.UTF8.GetString(buffer, n);
    }

    /// <summary>A ray against the terrains only (Physics.Raycast hits everything with a collider, terrains included).</summary>
    /// <param name="origin">Start point.</param>
    /// <param name="direction">Direction (normalized for you).</param>
    /// <param name="maxDistance">How far to look.</param>
    /// <param name="point">Where the ray hits the ground.</param>
    /// <param name="terrain">The terrain entity hit.</param>
    /// <returns>True when a terrain is hit.</returns>
    public static bool Raycast(Vector3 origin, Vector3 direction, float maxDistance, out Vector3 point, out EntityId terrain)
    {
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* r = stackalloc float[4];
        uint e = 0;
        if (NativeRaycast((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, o, d, maxDistance, r, &e) == 0)
        {
            point = default;
            terrain = default;
            return false;
        }
        point = new Vector3(r[0], r[1], r[2]);
        terrain = new EntityId(e);
        return true;
    }
}

/// <summary>The ground at a point (<see cref="Terrain.Sample"/>).</summary>
/// <param name="Height">World Y of the ground.</param>
/// <param name="Normal">The ground's normal (unit, up-facing).</param>
/// <param name="Slope">How steep the ground is, in degrees (0 = flat).</param>
/// <param name="Layer">The strongest layer of the terrain's material (<see cref="Terrain.LayerName"/>).</param>
/// <param name="LayerWeight">How much of the surface that layer is (0..1).</param>
/// <param name="Hole">True in a hole (no ground, no collision).</param>
/// <param name="Entity">The terrain entity.</param>
public readonly record struct TerrainSample(float Height, Vector3 Normal, float Slope, int Layer, float LayerWeight, bool Hole, EntityId Entity);
