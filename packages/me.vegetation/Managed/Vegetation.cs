using System;
using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// Plants on the <c>Terrain</c> of the same entity (C++: me::Vegetation, package me.vegetation): trees, bushes, stones and
/// grass from the list in a .vegetation file. None of them is an entity: the server and every client work out the same
/// plants from the file, the terrain and what was painted.
/// </summary>
/// <example>
/// <code>
/// // an axe: the ray hit something of a terrain; was it a tree?
/// if (Physics.Raycast(origin, direction, 3, out var hit) &amp;&amp;
///     Vegetation.Near(hit.Point, 1, out var plant, collidingOnly: true) &amp;&amp; plant.Name == "Oak")
///     GiveWood(player, plant.Scale);
/// </code>
/// </example>
[Component("MultiEngine.Vegetation")]
public unsafe partial struct Vegetation : IComponent
{
    /// <summary>The .vegetation file: the plants and where they grow.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Set;
    /// <summary>The .vegmap file with what was painted on this terrain; none = nothing.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Map;
    /// <summary>Other places for the same plants. Neighbors with the same seed continue each other.</summary>
    [Sync(SyncMode.Reliable)] public uint Seed;
    /// <summary>Multiplies the amount of every plant (0..1).</summary>
    [Sync(SyncMode.Reliable)] public float Amount;
    /// <summary>Multiplies the distances plants are drawn to.</summary>
    [Sync(SyncMode.Reliable)] public float Distance;
    /// <summary>1 = plants that have collision can be bumped into (package Physics).</summary>
    [Sync(SyncMode.Reliable)] public uint Collision;

    /// <summary>All of the plants at the distances of the file, with collision.</summary>
    public Vegetation()
    {
        Set = default;
        Map = default;
        Seed = 1;
        Amount = 1;
        Distance = 1;
        Collision = 1;
    }

    [DllImport("me.vegetation", EntryPoint = "meVegetationNear")]
    private static extern int NativeNear(void* host, float* position, float radius, int collidingOnly, float* result, int* info, ulong* mesh, byte* name, int capacity);

    /// <summary>
    /// The plant that stands nearest to a point, measured along the ground: the tree an axe hit, the bush berries are picked
    /// from. The same on the server and on clients, also for plants the game placed itself (<see cref="Plants.Place"/>). In a large world the first question about a place may wait until its
    /// terrain is read (<c>Terrain.Load</c>).
    /// </summary>
    /// <param name="position">A world point (its Y does not matter).</param>
    /// <param name="radius">How far to look, in meters.</param>
    /// <param name="plant">The plant, when the method returns true.</param>
    /// <param name="collidingOnly">True: only plants that can be bumped into.</param>
    /// <returns>False when nothing grows there.</returns>
    public static bool Near(Vector3 position, float radius, out PlantInfo plant, bool collidingOnly = false)
    {
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        float* r = stackalloc float[8];
        int* info = stackalloc int[4];
        byte* name = stackalloc byte[128];
        ulong mesh = 0;
        if (NativeNear((void*)CurrentWorld.NativeHost, p, radius, collidingOnly ? 1 : 0, r, info, &mesh, name, 128) == 0)
        {
            plant = default;
            return false;
        }
        int length = 0;
        while (length < 127 && name[length] != 0) ++length;
        plant = new PlantInfo(new PlantId(new EntityId((uint)info[0]), (uint)info[1], info[2], info[3]), Encoding.UTF8.GetString(name, length), new AssetRef(mesh),
                              new Vector3(r[0], r[1], r[2]), new Quaternion(r[3], r[4], r[5], r[6]), r[7]);
        return true;
    }
}

/// <summary>Which plant of a world: on a terrain the same on the server and on every client, also after a restart.</summary>
/// <param name="Terrain">The terrain it grows on, or the entity the game placed it on (<see cref="Plants.Place"/>).</param>
/// <param name="Plant">The kind: its id in the .vegetation file. Placed by the game: the patch
/// (<see cref="PlantPatch.PlantKind"/>), a number that is another one on every computer.</param>
/// <param name="X">Its square of the ground, counted from the world's origin in steps of the plant's spacing. Placed by the
/// game: its index in the list.</param>
/// <param name="Z">Its square along Z (placed by the game: 0).</param>
public readonly record struct PlantId(EntityId Terrain, uint Plant, int X, int Z);

/// <summary>A plant (<see cref="Vegetation.Near"/>).</summary>
/// <param name="Id">Which one it is.</param>
/// <param name="Name">The name of its kind in the .vegetation file ("Oak"), or <see cref="PlantModel.Name"/>.</param>
/// <param name="Model">The model it shows.</param>
/// <param name="Position">Where it stands (world).</param>
/// <param name="Rotation">How it is turned.</param>
/// <param name="Scale">Its size (1 = as modeled).</param>
public readonly record struct PlantInfo(PlantId Id, string Name, AssetRef Model, Vector3 Position, Quaternion Rotation, float Scale);
