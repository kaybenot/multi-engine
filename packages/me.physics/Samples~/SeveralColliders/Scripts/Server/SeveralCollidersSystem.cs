using System;
using System.Numerics;
using MultiEngine;

namespace Samples.SeveralColliders;

// Several Colliders - a sample of package me.physics.
//
// Press Play: a table made of a top and four legs stands on the floor with a box fixed to it, and a little later loses the leg
// under the box and tips over. A tank's turret turns on its hull; every second a ray looks for it and names the part it hit. Barrels
// (cylinders) roll over a plane. Every shape is a Collider on an entity of its own whose Body names the body it belongs to.
public sealed class SeveralCollidersSystem : ServerSystem
{
    public override void OnStart()
    {
        if (World.TryGetSingleton<SeveralCollidersSample>(out _)) return;  // already set up (the world outlives a hot reload)

        // The floor: a plane is solid below, so nothing falls through it.
        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -1, 0), Scale = new Vector3(30, 1, 30) });
        World.Add(floor, new Model { Tint = new Color32(90, 96, 110) });
        World.Add(floor, Collider.Plane(1f) with { Center = new Vector3(0, 1, 0) });  // the top of the placeholder cube

        // A table: the body has no Collider of its own, only parts.
        var table = Body(new Vector3(-4, 0, 0), mass: 20);
        Part(table, new Vector3(0, 1, 0), new Vector3(2, 0.1f, 1.2f), new Color32(170, 120, 80));
        EntityId leg = default;
        foreach (float x in (ReadOnlySpan<float>)[-0.9f, 0.9f])
            foreach (float z in (ReadOnlySpan<float>)[-0.5f, 0.5f])
                leg = Part(table, new Vector3(x, 0, z), new Vector3(0.1f, 1, 0.1f), new Color32(140, 95, 60));
        Part(table, new Vector3(0.7f, 1.1f, 0.3f), new Vector3(0.6f, 0.6f, 0.6f), new Color32(200, 170, 90));  // above the last leg

        // A tank: a hull, and a turret that carries a gun.
        var tank = Body(new Vector3(3, 0, 0), mass: 500);
        Part(tank, Vector3.Zero, new Vector3(2, 0.8f, 3), new Color32(90, 110, 80));
        var turret = Part(tank, new Vector3(0, 0.8f, 0), new Vector3(1.2f, 0.5f, 1.2f), new Color32(110, 130, 95));
        Part(turret, new Vector3(0, 0.15f, -1.3f), new Vector3(0.2f, 0.2f, 1.6f), new Color32(60, 70, 60));

        // Barrels lying on their side: a cylinder rolls where a box would slide.
        for (int i = 0; i < 4; i++)
        {
            var barrel = Body(new Vector3(-2 + i * 1.5f, 1, -6), mass: 30);
            World.Get<Transform>(barrel).Rotation = Quaternion.CreateFromAxisAngle(Vector3.UnitZ, MathF.PI / 2);
            World.Add(barrel, new Model { Mesh = BuiltinAssets.Cylinder, Tint = new Color32(180, 80, 60) });
            World.Add(barrel, Collider.Cylinder(0.5f, 1));
            World.Get<RigidBody>(barrel).Velocity = new Vector3(0, 0, 1 + i * 0.5f);
        }

        World.Add(World.Create(), new SeveralCollidersSample { NextShot = 1, Turret = turret, Tank = tank, Leg = leg });
        Log.Info("[colliders sample] a table, a tank and barrels");
    }

    // An entity that is a body; its shapes are added to it.
    EntityId Body(Vector3 position, float mass)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = position });
        World.Add(e, new RigidBody { Mass = mass });
        return e;
    }

    // A shape you can see: an entity attached to `parent` with the placeholder cube and a box of the same size. A shape without a
    // model needs no Transform and no Attachment: World.AddCollider(body, Collider.Box(...)).
    EntityId Part(EntityId parent, Vector3 position, Vector3 size, Color32 tint)
    {
        var e = World.Create();
        World.Add(e, new Transform { Scale = size });
        World.Add(e, new Attachment { Parent = parent, LocalPosition = position });
        World.Add(e, new Model { Tint = tint });
        World.Add(e, new Collider().OnBody(parent));  // a part of a part belongs to the same body
        return e;
    }

    public override void OnTick(float dt)
    {
        if (!World.TryGetSingleton<SeveralCollidersSample>(out _)) return;
        ref var state = ref World.GetSingleton<SeveralCollidersSample>();

        // the turret turns on the hull: only its place in the body changes
        World.Get<Attachment>(state.Turret).LocalRotation *= Quaternion.CreateFromAxisAngle(Vector3.UnitY, dt);

        state.NextShot -= dt;
        if (state.NextShot > 0) return;
        state.NextShot = 1;
        state.Shots++;

        // which part of the tank does a ray find?
        var tank = World.Get<Transform>(state.Tank).Position;
        if (Physics.Raycast(tank + new Vector3(0, 1, 8), -Vector3.UnitZ, 20f, out var hit) && hit.Entity == state.Tank)
            Log.Info($"[colliders sample] hit the tank: {(hit.Part == state.Turret ? "the turret" : "the gun or the hull")}, {hit.Distance:0.0} m away");

        // a leg breaks off: from now on it is a body of its own
        if (state.Shots == 5)
        {
            World.Remove<Attachment>(state.Leg);
            World.Get<Collider>(state.Leg).Body = default;
            World.Add(state.Leg, new RigidBody { Mass = 2, Velocity = new Vector3(2, 0, 2) });
            Log.Info("[colliders sample] the table lost a leg");
        }
    }
}
