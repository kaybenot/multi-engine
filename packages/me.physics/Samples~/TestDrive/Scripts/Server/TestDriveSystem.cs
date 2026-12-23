using System;
using System.Numerics;
using MultiEngine;

namespace Samples.TestDrive;

// Test Drive - a sample of package me.physics: the server.
//
// Press Play: walk to a car (WASD) and press E to get in, E again to get out. W / S is gas and brake (then reverse),
// A / D steers, Space is the hand brake. The car is Car.prefab: select it in the Project window and change the engine,
// gears and grip in the Inspector (Vehicle on the car, VehicleWheel on each wheel), then press Play again.
// The motorcycle leans into bends, the tank turns on the spot when you steer without gas.
// The blue patch is ice, the grey car drives itself. Try it with two clients and a simulated bad network
// (Play Settings): the own car reacts at once, and everyone sees the wheels of the others turn and steer.
public sealed class TestDriveSystem : ServerSystem
{
    static readonly AssetRef CarPrefab = new(0x1a7e5a0d00000020UL);  // Car.prefab (its .meta file)
    static readonly AssetRef MotorcyclePrefab = new(0x1a7e5a0d00000021UL);
    static readonly AssetRef TankPrefab = new(0x1a7e5a0d00000022UL);
    const float Reach = 4f;

    public override void OnStart()
    {
        if (World.TryGetSingleton<ComputerDriver>(out _)) return;  // already set up (hot reload)

        Block(new Vector3(0, -1, 0), new Vector3(300, 1, 300), new Color32(84, 92, 84));
        Block(new Vector3(0, -0.99f, -60), new Vector3(30, 1, 30), new Color32(150, 200, 235), friction: 0.03f);  // ice
        var ramp = Block(new Vector3(25, -0.45f, -10), new Vector3(5, 0.5f, 12), new Color32(190, 150, 90));
        World.Get<Transform>(ramp).Rotation = Transform.FromYawPitchRoll(0, 0.2f);
        for (int i = 0; i < 6; i++) Block(new Vector3(-25, -0.03f, -10 - i * 2.5f), new Vector3(6, 0.1f, 0.6f), new Color32(200, 190, 80));  // bumps

        for (int i = 0; i < 12; i++)
        {
            var crate = World.Create();
            World.Add(crate, new Transform { Position = new Vector3(-6 + i % 4 * 1.1f, i / 4 * 1.02f, -30) });
            World.Add(crate, new Model { Tint = new Color32(170, 120, 70) });
            World.Add(crate, new Collider());
            World.Add(crate, new RigidBody { Mass = 30f });
        }

        for (int i = 0; i < 3; i++) World.Instantiate(CarPrefab, new Vector3(-4 + i * 4, 0.05f, -8));
        World.Instantiate(MotorcyclePrefab, new Vector3(8, 0.05f, -8));
        World.Instantiate(TankPrefab, new Vector3(-10, 0.05f, -8));
        var driven = World.Instantiate(CarPrefab, new Vector3(45, 0.05f, 30));
        World.Add(driven, new ComputerDriver { Speed = 9f, Steer = -0.35f });
    }

    EntityId Block(Vector3 position, Vector3 size, Color32 color, float friction = 0.8f)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = position, Scale = size });
        World.Add(e, new Model { Tint = color });
        World.Add(e, new Collider());
        World.Add(e, new RigidBody { Motion = BodyMotion.Static, Friction = friction });
        return e;
    }

    public override void OnTick(float dt)
    {
        foreach (var car in World.Query<ComputerDriver>())
        {
            if (!World.Has<VehicleState>(car)) continue;
            var driver = World.Get<ComputerDriver>(car);
            float missing = driver.Speed - World.Get<VehicleState>(car).Speed;
            World.Get<Vehicle>(car).SetControls(throttle: Math.Clamp(missing * 0.3f, 0, 1), steer: driver.Steer);
        }
    }

    public override void OnPlayerConnected(Player player)
    {
        var hero = World.Create();
        World.Add(hero, new Transform { Position = new Vector3(player.Id % 4 * 1.5f, 0, 0), Scale = new Vector3(0.6f, 1.8f, 0.4f) });
        World.Add(hero, new Model { Tint = new Color32(230, 90, 70) });
        World.Add(hero, new CharacterController());
        World.SetOwner(hero, player);
        Net.SetViewer(player, hero);
    }

    public override void OnPlayerDisconnected(Player player)
    {
        var hero = Net.ViewerOf(player);
        if (!World.IsAlive(hero)) return;
        if (World.Has<InCar>(hero)) GetOut(hero);
        World.Destroy(hero);
    }

    [Handler]
    void OnUseCar(Player from, UseCar msg)
    {
        var hero = Net.ViewerOf(from);
        if (!World.IsAlive(hero)) return;
        if (msg.GetIn == World.Has<InCar>(hero)) return;  // (already so)
        if (msg.GetIn) GetIn(from, hero);
        else GetOut(hero);
    }

    void GetIn(Player player, EntityId hero)
    {
        var position = World.Get<Transform>(hero).Position;
        var nearest = EntityId.None;
        float distance = Reach;
        foreach (var car in World.Query<Vehicle>())
        {
            if (World.OwnerOf(car).IsValid || World.Has<ComputerDriver>(car)) continue;  // somebody drives it
            float d = Vector3.Distance(position, World.Get<Transform>(car).Position);
            if (d < distance) (nearest, distance) = (car, d);
        }
        if (!nearest.IsValid) return;

        World.Remove<CharacterController>(hero);          // it does not walk now
        World.Add(hero, new Attachment(nearest, SeatOf(nearest)));   // the car carries it
        World.Get<Transform>(hero).Scale = new Vector3(0.5f, 0.9f, 0.4f);
        World.Add(hero, new InCar { Car = nearest });
        World.SetOwner(nearest, player);                  // whoever owns a vehicle drives it
        World.Get<Vehicle>(nearest).Handbrake = 0;
    }

    // in the vehicle's space
    Vector3 SeatOf(EntityId vehicle) => World.Get<Vehicle>(vehicle).Type switch
    {
        VehicleType.Motorcycle => new Vector3(0, 0.85f, 0.2f),
        VehicleType.Tracked => new Vector3(0, 1.6f, 0.6f),  // the commander looks out of the turret
        _ => new Vector3(-0.35f, 0.35f, 0.2f),
    };

    void GetOut(EntityId hero)
    {
        var car = World.Get<InCar>(hero).Car;
        World.Remove<InCar>(hero);
        World.Remove<Attachment>(hero);
        ref var t = ref World.Get<Transform>(hero);
        t.Scale = new Vector3(0.6f, 1.8f, 0.4f);
        if (World.IsAlive(car))
        {
            World.SetOwner(car, Player.None);
            World.Get<Vehicle>(car).SetControls(0, 0, handbrake: 1);
            var at = World.Get<Transform>(car);
            t.Position = at.Position - Vector3.Transform(Vector3.UnitX, at.Rotation) * 2.2f + new Vector3(0, 0.3f, 0);  // next to its left door
            t.Rotation = Transform.FromYawPitchRoll(at.Yaw);
        }
        World.Add(hero, new CharacterController());
    }
}
