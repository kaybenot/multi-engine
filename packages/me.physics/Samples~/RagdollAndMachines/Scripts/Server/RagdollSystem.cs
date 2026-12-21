using System;
using System.Numerics;
using MultiEngine;

namespace Samples.RagdollAndMachines;

// Ragdoll and Machines - a sample of package me.physics.
//
// Press Play: a ragdoll of ten boxes (cone joints at the neck, shoulders, hips and waist, hinges at the elbows and
// knees) falls over and is pushed around every few seconds; a motor turns a big gear wheel that drives a small one
// twice as fast the other way (a Gear joint on an entity of its own: a second joint on the big wheel); a heavy
// counterweight on a rope over two pulleys lifts a cabin (a Pulley joint).
public sealed class RagdollSystem : ServerSystem
{
    public override void OnStart()
    {
        if (World.TryGetSingleton<RagdollSample>(out _)) return;  // already set up (the world outlives a hot reload)

        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -1, 0), Scale = new Vector3(24, 1, 24) });
        World.Add(floor, new Model { Tint = new Color32(90, 96, 110) });
        World.Add(floor, new Collider());

        var chest = Ragdoll(new Vector3(-4, 2.2f, 0));
        Gears(new Vector3(2, 0, 0));
        Lift(new Vector3(6, 0, 0));

        World.Add(World.Create(), new RagdollSample { NextPush = 3f, Chest = chest });
        Log.Info("[ragdoll sample] a ragdoll, two gears and a lift on a pulley");
    }

    // A ragdoll standing with its feet at `feet`; returns its chest. Every limb is a box on a joint to its parent:
    // `Axis` points along the bone, away from the joint, and the cone's angles say how far it swings towards
    // `Normal` (forward, +Z) and sideways.
    EntityId Ragdoll(Vector3 feet)
    {
        const float deg = MathF.PI / 180f;
        var skin = new Color32(220, 180, 150);
        var cloth = new Color32(70, 110, 170);
        var pelvis = Box(feet + new Vector3(0, 0.9f, 0), new Vector3(0.34f, 0.2f, 0.2f), cloth, mass: 10);

        var chest = Box(feet + new Vector3(0, 1.1f, 0), new Vector3(0.4f, 0.45f, 0.22f), cloth, mass: 15);
        World.Add(chest, Joint.Cone(anchor: Vector3.Zero, axis: Vector3.UnitY, normal: Vector3.UnitZ, swing: 30 * deg, swing2: 20 * deg,
            connected: pelvis).WithLimits(-25 * deg, 25 * deg));

        var head = Box(feet + new Vector3(0, 1.55f, 0), new Vector3(0.22f, 0.24f, 0.22f), skin, mass: 4);
        World.Add(head, Joint.Cone(anchor: Vector3.Zero, axis: Vector3.UnitY, normal: Vector3.UnitZ, swing: 40 * deg, swing2: 30 * deg,
            connected: chest).WithLimits(-60 * deg, 60 * deg));

        foreach (float side in new[] { -1f, 1f })
        {
            // arms hang from the shoulders: the bone points down; they swing far forward and back, less sideways
            var upperArm = Box(feet + new Vector3(side * 0.3f, 1.22f, 0), new Vector3(0.12f, 0.32f, 0.12f), cloth, mass: 2);
            World.Add(upperArm, Joint.Cone(anchor: new Vector3(0, 1, 0), axis: -Vector3.UnitY, normal: Vector3.UnitZ, swing: 80 * deg,
                swing2: 45 * deg, connected: chest).WithLimits(-45 * deg, 45 * deg));
            var forearm = Box(feet + new Vector3(side * 0.3f, 0.92f, 0), new Vector3(0.1f, 0.3f, 0.1f), skin, mass: 1.5f);
            World.Add(forearm, Joint.Hinge(anchor: new Vector3(0, 1, 0), axis: Vector3.UnitX, connected: upperArm).WithLimits(-140 * deg, 0f));

            var thigh = Box(feet + new Vector3(side * 0.1f, 0.45f, 0), new Vector3(0.15f, 0.45f, 0.15f), cloth, mass: 7);
            World.Add(thigh, Joint.Cone(anchor: new Vector3(0, 1, 0), axis: -Vector3.UnitY, normal: Vector3.UnitZ, swing: 70 * deg,
                swing2: 30 * deg, connected: pelvis).WithLimits(-30 * deg, 30 * deg));
            var shin = Box(feet + new Vector3(side * 0.1f, 0, 0), new Vector3(0.12f, 0.45f, 0.12f), skin, mass: 4);
            World.Add(shin, Joint.Hinge(anchor: new Vector3(0, 1, 0), axis: Vector3.UnitX, connected: thigh).WithLimits(0f, 140 * deg));
        }
        return chest;
    }

    // Two gear wheels on axles (hinges to the world); a motor drives the big one, the gear drives the small one.
    void Gears(Vector3 at)
    {
        var big = Box(at + new Vector3(0, 1, 0), new Vector3(1.2f, 1.2f, 0.1f), new Color32(200, 160, 60), mass: 5);
        var small = Box(at + new Vector3(1, 1.3f, 0), new Vector3(0.6f, 0.6f, 0.1f), new Color32(220, 200, 120), mass: 2);
        // axles through the middle of each wheel (anchors are in the unscaled box: 0.5 = halfway up)
        World.Add(big, Joint.Hinge(anchor: new Vector3(0, 0.5f, 0), axis: Vector3.UnitZ).WithVelocityMotor(1f, strength: 200f));
        World.Add(small, Joint.Hinge(anchor: new Vector3(0, 0.5f, 0), axis: Vector3.UnitZ));
        // the gear is a second joint on the big wheel, so it gets an entity of its own
        World.Add(World.Create(), Joint.Gear(body: big, connected: small, ratio: 2f));
    }

    // A cabin and a heavier counterweight on one rope over two pulleys 6 m up: the counterweight sinks, the cabin rises.
    void Lift(Vector3 at)
    {
        var cabin = Box(at, new Vector3(1, 0.3f, 1), new Color32(150, 150, 160), mass: 20);
        var counterweight = Box(at + new Vector3(2, 2.5f, 0), new Vector3(0.4f, 0.6f, 0.4f), new Color32(60, 60, 70), mass: 30);
        World.Add(cabin, Joint.Pulley(anchor: new Vector3(0, 1, 0), pulley: at + new Vector3(0, 6, 0), connectedAnchor: new Vector3(0, 1, 0),
            connectedPulley: at + new Vector3(2, 6, 0), connected: counterweight));
    }

    // A box standing on `position` (the placeholder cube and the collider are 1 m, scaled to `size`).
    EntityId Box(Vector3 position, Vector3 size, Color32 tint, float mass)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = position, Scale = size });
        World.Add(e, new Model { Tint = tint });
        World.Add(e, new Collider());
        World.Add(e, new RigidBody { Mass = mass });
        return e;
    }

    public override void OnTick(float dt)
    {
        if (!World.TryGetSingleton<RagdollSample>(out _)) return;
        ref var state = ref World.GetSingleton<RagdollSample>();
        state.NextPush -= dt;
        if (state.NextPush > 0) return;
        state.NextPush = 4f;
        // a shove from a random side, a little upwards: the limbs flail within their limits
        float angle = Random.Shared.NextSingle() * MathF.Tau;
        Physics.AddImpulse(state.Chest, new Vector3(MathF.Cos(angle) * 120f, 150f, MathF.Sin(angle) * 120f));
    }
}
