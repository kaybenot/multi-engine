using System;
using System.Numerics;
using MultiEngine;

namespace Samples.FastBodiesAndSurfaces;

// Fast Bodies and Surfaces - a sample of package me.physics.
//
// Press Play. Left: a conveyor belt (PhysicsSurface.Velocity) carries crates to its end; one that falls off starts again.
// Middle: a crate is thrown up through a one-way ledge (PhysicsSurface.OneWay) and lands on it. Right: a gun
// shoots a small ball at 200 m/s, over 3 m in one step, at a wall 10 cm thick. RigidBody.Continuous stops it there, and
// CollisionStarted says where and how hard it hit. Every fourth shot goes off (Physics.Explode).
public sealed class FastBodiesAndSurfacesSystem : ServerSystem
{
    static readonly Vector3 BeltStart = new(-6, 1.2f, -4);
    static readonly Vector3 LedgePlace = new(0, 0, 0);
    static readonly Vector3 Muzzle = new(5, 1, 6);

    public override void OnStart()
    {
        if (World.TryGetSingleton<FactoryState>(out _)) return;  // already set up (hot reload)

        Solid(new Vector3(0, -0.5f, 0), new Vector3(24, 1, 24), new Color32(90, 96, 110));

        // the belt: it stands still, its surface moves along its own Z
        var belt = Solid(new Vector3(-6, 0.5f, 0), new Vector3(1.4f, 0.4f, 9), new Color32(50, 50, 56));
        World.Add(belt, new PhysicsSurface { Velocity = new Vector3(0, 0, 1.5f), Friction = 0.8f });
        for (int i = 0; i < 4; i++)
            Crate(BeltStart + new Vector3(0, 0, i * 2f), new Color32(200, 150, 90));

        // the ledge: open from below
        var ledge = Solid(LedgePlace + new Vector3(0, 2.5f, 0), new Vector3(3, 0.2f, 3), new Color32(90, 150, 190));
        World.Add(ledge, new PhysicsSurface { OneWay = Vector3.UnitY });
        var jumper = Crate(LedgePlace + new Vector3(0, 0.5f, 0), new Color32(120, 200, 230));

        // the wall the gun shoots at, and a stack behind it that only the explosions move
        Solid(new Vector3(5, 1, -2), new Vector3(3, 2, 0.1f), new Color32(170, 170, 175));
        for (int i = 0; i < 3; i++)
            Crate(new Vector3(5, 0.4f + i * 0.8f, -4), new Color32(210, 120, 110));

        World.Add(World.Create(), new FactoryState { NextShot = 2f, Jumper = jumper });
    }

    public override void OnTick(float dt)
    {
        if (!World.TryGetSingleton<FactoryState>(out _)) return;

        // crates that fell off the belt's end go back to its start
        foreach (var crate in World.Query<RigidBody>())
        {
            ref var t = ref World.Get<Transform>(crate);
            if (t.Position.X > -4.5f || t.Position.Z < 4.6f || t.Position.Y > 0.6f) continue;
            t.Position = BeltStart;
            World.Get<RigidBody>(crate).Velocity = default;
        }

        ref var state = ref World.GetSingleton<FactoryState>();
        state.NextShot -= dt;
        if (state.NextShot > 0) return;
        state.NextShot = 2f;
        uint shot = ++state.Shots;
        var jumper = state.Jumper;
        if (World.IsAlive(state.Ball)) World.Destroy(state.Ball);   // the last shot's
        var ball = World.Create();
        state.Ball = ball;

        // up through the ledge; from on top of it, back down to the floor first
        if (World.Get<Transform>(jumper).Position.Y > 2f) World.Get<Transform>(jumper).Position = LedgePlace + new Vector3(0, 0.5f, 0);
        else Physics.AddImpulse(jumper, new Vector3(0, 9f * Physics.GetMass(jumper), 0));   // 9 m/s up

        World.Add(ball, new Transform { Position = Muzzle, Scale = new Vector3(0.12f) });
        World.Add(ball, new Model { Tint = new Color32(250, 220, 80) });
        World.Add(ball, Collider.Sphere(0.5f));
        World.Add(ball, new RigidBody
        {
            Mass = 0.05f,
            Velocity = new Vector3(0, 0, -200f),
            Continuous = 1,       // without it the ball would fly through the wall
            ReportContacts = 1,   // CollisionStarted below
        });

        if (shot % 4 == 0) Physics.Explode(new Vector3(5, 0, -5), radius: 4f, impulse: 60f, lift: 0.4f);
    }

    [Handler]
    void OnCollision(in CollisionStarted e)
    {
        if (e.Speed > 20f)
            Log.Info($"[physics sample] a ball hit {e.Other} at {e.Point.X:0.0}, {e.Point.Y:0.0}, {e.Point.Z:0.0} with {e.Speed:0} m/s ({e.Impulse:0.0} N·s)");
    }

    EntityId Solid(Vector3 center, Vector3 size, Color32 color)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = center - new Vector3(0, size.Y / 2, 0), Scale = size });   // the 1 m cube stands on its origin
        World.Add(e, new Model { Tint = color });
        World.Add(e, new Collider());
        return e;
    }

    EntityId Crate(Vector3 position, Color32 color)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = position, Scale = new Vector3(0.8f) });
        World.Add(e, new Model { Tint = color });
        World.Add(e, new Collider());
        World.Add(e, new RigidBody { Mass = 10f });
        return e;
    }
}
