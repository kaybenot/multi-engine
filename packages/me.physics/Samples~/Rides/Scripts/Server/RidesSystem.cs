using System;
using System.Numerics;
using MultiEngine;

namespace Samples.Rides;

// Rides - a sample of package me.physics.
//
// Press Play: a mine cart goes round a hilly closed track, a lift visits its floors with a crate on it, and a cable
// car goes there and back, its cabin swinging under the cable. Each is an ordinary dynamic body with a Path joint
// that keeps one of its points on the curve of a Spline; the motors are part of the joints.
public sealed class RidesSystem : ServerSystem
{
    const float LiftFloor = 4f;  // meters between the lift's floors
    const float CableSpeed = 3f;

    public override void OnStart()
    {
        if (World.TryGetSingleton<RidesSample>(out _)) return;  // already set up (the world outlives a hot reload)

        var ground = World.Create();
        World.Add(ground, new Transform { Position = new Vector3(0, -1, 0), Scale = new Vector3(60, 1, 60) });
        World.Add(ground, new Model { Tint = new Color32(90, 96, 110) });
        World.Add(ground, new Collider());

        // A closed track over two hills. Points bank it in the bends: 0.3 rad to the inside (it turns left, so the roll is negative).
        const float Bank = -0.3f;
        var track = Splines.Create(new SplinePoint[]
        {
            new(new Vector3(12, 0.5f, 6), Bank), new(new Vector3(12, 2.5f, -6), Bank), new(new Vector3(4, 4, -12), Bank),
            new(new Vector3(-6, 1, -12), Bank), new(new Vector3(-12, 0.5f, -4), Bank), new(new Vector3(-12, 3, 6), Bank),
            new(new Vector3(-4, 1.5f, 12), Bank), new(new Vector3(6, 0.5f, 12), Bank),
        }, closed: true);
        // sleepers: Splines.Place gives the position and the rotation some meters along
        for (float at = 0; at < Splines.Length(track); at += 1.2f)
        {
            var place = Splines.Place(track, at);
            var sleeper = World.Create();
            World.Add(sleeper, new Transform { Position = place.Position, Rotation = place.Rotation, Scale = new Vector3(1.4f, 0.08f, 0.25f) });
            World.Add(sleeper, new Model { Tint = new Color32(110, 80, 55) });
        }
        // The cart's wheels (a point just under its floor) stay on the curve; WithFrame turns it to look along the track.
        var cart = Box(Splines.Place(track, 0).Position, new Vector3(1, 0.8f, 1.6f), new Color32(200, 140, 60), mass: 200);
        World.Add(cart, Joint.Path(track, anchor: new Vector3(0, -0.2f, 0))
            .WithFrame(axis: -Vector3.UnitZ, normal: Vector3.UnitY)
            .WithVelocityMotor(7f, strength: 4000f));

        // A lift: straight up, never turning, at a steady 2 m/s. The crate just stands on it.
        var shaft = Splines.Create([new(0, 0.2f, 0), new(0, 0.2f + 3 * LiftFloor, 0)]);
        var lift = Box(new Vector3(0, 0.2f, 0), new Vector3(2.5f, 0.2f, 2.5f), new Color32(120, 160, 200), mass: 300);
        World.Add(lift, Joint.Path(shaft, turn: PathTurn.Keep).WithPositionMotor(0f, strength: 20000f).WithMotorSpeed(2f) with { MotorFrequency = 5f });
        Box(new Vector3(0, 0.45f, 0), new Vector3(0.8f, 0.8f, 0.8f), new Color32(180, 180, 90), mass: 40);

        // A cable car: the cabin's floor hangs 2.4 m below the cable; it goes where the cable goes and swings forward and back.
        var cable = Splines.Create([new(-20, 6, 20), new(0, 8, 21), new(20, 14, 20)]);
        var cabin = Box(new Vector3(-20, 3.6f, 20), new Vector3(1.5f, 1.5f, 2f), new Color32(200, 70, 70), mass: 250);
        World.Add(cabin, Joint.Path(cable, anchor: new Vector3(0, 1.6f, 0), turn: PathTurn.Pitch)
            .WithFrame(axis: -Vector3.UnitZ, normal: Vector3.UnitY)
            .WithVelocityMotor(CableSpeed, strength: 1500f));

        World.Add(World.Create(), new RidesSample { Lift = lift, Cart = cart, Cabin = cabin, Cable = cable, Wait = 2f });
        Log.Info($"[rides sample] a {Splines.Length(track):0} m track, a lift with 4 floors and a cable car");
    }

    // A box standing on `position`. (Joint anchors are in its space, so they are scaled with it.)
    EntityId Box(Vector3 position, Vector3 size, Color32 tint, float mass)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = position, Scale = size });  // the placeholder cube and the collider are 1 m
        World.Add(e, new Model { Tint = tint });
        World.Add(e, new Collider());
        World.Add(e, new RigidBody { Mass = mass });
        return e;
    }

    public override void OnTick(float dt)
    {
        if (!World.TryGetSingleton<RidesSample>(out _)) return;
        ref var state = ref World.GetSingleton<RidesSample>();

        // the lift: at its floor for 2 seconds, then to the next one, and from the top back down
        ref var lift = ref World.Get<Joint>(state.Lift);
        if (MathF.Abs(lift.Position - lift.MotorTarget) < 0.05f) state.Wait -= dt;
        if (state.Wait <= 0)
        {
            state.Wait = 2f;
            lift.MotorTarget = lift.MotorTarget > 2.5f * LiftFloor ? 0 : lift.MotorTarget + LiftFloor;
            Log.Info($"[rides sample] the lift goes to {lift.MotorTarget:0} m; the cart is at {World.Get<Joint>(state.Cart).Position:0} m of its track");
        }

        // the cable car turns back at the ends of its cable
        ref var cabin = ref World.Get<Joint>(state.Cabin);
        if (cabin.Position > Splines.Length(state.Cable) - 0.5f) cabin.MotorTarget = -CableSpeed;
        else if (cabin.Position < 0.5f) cabin.MotorTarget = CableSpeed;
    }
}
