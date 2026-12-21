using System;
using System.Numerics;
using MultiEngine;

namespace Samples.Joints;

// Joints - a sample of package me.physics.
//
// Press Play: a door swings open and shut on a hinge driven by a motor, a drawer slides out on a slider and
// stops at its limit, a chain of links hangs from a point in the air and swings, and a box welded to a post
// breaks off when a heavy ball lands on it (a JointBroken event). Every joint is a Joint component on the body it
// moves: the engine makes the constraint on the server and writes the results into Transform.
public sealed class JointsSystem : ServerSystem
{
    public override void OnStart()
    {
        if (World.TryGetSingleton<JointsSample>(out _)) return;  // already set up (the world outlives a hot reload)

        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -1, 0), Scale = new Vector3(20, 1, 20) });
        World.Add(floor, new Model { Tint = new Color32(90, 96, 110) });
        World.Add(floor, new Collider());

        // A door, 1 m wide and 2 m tall, hinged at its left edge to the world. Its start pose is angle 0; it may
        // open 100 degrees one way. The motor is not too strong, so a player can push against it.
        var door = Box(new Vector3(-4, 0.05f, 0), new Vector3(1, 2, 0.1f), new Color32(160, 110, 70), mass: 30);
        World.Add(door, Joint.Hinge(anchor: new Vector3(-0.5f, 1, 0), axis: Vector3.UnitY)
            .WithLimits(-100f * MathF.PI / 180f, 0f)
            .WithVelocityMotor(-1.5f, strength: 200f));

        // A drawer that slides out along +X by 0.8 m and stops there.
        var drawer = Box(new Vector3(0, 1, 0), new Vector3(0.6f, 0.25f, 0.5f), new Color32(200, 180, 120), mass: 5);
        World.Add(drawer, Joint.Slider(axis: Vector3.UnitX).WithLimits(0f, 0.8f).WithVelocityMotor(0.4f, strength: 50f));

        // A chain of five links hanging from a point 6 m up, each on a ball and socket at the top of its link;
        // the first is pushed sideways, so the chain swings.
        var previous = default(EntityId);
        for (int i = 0; i < 5; i++)
        {
            var link = Box(new Vector3(4, 5.4f - i * 0.6f, 0), new Vector3(0.15f, 0.6f, 0.15f), new Color32(170, 170, 180), mass: 1);
            World.Add(link, Joint.Point(anchor: new Vector3(0, 0.6f, 0), connected: previous));
            previous = link;
            if (i == 0) World.Get<RigidBody>(link).Velocity = new Vector3(0, 0, 3);
        }

        // A post with a box welded to its side; the weld holds the box's weight, but not a 50 kg ball landing on it.
        var post = Box(new Vector3(0, 0, -4), new Vector3(0.3f, 2, 0.3f), new Color32(120, 120, 130), mass: 0);
        var shelf = Box(new Vector3(0.55f, 1.5f, -4), new Vector3(0.8f, 0.2f, 0.6f), new Color32(220, 120, 90), mass: 4);
        World.Add(shelf, Joint.Fixed(connected: post, breakForce: 400f));
        var ball = World.Create();
        World.Add(ball, new Transform { Position = new Vector3(0.7f, 8, -4) });
        World.Add(ball, new Model { Tint = new Color32(60, 60, 70) });
        World.Add(ball, Collider.Sphere(0.3f));
        World.Add(ball, new RigidBody { Mass = 50, GravityScale = 0 });  // waits in the air until dropped

        World.Add(World.Create(), new JointsSample { NextSwing = 3f, Door = door, Ball = ball });
        Log.Info("[joints sample] a door, a drawer, a chain and a weld");
    }

    // A box standing on `position`; mass 0 = a static post (no RigidBody).
    EntityId Box(Vector3 position, Vector3 size, Color32 tint, float mass)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = position, Scale = size });  // the placeholder cube and the collider are 1 m
        World.Add(e, new Model { Tint = tint });
        World.Add(e, new Collider());
        if (mass > 0) World.Add(e, new RigidBody { Mass = mass });
        return e;
    }

    public override void OnTick(float dt)
    {
        if (!World.TryGetSingleton<JointsSample>(out _)) return;
        ref var state = ref World.GetSingleton<JointsSample>();
        state.NextSwing -= dt;
        if (state.NextSwing > 0) return;
        state.NextSwing = 3f;

        // the door's motor turns the other way: changing the component is all it takes
        ref var hinge = ref World.Get<Joint>(state.Door);
        hinge.MotorTarget = -hinge.MotorTarget;
        Log.Info($"[joints sample] the door is at {hinge.Position * 180f / MathF.PI:0} degrees, now turning {(hinge.MotorTarget < 0 ? "open" : "shut")}");

        // the first swing drops the ball on the shelf
        if (World.IsAlive(state.Ball) && World.Get<RigidBody>(state.Ball).GravityScale == 0)
            World.Get<RigidBody>(state.Ball).GravityScale = 1;
    }

    [Handler]
    void OnJointBroken(in JointBroken e)
    {
        Log.Info($"[joints sample] the weld of {e.Entity} to {e.Connected} broke");
    }
}
