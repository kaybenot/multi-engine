using System;
using System.Numerics;
using MultiEngine;

namespace Samples.GroundFromCode;

/// <summary>A piece of the ground: what the mesh of its entity is made from, on the server and on every client.</summary>
[Component]
public partial struct GroundPiece : IComponent
{
    /// <summary>Which landscape it is a piece of.</summary>
    [Sync] public int Seed;
    /// <summary>Its place among the pieces, along X.</summary>
    [Sync] public int X;
    /// <summary>Its place among the pieces, along Z.</summary>
    [Sync] public int Z;
}

/// <summary>When the landscape changes next (server only, so no [Sync]).</summary>
[Component]
public partial struct GroundClock : IComponent
{
    /// <summary>Seconds until then.</summary>
    public float Next;
}

/// <summary>The hills. Plain code without a world: both sides call it and get the same mesh.</summary>
public static class Ground
{
    /// <summary>How long a side of a piece is, meters.</summary>
    public const float Size = 12;
    const int Steps = 24;  // squares along a side

    /// <summary>
    /// The mesh of a piece, made if this world has not made it. Its name holds everything it is made from, so one name
    /// always means one mesh, whichever side makes it first.
    /// </summary>
    /// <param name="piece">The piece.</param>
    /// <returns>For Model.Mesh and Collider.Mesh.</returns>
    public static AssetRef Make(in GroundPiece piece) => RuntimeMeshes.Set(Name(piece), Build(piece));

    /// <summary>The name of a piece's mesh.</summary>
    /// <param name="piece">The piece.</param>
    /// <returns>The name.</returns>
    public static string Name(in GroundPiece piece) => $"sample ground/{piece.Seed}/{piece.X}/{piece.Z}";

    /// <summary>How high the ground is at a place of the world.</summary>
    /// <param name="seed">Which landscape.</param>
    /// <param name="x">Meters.</param>
    /// <param name="z">Meters.</param>
    /// <returns>Meters.</returns>
    public static float Height(int seed, float x, float z)
        => MathF.Sin(x * 0.32f + seed * 1.7f) * 0.9f + MathF.Cos(z * 0.41f - seed * 2.3f) * 0.8f + MathF.Sin((x + z) * 0.9f + seed) * 0.15f;

    static MeshData Build(in GroundPiece piece)
    {
        var mesh = new MeshData();
        const float step = Size / Steps;
        for (int row = 0; row <= Steps; row++)
            for (int column = 0; column <= Steps; column++)
            {
                // heights come from the place in the world, so the edges of two pieces meet; so do their normals
                float x = piece.X * Size + column * step, z = piece.Z * Size + row * step;
                float y = Height(piece.Seed, x, z);
                var normal = Vector3.Normalize(new Vector3(y - Height(piece.Seed, x + 0.1f, z), 0.1f, y - Height(piece.Seed, x, z + 0.1f)));
                mesh.AddVertex(new Vector3(column * step, y, row * step), normal, new Vector2(column, row) / Steps);
                float high = Math.Clamp(y / 3.7f + 0.5f, 0, 1);
                mesh.Colors.Add(new Color32((byte)(70 + 120 * high), (byte)(120 + 60 * high), (byte)(60 + 80 * high)));
            }
        for (int row = 0; row < Steps; row++)
            for (int column = 0; column < Steps; column++)
            {
                int a = row * (Steps + 1) + column, below = a + Steps + 1;
                mesh.AddQuad(a, below, below + 1, a + 1);  // counter-clockwise from above
            }
        return mesh;
    }
}
