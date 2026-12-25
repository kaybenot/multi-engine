using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>What a mesh made by code is for (<see cref="MeshData.Use"/>).</summary>
[Flags]
public enum MeshUse
{
    /// <summary>Drawn: <see cref="Model.Mesh"/> and other fields that show a model.</summary>
    Draw = 1,
    /// <summary>Collides: a Collider of the shape Mesh or ConvexHull (package me.physics).</summary>
    Collide = 2,
    /// <summary>Both.</summary>
    DrawAndCollide = Draw | Collide,
}

/// <summary>Triangles of a mesh with a material of their own (<see cref="MeshData.Parts"/>).</summary>
/// <param name="FirstIndex">Where they start in <see cref="MeshData.Indices"/> (a multiple of 3).</param>
/// <param name="IndexCount">How many indices they are (a multiple of 3).</param>
/// <param name="Material">What they are drawn with when the <see cref="Model"/> has <see cref="BuiltinAssets.DefaultLit"/>; none = the default material.</param>
[StructLayout(LayoutKind.Sequential)]
public readonly record struct MeshPart(int FirstIndex, int IndexCount, AssetRef Material);

/// <summary>
/// The triangles of a mesh that code makes: fill the lists and give it a name with <see cref="RuntimeMeshes.Set"/>.
/// Plain data that belongs to no world: fill it on another thread (<c>Task.Run</c>) when that takes long, and use one
/// again for the next mesh after <see cref="Clear"/>.
/// </summary>
/// <remarks>
/// Positions are meters in the entity's space, +Y up. A triangle is seen from the side where its three corners go around
/// counter-clockwise. Vertices with different normals or texture coordinates (the edge of a box) are separate vertices.
/// </remarks>
public sealed class MeshData
{
    /// <summary>The vertices.</summary>
    public List<Vector3> Positions { get; } = new();
    /// <summary>The direction each vertex faces (unit length). Empty: smooth ones are worked out from the triangles.</summary>
    public List<Vector3> Normals { get; } = new();
    /// <summary>Texture coordinates of the vertices. Empty: all zero.</summary>
    public List<Vector2> Uvs { get; } = new();
    /// <summary>Vertex colors, multiplied with the material's by the default material. Empty: white.</summary>
    public List<Color32> Colors { get; } = new();
    /// <summary>
    /// How much of four layers of textures each vertex shows (X = layer 1, ..., W = layer 4, from 0 to 1), for a material with the
    /// shader Layered Lit or a shader graph with a <i>Layer Weights</i> node: a road's shoulder that passes into grass. What they
    /// leave up to 1 is the material's base; weights that make more than 1 share it. They take the place of <see cref="Colors"/>: a mesh
    /// has one or the other. Empty: no layers.
    /// </summary>
    public List<Vector4> Layers { get; } = new();
    /// <summary>Three vertices (numbers in <see cref="Positions"/>) for each triangle.</summary>
    public List<int> Indices { get; } = new();
    /// <summary>Parts with materials of their own, which cover the indices in order. Empty: one part, drawn with the <see cref="Model"/>'s material.</summary>
    public List<MeshPart> Parts { get; } = new();
    /// <summary>What it is for. Ground that is collided with in coarser triangles than it is drawn with is two meshes with two names.</summary>
    public MeshUse Use { get; set; } = MeshUse.DrawAndCollide;
    /// <summary>
    /// Far away it is drawn with fewer triangles, as an imported model is (on by default). The copies are made on a background thread
    /// when the mesh is first drawn, about 30 ms for 10,000 triangles, and a server makes none. Open edges stay as
    /// they are, so pieces of ground next to each other show no gap. Turn it off for a mesh that is replaced all the time.
    /// </summary>
    public bool Simplify { get; set; } = true;

    /// <summary>Adds a vertex.</summary>
    /// <param name="position">Where it is.</param>
    /// <returns>Its number, for <see cref="Indices"/>.</returns>
    public int AddVertex(Vector3 position)
    {
        Positions.Add(position);
        return Positions.Count - 1;
    }

    /// <summary>Adds a vertex with its normal and texture coordinates (every vertex of a mesh has them, or none).</summary>
    /// <param name="position">Where it is.</param>
    /// <param name="normal">The direction it faces.</param>
    /// <param name="uv">Its texture coordinates.</param>
    /// <returns>Its number, for <see cref="Indices"/>.</returns>
    public int AddVertex(Vector3 position, Vector3 normal, Vector2 uv)
    {
        Normals.Add(normal);
        Uvs.Add(uv);
        return AddVertex(position);
    }

    /// <summary>Adds a triangle, seen from the side where its corners go around counter-clockwise.</summary>
    /// <param name="a">A vertex.</param>
    /// <param name="b">The next one, counter-clockwise.</param>
    /// <param name="c">The third.</param>
    public void AddTriangle(int a, int b, int c)
    {
        Indices.Add(a);
        Indices.Add(b);
        Indices.Add(c);
    }

    /// <summary>Adds two triangles with the four corners given counter-clockwise.</summary>
    /// <param name="a">A vertex.</param>
    /// <param name="b">The next one, counter-clockwise.</param>
    /// <param name="c">The corner across from <paramref name="a"/>.</param>
    /// <param name="d">The last one.</param>
    public void AddQuad(int a, int b, int c, int d)
    {
        AddTriangle(a, b, c);
        AddTriangle(a, c, d);
    }

    /// <summary>Empties the lists and keeps their memory, to fill them again. <see cref="Use"/> and <see cref="Simplify"/> stay.</summary>
    public void Clear()
    {
        Positions.Clear();
        Normals.Clear();
        Uvs.Clear();
        Colors.Clear();
        Layers.Clear();
        Indices.Clear();
        Parts.Clear();
    }

    /// <summary>
    /// The vertex color that stands for the weights of four layers, as <see cref="Layers"/> stores them. Shaders read red, green and blue as
    /// sRGB, so a weight of 0.5 is not the byte 128.
    /// </summary>
    /// <param name="weights">X = layer 1, ..., W = layer 4. Below 0 counts as 0; more than 1 in total is scaled to 1.</param>
    /// <returns>The color.</returns>
    public static Color32 LayerColor(Vector4 weights)
    {
        Vector4 w = Vector4.Max(weights, Vector4.Zero);
        w /= MathF.Max(w.X + w.Y + w.Z + w.W, 1);
        return Color32.FromFloats(Encode(w.X), Encode(w.Y), Encode(w.Z), w.W);

        static float Encode(float c) => c <= 0.0031308f ? c * 12.92f : 1.055f * MathF.Pow(c, 1 / 2.4f) - 0.055f;
    }
}

/// <summary>
/// Meshes that game code makes while the game runs: roads, caves, ground, buildings. No files are written. A mesh has a
/// name; its <see cref="AssetRef"/> follows from the name and goes wherever an imported model does: <see cref="Model.Mesh"/>,
/// the Mesh of a Collider, <see cref="Foliage.Mesh"/>.
/// </summary>
/// <remarks>
/// <para>The mesh itself is not sent over the network. In a game with a server, both sides make it under the same name from
/// the same numbers (a seed, a place): the server to collide with, each client to draw it and to predict its player. What
/// names a mesh that is not made yet is not drawn and collides with nothing, and shows up as soon as it is made.</para>
/// <para>A mesh belongs to the worlds that made it. A server and a client in one process (play mode, a co-op host) share the
/// one of the same name. It is gone when every world that made it has removed it or stopped, and with it the
/// memory of its collision shape and on the graphics card.</para>
/// <para><see cref="Set"/> copies the data. The collision shape is built when a body first needs it, and the graphics card gets
/// the mesh when something shows it.</para>
/// </remarks>
/// <example>
/// <code>
/// // a server system and a client system both do this for the pieces near the player
/// string name = $"road/{piece}";
/// MeshData mesh = await Task.Run(() =&gt; BuildRoad(seed, piece));   // plain code: it may run on another thread
/// AssetRef road = RuntimeMeshes.Set(name, mesh);
///
/// // server: the entity clients see too
/// World.Add(e, new Model { Mesh = road });
/// World.Add(e, Collider.FromMesh(road));
///
/// // both, when the piece is far behind
/// RuntimeMeshes.Remove(name);
/// </code>
/// </example>
public static unsafe class RuntimeMeshes
{
    [DllImport("me.rendering", EntryPoint = "meRuntimeMeshId")]
    private static extern ulong NativeId(byte* name, int nameLength);

    [DllImport("me.rendering", EntryPoint = "meRuntimeMeshOwner")]
    private static extern ulong NativeOwner();

    [DllImport("me.rendering", EntryPoint = "meRuntimeMeshSet")]
    private static extern ulong NativeSet(ulong owner, byte* name, int nameLength, NativeMesh* mesh, byte* error, int errorSize);

    [DllImport("me.rendering", EntryPoint = "meRuntimeMeshRemove")]
    private static extern int NativeRemove(ulong owner, ulong id);

    [DllImport("me.rendering", EntryPoint = "meRuntimeMeshRemoveAll")]
    private static extern void NativeRemoveAll(ulong owner);

    [DllImport("me.rendering", EntryPoint = "meRuntimeMeshExists")]
    private static extern int NativeExists(ulong id);

    // The same layout as RuntimeMeshInput in RenderingExports.cpp.
    [StructLayout(LayoutKind.Sequential)]
    private struct NativeMesh
    {
        public Vector3* Positions, Normals;
        public Vector2* Uvs;
        public Color32* Colors;
        public int* Indices;
        public MeshPart* Parts;
        public int VertexCount, IndexCount, PartCount, Use;
    }

    // The meshes of one world.
    private sealed class Owner : IDisposable
    {
        public readonly ulong Id = NativeOwner();
        public void Dispose() => NativeRemoveAll(Id);
    }

    /// <summary>
    /// The asset a name stands for, also before the mesh is made: the same in every process. Any thread.
    /// </summary>
    /// <param name="name">Any text ("road/12"); upper and lower case differ.</param>
    /// <returns>The asset.</returns>
    public static AssetRef IdOf(string name)
    {
        byte[] utf8 = Utf8(name);
        fixed (byte* n = utf8) return new AssetRef(NativeId(n, utf8.Length));
    }

    /// <summary>
    /// Makes the mesh of this name, or replaces it: what shows it and what collides with it follows. The same data again changes nothing.
    /// Call it from a system (also after an <c>await</c>): the mesh belongs to that system's world.
    /// </summary>
    /// <param name="name">Any text ("road/12"). Worlds that use the same name mean the same mesh; the newest data counts.</param>
    /// <param name="mesh">Its triangles. They are copied: the object may be changed or used again afterwards.</param>
    /// <returns>The asset, <see cref="IdOf"/> of the name.</returns>
    /// <exception cref="ArgumentException">Not a mesh: no triangles, an index without a vertex, lists of different lengths, colors and layers at once, a position that is not a number.</exception>
    /// <exception cref="InvalidOperationException">No world is running here (a constructor, another thread).</exception>
    public static AssetRef Set(string name, MeshData mesh)
    {
        ArgumentNullException.ThrowIfNull(mesh);
        byte[] utf8 = Utf8(name);
        ulong owner = CurrentWorld.Service<Owner>().Id;
        int vertices = mesh.Positions.Count;
        CheckLength(mesh.Normals.Count, vertices, nameof(MeshData.Normals));
        CheckLength(mesh.Uvs.Count, vertices, nameof(MeshData.Uvs));
        CheckLength(mesh.Colors.Count, vertices, nameof(MeshData.Colors));
        CheckLength(mesh.Layers.Count, vertices, nameof(MeshData.Layers));
        if (mesh.Colors.Count != 0 && mesh.Layers.Count != 0)
            throw new ArgumentException("a mesh has Colors or Layers, not both: the weights of the layers are stored as its colors", nameof(mesh));
        Color32[]? layers = mesh.Layers.Count == 0 ? null : new Color32[vertices];
        for (int i = 0; layers != null && i < vertices; i++) layers[i] = MeshData.LayerColor(mesh.Layers[i]);
        const int errorSize = 512;
        byte* error = stackalloc byte[errorSize];
        error[0] = 0;
        ulong id;
        fixed (byte* n = utf8)
        fixed (Vector3* positions = CollectionsMarshal.AsSpan(mesh.Positions), normals = CollectionsMarshal.AsSpan(mesh.Normals))
        fixed (Vector2* uvs = CollectionsMarshal.AsSpan(mesh.Uvs))
        fixed (Color32* colors = layers ?? CollectionsMarshal.AsSpan(mesh.Colors))
        fixed (int* indices = CollectionsMarshal.AsSpan(mesh.Indices))
        fixed (MeshPart* parts = CollectionsMarshal.AsSpan(mesh.Parts))
        {
            NativeMesh native = new()
            {
                Positions = positions, Normals = normals, Uvs = uvs, Colors = colors, Indices = indices, Parts = parts,
                VertexCount = vertices, IndexCount = mesh.Indices.Count, PartCount = mesh.Parts.Count, Use = (int)mesh.Use | (mesh.Simplify ? 4 : 0),
            };
            id = NativeSet(owner, n, utf8.Length, &native, error, errorSize);
        }
        if (id == 0) throw new ArgumentException($"the mesh \"{name}\": {Marshal.PtrToStringUTF8((nint)error)}", nameof(mesh));
        return new AssetRef(id);
    }

    /// <summary>This world does not need the mesh any more. It is gone once no other world of the process has it. Call it from a system.</summary>
    /// <param name="name">The name it was made with.</param>
    /// <returns>False when this world had not made it.</returns>
    public static bool Remove(string name) => Remove(IdOf(name));

    /// <summary>This world does not need the mesh any more. It is gone once no other world of the process has it. Call it from a system.</summary>
    /// <param name="mesh">What <see cref="Set"/> returned.</param>
    /// <returns>False when this world had not made it.</returns>
    public static bool Remove(AssetRef mesh) => NativeRemove(CurrentWorld.Service<Owner>().Id, mesh.Id) != 0;

    /// <summary>Whether some world of this process has made the mesh. Any thread.</summary>
    /// <param name="mesh">What <see cref="Set"/> or <see cref="IdOf"/> returned.</param>
    /// <returns>True when it is there.</returns>
    public static bool Exists(AssetRef mesh) => NativeExists(mesh.Id) != 0;

    private static byte[] Utf8(string name)
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        return Encoding.UTF8.GetBytes(name);
    }

    private static void CheckLength(int count, int vertices, string list)
    {
        if (count != 0 && count != vertices) throw new ArgumentException($"{list} has {count} entries for {vertices} vertices: one for each, or none", "mesh");
    }
}
