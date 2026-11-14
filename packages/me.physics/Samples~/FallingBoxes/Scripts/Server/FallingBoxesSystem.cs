using System.Numerics;
using MultiEngine;

namespace Samples.FallingBoxes;

// Falling Boxes - the sample of package me.physics.
//
// Press Play: a floor and a pile of boxes appear; the boxes fall, bounce and settle. Every two
// seconds one box is kicked up (Physics.AddImpulse) and a ray cast from above (Physics.Raycast)
// logs what it hits. Everything physical comes from components: Collider gives a shape,
// RigidBody makes it move; the engine writes the simulated positions back into Transform, which
// replicates to clients like any other component.
public sealed class FallingBoxesSystem : ServerSystem
{
    const int BoxCount = 12;

    public override void OnStart()
    {
        if (World.TryGetSingleton<BoxSpawner>(out _)) return;  // already set up (the world outlives a hot reload)
        World.Add(World.Create(), new BoxSpawner { NextKick = 2f });

        // The floor: a collider without a RigidBody is static. The placeholder cube (Model without a
        // mesh) and the default box collider are both 1 m, standing on y = 0, so one Scale sizes both.
        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -1, 0), Scale = new Vector3(16, 1, 16) });
        World.Add(floor, new Model { Tint = new Color32(90, 96, 110) });
        World.Add(floor, new Collider());

        // The boxes: a RigidBody makes them dynamic. Mass 1 kg, so an impulse of N kg·m/s gives N m/s.
        for (int i = 0; i < BoxCount; i++)
        {
            var box = World.Create();
            float x = (i % 3 - 1) * 1.1f, z = (i / 3 % 2 - 0.5f) * 1.1f;
            World.Add(box, new Transform { Position = new Vector3(x, 2 + i * 0.8f, z), Yaw = i * 0.4f });
            World.Add(box, new Model { Tint = new Color32((byte)(120 + i * 10), 140, (byte)(230 - i * 12)) });
            World.Add(box, Collider.Box(new Vector3(0.8f, 0.8f, 0.8f)));
            World.Add(box, new RigidBody { Mass = 1f, Restitution = 0.3f });
        }
        Log.Info($"[physics sample] {BoxCount} boxes on a floor");
    }

    public override void OnTick(float dt)
    {
        if (!World.TryGetSingleton<BoxSpawner>(out _)) return;
        ref var state = ref World.GetSingleton<BoxSpawner>();  // the sample's state lives in a component (systems keep none)
        state.NextKick -= dt;
        if (state.NextKick > 0) return;
        state.NextKick = 2f;

        var boxes = World.Query<RigidBody>().ToArray();  // an array to pick one by index
        if (boxes.Length == 0) return;
        var box = boxes[(int)(state.Kicks++ % (uint)boxes.Length)];
        Physics.AddImpulse(box, new Vector3(0, 6f, 0));  // straight up, 6 m/s

        // What is under the middle of the floor?
        if (Physics.Raycast(new Vector3(0, 20, 0), -Vector3.UnitY, 40f, out var hit))
            Log.Info($"[physics sample] kicked {box}; the ray from above hit {hit.Entity} {hit.Distance:0.0} m down, at y = {hit.Point.Y:0.00}");
    }
}
