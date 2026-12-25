using System.Numerics;
using MultiEngine;

namespace Samples.WoodsFromCode;

// Woods from Code - a sample of package me.vegetation.
//
// Press Play: hills with a path, firs and grass, and none of it is in a file or on a terrain of the engine. The server makes
// the ground's meshes and places the trunks to collide with; every client makes the same ground and the same trees to look
// at, and the grass (WoodsClient). Balls roll down the hills and bounce off the trunks. Only the places of the pieces go over the network.
public sealed class WoodsSystem : ServerSystem
{
    const int Pieces = 6;  // along each side
    const int Balls = 40;

    public override void OnStart()
    {
        int trunks = 0;
        var fir = new PlantModel(RuntimeMeshes.IdOf(Woods.TreeName)) { Name = "Fir", CollisionRadius = Woods.TrunkRadius, CollisionHeight = 8 };
        bool again = false;
        foreach (var e in World.Query<WoodsPiece>())  // already there (hot reload): the ground and the trunks once more
        {
            again = true;
            trunks += Fill(e, World.Get<WoodsPiece>(e), fir);
        }
        if (again) return;

        for (int x = 0; x < Pieces; x++)
            for (int z = 0; z < Pieces; z++)
            {
                var piece = new WoodsPiece { X = x - Pieces / 2, Z = z - Pieces / 2 };
                var e = World.Create();
                World.Add(e, new Transform { Position = new Vector3(piece.X * Woods.Size, 0, piece.Z * Woods.Size) });
                World.Add(e, piece);
                AssetRef ground = RuntimeMeshes.IdOf(Woods.GroundName(piece));
                World.Add(e, new Model { Mesh = ground });
                World.Add(e, Collider.FromMesh(ground));
                World.Add(e, new AlwaysRelevant());
                trunks += Fill(e, piece, fir);
            }

        for (int i = 0; i < Balls; i++)
        {
            float x = (i % 8 - 4) * 5 + 1, z = (i / 8 - 2) * 9 - 12;
            var ball = World.Create();
            World.Add(ball, new Transform { Position = new Vector3(x, Woods.Height(x, z) + 6, z) });
            World.Add(ball, new Model { Mesh = BuiltinAssets.Sphere, Tint = new Color32(230, (byte)(60 + i * 4), 50) });
            World.Add(ball, new Collider { Shape = ColliderShape.Sphere, Radius = 0.5f, Center = new Vector3(0, 0.5f, 0) });
            World.Add(ball, new RigidBody { Mass = 5, Restitution = 0.5f });
        }
        Log.Info($"[woods sample] {Pieces * Pieces} pieces of land made by code with {trunks} trees");
    }

    static int Fill(EntityId e, in WoodsPiece piece, PlantModel fir)
    {
        RuntimeMeshes.Set(Woods.GroundName(piece), Woods.Ground(piece));
        PlantPlace[] trees = Woods.Trees(piece);
        Plants.Place(e, fir, trees);
        return trees.Length;
    }
}
