using System;
using System.Numerics;
using MultiEngine;

namespace Samples.GroundFromCode;

// Ground from Code - a sample of package me.physics.
//
// Press Play: hills appear that no file holds, and balls roll down them. The server makes the meshes (RuntimeMeshes.Set) to
// collide with; every client makes the same ones to draw (GroundFromCodeClient). Only the seed and the places of the
// pieces go over the network. Every twelve seconds there is another landscape: new meshes, and the old ones are removed.
public sealed class GroundFromCodeSystem : ServerSystem
{
    const int Pieces = 3;   // along each side
    const int Balls = 30;
    const float Every = 12;

    public override void OnStart()
    {
        if (World.TryGetSingleton<GroundClock>(out _)) return;  // already set up (hot reload)
        World.Add(World.Create(), new GroundClock { Next = Every });

        for (int x = 0; x < Pieces; x++)
            for (int z = 0; z < Pieces; z++)
            {
                var piece = new GroundPiece { Seed = 1, X = x - 1, Z = z - 1 };
                AssetRef mesh = Ground.Make(piece);
                var e = World.Create();
                World.Add(e, new Transform { Position = new Vector3(piece.X * Ground.Size, 0, piece.Z * Ground.Size) });
                World.Add(e, piece);
                World.Add(e, new Model { Mesh = mesh });
                World.Add(e, Collider.FromMesh(mesh));
                World.Add(e, new AlwaysRelevant());
            }

        for (int i = 0; i < Balls; i++)
        {
            var ball = World.Create();
            World.Add(ball, new Transform { Position = Above(1, i), Scale = new Vector3(0.6f) });
            World.Add(ball, new Model { Mesh = BuiltinAssets.Sphere, Tint = new Color32(230, (byte)(80 + i * 5), 60) });
            World.Add(ball, new Collider { Shape = ColliderShape.Sphere, Radius = 0.5f, Center = new Vector3(0, 0.5f, 0) });
            World.Add(ball, new RigidBody { Mass = 1, Restitution = 0.3f });
            World.Add(ball, new AlwaysRelevant());  // also for a client without a character
        }
        Log.Info($"[ground sample] {Pieces * Pieces} pieces of ground made by code, {Balls} balls");
    }

    public override void OnTick(float dt)
    {
        if (!World.TryGetSingleton<GroundClock>(out _)) return;
        ref var clock = ref World.GetSingleton<GroundClock>();
        clock.Next -= dt;
        if (clock.Next > 0) return;
        clock.Next = Every;

        int seed = 1;
        foreach (var e in World.Query<GroundPiece>())
        {
            ref var piece = ref World.Get<GroundPiece>(e);
            RuntimeMeshes.Remove(Ground.Name(piece));  // the old mesh and its collision shape
            seed = ++piece.Seed;
            AssetRef mesh = Ground.Make(piece);
            World.Get<Model>(e).Mesh = mesh;
            World.Get<Collider>(e).Mesh = mesh;
        }
        int i = 0;
        foreach (var ball in World.Query<RigidBody>())  // the new hills may be above them: drop them again
        {
            World.Get<Transform>(ball).Position = Above(seed, i++);
            World.Get<RigidBody>(ball).Velocity = Vector3.Zero;
        }
        Log.Info($"[ground sample] landscape {seed}");
    }

    static Vector3 Above(int seed, int ball)
    {
        float x = (ball % 6 - 2) * 3f, z = (ball / 6 - 1) * 3f;
        return new Vector3(x, Ground.Height(seed, x, z) + 3 + ball * 0.1f, z);
    }
}
