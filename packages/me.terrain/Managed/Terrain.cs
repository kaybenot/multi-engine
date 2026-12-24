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
    /// <summary>The type of generator that makes the heights (e.g. "me.terrain.graph"); empty: none. Used in the editor, and in games together with <see cref="TerrainWorld"/>.</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 Generator;
    /// <summary>The generator's source (e.g. a .terraingraph file).</summary>
    [Sync(SyncMode.Reliable)] public AssetRef GeneratorAsset;
    /// <summary>The generator's seed: another one is another world from the same source.</summary>
    [Sync(SyncMode.Reliable)] public uint GeneratorSeed;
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

    [DllImport("me.terrain", EntryPoint = "meTerrainEdit")]
    private static extern float NativeEdit(void* host, int kind, float* position, float* values, int layer);

    private static float Edit(int kind, Vector3 position, float radius, float softness, float amount, int layer = 0)
    {
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        float* v = stackalloc float[4] { radius, softness, amount, 0 };
        float changed = NativeEdit((void*)CurrentWorld.NativeHost, kind, p, v, layer);
        if (float.IsNaN(changed)) throw new InvalidOperationException("The ground is changed on the server: send a command and call this from its handler.");
        return changed;
    }

    /// <summary>
    /// Raises the ground around a point (server only). Every player near it sees and stands on the changed ground, whoever
    /// joins later too, and saved games keep it. Heights are kept in steps of 4 mm.
    /// </summary>
    /// <param name="position">The middle (its Y does not matter).</param>
    /// <param name="radius">How far it reaches, in meters.</param>
    /// <param name="meters">How much higher the middle gets.</param>
    /// <param name="softness">0: straight sides, 1: rounded all the way from the middle.</param>
    /// <returns>The ground added, in cubic meters (0: no terrain there).</returns>
    public static float Raise(Vector3 position, float radius, float meters, float softness = 0.5f) => Edit(0, position, radius, softness, meters);

    /// <summary>Lowers the ground around a point: digging (server only, see <see cref="Raise"/>).</summary>
    /// <param name="position">The middle (its Y does not matter).</param>
    /// <param name="radius">How far it reaches, in meters.</param>
    /// <param name="meters">How much lower the middle gets.</param>
    /// <param name="softness">0: straight sides, 1: rounded all the way from the middle.</param>
    /// <returns>The ground taken away, in cubic meters: what the player gets for it, for example.</returns>
    public static float Lower(Vector3 position, float radius, float meters, float softness = 0.5f) => -Edit(0, position, radius, softness, -meters);

    /// <summary>Moves the ground towards the height of a point: a place to build on (server only, see <see cref="Raise"/>).</summary>
    /// <param name="position">The middle; its Y is the height the ground gets.</param>
    /// <param name="radius">How far it reaches, in meters.</param>
    /// <param name="strength">0..1: how much of the way (1: at once).</param>
    /// <param name="softness">0: a step at the edge, 1: a slope all the way from the middle.</param>
    /// <returns>The cubic meters added minus those taken away.</returns>
    public static float Flatten(Vector3 position, float radius, float strength = 1, float softness = 0.5f) => Edit(1, position, radius, softness, strength);

    /// <summary>Takes the bumps out of the ground (server only, see <see cref="Raise"/>). Call it several times for more.</summary>
    /// <param name="position">The middle (its Y does not matter).</param>
    /// <param name="radius">How far it reaches, in meters.</param>
    /// <param name="strength">0..1.</param>
    /// <param name="softness">0..1: the part of the radius that fades out.</param>
    /// <returns>The cubic meters added minus those taken away.</returns>
    public static float Smooth(Vector3 position, float radius, float strength = 1, float softness = 0.5f) => Edit(2, position, radius, softness, strength);

    /// <summary>Paints a layer of the terrain's material over what is there: a trodden path, scorched earth (server only).</summary>
    /// <param name="position">The middle (its Y does not matter).</param>
    /// <param name="radius">How far it reaches, in meters.</param>
    /// <param name="layer">The layer's index in the material (<see cref="LayerName"/>).</param>
    /// <param name="strength">0..1: how much of the ground it covers.</param>
    /// <param name="softness">0..1: the part of the radius that fades out.</param>
    /// <returns>The square meters that changed.</returns>
    public static float Paint(Vector3 position, float radius, int layer, float strength = 1, float softness = 0.5f)
    {
        if (layer is < 0 or >= 16) throw new ArgumentOutOfRangeException(nameof(layer), "A terrain material has layers 0 to 15.");
        return Edit(3, position, radius, softness, strength, layer);
    }

    /// <summary>Cuts a hole into the ground, or closes one (server only): nothing is drawn there and everything falls through.</summary>
    /// <param name="position">The middle (its Y does not matter).</param>
    /// <param name="radius">How far it reaches, in meters.</param>
    /// <param name="hole">False: ground again.</param>
    /// <returns>The square meters that changed.</returns>
    public static float SetHole(Vector3 position, float radius, bool hole = true) => Edit(hole ? 4 : 5, position, radius, 0, 1);

    /// <summary>Brings the ground back to how it was made: heights, paint and holes (server only).</summary>
    /// <param name="position">The middle (its Y does not matter).</param>
    /// <param name="radius">How far it reaches, in meters.</param>
    /// <param name="strength">0..1: how much of the way (1: at once).</param>
    /// <param name="softness">0..1: the part of the radius that fades out.</param>
    /// <returns>The cubic meters added minus those taken away.</returns>
    public static float Restore(Vector3 position, float radius, float strength = 1, float softness = 0) => Edit(6, position, radius, softness, strength);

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

/// <summary>
/// Ground without an end, generated around the players while the game runs (C++: me::TerrainWorld, package me.terrain).
/// On an entity together with a <see cref="Terrain"/> that has a generator and no data: every terrain that is made looks and
/// collides like that one. The entity's position is the corner of the terrain in the middle.
/// </summary>
/// <remarks>
/// The server and every client make the same ground from the same graph and seed; none of it is sent. The ground right under
/// a player is always there. <see cref="Terrain.Sample"/> finds nothing where no player, camera or <see cref="TerrainAnchor"/>
/// is near: spawn things where somebody is, or put an anchor there and wait until the ground is found.
/// </remarks>
/// <example>
/// <code>
/// // a new game: another world from the same graph
/// ref var terrain = ref world.Get&lt;Terrain&gt;(ground);
/// terrain.GeneratorSeed = (uint)Random.Shared.Next(1, int.MaxValue);
/// </code>
/// </example>
[Component("MultiEngine.TerrainWorld")]
public partial struct TerrainWorld : IComponent
{
    /// <summary>Meters per side of one terrain.</summary>
    [Sync(SyncMode.Reliable)] public float Size;
    /// <summary>Height samples per side of one terrain (129, 257, 513, 1025, ...).</summary>
    [Sync(SyncMode.Reliable)] public uint Resolution;
    /// <summary>The lowest the ground can be, in meters from the entity.</summary>
    [Sync(SyncMode.Reliable)] public float MinHeight;
    /// <summary>The highest the ground can be, in meters from the entity.</summary>
    [Sync(SyncMode.Reliable)] public float MaxHeight;
    /// <summary>Meters around players in which the server has ground.</summary>
    public float ServerDistance;
    /// <summary>Meters around cameras in which clients draw it.</summary>
    [Sync(SyncMode.Reliable)] public float ClientDistance;
    /// <summary>Meters from the entity to each side the world reaches; 0: no end.</summary>
    [Sync(SyncMode.Reliable)] public float Extent;

    /// <summary>Terrains of 1024 m with a sample per meter, 1 km around players and 4 km around cameras, without an end.</summary>
    public TerrainWorld()
    {
        Size = 1024;
        Resolution = 1025;
        MinHeight = -500;
        MaxHeight = 1500;
        ServerDistance = 1000;
        ClientDistance = 4000;
        Extent = 0;
    }
}

/// <summary>
/// The server keeps the ground of a <see cref="TerrainWorld"/> around this entity, also when no player is near: a caravan on
/// its way, a base that is attacked while nobody is there.
/// </summary>
[Component("MultiEngine.TerrainAnchor")]
public partial struct TerrainAnchor : IComponent
{
    /// <summary>Meters around the entity; 0: the world's <see cref="TerrainWorld.ServerDistance"/>.</summary>
    public float Radius;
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
