# Physics (Jolt)

Rigid bodies, collisions and walking characters, simulated by [Jolt Physics](https://github.com/jrouwe/JoltPhysics) on the server. The components are the source of truth: you describe what an entity *is* with [Collider](api:Collider), [RigidBody](api:RigidBody) and [CharacterController](api:CharacterController); every tick the package creates, updates and removes Jolt bodies to match them and writes the results back into `Transform`, which replicates to clients like any other component. Game code never sees Jolt types.

| Component | Makes the entity |
|---|---|
| [Collider](api:Collider) alone | a static obstacle (walls, ground, trees) |
| Collider + [RigidBody](api:RigidBody) `Dynamic` | fall, collide, get pushed (crates, barrels, ragdoll parts) |
| Collider + RigidBody `Kinematic` | move only when game code moves its Transform, pushing dynamic bodies (doors, platforms) |
| [CharacterController](api:CharacterController) | walk: slopes, steps, gravity, jumping; a player's character is predicted on its client |
| Collider + RigidBody + [Joint](api:Joint) | hang on another body or on the world: a door on a hinge, a drawer on a slider, a rope, a weld, ragdoll limbs, gears, pulleys |
| Collider + RigidBody + [Vehicle](api:Vehicle), with [VehicleWheel](api:VehicleWheel)s | a car, motorcycle or tank that a player drives, predicted on their client |
| Collider + [PhysicsSurface](api:PhysicsSurface) | slippery, bouncy, a conveyor belt, or a platform open from below |
| Collider with `Trigger` = 1 | a zone: nothing collides with it, and bodies and characters coming in and going out are events (portals, traps, checkpoints) |

Clients also get a physics world, built from the colliders they can see: the player's own character is predicted against it, and client code can cast rays (aiming, ground checks).

## Usage example

A crate that falls when the server starts and hops up again whenever it lands (the **Falling Boxes** sample has a complete scene):

```csharp
// Scripts/Server/CrateSystem.cs
using System.Numerics;

public sealed class CrateSystem : ServerSystem
{
    public override void OnStart()
    {
        var crate = World.Create();
        World.Add(crate, new Transform { Position = new Vector3(0, 5, 0) });
        World.Add(crate, new Model());                                // the placeholder cube, 1 m
        World.Add(crate, Collider.Box(new Vector3(1, 1, 1)));
        World.Add(crate, new RigidBody { Mass = 20f, Restitution = 0.2f });
    }

    public override void OnTick(float dt)
    {
        foreach (var crate in World.Query<RigidBody>())
        {
            var p = World.Get<Transform>(crate).Position;
            // anything solid right below the crate?
            if (Physics.Raycast(p + new Vector3(0, 0.5f, 0), -Vector3.UnitY, 0.6f, out var hit, ignore: crate))
                Physics.AddImpulse(crate, new Vector3(0, 20f * 4f, 0));   // mass x velocity: 4 m/s up
        }
    }
}
```

Colliders can also be added in the editor: select an entity, Add Component → Collider, and **Fit to model** sizes the shape to its mesh. Scene view → Gizmos → *Show all colliders* draws them.

In the Scene view the **Edit collider** tool (tool palette, group Physics) shows dots on the outline of the selected collider: drag one to resize the shape on that side (Shift: both sides at once). Its gizmo moves the shape or turns it; the entity and its model stay where they are.

## Shapes

| Shape | C# | For |
|---|---|---|
| Box, Sphere, Capsule | `Collider.Box`, `Collider.Sphere`, `Collider.Capsule` | most things; the cheapest ones |
| Cylinder | `Collider.Cylinder(radius, height)` | barrels, pillars, coins, wheels (`.Turned(...)` lays it down) |
| Tapered cylinder | `Collider.TaperedCylinder(radius, topRadius, height)`, `Collider.Cone` | buckets, traffic cones |
| Tapered capsule | `Collider.TaperedCapsule(radius, topRadius, height)` | limbs, bottles |
| Convex hull | `Collider.ConvexHull()` | rocks and props: the model without its hollows, also for bodies that move |
| Mesh | `Collider.FromMesh()` | level geometry, exactly as it looks ([below](#colliding-as-the-model-looks-mesh)) |
| Plane | `Collider.Plane(size)` | flat ground nothing can fall through, however fast; a zone for everything below a height |

- Round shapes stand along Y. `Rotation` turns a shape about its center, without turning the entity.
- `Transform.Scale` scales the shape. A round shape stays round: its radius takes the larger scale of the two (three for a ball) axes.
- A plane is solid below as far as it reaches (`Size` X or Z, the larger one both ways). Only bodies that never move can have one: a moving body gets a thin box.
- Change a shape whenever you like, in the editor or from code (a crouching boss, a growing snowball): the body keeps its speed and its joints. Its mass follows the shape's volume unless `RigidBody.Mass` is set.

## Several colliders on one body

A table is a top and four legs, a car is a hull and a cabin. Such a body has one entity with the `RigidBody`, and one more entity for each shape, whose [Collider.Body](api:Collider.Body) names it. The body itself needs no Collider.

```csharp
var table = World.Create();
World.Add(table, new Transform { Position = position });
World.Add(table, new Model { Mesh = tableModel });
World.Add(table, new RigidBody { Mass = 20 });
World.AddCollider(table, Collider.Box(new Vector3(2, 0.1f, 1)) with { Center = new Vector3(0, 0.95f, 0) });
foreach (float x in new[] { -0.9f, 0.9f })
    World.AddCollider(table, Collider.Box(new Vector3(0.1f, 0.9f, 1)) with { Center = new Vector3(x, 0.45f, 0) });
```

In the editor press **Add collider** below the body's Collider or RigidBody: it adds an entity attached to the body and starts the Edit collider tool on it. The tool also shows a ring in the middle of the body's other shapes; a click goes on with that one.

- **Where a shape sits.** If its entity is attached to the body ([Attachment](api:Attachment)), at the place the attachment gives it: a tank's turret with its own model and collider turns with its `Attachment.LocalRotation`. Otherwise `Center` and `Rotation` are in the body's space, and the entity needs no Transform. Without a Transform it also costs nothing on the network while the body moves.
- **What counts for the body.** `Layer`, `Ignore`, `Trigger` and the mass are the body's. A shape's own friction and bounce count when its entity has a [PhysicsSurface](api:PhysicsSurface): rubber tires on a steel car. (A walking character is carried only by a belt that is the body's own surface.)
- **What was hit.** [RaycastHit.Entity](api:RaycastHit.Entity) is the body and [RaycastHit.Part](api:RaycastHit.Part) the entity whose collider it was: a boss's weak spot, a car's door.
- **Breaking off.** Set `Body` to none and give the entity a Transform and a RigidBody: it goes on as a body of its own. The rest of the body keeps its speed.
- **Destroying.** Destroy the shapes together with the body. A shape whose body is gone collides with nothing on the server.
- **Zones.** A shape with `Trigger` = 1 stays a zone of its own that moves with the body (a guard's field of view). Shapes of a body that is a zone itself add to that zone.
- **Navigation.** The navigation mesh sees the shapes of a body that is Static and does not move.
- A character ([CharacterController](api:CharacterController)) always collides as its capsule; other shapes on it do nothing.

AI assistants use the MCP tool `physics_add_collider`. The **Several Colliders** sample has a table that loses a leg, a tank with a turning turret, and barrels.

## Colliding as the model looks (Mesh)

The `Mesh` shape collides with the model's own triangles instead of a box around it. A character then walks up stairs, ramps and arches exactly as they look. The triangles are in a collision file, `Library/Imported/<id>.col`, which the importers write: the [Modeler](package:me.modeler) for every graybox shape (new shapes get such a collider by themselves) and model import for models without a skeleton. The dedicated server gets it too, even though it has no `.mesh` files.

```csharp
World.Add(stairs, Collider.FromMesh());          // the triangles of this entity's Model
World.Add(rock, Collider.FromMesh(rockModel));   // the triangles of another model
```

- Static colliders (no `RigidBody`, or `Static`) and kinematic ones collide exactly. Dynamic bodies collide with the mesh's convex hull, because Jolt does not simulate concave meshes.
- `Transform.Scale` scales the mesh, and `Center` is not used.
- **Ground made of pieces.** The border of a mesh is a real edge: a wheel that rolls fast from one level piece onto the next hits it like a curb and is thrown up. Set [Seamless](api:Collider.Seamless) = 1 on every piece whose neighbour goes on where it ends (Inspector: *Seamless*), and the seam is as smooth as the inside of one mesh. Curbs, ledges and other edges inside a piece work as before. The pieces may differ by a centimeter; a real step belongs inside a piece, not on its border. Where nothing goes on, things still roll over the border and fall. Terrains side by side need no option.
- Fast wheels and balls also need `RigidBody.SmoothContacts` = 1 on themselves: that is what smooths the edges inside a mesh. The engine's own [vehicles](#vehicles) need neither.
- A model without a collision file (imported before this version) collides as a 1 m cube until you reimport it. The Inspector then says what to do.
- A mesh that game code made ([RuntimeMeshes.Set](api:RuntimeMeshes.Set)) works the same way, for `Mesh` and `ConvexHull`, without a file: see [Meshes made by code](package:me.rendering). A server and a client each make it; until then the collider has no body, and when the mesh is replaced, the shape of the body follows. Make the ground before you put things on it. The **Ground from Code** sample does this for hills with balls on them.

### Meshes added while the game runs

Making the shape of a large mesh takes milliseconds, and the tick that first sees the collider waits for it. At a map's start nobody notices; when a world is built around the players as they move, it is a hitch. `Background` = 1 makes the shape on other threads, and the body comes when it is ready:

```csharp
World.Add(piece, Collider.FromMesh(ground) with { Background = 1 });
```

- Nothing falls through ground that appears under it. Where a character or a moving body is right at the shape (about 2 m, more when it is fast), the triangles around it are there in the same tick, which takes a fraction of a millisecond, and the rest of the mesh follows. Small meshes, convex hulls and bodies of [several colliders](#several-colliders-on-one-body) come as a whole; for those the tick waits.
- Until the body is there, nothing else collides with it and queries (`Raycast`, `Overlap`, ...) do not find it, or only the part around what moves. Usually that is a tick or two; add geometry before anybody can shoot at it.
- A dynamic body waits in place until its shape is ready. A body whose `Mesh` changes keeps the old shape until the new one is there. A zone reports nothing before its shape is ready.
- `Background` counts for the whole body when [several colliders](#several-colliders-on-one-body) make it.

`Physics.Preload(mesh)` makes a shape before there is a collider, and `Physics.IsLoaded(mesh)` says whether it is ready. A collider whose shape is loaded gets its body in the next tick, also without `Background`. Preload the convex hull (`convexHull: true`) for dynamic bodies. The collision file must exist when you ask.

## Bodies

A [RigidBody](api:RigidBody) works without any setup. These fields are for the bodies that need more:

| Field | For |
|---|---|
| `Continuous` = 1 | small and fast things (bullets, balls): the body is swept along its path, so it cannot pass through a thin wall between two steps |
| `LockAxes` | axes of the world it does not move along or turn around: `JointAxes.MoveZ \| JointAxes.TurnX \| JointAxes.TurnY` makes a side view |
| `CenterOfMass` | a low one keeps a car or a boat upright. It is an offset from where the shape has it |
| `InertiaScale` | how hard it is to turn, times what the shape gives |
| `MaxSpeed`, `MaxAngularSpeed` | safety limits (500 m/s, 47 rad/s); 0 = none. Raise the second one for wheels and propellers |
| `AllowSleep` | a resting body falls asleep and costs nothing; 0 keeps it simulated |
| `Gyroscopic` = 1 | thrown hammers and spinning tops tumble as real ones do |
| `SmoothContacts` = 1 | balls and pucks that must not hop on the edges inside a mesh floor |
| `Iterations`, `PositionIterations` | more solver work for this body (high stacks, heavy things on light ones); 0 = the project's |

All of them can be changed at any time. `Continuous` sweeps dynamic bodies; a kinematic one that game code moves far in one tick still jumps.

### Pushing

```csharp
// Scripts/Server/RocketSystem.cs: an engine that pushes along the rocket's own Y, from its tail
[Component]
public partial struct Rocket : IComponent { public float Thrust; }

public sealed class RocketSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var rocket in World.Query<Rocket, RigidBody>())
        {
            var t = World.Get<Transform>(rocket);
            Physics.AddForce(rocket, Vector3.Transform(Vector3.UnitY, t.Rotation) * World.Get<Rocket>(rocket).Thrust, at: t.Position);
        }
    }
}
```

| Call | Unit | |
|---|---|---|
| [Physics.AddForce](api:Physics.AddForce), [AddTorque](api:Physics.AddTorque) | N, N·m | for the next tick: call it every tick while it acts |
| [Physics.AddImpulse](api:Physics.AddImpulse), [AddAngularImpulse](api:Physics.AddAngularImpulse) | N·s, N·m·s | once: a hit, a jump |
| [Physics.Explode](api:Physics.Explode) | N·s | pushes every dynamic body within a radius away, less with the distance |

`at` is a point in the world: a push off the center of mass turns the body too. `Velocity` and `AngularVelocity` can be read and set directly. [GetMass](api:Physics.GetMass), [GetCenterOfMass](api:Physics.GetCenterOfMass) and [GetVelocityAt](api:Physics.GetVelocityAt) say what the body really has (`Mass` = 0 means "from the volume"); [WakeUp](api:Physics.WakeUp), [Sleep](api:Physics.Sleep) and [IsSleeping](api:Physics.IsSleeping) are there for the rare case in which the engine does not get sleeping right by itself. All of this is server code. Characters are not bodies: push them through `CharacterController.Velocity`.

## Surfaces: ice, conveyor belts, one-way platforms

[PhysicsSurface](api:PhysicsSurface) describes the surface of the entity's `Collider`, also of a static one without a `RigidBody`:

```csharp
World.Add(belt, new PhysicsSurface { Velocity = new Vector3(2, 0, 0) });     // carries things along its own X at 2 m/s
World.Add(turntable, new PhysicsSurface { Spin = new Vector3(0, 1, 0) });    // 1 rad/s around its origin
World.Add(ledge, new PhysicsSurface { OneWay = Vector3.UnitY });             // jump up through it, land on it
World.Add(ice, new PhysicsSurface { Friction = 0.02f, FrictionCombine = SurfaceCombine.Minimum });
```

- **Friction and bounce.** Two surfaces that touch give one value: the square root of a × b for friction, the larger one for restitution. `FrictionCombine` and `RestitutionCombine` change that: `Minimum` for ice (slippery whatever lies on it), `Maximum` for rubber. When the two surfaces differ, the later mode in the list wins.
- **Moving surfaces.** The entity stands still and only its surface moves: `Velocity` and `Spin` are in the entity's own space. Bodies are pulled along by friction, so a heavy belt with little friction slips. Characters are carried exactly.
- **One-way platforms.** `OneWay` is the direction in which things pass through. From the other side they land on it, also fast ones, and what lies on it stays on it. To let a player drop down through a ledge, move the character 10 cm down into it, or give the ledge a layer that the character stops colliding with for a moment.
- Clients get the whole component, so the player's own character is predicted on belts and ledges, and their vehicle on ice.
- A `Mesh` or box has one surface for all its sides.

## Collision events

With `ReportContacts` = 1 a body tells what it touches: [CollisionStarted](api:CollisionStarted) and [CollisionEnded](api:CollisionEnded) on the server's EventBus.

```csharp
// Scripts/Server/VaseSystem.cs: breaks when something hits it hard, or when it falls
[Component]
public partial struct Vase : IComponent { public float Strength; }

public sealed class VaseSystem : ServerSystem
{
    [Handler]
    void OnCollision(in CollisionStarted e)
    {
        if (World.Has<Vase>(e.Entity) && e.Impulse > World.Get<Vase>(e.Entity).Strength)   // N·s
            World.Destroy(e.Entity);
    }
}
```

- One start and one end for a pair, however many points touch. Falling asleep on something does not end it.
- `Point`, `Normal` (of the other's surface, towards the body), `Speed` (m/s along the normal) and `Impulse` (N·s, an estimate) say where and how hard. A light touch is reported too: compare `Speed` or `Impulse`.
- `Entity` is always the body that reports. When both do, each gets its own event. A character that is touched is the `Other`; what a character walks into is not reported.
- Only bodies that ask cost anything. Order: ends first, then starts, by entity (deterministic).
- `Gone` = true: the other entity no longer exists.
- For effects on clients, send your own networked event from the handler, so the server decides what everybody hears.

## Zones (triggers)

A zone is an ordinary [Collider](api:Collider) with `Trigger` = 1 (in the inspector: *Trigger*; a pink outline in the scene view). Nothing collides with it and rays pass through, but the engine keeps track of what is inside and emits [TriggerEntered](api:TriggerEntered) and [TriggerExited](api:TriggerExited) on the world's EventBus (the zone's entity and the entity that came in or went out).

```csharp
// Scripts/Server/TrapSystem.cs: spikes hurt whoever steps on them
public sealed class TrapSystem : ServerSystem
{
    [Handler]
    void OnEntered(in TriggerEntered e)
    {
        if (World.Has<Spikes>(e.Trigger) && World.Has<Health>(e.Entity))
            World.Get<Health>(e.Entity).Current -= World.Get<Spikes>(e.Trigger).Damage;
    }

    [Handler]
    void OnExited(in TriggerExited e)
    {
        if (e.Gone) return;   // the entity no longer exists (destroyed, moved to another map): do not read its components
        Log.Info($"{e.Entity} stepped off the spikes");
    }
}
// a zone from code: World.Add(spikes, Collider.TriggerBox(new Vector3(2, 0.5f, 2)));
```

- **What it detects:** dynamic and kinematic bodies and characters (`CharacterController`). Static geometry standing in a zone is not "in" it.
- **Where:** on the server after every physics step, separately in every map instance (`MapInstance`): these are gameplay events. Every client gets the same events for what it sees itself (its own character is predicted, so entering shows at once): for effects, sounds and hints, not for decisions.
- **Order:** deterministic. Zones one after another by entity; in each, exits first, then entries, entities in ascending order. Every entry gets exactly one exit.
- **Disappearing:** an entity destroyed inside a zone, moved to another map (`Maps.Transfer`) or (on a client) out of view gives `TriggerExited` with `Gone = true`. Removing the zone itself (or its `Collider`) makes everything in it leave. On the new map, a player who appears inside a zone gets an ordinary entry.
- **Moving zones:** a zone follows its entity's `Transform` (e.g. attached to a boss with `Attachment` as an attack area).
- **Cost:** one shape query per zone per tick, so hundreds of zones cost nothing.

## Joints

A [Joint](api:Joint) connects the body of its entity (a `Collider` with a `RigidBody`) to another body, or to the world when `Connected` is empty. It is simulated on the server; clients see the bodies move through their Transforms like any other.

| Type | Lets the body | For |
|---|---|---|
| `Fixed` | not move at all relative to the other body | welds that can break, objects made of several bodies |
| `Hinge` | turn around `Axis` through `Anchor` | doors, wheels, levers, trapdoors |
| `Slider` | move along `Axis`, without turning | drawers, lifts, pistons, sliding doors |
| `Point` | turn freely around `Anchor` (ball and socket) | hanging lamps, chains, simple ragdoll joints |
| `Distance` | keep `Anchor` and `ConnectedAnchor` at a distance | ropes, rods, springs |
| `Cone` | turn around `Anchor` with `Axis` inside a cone, twisting within limits | ragdoll shoulders, hips, necks, spines |
| `SixDof` | move along and turn around each axis of its frame: locked, limited or free | knees that also slide, suspension, anything in between |
| `Gear` | turn together with another hinged body | gears, belts, linked levers |
| `RackAndPinion` | slide while another body turns (or the other way round) | steering, sliding gates, jacks, lifts |
| `Pulley` | hang on a rope over two fixed points, against the other body | lifts, counterweights, block and tackle |
| `Path` | move along the curve of a `Spline` | mine carts, trains, lifts, cable cars, roller coasters |

```csharp
// a door hinged at its left edge, opening up to 100 degrees, pushed open by a motor a player can push back
World.Add(door, Joint.Hinge(anchor: new Vector3(-0.5f, 1, 0), axis: Vector3.UnitY)
    .WithLimits(-100f * MathF.PI / 180f, 0f)
    .WithVelocityMotor(-1.5f, strength: 200f));

// later, from any server system: close it again
World.Get<Joint>(door).MotorTarget = 1.5f;

// a lamp on a 2 m rope from the ceiling, a crate welded to a cart that breaks off above 2000 N
World.Add(lamp, Joint.Distance(Vector3.Zero, ceilingPoint));
World.Add(crate, Joint.Fixed(connected: cart, breakForce: 2000f));
```

- **Start pose.** The joint is made the first time both bodies exist, from where they stand then. That pose is angle 0 (hinge) and position 0 (slider), and a `Distance` joint keeps the length it had (unless `Limits` give a range). Place the bodies in the scene the way the joint should start. `Anchor` and `Axis` are in the entity's own space (scaled by `Transform.Scale`).
- **Limits.** `WithLimits(min, max)`: radians for a hinge (`min` -π..0, `max` 0..π: a door opening one way has `max` = 0), meters for a slider (`min` ≤ 0 ≤ `max`), the shortest and longest length for a distance joint. `Spring` (Hz) and `Damping` make the limits soft; for a distance joint they make it a spring.
- **Motor.** Cones and six-degrees-of-freedom joints hold a whole pose, see [below](#motors-that-hold-a-pose). Hinges and sliders: `WithVelocityMotor` keeps them turning (rad/s) or sliding (m/s), `WithPositionMotor` takes them to an angle or position and holds it there. `MotorStrength` is the motor's maximum torque (N·m) or force (N), 1000 by default: a weaker motor can be pushed back by players and crates. `Friction` makes a joint without a motor stiff. `MotorFrequency` (2 Hz) and `MotorDamping` say how stiffly a position motor goes to its target. `WithMotorSpeed` makes a position motor go there at a steady speed (a lift, a gate) and wait while something is in the way; 0, the default, is as fast as its strength allows. Change `Motor`, `MotorTarget`, the limits or the spring at any time: the joint follows without being made again.
- **Breaking.** With `BreakForce` (N) or `BreakTorque` (N·m), a joint that has to hold more breaks: `Broken` becomes 1 and the server emits [JointBroken](api:JointBroken). Set `Broken` back to 0 to join the bodies again where they are then.
- **Collisions.** Joined bodies pass through each other (a door and its frame, the links of a chain), unless `CollideConnected` = 1.
- **Reading it.** The server writes `Position`: the hinge's angle, the slider's position, the distance's length or the place along a path. Read it to know whether a door is open. It also writes `Force` (N) and `Torque` (N·m), what the joint holds now: compare them with `BreakForce` to let a bridge creak before it breaks, or weigh what hangs on a crane.
- **Switching off.** `Disabled` = 1 lets go for a while (a clutch, a magnet, a cart lifted off its track). Back at 0 the bodies are joined again as they were at the start.
- **Bridges and heavy chains.** Many joints in a row sag and stretch. `Iterations` gives the solver more passes for the forces, `PositionIterations` for pulling drifted bodies back together (a bridge of 16 planks sags a third less with 20). Joints with a higher `Priority` give way least when joints disagree.
- **Several joints on one body.** An entity has one `Joint`; a chain is one joint per link, each connected to the link before. When a body needs more (a plank hung from two ropes, a wheel on an axle that also drives a gear), put each extra joint on an entity of its own (an empty child is handy) and set `Body` to the body it moves (`OnBody(plank)` in C#): `Anchor`, `Axis` and `Normal` are then in that body's space. A body made again (its collider edited during play) keeps its joints and their start pose.
- **Prefabs.** `Connected` and `Body` pointing to another entity of the same prefab are pointed to the new entity when the prefab is placed or spawned.

### Ragdolls: cone and six degrees of freedom

A character with a skinned model does not need any of this by hand: `Animation.StartRagdoll` makes its bodies and joints from the skeleton and its rig ([package me.animation](package:me.animation)). This is what it is made of, and how to build one from boxes. A ragdoll is one body per bone (a capsule along it), each joined to its parent bone, all with `Connected` = the parent: the chest to the pelvis, the upper arm to the chest, the forearm to the upper arm. Knees and elbows are hinges; shoulders, hips, the neck and the spine are cones:

```csharp
// an upper arm hanging from the chest: its bone points down (-Y); it swings 80 degrees forward and back
// (towards Normal = Z), 45 degrees sideways, and twists a quarter turn each way
World.Add(upperArm, Joint.Cone(anchor: new Vector3(0, 0.15f, 0), axis: -Vector3.UnitY, normal: Vector3.UnitZ,
        swing: 80f * MathF.PI / 180f, swing2: 45f * MathF.PI / 180f, connected: chest)
    .WithLimits(-MathF.PI / 4, MathF.PI / 4));
World.Add(forearm, Joint.Hinge(anchor: new Vector3(0, 0.13f, 0), axis: Vector3.UnitX, connected: upperArm)
    .WithLimits(0f, 2.5f));
```

- `Axis` points along the bone, away from the pivot, in the start pose. `ConeAngle` is how far it may swing towards `Normal`, `ConeAngle2` across it (an elliptical cone: a hip swings further forward than sideways). With `Limits` = 1, `LimitMin` .. `LimitMax` limit the twist around the bone; otherwise it twists freely. `Friction` makes the limb stiff.
- `SixDof` is the general joint: its frame is `Axis` (X), `Normal` (Y) and the axis across both (Z). Each of the six (`Move X/Y/Z`, `Turn X/Y/Z`) is locked (`LinearMin` = `LinearMax`, `AngularMin` = `AngularMax`, the default), limited to the range between them (meters, radians from the start pose; turns around Y and Z may be uneven) or free (`FreeAxes`, `WithFreeAxes(JointAxes.MoveY | JointAxes.TurnX)`). `Spring` makes the move limits soft, `Friction` resists every axis.

### Motors that hold a pose

A position motor on a cone or six-degrees-of-freedom joint is a muscle: it turns the body to a pose and holds it as far as its strength allows. Without one, a ragdoll only falls.

```csharp
// the upper arm raised 60 degrees sideways; a hit pushes it down and it comes back up
World.Get<Joint>(upperArm) = World.Get<Joint>(upperArm)
    .WithPoseMotor(Quaternion.CreateFromAxisAngle(Vector3.UnitZ, MathF.PI / 3), torque: 80f, frequency: 6f);

// a crate that hovers 2 m above where it stands: every axis free, the motor carries it
World.Add(crate, Joint.SixDof(anchor: Vector3.Zero, axis: Vector3.UnitX, normal: Vector3.UnitY)
    .WithFreeAxes(JointAxes.Move | JointAxes.Turn)
    .WithPlaceMotor(new Vector3(0, 2, 0), force: 2000f));
```

- `MotorRotation` is the turn from the start pose about the body's own axes, `MotorPosition` (`SixDof`) the place along the frame's axes. Change them every tick to follow an animation. `Motor` = `Velocity` turns and moves at `MotorAngularVelocity` and `MotorVelocity` instead.
- A cone's `MotorStrength` is a torque. A `SixDof` has both: `MotorStrength` (N) for its moves, `MotorTorque` (N·m) for its turns, and `MotorAxes` to drive only some of the axes.
- `MotorFrequency` is measured on the two joined bodies. A joint that carries more (a spine with the chest and arms on it) needs a higher one.
- Long chains of strong motors can shake. Give the joints more solver passes (`Iterations` = 20) and thin bodies a `RigidBody.MinInertia`.
- `WithReference` gives the pose at which the angles are 0, when the bodies do not start in it.
- `Collider.Ignore` names an entity that a collider passes through, and queries that ignore that entity skip the collider too: the limbs of a character, its shield. With `Collider.Internal` = 1 it is there only for the other colliders that ignore the same entity, and no query or zone finds it: the animated body that a limp arm hangs on.

### Gears, racks and pulleys

```csharp
// two wheels on axles (hinges to a frame); the gear sits on an entity of its own: a second joint on the big wheel
World.Add(bigWheel, Joint.Hinge(Vector3.Zero, Vector3.UnitZ, connected: frame).WithVelocityMotor(2f, strength: 500f));
World.Add(smallWheel, Joint.Hinge(Vector3.Zero, Vector3.UnitZ, connected: frame));
World.Add(World.Create(), Joint.Gear(bigWheel, smallWheel, ratio: 3f));   // the small one turns 3x as fast, the other way

// a hand wheel that slides a gate open: 0.2 m per radian, about 1.26 m per turn
World.Add(wheel, Joint.Hinge(Vector3.Zero, Vector3.UnitZ));
World.Add(gate, Joint.Slider(Vector3.Zero, Vector3.UnitX).WithLimits(0f, 3f));
World.Add(World.Create(), Joint.RackAndPinion(wheel, gate, radius: 0.2f));

// a lift and its counterweight on one rope over two pulleys in the ceiling
World.Add(cabin, Joint.Pulley(anchor: new Vector3(0, 2, 0), pulley: new Vector3(0, 20, 0),
    connectedAnchor: new Vector3(0, 0.5f, 0), connectedPulley: new Vector3(3, 20, 0), connected: counterweight));
```

- **Gear.** `Body` and `Connected` must each have a `Hinge` of their own (to the world or to a frame); the gear turns with those hinges and waits until both exist. The connected body turns `-Ratio` times as far (meshing gears turn opposite ways; a negative ratio turns them the same way, like a belt). Gears pass through each other, so their colliders may overlap where the teeth would mesh.
- **Rack and pinion.** One of `Body` and `Connected` has a `Hinge` (the pinion), the other a `Slider` (the rack); which is which does not matter. The slider's `Position` is `Ratio` times the hinge's, so `Ratio` is the pinion's radius, and a negative one reverses it. It works both ways: a motor on the hinge moves the rack, a push on the rack turns the pinion, and a limit of the slider stops both. `BreakForce` is the force on the teeth, `BreakTorque` the torque on the pinion. Like a gear it waits until both joints exist.
- **Pulley.** The rope runs from `Anchor` up to `PulleyPoint`, across to `ConnectedPulleyPoint` and down to `ConnectedAnchor` (both pulley points in world space). Its length, `|anchor - pulley| + Ratio * |connected anchor - connected pulley|`, stays at most what it was at the start: the rope can go slack but not stretch. `Ratio` 2 makes a block and tackle (the connected side moves half as far, with twice the force); `Limits` set the shortest and longest rope. `Position` is the rope's length.

### On a path: carts, lifts, cable cars

A `Path` joint keeps `Anchor` on the curve of a [Spline](api:Spline): a component on an entity of its own whose points are edited in the scene view.

```csharp
// a mine cart driven around a closed track, turned to look along it
var track = Splines.Create([new(0, 1, 0), new(20, 1, 0), new(20, 3, 20), new(0, 1, 20)], closed: true);
World.Add(cart, Joint.Path(track, anchor: new Vector3(0, -0.5f, 0))      // the wheels stay on the curve
    .WithFrame(axis: -Vector3.UnitZ, normal: Vector3.UnitY)              // its front along the track, its top up
    .WithVelocityMotor(6f, strength: 5000f));

// a lift: straight up, 2 m/s, without turning
var shaft = Splines.Create([new(5, 0, 5), new(5, 30, 5)]);
World.Add(cabin, Joint.Path(shaft, turn: PathTurn.Keep).WithPositionMotor(0f, strength: 50000f).WithMotorSpeed(2f));
World.Get<Joint>(cabin).MotorTarget = 12f;   // to the floor 12 m up
```

- **The body** starts at the place on the curve nearest to its anchor and is pulled onto it. `PathTurn` says how it turns on the way:

| PathTurn | The body | For |
|---|---|---|
| `Follow` | turns with the curve | mine carts, trains, roller coasters |
| `Keep` | does not turn at all | lifts, moving platforms |
| `Free` | hangs or tumbles freely from its anchor | a zip line, a bead on a wire |
| `Roll` | turns with the curve, swings sideways | a chair or a cabin under a cable |
| `Pitch` | turns with the curve, swings forward and back | a cabin that stays level on a slope |
| `Yaw` | turns freely around the curve's up | a turntable on rails |

- **Which way it faces.** By default the body keeps the way it stands to the curve at the start. `WithFrame(axis, normal)` turns it instead: `axis` goes along the curve and `normal` up.
- **Motor and limits** are in meters from the curve's first point, and `Position` says where the body is. `WithVelocityMotor` drives it at a speed (negative: back), `WithPositionMotor` takes it to a place, on a closed curve the shorter way round. Without a motor it rolls downhill; `Friction` slows it down. The ends of an open curve stop it, `WithLimits` keeps it on a stretch (a closed curve: also across its start, `WithLimits(-5, 5)`).
- **Derailing.** With a `BreakForce` a cart that takes a bend too fast leaves the track: the rails push with about `mass * speed² / radius`.
- **Moving tracks.** The curve stands where its entity is, or moves with the `Connected` body: rails on the deck of a ship are a `Spline` on the ship and `connected: ship`. Points and entity may change during play (`Splines.SetPoints`): what rides on the curve stays on it.
- **The curve** goes through every point by itself, or as its `Kind` says: with handles, straight, or near the points and smoother (see [curves in space](scripting.md)). `Closed` joins the last point to the first. Its up is as close to the entity's Y as the curve allows, and `Roll` banks it at a point. For loops set `CarryUp`: up is then carried along the curve and is upside down at the top. A loop that ends beside where it began may leave the curve leaning a little; the `Roll` of the points behind it straightens it.
- **Any number of points.** One component holds 32; [Splines](api:Splines) and the editor put more on further entities linked by `Next`. A copy of such an entity made by hand shares them with the original. `Splines.Destroy` removes them all.
- **Along the curve.** `Splines.Length`, `Splines.Place` (position and rotation some meters along) and `Splines.Closest` work on the server and on clients: put sleepers and pylons along a track, run a camera on a dolly, measure how far a cart is from the station.
- **Network.** The joint runs on the server, and clients see the body move through its Transform like any other body, so a cart costs no more than a crate that rolls. The curve itself is sent once to a client that comes near its entity (about half a kilobyte per 32 points, more with handles), and not at all when the entity is `Static`: then clients load it with the scene. Clients that draw something along a long track from far away need `AlwaysRelevant` on its entity.

In the editor: Entity → Spline makes a curve, and the **Curve points** tool of the scene view's palette edits its points ([the editor](editor.md)). The inspector of a Path joint picks the curve, slides the body along it (*Place*) and turns it to look along it. The scene view shows the stretch between its limits and where a position motor takes it. AI assistants use the MCP tools `spline_set` and `physics_add_joint`. The **Rides** sample has a mine cart, a lift and a cable car.

### Joints in the editor

Add Component → Physics → Joint. The inspector shows only the fields the type uses (angles in degrees), lists the scene's bodies under *Body* (this entity's own by default) and *Connected to*, and shows the free and the motor-driven axes of a six-degrees-of-freedom joint as checkboxes. The scene view draws a selected joint, and the joints on a selected body (all joints while *Show all colliders* is on): its anchor, its axis with the range the limits allow (an arc for a hinge, a bar for a slider, the cone of a cone joint, the frame of a six-degrees-of-freedom joint), a pulley's rope and a line to what it is connected to. AI assistants use the MCP tool `physics_add_joint`. The **Joints** sample has a door, a drawer, a chain and a breaking weld.

## Vehicles

A vehicle is a dynamic body (`Collider` + `RigidBody`) with a [Vehicle](api:Vehicle): engine, gears, steering and brakes. Its wheels are entities with a [VehicleWheel](api:VehicleWheel), attached to it. Forward is -Z. Any number of wheels works; two opposite each other make an axle.

In the editor: put the `Vehicle` on the car's body and press **Add wheels**. Attached entities whose name has "wheel" in it become its wheels (with the radius of their model); without any, four are added at the corners. The front ones steer, the rear ones drive. The scene view shows each wheel and how far its spring lets it move. Make a prefab of it all. The **Test Drive** sample has cars, a motorcycle and a tank to get into, ice, a ramp and a car the server drives.

Whoever owns the vehicle drives it:

```csharp
// Scripts/Server: the player gets into the car
World.SetOwner(car, player);

// Scripts/Client/DriveSystem.cs
public sealed class DriveSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        var move = Input.Action("Player/Move").Vector;
        foreach (var car in World.Query<Vehicle>())
            if (Net.IsMine(car))
                World.Get<Vehicle>(car).SetControls(throttle: move.Y, steer: move.X, handbrake: Input.IsDown(Key.Space) ? 1 : 0);
    }
}
```

- **It reacts at once.** The driver's client simulates its own vehicle from the controls and sends them; the server simulates the same and corrects the client when it was wrong (another player rammed it). No other message is needed, and the server never takes a position from a client.
- **Without an owner** the server's code drives it, with the same `SetControls`: computer drivers, a convoy. When the owner leaves the car (`SetOwner(car, Player.None)`), nobody is on the pedals.
- **Everyone else** sees the body move. Each client turns, steers and springs the wheels by itself, so a wheel costs no traffic. The same goes for everything attached to the vehicle.
- **Who sits in it.** Take the `CharacterController` off the character while it drives and attach it to the car, as the sample does.

### Tuning

| | Fields |
|---|---|
| How fast | `MaxTorque`, `FinalDrive` (larger: more pull, less speed), `Gears`, `FirstGear` and `TopGear`, or every gear in `GearRatios`; `Drag` sets the top speed |
| Which wheels pull | `VehicleWheel.Drive`: 1 on two wheels, or on all four for all-wheel drive; different values split the torque |
| Off-road, rally | `WheelSlipRatio` and `AxleSlipRatio` just above 1 lock the differentials; more `TravelUp` / `TravelDown`, a lower `SpringFrequency` |
| Drifting | less `SideGrip` on the rear wheels, `TractionControl` 0, a strong `HandbrakeTorque` |
| Leaning in bends | `AntiRoll`; `RigidBody.CenterOfMass` with a Y below 0 |
| Never rolling over | `MaxTilt` |
| Steering at speed | `SteerHalfSpeed`; `SteerTime` for keys |
| Shifting by hand | `ManualGears` = 1, then `SetGear(gear, clutch)` |

A wheel stands where it was modeled, whatever the vehicle weighs: `SpringFrequency` and `SpringDamping` say how it moves around that place, so changing the mass does not mean tuning the springs again.

### Motorcycles and tracks

`Vehicle.Type` says what it runs on. Everything above works the same for all of them, with the same `SetControls`; `Vehicle.Motorcycle()` and `Vehicle.Tracked()` in C#, and **Usual values for this type** in the Inspector, give engines and gears that suit them.

- **Motorcycle**: two wheels in line. It leans as far as the bend needs, at most `MaxLean`, and at speed it steers no further than that lean carries. `LeanFrequency` is how quickly it leans. It is held upright while its wheels touch the ground, also when it stands; `Balance` = 0 lets it fall over, for a crash or without a rider. `TractionControl` also eases off when the front wheel lifts under gas or the rear one would under braking: 0 allows wheelies, and falling off.
- **Tracked**: wheels on both sides that turn together, without `MaxSteer`; all of them are driven. It steers by running the inner track slower (`TrackTurn`) and turns on the spot when you steer without gas (`PivotSpeed`). `FinalDrive` counts from the gear box to the wheel with a `Drive` (or the first one on each side); the hand brake works like the foot brake. For a moving belt, shift its texture by `VehicleWheel.Spin * Radius` of a wheel on that side. Give it a mass of a few tons, not 60: very heavy bodies on light ones make the simulation shake.

### Wheels that are bones

A car whose wheels are bones of one skinned model needs no wheel models: give each wheel an entity with a `VehicleWheel` that names the `Vehicle`, the `Bone` and its `Position` in the vehicle. With [me.animation](package:me.animation) the bone then turns, steers and springs, over whatever animation plays.

### Dashboards, sound, smoke

The server adds a [VehicleState](api:VehicleState) to every vehicle, for everyone: speed, turns, gear, brakes. The wheels say how much they `Slip` (locked, spinning) and `Skid` (sideways) and where they touch the ground (`Contact`): emit smoke and leave marks from there.

```csharp
ref var state = ref World.Get<VehicleState>(car);
float kmh = MathF.Abs(state.Speed) * 3.6f, rpm = state.Rpm * World.Get<Vehicle>(car).MaxRpm;
```

### Good to know

- The ground's friction counts for tires only when it is slippery (below 0.2: ice, oil). Asphalt, concrete and grass that you made with frictions above that all give the tires' own `Grip`.
- Cars that hit each other or a crate: the driver sees the crash at once, as their client guesses it, and the server's result a moment later. The difference is blended.
- A `Joint` on the vehicle (a trailer) is simulated on the server only: the driver feels it a moment late, as small corrections.
- The surface speed of a `PhysicsSurface` (a conveyor belt) does not carry wheels.

## Queries: ray, overlap, casts

All of them work on the world whose code is running (server: the real simulation; client: what it sees), take `ignore` (e.g. one's own character) and a layer mask (`null` = all), and skip zones.

| Query | For |
|---|---|
| [Physics.Raycast](api:Physics.Raycast) | aiming, ground checks, line of sight |
| [Physics.RaycastAll](api:Physics.RaycastAll) | everything on the ray, nearest first: bullets that pierce |
| [Physics.SphereCast](api:Physics.SphereCast) | a sphere moved along a ray: a camera that does not go into walls, thick projectiles, sword hits |
| [Physics.OverlapSphere](api:Physics.OverlapSphere) / [OverlapBox](api:Physics.OverlapBox) | "who is here": area attacks, explosions, the area in front of a character |
| [Physics.Cast](api:Physics.Cast) / [CastAll](api:Physics.CastAll) | any [Collider](api:Collider) moved along a ray: is the way free for this capsule; everything a sword swings through |
| [Physics.Overlap](api:Physics.Overlap) | any Collider standing somewhere: does this building fit, is there room to stand up |

```csharp
// the boss's area attack: no allocation, results into a buffer on the stack, entities in order (deterministic)
Span<EntityId> near = stackalloc EntityId[32];
int n = Physics.OverlapSphere(bossPosition, 4f, near, ignore: boss, layers: LayerMask.Of(PhysicsLayers.Player));
foreach (var e in near[..n])
    World.Get<Health>(e).Current -= 20;

// a third-person camera with collision (a client system)
if (Physics.SphereCast(head, 0.3f, back, distance, out var hit, ignore: player))
    distance = hit.Distance;   // how far the sphere's center got
```

- `RaycastAll` and `CastAll` give each entity once. With more hits than room you get the nearest ones.
- `Cast`, `CastAll` and `Overlap` take a `Collider` as you would put it on an entity, so `Collider.Capsule(...)` stands on `position`. A `Mesh` moves as its convex hull.
- `OverlapSphere` / `OverlapBox` return how many entities were written into the buffer. If that equals its length, there may have been more.
- Characters are found on the server (they have a body there). On a client, queries do not see its own predicted character.
- A `SphereCast` that starts inside something returns a hit with `Distance = 0`.

## Collision layers

Every [Collider](api:Collider) and [CharacterController](api:CharacterController) has a `Layer` field (0..31, default 0 = *Default*). Layer names and the matrix of who collides with whom are set in Project Settings → **Physics → Collision layers** (saved in `ProjectSettings/Physics.json`: `layers` and the pairs that do *not* collide, `ignoredLayerPairs`). By default everything collides with everything. The inspector shows the `Layer` field as a list of names.

C# gets the names as constants: the generator turns `Physics.json` into the `PhysicsLayers` class (`PhysicsLayers.Player` = the number of the layer *Player*), like `InputActions` and `MapNames`. Renaming a layer in the settings is a compile error wherever the old name was used.

```csharp
World.Add(ghost, new CharacterController { Layer = PhysicsLayers.Ghost });   // passes through what the matrix leaves unticked

// queries take a layer mask (null = all): LayerMask.Of(...), |, With, Without
var solid = LayerMask.All.Without(PhysicsLayers.Ghost);
if (Physics.Raycast(eye, forward, 30f, out var hit, ignore: self, layers: solid)) ...
```

- Bodies and characters on layers that do not collide pass through each other (the player's character in prediction too: the client has the same settings).
- A zone on layer X reports only what collides with X (e.g. a zone on a *PlayerOnly* layer that collides only with *Player* ignores crates).
- A query's mask picks layers regardless of the matrix (a query has no layer of its own).
- Terrains are on layer 0.

## Settings

Project Settings → **Physics**: gravity, simulation rate (collision steps per second, independent of the tick rate), the maximum number of bodies, how hard characters push dynamic bodies, and the collision layers (above).

- **Surfaces.** The friction and restitution of colliders with neither a `RigidBody` nor a `PhysicsSurface`, and the impact speed below which nothing bounces.
- **Sleeping.** How long and how slowly a body has to lie before it falls asleep. 0 s: bodies never sleep.
- **Terrain collision memory.** Per map. A map whose terrains need more has the collision of a terrain in memory only while a character or a moving body is on it or heads there, or a ray, sweep or overlap reaches it; the ones not needed lately are dropped. Queries and movement give the same results as with everything loaded. 0: every terrain is loaded with the map. See [large worlds](package:me.terrain).
- **Collision shape memory.** 256 MB by default, for the whole process. The shapes that *Mesh* and *Convex Hull* colliders make from models are shared and stay in memory after the last body that used them is gone, so that the next one costs nothing. When they take more than this, those that no body uses any more are dropped, the ones not used for the longest time first, and made again when a body needs them. Shapes in use always stay. 0: no limit. "Physics: collision shapes" in the performance statistics (Memory) says what they take.
- **Solver.** Speed and position iterations: more make high stacks and long chains firmer and cost CPU. *Max body pairs* and *Max contacts* follow the number of bodies when 0; raise them for a pile in which everything touches everything.

## Notes

- A body's `Velocity` is written back every tick: read it for effects, set it to throw something.
- `Transform.Scale` scales the collider too (a `Mesh` one as well).
- `LockRotation` keeps a dynamic body upright (e.g. a pushed barrel that must not tip over). `LockAxes` locks any axes.
- The Inspector shows the fields of dynamic bodies only for `Dynamic`, and the scene view draws a moved center of mass, the way a surface carries, and the open side of a one-way platform. The **Fast Bodies and Surfaces** sample shows all of it.
- [Physics.Raycast](api:Physics.Raycast) on the server queries the real simulation; on a client, the colliders that client sees.

## In C++

Joints are the `me::Joint` component (`me/physics/PhysicsComponents.h`); `JoltPhysicsWorld::jointCount()` says how many are simulated now. Other native packages reach the simulation through `me::PhysicsWorld` (`me/physics/PhysicsWorld.h`): `MapInstance::physics()` returns the world's physics (or null with this package off), with queries, pushes, the state of a body and the character movement step used by prediction.

The step's `MoveIntent` may carry a `MoveDrive`: movement that replaces walking (`Horizontal`, a velocity in x/z plus `control` × the walking wish) or falling (`Vertical`: no gravity), an impulse (`Impulse`: the velocity is set or gets it added; half a step of gravity follows it, so a launch of v reaches exactly v²/2g), a gravity scale and `NoJump`. [Actions](package:me.actions) fills it from an action's root motion (`rootMotion.drive`), the same on the server and in the owner's prediction.
