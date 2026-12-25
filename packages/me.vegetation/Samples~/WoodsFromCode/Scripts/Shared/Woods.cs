using System;
using System.Collections.Generic;
using System.Numerics;
using MultiEngine;

namespace Samples.WoodsFromCode;

/// <summary>A piece of the world: what its ground and its plants are made from, on the server and on every client.</summary>
[Component]
public partial struct WoodsPiece : IComponent
{
    /// <summary>Its place among the pieces, along X.</summary>
    [Sync] public int X;
    /// <summary>Its place among the pieces, along Z.</summary>
    [Sync] public int Z;
}

/// <summary>The land. Plain code without a world: both sides call it and get the same ground and the same trees.</summary>
public static class Woods
{
    /// <summary>How long a side of a piece is, meters.</summary>
    public const float Size = 48;
    const int Steps = 48;  // squares along a side

    /// <summary>The mesh of the trees, made from code too (RuntimeMeshes.Set).</summary>
    public const string TreeName = "sample woods/tree";
    /// <summary>What a trunk is to bump into, meters.</summary>
    public const float TrunkRadius = 0.25f;

    /// <summary>The name of a piece's mesh.</summary>
    /// <param name="piece">The piece.</param>
    /// <returns>The name.</returns>
    public static string GroundName(in WoodsPiece piece) => $"sample woods/ground/{piece.X}/{piece.Z}";

    /// <summary>How high the ground is at a place of the world.</summary>
    /// <param name="x">Meters.</param>
    /// <param name="z">Meters.</param>
    /// <returns>Meters.</returns>
    public static float Height(float x, float z)
        => MathF.Sin(x * 0.045f) * 3.0f + MathF.Cos(z * 0.052f) * 2.6f + MathF.Sin((x + z) * 0.17f) * 0.35f;

    /// <summary>How far a place is from the middle of the path that winds through the woods.</summary>
    /// <param name="x">Meters.</param>
    /// <param name="z">Meters.</param>
    /// <returns>Meters.</returns>
    public static float FromPath(float x, float z) => MathF.Abs(x - MathF.Sin(z * 0.06f) * 9f);

    /// <summary>The trees of a piece, from its entity's position: the same list wherever it is asked for.</summary>
    /// <param name="piece">The piece.</param>
    /// <returns>Where they stand.</returns>
    public static PlantPlace[] Trees(in WoodsPiece piece)
    {
        var random = new Random(piece.X * 7919 + piece.Z * 104729);
        var places = new List<PlantPlace>();
        for (int i = 0; i < 90; i++)
        {
            float x = random.NextSingle() * Size, z = random.NextSingle() * Size, yaw = random.NextSingle() * MathF.Tau, scale = 0.7f + 0.7f * random.NextSingle();
            float worldX = piece.X * Size + x, worldZ = piece.Z * Size + z;
            if (FromPath(worldX, worldZ) < 4) continue;
            places.Add(new PlantPlace(new Vector3(x, Height(worldX, worldZ) - 0.1f, z), yaw, scale));
        }
        return places.ToArray();
    }

    /// <summary>The ground's heights at the corners of its mesh, for the grass: none on the path.</summary>
    /// <param name="piece">The piece.</param>
    /// <returns>The heights and how much grows.</returns>
    public static GroundHeights Meadow(in WoodsPiece piece)
    {
        float left = piece.X * Size, back = piece.Z * Size;
        return GroundHeights.Sample(0, 0, Size, Size, Size / Steps, (x, z) => Height(left + x, back + z),
                                    (x, z) => Math.Clamp((FromPath(left + x, back + z) - 1.5f) / 1.5f, 0, 1));
    }

    /// <summary>The ground of a piece.</summary>
    /// <param name="piece">The piece.</param>
    /// <returns>Its triangles.</returns>
    public static MeshData Ground(in WoodsPiece piece)
    {
        var mesh = new MeshData();
        const float step = Size / Steps;
        for (int row = 0; row <= Steps; row++)
            for (int column = 0; column <= Steps; column++)
            {
                // from the place in the world, so the edges of two pieces meet; so do their normals
                float x = piece.X * Size + column * step, z = piece.Z * Size + row * step, y = Height(x, z);
                var normal = Vector3.Normalize(new Vector3(y - Height(x + 0.1f, z), 0.1f, y - Height(x, z + 0.1f)));
                mesh.AddVertex(new Vector3(column * step, y, row * step), normal, new Vector2(column, row) / Steps);
                mesh.Colors.Add(FromPath(x, z) < 2 ? new Color32(134, 108, 74) : new Color32(74, 98, 44));
            }
        for (int row = 0; row < Steps; row++)
            for (int column = 0; column < Steps; column++)
            {
                int a = row * (Steps + 1) + column, below = a + Steps + 1;
                mesh.AddQuad(a, below, below + 1, a + 1);  // counter-clockwise from above
            }
        return mesh;
    }

    /// <summary>A fir: a trunk and four skirts of branches. Far away the engine draws it with fewer triangles (MeshData.Simplify), then as a picture.</summary>
    /// <returns>Its triangles, 9 m high.</returns>
    public static MeshData Fir()
    {
        var mesh = new MeshData { Use = MeshUse.Draw };  // it collides as a capsule: PlantModel.CollisionRadius
        Cone(mesh, 0, 2.5f, TrunkRadius, 0.2f, new Color32(92, 66, 44));
        for (int i = 0; i < 4; i++) Cone(mesh, 1.6f + i * 1.7f, 4.0f + i * 1.7f, 2.3f - i * 0.45f, 0.05f, new Color32((byte)(38 + i * 8), (byte)(74 + i * 12), 36));
        return mesh;
    }

    static void Cone(MeshData mesh, float bottom, float top, float radius, float topRadius, Color32 color)
    {
        const int sides = 24, rings = 6;
        int first = mesh.Positions.Count;
        float slope = (radius - topRadius) / (top - bottom);
        for (int ring = 0; ring <= rings; ring++)
            for (int side = 0; side <= sides; side++)
            {
                float up = (float)ring / rings, angle = MathF.Tau * side / sides, r = radius + (topRadius - radius) * up;
                var around = new Vector3(MathF.Cos(angle), 0, MathF.Sin(angle));
                mesh.AddVertex(around * r + new Vector3(0, bottom + (top - bottom) * up, 0), Vector3.Normalize(around + new Vector3(0, slope, 0)), new Vector2((float)side / sides, up));
                mesh.Colors.Add(color);
            }
        for (int ring = 0; ring < rings; ring++)
            for (int side = 0; side < sides; side++)
            {
                int a = first + ring * (sides + 1) + side, above = a + sides + 1;
                mesh.AddQuad(a, above, above + 1, a + 1);
            }
    }
}
