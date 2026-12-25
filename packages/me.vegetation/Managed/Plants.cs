using System;
using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// Plants for worlds without the engine's terrain: ground made in code, tiles, islands. The game says where they stand, the
/// engine does the rest: none of them is an entity, near ones have levels of detail, far ones are flat pictures or thinned
/// out, and trunks can be bumped into.
/// </summary>
/// <remarks>
/// Plants belong to an entity, usually the piece of ground they stand on: positions count from it, they follow when it is
/// moved (not when it turns or is scaled), and they go when it is destroyed. They exist only in the world the call is made in
/// and are not sent over the network. For plants to look at, call from the client. For trunks to bump into, call on the
/// server too, with the same places.
/// </remarks>
/// <example>
/// <code>
/// // a piece of the world has just been made
/// var trees = new PlantPlace[200];
/// for (int i = 0; i &lt; trees.Length; ++i)
/// {
///     float x = random.NextSingle() * 64, z = random.NextSingle() * 64;
///     trees[i] = new PlantPlace(new Vector3(x, HeightAt(x, z), z), yaw: random.NextSingle() * 6.28f, scale: 0.8f + 0.4f * random.NextSingle());
/// }
/// Plants.Place(piece, new PlantModel(OakModel) { CollisionRadius = 0.3f }, trees);
/// Plants.PlaceGrass(piece, new GrassLook(), GroundHeights.Sample(0, 0, 64, 64, 1, HeightAt));
/// </code>
/// </example>
public static unsafe class Plants
{
    [StructLayout(LayoutKind.Sequential)]
    private struct Look  // (LookFromGame in VegetationExports.cpp)
    {
        public ulong Mesh, Material;
        public float DrawDistance, ShadowDistance, FlatDistance, Wind;
        public float CollisionRadius, CollisionHeight;
        public float Spacing, Amount, Height, Width, Bend, ScaleMin, ScaleMax, SlopeMax, FollowGround;
        public uint Blades, ColorA, ColorB;
    }

    [DllImport("me.vegetation", EntryPoint = "meVegetationPlace")]
    private static extern ulong NativePlace(void* host, uint entity, void* look, byte* name, void* places, int count);
    [DllImport("me.vegetation", EntryPoint = "meVegetationPlaceGrass")]
    private static extern ulong NativePlaceGrass(void* host, uint entity, void* look, float* ground, int columns, int rows, float* heights, float* amounts, uint seed);

    /// <summary>
    /// Places trees, bushes or stones: one call for each kind and piece of the world. The list is copied. A few hundred to
    /// some ten thousand plants in one call are fine.
    /// </summary>
    /// <param name="piece">The entity they stand on. It needs a Transform, or they count from the world's origin.</param>
    /// <param name="kind">What each of them shows and how far.</param>
    /// <param name="places">Where they stand, from the entity's position. Places with a scale of 0 are left out.</param>
    /// <returns>The patch, to take the plants away before the entity goes.</returns>
    public static PlantPatch Place(EntityId piece, PlantModel kind, ReadOnlySpan<PlantPlace> places)
    {
        ArgumentNullException.ThrowIfNull(kind);
        if (places.IsEmpty) return default;
        var look = new Look
        {
            Mesh = kind.Model.Id,
            Material = kind.Material.Id,
            DrawDistance = kind.DrawDistance,
            ShadowDistance = kind.ShadowDistance,
            FlatDistance = kind.FlatPictureDistance,
            Wind = kind.Wind,
            CollisionRadius = kind.CollisionRadius,
            CollisionHeight = kind.CollisionHeight,
        };
        byte[] name = Encoding.UTF8.GetBytes((kind.Name ?? "") + "\0");
        fixed (byte* n = name)
        fixed (PlantPlace* p = places)
            return new PlantPatch(NativePlace((void*)CurrentWorld.NativeHost, piece.Value, &look, n, p, places.Length));
    }

    /// <summary>
    /// Spreads grass on a piece of ground. The blades are made in the background, only near the camera. The grass of pieces
    /// side by side continues across their border when they have the same look and seed.
    /// </summary>
    /// <param name="piece">The entity it grows on. It needs a Transform, or the ground counts from the world's origin.</param>
    /// <param name="look">How the grass looks and how densely it stands.</param>
    /// <param name="ground">The ground's heights (copied).</param>
    /// <param name="seed">Another seed: other places for the blades.</param>
    /// <returns>The patch, to take the grass away before the entity goes.</returns>
    public static PlantPatch PlaceGrass(EntityId piece, GrassLook look, GroundHeights ground, uint seed = 1)
    {
        ArgumentNullException.ThrowIfNull(look);
        ArgumentNullException.ThrowIfNull(ground);
        var native = new Look
        {
            DrawDistance = look.DrawDistance,
            ShadowDistance = look.ShadowDistance,
            FlatDistance = -1,
            Wind = look.Wind,
            Spacing = look.Spacing,
            Amount = look.Amount,
            Height = look.Height,
            Width = look.Width,
            Bend = look.Bend,
            ScaleMin = look.ScaleMin,
            ScaleMax = look.ScaleMax,
            SlopeMax = look.SlopeMax,
            FollowGround = look.FollowGround,
            Blades = look.Blades,
            ColorA = look.ColorA.Packed,
            ColorB = look.ColorB.Packed,
        };
        float* place = stackalloc float[3] { ground.X, ground.Z, ground.Step };
        fixed (float* heights = ground.Heights)
        fixed (float* amounts = ground.Amounts)
            return new PlantPatch(NativePlaceGrass((void*)CurrentWorld.NativeHost, piece.Value, &native, place, ground.Columns, ground.Rows, heights, amounts, seed));
    }
}

/// <summary>Where one plant of a list stands (<see cref="Plants.Place"/>).</summary>
[StructLayout(LayoutKind.Sequential)]
public struct PlantPlace
{
    /// <summary>Its foot, in meters from the entity.</summary>
    public Vector3 Position;
    /// <summary>How it is turned (the default value: not at all).</summary>
    public Quaternion Rotation;
    /// <summary>Its size: 1 = as modeled, 0 = there is no plant.</summary>
    public float Scale;
    /// <summary>A color multiplied with the model's.</summary>
    public Color32 Tint;

    /// <summary>An upright plant.</summary>
    /// <param name="position">Its foot, in meters from the entity.</param>
    /// <param name="yaw">Its turn around the up axis, in radians.</param>
    /// <param name="scale">Its size, 1 = as modeled.</param>
    public PlantPlace(Vector3 position, float yaw = 0, float scale = 1)
        : this(position, Quaternion.CreateFromAxisAngle(Vector3.UnitY, yaw), scale, new Color32(255, 255, 255)) { }

    /// <summary>A plant that may lean, with a tint.</summary>
    /// <param name="position">Its foot, in meters from the entity.</param>
    /// <param name="rotation">How it is turned.</param>
    /// <param name="scale">Its size, 1 = as modeled.</param>
    /// <param name="tint">A color multiplied with the model's.</param>
    public PlantPlace(Vector3 position, Quaternion rotation, float scale, Color32 tint)
    {
        Position = position;
        Rotation = rotation;
        Scale = scale;
        Tint = tint;
    }
}

/// <summary>A kind of plant that is a model: a tree, a bush, a stone (<see cref="Plants.Place"/>).</summary>
public sealed class PlantModel
{
    /// <summary>A kind that shows a model.</summary>
    /// <param name="model">The model.</param>
    public PlantModel(AssetRef model) { Model = model; }

    /// <summary>The model: an imported one, a built-in one, or a mesh made in code.</summary>
    public AssetRef Model { get; init; }
    /// <summary>A material for all of it; none = the model's own.</summary>
    public AssetRef Material { get; init; }
    /// <summary>What <see cref="Vegetation.Near"/> calls it ("Oak").</summary>
    public string Name { get; init; } = "";
    /// <summary>How far they are drawn, in meters. They get sparser over the last third. 0 = as far as the camera sees.</summary>
    public float DrawDistance { get; init; } = 1000;
    /// <summary>How far from the camera they cast shadows, in meters. 0 = always, negative = never.</summary>
    public float ShadowDistance { get; init; }
    /// <summary>From how far a flat picture stands for the model, in meters. 0 = where it is small on the screen, negative = never.</summary>
    public float FlatPictureDistance { get; init; }
    /// <summary>How much the wind moves them (0 = not at all, for stones).</summary>
    public float Wind { get; init; } = 1;
    /// <summary>The trunk to bump into (package Physics): an upright capsule of this radius at scale 1, in meters. 0 = none.</summary>
    public float CollisionRadius { get; init; }
    /// <summary>How high the trunk is at scale 1, in meters.</summary>
    public float CollisionHeight { get; init; } = 4;
}

/// <summary>How grass looks (<see cref="Plants.PlaceGrass"/>). A new one is a meadow about knee-high.</summary>
public sealed class GrassLook
{
    /// <summary>Meters between tufts.</summary>
    public float Spacing { get; init; } = 0.3f;
    /// <summary>The share of the places that has a tuft (0..1).</summary>
    public float Amount { get; init; } = 1;
    /// <summary>Blades in a tuft (64 at most).</summary>
    public uint Blades { get; init; } = 8;
    /// <summary>How high a blade is, in meters.</summary>
    public float Height { get; init; } = 0.5f;
    /// <summary>How wide a blade is, in meters.</summary>
    public float Width { get; init; } = 0.03f;
    /// <summary>0 = straight, 1 = bent over.</summary>
    public float Bend { get; init; } = 0.4f;
    /// <summary>The size of the smallest tufts.</summary>
    public float ScaleMin { get; init; } = 0.6f;
    /// <summary>The size of the largest tufts.</summary>
    public float ScaleMax { get; init; } = 1.3f;
    /// <summary>Nothing grows where the ground is steeper, in degrees.</summary>
    public float SlopeMax { get; init; } = 45;
    /// <summary>How much tufts lean with the ground: 0 = upright, 1 = along its normal.</summary>
    public float FollowGround { get; init; } = 0.5f;
    /// <summary>Tufts have a color between this one ...</summary>
    public Color32 ColorA { get; init; } = Color32.FromPacked(0xFF2F7A4E);
    /// <summary>... and this one.</summary>
    public Color32 ColorB { get; init; } = Color32.FromPacked(0xFF3FA08C);
    /// <summary>How far it is drawn, in meters. It gets sparser on the way there.</summary>
    public float DrawDistance { get; init; } = 80;
    /// <summary>How far from the camera it casts shadows, in meters. 0 = everywhere, negative = never.</summary>
    public float ShadowDistance { get; init; } = -1;
    /// <summary>How much the wind moves it.</summary>
    public float Wind { get; init; } = 1;
}

/// <summary>The heights of a rectangle of ground, for <see cref="Plants.PlaceGrass"/>: samples in rows, straight in between.</summary>
public sealed class GroundHeights
{
    /// <summary>An empty grid: fill in <see cref="Heights"/>.</summary>
    /// <param name="x">X of the first sample, in meters from the entity.</param>
    /// <param name="z">Z of the first sample.</param>
    /// <param name="columns">Samples along X, at least 2.</param>
    /// <param name="rows">Samples along Z, at least 2.</param>
    /// <param name="step">Meters between samples. As in the ground's mesh, or the grass floats over it.</param>
    public GroundHeights(float x, float z, int columns, int rows, float step)
    {
        ArgumentOutOfRangeException.ThrowIfLessThan(columns, 2);
        ArgumentOutOfRangeException.ThrowIfLessThan(rows, 2);
        if (!(step > 0) || !float.IsFinite(step)) throw new ArgumentOutOfRangeException(nameof(step));
        (X, Z, Columns, Rows, Step) = (x, z, columns, rows, step);
        Heights = new float[checked(columns * rows)];
    }

    /// <summary>X of the first sample, in meters from the entity.</summary>
    public float X { get; }
    /// <summary>Z of the first sample, in meters from the entity.</summary>
    public float Z { get; }
    /// <summary>Samples along X.</summary>
    public int Columns { get; }
    /// <summary>Samples along Z.</summary>
    public int Rows { get; }
    /// <summary>Meters between samples.</summary>
    public float Step { get; }
    /// <summary>Meters above the entity, row by row: the sample at column x and row z is <c>Heights[z * Columns + x]</c>.
    /// <c>float.NaN</c>: there is no ground around it, nothing grows.</summary>
    public float[] Heights { get; }
    /// <summary>How much grows at each sample (0..1), in the same order: 0 on a road. Null = everywhere the same.</summary>
    public float[]? Amounts
    {
        get => amounts_;
        set => amounts_ = value is null || value.Length == Heights.Length ? value : throw new ArgumentException($"needs {Heights.Length} values, one per sample");
    }
    private float[]? amounts_;

    /// <summary>Asks a function for the heights of a rectangle.</summary>
    /// <param name="x">Its left side, in meters from the entity.</param>
    /// <param name="z">Its near side.</param>
    /// <param name="width">How wide it is along X, in meters.</param>
    /// <param name="depth">How deep it is along Z, in meters.</param>
    /// <param name="step">Meters between samples, about: whole steps fit into the width, and the depth is rounded to them.</param>
    /// <param name="height">The height at x and z, all in meters from the entity.</param>
    /// <param name="amount">How much grows at x and z (0..1); null = everywhere the same.</param>
    /// <returns>The samples.</returns>
    public static GroundHeights Sample(float x, float z, float width, float depth, float step, Func<float, float, float> height, Func<float, float, float>? amount = null)
    {
        ArgumentNullException.ThrowIfNull(height);
        if (!(width > 0) || !(depth > 0) || !(step > 0)) throw new ArgumentOutOfRangeException(nameof(step), "the rectangle and the step must be larger than 0");
        int across = Math.Max(1, (int)MathF.Round(width / step));
        step = width / across;
        int along = Math.Max(1, (int)MathF.Round(depth / step));
        var ground = new GroundHeights(x, z, across + 1, along + 1, step);
        float[]? amounts = amount is null ? null : new float[ground.Heights.Length];
        for (int j = 0; j <= along; ++j)
            for (int i = 0; i <= across; ++i)
            {
                int k = j * ground.Columns + i;
                ground.Heights[k] = height(x + i * step, z + j * step);
                if (amounts is not null) amounts[k] = amount!(x + i * step, z + j * step);
            }
        ground.Amounts = amounts;
        return ground;
    }
}

/// <summary>Plants placed with one call of <see cref="Plants"/>.</summary>
/// <param name="Id">Its number in this process, never used twice (0 = nothing was placed).</param>
public readonly record struct PlantPatch(ulong Id)
{
    [DllImport("me.vegetation", EntryPoint = "meVegetationRemovePlaced")]
    private static extern int NativeRemove(ulong patch);
    [DllImport("me.vegetation", EntryPoint = "meVegetationHasPlaced")]
    private static extern int NativeHas(ulong patch);

    /// <summary>True while the plants stand.</summary>
    public bool Exists => Id != 0 && NativeHas(Id) != 0;
    /// <summary><see cref="PlantId.Plant"/> of these plants: which patch <see cref="Vegetation.Near"/> found.</summary>
    public uint PlantKind => (uint)Id;

    /// <summary>Takes the plants away. To take away one of them, place the rest again.</summary>
    /// <returns>False when they were gone already (also with their entity).</returns>
    public bool Remove() => Id != 0 && NativeRemove(Id) != 0;
}
