using System;
using System.Numerics;

namespace MultiEngine;

// Vehicles of package me.physics (C++: core/include/me/physics/VehicleComponents.h, same names and memory layout),
// simulated by Jolt Physics. docs/design/vehicles.md

/// <summary>What a <see cref="Vehicle"/> runs on.</summary>
public enum VehicleType : uint
{
    /// <summary>Wheels on springs, steered by turning them: cars, trucks, carts. Any number of wheels.</summary>
    Wheeled = 0,
    /// <summary>Two (or three) wheels in line: leans into bends, and is held upright while its wheels are on the ground.</summary>
    Motorcycle = 1,
    /// <summary>Tanks, excavators: the wheels on each side turn together, and it steers by running them at different speeds, on the spot too.</summary>
    Tracked = 2,
}

/// <summary>
/// Makes a dynamic body (<see cref="Collider"/> + <see cref="RigidBody"/>) a vehicle that is driven: engine, gears,
/// brakes and steering. Its wheels are entities with a <see cref="VehicleWheel"/>.
/// <para>
/// The player who owns the vehicle (<c>World.SetOwner(car, player)</c>) drives it: that player's client calls
/// <see cref="SetControls"/> every tick, sees the car react at once, and the engine sends the controls to the server,
/// which simulates the same and corrects the client if needed. A vehicle without an owner is driven by server code that calls
/// <see cref="SetControls"/> (computer drivers). Everyone else sees the body move, and its wheels turn, steer and
/// spring.
/// </para>
/// </summary>
/// <example>
/// <code>
/// // the driver's client
/// var move = Input.Action("Player/Move").Vector;
/// foreach (var car in World.Query&lt;Vehicle&gt;())
///     if (Net.IsMine(car))
///         World.Get&lt;Vehicle&gt;(car).SetControls(throttle: move.Y, steer: move.X, handbrake: Input.IsDown(Key.Space) ? 1 : 0);
/// </code>
/// </example>
[Component("MultiEngine.Vehicle")]
public partial struct Vehicle : IComponent
{
    /// <summary>What it runs on.</summary>
    [Sync(SyncMode.Reliable)] public VehicleType Type;

    /// <summary>Gas, -1 to 1. Below 0 it brakes and then drives backwards (<see cref="AutoReverse"/>). The driver's client or, without an owner, the server sets it.</summary>
    public float Throttle;
    /// <summary>-1 (left) to 1 (right). The driver's client or, without an owner, the server sets it.</summary>
    public float Steer;
    /// <summary>Foot brake, 0 to 1.</summary>
    public float Brake;
    /// <summary>Hand brake, 0 to 1: works on the wheels with a <see cref="VehicleWheel.HandbrakeTorque"/>.</summary>
    public float Handbrake;
    /// <summary>With <see cref="ManualGears"/>: how far the clutch pedal is down, 0 to 1.</summary>
    public float Clutch;
    /// <summary>With <see cref="ManualGears"/>: the gear to be in, -1 reverse, 0 neutral, 1 and up forward.</summary>
    public int Gear;

    /// <summary>0 = the engine gives no torque (no fuel, broken, nobody has the key).</summary>
    [Sync(SyncMode.Reliable)] public uint EngineOn;
    /// <summary>The engine's torque at <see cref="PeakRpm"/>, in N·m.</summary>
    [Sync(SyncMode.Reliable)] public float MaxTorque;
    /// <summary>Turns per minute it idles at.</summary>
    [Sync(SyncMode.Reliable)] public float MinRpm;
    /// <summary>Turns per minute it cannot go beyond.</summary>
    [Sync(SyncMode.Reliable)] public float MaxRpm;
    /// <summary>Turns per minute at which it gives <see cref="MaxTorque"/>.</summary>
    [Sync(SyncMode.Reliable)] public float PeakRpm;
    /// <summary>Share of <see cref="MaxTorque"/> it gives at 0 turns per minute.</summary>
    [Sync(SyncMode.Reliable)] public float TorqueAtMin;
    /// <summary>Share of <see cref="MaxTorque"/> it gives at <see cref="MaxRpm"/>.</summary>
    [Sync(SyncMode.Reliable)] public float TorqueAtMax;
    /// <summary>kg·m²: how slowly it revs up and down.</summary>
    [Sync(SyncMode.Reliable)] public float EngineInertia;
    /// <summary>How much it slows down without gas.</summary>
    [Sync(SyncMode.Reliable)] public float EngineDamping;

    /// <summary>0 = shifts by itself. 1 = the driver shifts with <see cref="Gear"/> and <see cref="Clutch"/>.</summary>
    [Sync(SyncMode.Reliable)] public uint ManualGears;
    /// <summary>1 = with automatic gears, <see cref="Throttle"/> against the direction of travel brakes first and then drives the other way.</summary>
    [Sync(SyncMode.Reliable)] public uint AutoReverse;
    /// <summary>How many forward gears, spaced evenly from <see cref="FirstGear"/> to <see cref="TopGear"/>.</summary>
    [Sync(SyncMode.Reliable)] public uint Gears;
    /// <summary>Turns of the engine for one turn of the gear box's output in the first gear.</summary>
    [Sync(SyncMode.Reliable)] public float FirstGear;
    /// <summary>The same in the highest gear.</summary>
    [Sync(SyncMode.Reliable)] public float TopGear;
    /// <summary>The same in reverse (above 0).</summary>
    [Sync(SyncMode.Reliable)] public float ReverseGear;
    /// <summary>Every forward gear by itself instead, e.g. "2.66 1.78 1.3 1 0.74"; empty = <see cref="Gears"/>, <see cref="FirstGear"/> and <see cref="TopGear"/>.</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 GearRatios;
    /// <summary>Turns of the gear box's output for one turn of the wheels. Larger = more pull, a lower top speed.</summary>
    [Sync(SyncMode.Reliable)] public float FinalDrive;
    /// <summary>Automatic gears: turns per minute above which it shifts up.</summary>
    [Sync(SyncMode.Reliable)] public float ShiftUpRpm;
    /// <summary>Automatic gears: turns per minute below which it shifts down.</summary>
    [Sync(SyncMode.Reliable)] public float ShiftDownRpm;
    /// <summary>Seconds a shift takes, without torque at the wheels.</summary>
    [Sync(SyncMode.Reliable)] public float ShiftTime;
    /// <summary>Seconds until the clutch grips again after a shift.</summary>
    [Sync(SyncMode.Reliable)] public float ClutchTime;
    /// <summary>Automatic gears: seconds before it may shift again.</summary>
    [Sync(SyncMode.Reliable)] public float ShiftDelay;
    /// <summary>How firmly the clutch ties the engine to the wheels.</summary>
    [Sync(SyncMode.Reliable)] public float ClutchStrength;
    /// <summary>
    /// Limited slip between the two wheels of an axle: how many times faster one may turn than the other before all torque
    /// goes to the slower one. 0 = an open differential (default), just above 1 = nearly locked (rally cars, tractors).
    /// </summary>
    [Sync(SyncMode.Reliable)] public float WheelSlipRatio;
    /// <summary>The same between the driven axles of an all-wheel drive.</summary>
    [Sync(SyncMode.Reliable)] public float AxleSlipRatio;

    /// <summary>0 to 1: how much gas is taken away while the driven wheels spin. 0 = none, for drifting and burning rubber.</summary>
    [Sync(SyncMode.Reliable)] public float TractionControl;
    /// <summary>Seconds from straight ahead to full lock, so that keys feel like a steering wheel.</summary>
    [Sync(SyncMode.Reliable)] public float SteerTime;
    /// <summary>Speed (m/s) at which the wheels turn only half as far; 0 = as far at any speed.</summary>
    [Sync(SyncMode.Reliable)] public float SteerHalfSpeed;
    /// <summary>N per (m/s)²: presses the car to the road the faster it goes (wings).</summary>
    [Sync(SyncMode.Reliable)] public float Downforce;
    /// <summary>N per (m/s)²: air resistance; with the engine's power it sets the top speed.</summary>
    [Sync(SyncMode.Reliable)] public float Drag;
    /// <summary>Radians it may lean from upright; 0 = it may roll over.</summary>
    [Sync(SyncMode.Reliable)] public float MaxTilt;

    /// <summary>Motorcycle: 1 = it is held upright. 0 = it falls over (no rider, a crash).</summary>
    [Sync(SyncMode.Reliable)] public uint Balance;
    /// <summary>Motorcycle: radians it leans in a bend at most; it steers no further than that lean carries.</summary>
    [Sync(SyncMode.Reliable)] public float MaxLean;
    /// <summary>Motorcycle: how quickly it leans, in Hz, whatever it weighs.</summary>
    [Sync(SyncMode.Reliable)] public float LeanFrequency;
    /// <summary>Motorcycle: 0 = it sways, 1 = it leans without overshooting.</summary>
    [Sync(SyncMode.Reliable)] public float LeanDamping;
    /// <summary>Tracked: kg·m² of a track with its wheels, at the wheel that drives it: how slowly it speeds up.</summary>
    [Sync(SyncMode.Reliable)] public float TrackInertia;
    /// <summary>Tracked: how much a track slows down by itself.</summary>
    [Sync(SyncMode.Reliable)] public float TrackDamping;
    /// <summary>Tracked: speed of the inner track at full lock, as a share of the outer one's (0 to 1). Less = tighter bends.</summary>
    [Sync(SyncMode.Reliable)] public float TrackTurn;
    /// <summary>Tracked: m/s of the tracks when it turns on the spot (steering without gas); 0 = it cannot.</summary>
    [Sync(SyncMode.Reliable)] public float PivotSpeed;

    /// <summary>A mid-size car: 300 N·m, five automatic gears.</summary>
    public Vehicle()
    {
        Type = VehicleType.Wheeled;
        Throttle = Steer = Brake = Handbrake = Clutch = 0;
        Gear = 0;
        EngineOn = 1;
        MaxTorque = 300;
        MinRpm = 1000;
        MaxRpm = 6000;
        PeakRpm = 4000;
        TorqueAtMin = 0.8f;
        TorqueAtMax = 0.8f;
        EngineInertia = 0.5f;
        EngineDamping = 0.2f;
        ManualGears = 0;
        AutoReverse = 1;
        Gears = 5;
        FirstGear = 2.66f;
        TopGear = 0.74f;
        ReverseGear = 2.9f;
        GearRatios = default;
        FinalDrive = 3.42f;
        ShiftUpRpm = 4000;
        ShiftDownRpm = 2000;
        ShiftTime = 0.5f;
        ClutchTime = 0.3f;
        ShiftDelay = 0.5f;
        ClutchStrength = 10;
        WheelSlipRatio = 0;
        AxleSlipRatio = 0;
        TractionControl = 1;
        SteerTime = 0.15f;
        SteerHalfSpeed = 30;
        Downforce = 0;
        Drag = 0.4f;
        MaxTilt = 0;
        Balance = 1;
        MaxLean = 0.785f;
        LeanFrequency = 3;
        LeanDamping = 1;
        TrackInertia = 10;
        TrackDamping = 0.5f;
        TrackTurn = 0.6f;
        PivotSpeed = 2;
    }

    /// <summary>A motorcycle to start from: 150 N·m, six gears, for a body of about 240 kg.</summary>
    public static Vehicle Motorcycle() => new()
    {
        Type = VehicleType.Motorcycle,
        MaxTorque = 150, MaxRpm = 10000, PeakRpm = 7000, EngineInertia = 0.1f,
        Gears = 6, FirstGear = 2.27f, TopGear = 0.88f, ReverseGear = 4, FinalDrive = 4.8f,
        ShiftUpRpm = 8000, ShiftDownRpm = 3000, ShiftTime = 0.2f, ShiftDelay = 0.3f, ClutchStrength = 2,
        SteerHalfSpeed = 0, Drag = 0.3f,
    };

    /// <summary>A tracked vehicle to start from: 500 N·m, four gears, for a body of about 4000 kg (much lighter than a real tank, so that what it runs into behaves).</summary>
    public static Vehicle Tracked() => new()
    {
        Type = VehicleType.Tracked,
        MaxTorque = 500, MinRpm = 500, MaxRpm = 4000, PeakRpm = 2600,
        Gears = 4, FirstGear = 4, TopGear = 1, ReverseGear = 4, FinalDrive = 6,
        ShiftUpRpm = 3500, ShiftDownRpm = 1000, Drag = 2, SteerTime = 0.3f,
    };

    /// <summary>
    /// What the driver does now. On the client that owns the vehicle, or on the server for one without an owner; it stays
    /// until the next call.
    /// </summary>
    /// <param name="throttle">Gas, -1 to 1 (see <see cref="Throttle"/>).</param>
    /// <param name="steer">-1 (left) to 1 (right).</param>
    /// <param name="brake">Foot brake, 0 to 1.</param>
    /// <param name="handbrake">Hand brake, 0 to 1.</param>
    public void SetControls(float throttle, float steer, float brake = 0, float handbrake = 0)
    {
        Throttle = throttle;
        Steer = steer;
        Brake = brake;
        Handbrake = handbrake;
    }

    /// <summary>With <see cref="ManualGears"/>: the gear and the clutch pedal.</summary>
    /// <param name="gear">-1 reverse, 0 neutral, 1 and up forward.</param>
    /// <param name="clutch">0 (up, grips) to 1 (down).</param>
    public void SetGear(int gear, float clutch = 0)
    {
        Gear = gear;
        Clutch = clutch;
    }
}

/// <summary>
/// A wheel of a <see cref="MultiEngine.Vehicle"/>. Usually on the model of a wheel that is attached to the vehicle (<see cref="Attachment"/>):
/// it belongs to what it is attached to, rests where it is attached, and the engine turns, steers and springs it. A wheel that
/// is part of the vehicle's own model names its <see cref="Bone"/> instead (package me.animation) and says
/// which <see cref="Vehicle"/> it belongs to and at what <see cref="Position"/>.
/// <para>
/// Wheels have no colliders or bodies of their own: each finds the ground under it. An axle is a pair of wheels opposite
/// each other.
/// </para>
/// </summary>
/// <example>
/// <code>
/// Vehicles.AddWheel(car, new Vector3(-0.8f, 0.35f, -1.3f), VehicleWheel.Steered(0.35f));
/// Vehicles.AddWheel(car, new Vector3( 0.8f, 0.35f, -1.3f), VehicleWheel.Steered(0.35f));
/// Vehicles.AddWheel(car, new Vector3(-0.8f, 0.35f,  1.3f), VehicleWheel.Driven(0.35f));
/// Vehicles.AddWheel(car, new Vector3( 0.8f, 0.35f,  1.3f), VehicleWheel.Driven(0.35f));
/// </code>
/// </example>
[Component("MultiEngine.VehicleWheel")]
public partial struct VehicleWheel : IComponent
{
    /// <summary>The vehicle; none (default) = the entity this one is attached to.</summary>
    [Sync(SyncMode.Reliable)] public EntityId Vehicle;
    /// <summary>The wheel's center at rest, in the vehicle's space. Attached wheels rest where they are attached instead.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Position;
    /// <summary>A bone of the vehicle's model that shows this wheel (package me.animation); empty = this entity is the wheel.</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 Bone;
    /// <summary>Radius in meters.</summary>
    [Sync(SyncMode.Reliable)] public float Radius;
    /// <summary>Width in meters.</summary>
    [Sync(SyncMode.Reliable)] public float Width;
    /// <summary>kg·m²: how hard it is to spin; 0 = from its radius.</summary>
    [Sync(SyncMode.Reliable)] public float Inertia;
    /// <summary>How far it can move up from its place at rest, in meters.</summary>
    [Sync(SyncMode.Reliable)] public float TravelUp;
    /// <summary>How far it can hang down from its place at rest, in meters.</summary>
    [Sync(SyncMode.Reliable)] public float TravelDown;
    /// <summary>Stiffness of the spring in Hz, whatever the vehicle weighs: about 1.2 is soft, 1.6 a road car, 3 a race car.</summary>
    [Sync(SyncMode.Reliable)] public float SpringFrequency;
    /// <summary>Shock absorber: 0 = the car keeps bouncing, 1 = it comes to rest without overshooting.</summary>
    [Sync(SyncMode.Reliable)] public float SpringDamping;
    /// <summary>Anti-roll bar: N per meter that the two wheels of the axle differ in height. More = less leaning in bends.</summary>
    [Sync(SyncMode.Reliable)] public float AntiRoll;
    /// <summary>Radians it turns at full lock; 0 = does not steer, below 0 = steers the other way (rear wheels).</summary>
    [Sync(SyncMode.Reliable)] public float MaxSteer;
    /// <summary>Share of the engine's torque it gets, relative to the other wheels' shares; 0 = not driven.</summary>
    [Sync(SyncMode.Reliable)] public float Drive;
    /// <summary>N·m the foot brake holds it with.</summary>
    [Sync(SyncMode.Reliable)] public float BrakeTorque;
    /// <summary>N·m the hand brake holds it with; 0 = it does not reach this wheel.</summary>
    [Sync(SyncMode.Reliable)] public float HandbrakeTorque;
    /// <summary>Grip of the tire along its direction: 1 = a road car's. Ground with a friction below 0.2 has less (ice: 0.03).</summary>
    [Sync(SyncMode.Reliable)] public float Grip;
    /// <summary>Grip of the tire sideways: 1 = a road car's; less on the rear wheels lets the car drift.</summary>
    [Sync(SyncMode.Reliable)] public float SideGrip;
    /// <summary>-1 = locked, 0 = rolling, 1 = spinning on the spot. Written by the server for everyone: smoke, skid marks, sound.</summary>
    [Sync(SyncMode.Unreliable), Quantize(-1f, 8f / 7f, 4)] public float Slip;
    /// <summary>0 to 1: how much it slides sideways. Written by the server for everyone.</summary>
    [Sync(SyncMode.Unreliable), Quantize(0f, 1f, 4)] public float Skid;
    /// <summary>Radians it has rolled (within one turn on clients that watch). Written on each side for itself.</summary>
    public float Spin;
    /// <summary>Radians it is steered to the right now. Written on each side for itself.</summary>
    public float SteerAngle;
    /// <summary>Meters it is above (+) or below (-) its place at rest now. Written on each side for itself.</summary>
    public float Lift;
    /// <summary>1 while it touches the ground; see <see cref="IsGrounded"/>.</summary>
    public uint Grounded;
    /// <summary>Where it touches the ground, in world space, while <see cref="IsGrounded"/>.</summary>
    public WorldPosition Contact;

    /// <summary>True while it touches the ground.</summary>
    public readonly bool IsGrounded => Grounded != 0;

    /// <summary>A road car's wheel that neither steers nor drives.</summary>
    public VehicleWheel()
    {
        Vehicle = default;
        Position = default;
        Bone = default;
        Radius = 0.35f;
        Width = 0.22f;
        Inertia = 0;
        TravelUp = 0.15f;
        TravelDown = 0.15f;
        SpringFrequency = 1.6f;
        SpringDamping = 0.5f;
        AntiRoll = 8000;
        MaxSteer = 0;
        Drive = 0;
        BrakeTorque = 1500;
        HandbrakeTorque = 0;
        Grip = 1;
        SideGrip = 1;
        Slip = Skid = Spin = SteerAngle = Lift = 0;
        Grounded = 0;
        Contact = default;
    }

    /// <summary>A front wheel: it steers and is not driven.</summary>
    /// <param name="radius">Radius in meters.</param>
    /// <param name="maxSteer">Radians at full lock (0.6 is about 35 degrees).</param>
    public static VehicleWheel Steered(float radius, float maxSteer = 0.6f) => new() { Radius = radius, MaxSteer = maxSteer };

    /// <summary>A rear wheel: the engine drives it and the hand brake holds it.</summary>
    /// <param name="radius">Radius in meters.</param>
    /// <param name="handbrakeTorque">N·m of the hand brake.</param>
    public static VehicleWheel Driven(float radius, float handbrakeTorque = 4000f) => new() { Radius = radius, Drive = 1, HandbrakeTorque = handbrakeTorque };
}

/// <summary>
/// What everyone may know of a <see cref="Vehicle"/>: for the dashboard, the engine's sound, brake lights. The server adds it to
/// every vehicle and clients read it.
/// </summary>
/// <example>
/// <code>
/// if (World.Has&lt;VehicleState&gt;(car))
/// {
///     ref var state = ref World.Get&lt;VehicleState&gt;(car);
///     Log.Info($"{MathF.Abs(state.Speed) * 3.6f:0} km/h, gear {state.Gear}, {state.Rpm * World.Get&lt;Vehicle&gt;(car).MaxRpm:0} rpm");
/// }
/// </code>
/// </example>
[Component("MultiEngine.VehicleState")]
public partial struct VehicleState : IComponent
{
    /// <summary>How far the steering is turned now, -1 (left) to 1 (right).</summary>
    [Sync(SyncMode.Unreliable), Quantize(-1f, 128f / 127f, 8)] public float Steer;
    /// <summary>The gas the driver gives, -1 to 1.</summary>
    [Sync(SyncMode.Unreliable), Quantize(-1f, 8f / 7f, 4)] public float Throttle;
    /// <summary>How hard it brakes, 0 to 1.</summary>
    [Sync(SyncMode.Unreliable), Quantize(0f, 1f, 4)] public float Brake;
    /// <summary>The hand brake, 0 to 1.</summary>
    [Sync(SyncMode.Unreliable), Quantize(0f, 1f, 4)] public float Handbrake;
    /// <summary>The engine's turns per minute as a share of <see cref="Vehicle.MaxRpm"/>, 0 to 1.</summary>
    [Sync(SyncMode.Unreliable), Quantize(0f, 1f, 8)] public float Rpm;
    /// <summary>-1 reverse, 0 neutral, 1 and up forward.</summary>
    [Sync(SyncMode.Unreliable)] public int Gear;
    /// <summary>m/s forwards (below 0: backwards). Each side computes it for itself.</summary>
    public float Speed;

    /// <summary>True while the brakes are on.</summary>
    public readonly bool IsBraking => Brake > 0;
}

/// <summary>Building vehicles from code and finding their wheels. Acts on the world whose code is running (<see cref="CurrentWorld"/>).</summary>
public static class Vehicles
{
    /// <summary>
    /// Creates a wheel of a vehicle: an entity attached to it. Add a Model to the returned entity to see it, or do the same in
    /// the editor (a wheel's entity attached to the vehicle's) and make a prefab of it all.
    /// </summary>
    /// <param name="vehicle">The vehicle's entity.</param>
    /// <param name="position">The wheel's center at rest, in the vehicle's space: forward is -Z.</param>
    /// <param name="wheel">What kind of wheel, e.g. <see cref="VehicleWheel.Steered"/>.</param>
    /// <param name="rotation">How the wheel's model is turned to stand upright and roll forward (identity when omitted).</param>
    /// <returns>The wheel's entity.</returns>
    public static EntityId AddWheel(EntityId vehicle, Vector3 position, VehicleWheel wheel, Quaternion? rotation = null)
    {
        var world = CurrentWorld.World;
        var entity = world.Create();
        var place = new Attachment(vehicle, position, rotation);
        var transform = new Transform();
        if (world.Has<Transform>(vehicle)) transform = place.Place(world.Get<Transform>(vehicle), transform);
        world.Add(entity, transform);
        world.Add(entity, place);
        world.Add(entity, wheel);
        return entity;
    }

    /// <summary>The wheels of a vehicle.</summary>
    /// <param name="vehicle">The vehicle's entity.</param>
    /// <param name="results">Where the wheels go. If the count equals its length there may be more.</param>
    /// <returns>How many wheels were written into <paramref name="results"/>.</returns>
    public static int WheelsOf(EntityId vehicle, Span<EntityId> results)
    {
        var world = CurrentWorld.World;
        int count = 0;
        foreach (var e in world.Query<VehicleWheel>())
        {
            if (count == results.Length) break;
            if (VehicleOf(world, e) == vehicle) results[count++] = e;
        }
        return count;
    }

    /// <summary>The vehicle a wheel belongs to: <see cref="VehicleWheel.Vehicle"/>, or what the wheel is attached to.</summary>
    /// <param name="wheel">The wheel's entity.</param>
    /// <returns>The vehicle; none if the entity is not a wheel or belongs to nothing.</returns>
    public static EntityId VehicleOf(EntityId wheel) => VehicleOf(CurrentWorld.World, wheel);

    private static EntityId VehicleOf(World world, EntityId wheel)
    {
        if (!world.Has<VehicleWheel>(wheel)) return EntityId.None;
        var vehicle = world.Get<VehicleWheel>(wheel).Vehicle;
        return vehicle.IsValid || !world.Has<Attachment>(wheel) ? vehicle : world.Get<Attachment>(wheel).Parent;
    }

    /// <summary>
    /// Destroys a vehicle and its wheels. (<c>World.Destroy</c> of the vehicle alone leaves the wheels' entities.)
    /// </summary>
    /// <param name="vehicle">The vehicle's entity.</param>
    public static void Destroy(EntityId vehicle)
    {
        var world = CurrentWorld.World;
        var wheels = new System.Collections.Generic.List<EntityId>();
        foreach (var e in world.Query<VehicleWheel>())
            if (VehicleOf(world, e) == vehicle) wheels.Add(e);
        foreach (var e in wheels) world.Destroy(e);
        if (world.IsAlive(vehicle)) world.Destroy(vehicle);
    }
}
