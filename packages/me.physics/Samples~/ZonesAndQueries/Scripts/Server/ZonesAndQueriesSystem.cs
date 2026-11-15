using System;
using System.Numerics;
using MultiEngine;

namespace Samples.ZonesAndQueries;

// Zones and Queries - a sample of package me.physics.
//
// Press Play: crates fall onto a floor with a launch pad (a zone: Collider.TriggerBox). Whatever
// enters the pad is thrown up (TriggerEntered); leaving it is logged (TriggerExited). Every three
// seconds a blast in the middle pushes every crate within 4 m away (Physics.OverlapSphere +
// AddImpulse), and a sphere cast from above finds the first crate under it (Physics.SphereCast).
// The crates are on the "Item" layer of the project template (PhysicsLayers.Item); the queries
// only look at that layer, so the floor is never pushed or hit.
public sealed class ZonesAndQueriesSystem : ServerSystem
{
    const int CrateCount = 10;

    public override void OnStart()
    {
        if (World.TryGetSingleton<BlastClock>(out _)) return;  // already set up (hot reload)
        World.Add(World.Create(), new BlastClock { Next = 3f });

        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -1, 0), Scale = new Vector3(20, 1, 20) });
        World.Add(floor, new Model { Tint = new Color32(90, 96, 110) });
        World.Add(floor, new Collider());

        // the launch pad: a flat zone; nothing collides with it, the crates fall through onto the floor
        var pad = World.Create();
        World.Add(pad, new Transform { Position = new Vector3(5, 0, 0) });
        World.Add(pad, Collider.TriggerBox(new Vector3(3, 1, 3)));
        World.Add(pad, new LaunchPad { Speed = 9f });

        for (int i = 0; i < CrateCount; i++)
        {
            var crate = World.Create();
            World.Add(crate, new Transform { Position = new Vector3(-3 + i % 5 * 1.5f, 2 + i / 5 * 1.5f, i % 2) });
            World.Add(crate, new Model { Tint = new Color32((byte)(140 + i * 10), 120, 90) });
            World.Add(crate, Collider.Box(new Vector3(0.8f, 0.8f, 0.8f)) with { Layer = PhysicsLayers.Item });
            World.Add(crate, new RigidBody { Mass = 1f, Restitution = 0.2f });
        }
    }

    [Handler]
    void OnEntered(in TriggerEntered e)
    {
        if (!World.Has<LaunchPad>(e.Trigger) || !World.Has<RigidBody>(e.Entity)) return;
        World.Get<RigidBody>(e.Entity).Velocity += new Vector3(0, World.Get<LaunchPad>(e.Trigger).Speed, 0);
    }

    [Handler]
    void OnExited(in TriggerExited e)
    {
        if (World.Has<LaunchPad>(e.Trigger)) Log.Info($"[zones sample] {e.Entity} left the pad{(e.Gone ? " (gone)" : "")}");
    }

    public override void OnTick(float dt)
    {
        ref var clock = ref World.GetSingleton<BlastClock>();
        clock.Next -= dt;
        if (clock.Next > 0) return;
        clock.Next = 3f;

        var items = LayerMask.Of(PhysicsLayers.Item);
        Span<EntityId> near = stackalloc EntityId[32];
        int n = Physics.OverlapSphere(Vector3.Zero, 4f, near, layers: items);
        foreach (var crate in near[..n])
        {
            var away = World.Get<Transform>(crate).Position;
            away.Y = 0;
            Physics.AddImpulse(crate, (away.LengthSquared() > 1e-4f ? Vector3.Normalize(away) : Vector3.UnitX) * 4f + new Vector3(0, 3, 0));
        }
        if (Physics.SphereCast(new Vector3(0, 10, 0), 0.5f, -Vector3.UnitY, 20f, out var hit, layers: items))
            Log.Info($"[zones sample] blast: {n} crate(s) pushed, {hit.Entity} under the drop point at {hit.Distance:0.0} m");
    }
}
