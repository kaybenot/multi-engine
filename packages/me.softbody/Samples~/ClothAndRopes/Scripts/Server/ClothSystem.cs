using System;
using System.Numerics;
using MultiEngine;

namespace Samples.ClothAndRopes;

// Cloth and Ropes - a sample of package me.softbody.
//
// Press Play: a flag flies on its pole, a box is thrown through a curtain, a rope hangs between two posts, a lamp swings on
// another one, and jelly and a balloon lie about. A blast every few seconds pushes all of them. The flag, the curtain and the ropes
// are for looks: every client simulates its own. The jelly and the balloon are simulated by the server, so bodies rest on them.
public sealed class ClothSystem : ServerSystem
{
    public override void OnStart()
    {
        if (World.TryGetSingleton<ClothSample>(out _)) return;  // already set up (the world outlives a hot reload)

        Box(new Vector3(0, -1, 0), new Vector3(24, 1, 24), new Color32(90, 96, 110));

        // the wind blows along +X: a flag held at its left edge flies
        var wind = World.Create();
        World.Add(wind, new Transform { Rotation = Quaternion.CreateFromAxisAngle(Vector3.UnitY, -MathF.PI / 2) });
        World.Add(wind, new Wind { Speed = 7, Turbulence = 0.5f });
        Box(new Vector3(-6, 0, -3), new Vector3(0.08f, 5, 0.08f), new Color32(200, 200, 205));
        Soft(new Vector3(-4.95f, 4.3f, -3), new Color32(200, 45, 45), SoftBody.Cloth(2f, 1.2f, SoftBodyPins.Left) with { Mass = 0.25f });

        // a curtain in a gate, held at its top
        Box(new Vector3(-1.1f, 0, 2), new Vector3(0.2f, 2.6f, 0.2f), new Color32(120, 100, 80));
        Box(new Vector3(1.1f, 0, 2), new Vector3(0.2f, 2.6f, 0.2f), new Color32(120, 100, 80));
        Soft(new Vector3(0, 1.4f, 2), new Color32(70, 110, 180), SoftBody.Cloth(1.9f, 2.2f, SoftBodyPins.Top) with { Mass = 1.2f, AirDrag = 0.3f });
        var box = Box(new Vector3(0, 0.6f, 6), new Vector3(0.6f), new Color32(190, 150, 90), mass: 8);

        // a rope that hangs through between two posts
        var left = Box(new Vector3(3, 0, -3), new Vector3(0.15f, 2.5f, 0.15f), new Color32(120, 100, 80));
        var right = Box(new Vector3(7, 0, -3), new Vector3(0.15f, 2.5f, 0.15f), new Color32(120, 100, 80));
        Soft(World.Get<Transform>(left).Position + new Vector3(0, 2.4f, 0), new Color32(170, 140, 90),
            SoftBody.Rope(5f, attached: right, offset: new Vector3(0, 2.4f, 0)) with { Radius = 0.03f });

        // a lamp on a rope: a Joint carries it, the rope is what one sees
        var hook = new Vector3(5, 5, 2);
        var lamp = Box(new Vector3(6.2f, 3.2f, 2), new Vector3(0.35f), new Color32(250, 220, 140), mass: 3);
        World.Add(lamp, Joint.Distance(anchor: new Vector3(0, 0.35f, 0), connectedAnchor: hook));
        Soft(hook, new Color32(170, 170, 175), SoftBody.Rope(Vector3.Distance(hook, new Vector3(6.2f, 3.55f, 2)), attached: lamp, offset: new Vector3(0, 0.35f, 0)));

        // simulated by the server: they carry things, and their Transforms go where they go
        var jelly = Soft(new Vector3(-3, 1.5f, 6), new Color32(90, 200, 120), SoftBody.Jelly(mass: 12f), BuiltinAssets.Sphere);
        Box(new Vector3(-3, 4, 6), new Vector3(0.4f), new Color32(220, 120, 90), mass: 1);
        Soft(new Vector3(3, 2, 6), new Color32(230, 90, 160), SoftBody.Balloon(mass: 0.3f) with { GravityScale = 0.2f, AirDrag = 0 }, BuiltinAssets.Sphere);

        World.Add(World.Create(), new ClothSample { NextBlast = 5f, Box = box, Jelly = jelly });
        Log.Info("[cloth sample] a flag, a curtain, two ropes, jelly and a balloon");
    }

    // A project without a player character (a new one): its players watch from here. A client gets the entities near its
    // viewer entity, so without one it would see nothing. The game's own spawn (Net.SetViewer on a character) takes
    // over when it comes after this.
    public override void OnPlayerConnected(Player player)
    {
        if (Net.ViewerOf(player).IsValid) return;
        var eye = World.Create();
        World.Add(eye, new Transform());
        Net.SetViewer(player, eye);
    }

    EntityId Soft(Vector3 position, Color32 tint, SoftBody soft, AssetRef mesh = default)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = position });
        World.Add(e, new Model { Mesh = mesh, Tint = tint });  // a cloth or a rope brings its own mesh
        World.Add(e, soft);
        return e;
    }

    // A box standing on `position`; mass 0 = it does not move.
    EntityId Box(Vector3 position, Vector3 size, Color32 tint, float mass = 0)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = position, Scale = size });
        World.Add(e, new Model { Tint = tint });
        World.Add(e, new Collider());
        if (mass > 0) World.Add(e, new RigidBody { Mass = mass });
        return e;
    }

    public override void OnTick(float dt)
    {
        if (!World.TryGetSingleton<ClothSample>(out _)) return;
        ref var state = ref World.GetSingleton<ClothSample>();
        state.NextBlast -= dt;
        if (state.NextBlast > 0) return;
        state.NextBlast = 5f;

        // the box flies through the curtain once more
        World.Get<Transform>(state.Box).Position = new Vector3(0, 0.6f, 6);
        World.Get<RigidBody>(state.Box).Velocity = new Vector3(0, 2, -9);

        var center = new Vector3(0, 0.5f, 0);
        Net.Broadcast(new Blast(center));                          // cloth on every client
        SoftBodies.AddImpulse(state.Jelly, new Vector3(0, 40, 0));  // jelly on the server
        Log.Info("[cloth sample] blast");
    }
}
