# Physics (Jolt)

Rigid bodies, collisions and walking characters, simulated by [Jolt Physics](https://github.com/jrouwe/JoltPhysics) on the server. The components are the source of truth: you describe what an entity *is* with [Collider](api:Collider), [RigidBody](api:RigidBody) and [CharacterController](api:CharacterController); every tick the package creates, updates and removes Jolt bodies to match them and writes the results back into `Transform`, which replicates to clients like any other component. Game code never sees Jolt types.

| Component | Makes the entity |
|---|---|
| [Collider](api:Collider) alone | a static obstacle (walls, ground, trees) |
| Collider + [RigidBody](api:RigidBody) `Dynamic` | fall, collide, get pushed (crates, barrels, ragdoll parts) |
| Collider + RigidBody `Kinematic` | move only when game code moves its Transform, pushing dynamic bodies (doors, platforms) |
| [CharacterController](api:CharacterController) | walk: slopes, steps, gravity, jumping; a player's character is predicted on its client |
| Collider + RigidBody + [Joint](api:Joint) | hang on another body or on the world: a door on a hinge, a drawer on a slider, a rope, a weld |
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

## Colliding as the model looks (Mesh)

The `Mesh` shape collides with the model's own triangles instead of a box around it. A character then walks up stairs, ramps and arches exactly as they look. The triangles are in a collision file, `Library/Imported/<id>.col`, which the importers write: the [Modeler](package:me.modeler) for every graybox shape (new shapes get such a collider by themselves) and model import for models without a skeleton. The dedicated server gets it too, even though it has no `.mesh` files.

```csharp
World.Add(stairs, Collider.FromMesh());          // the triangles of this entity's Model
World.Add(rock, Collider.FromMesh(rockModel));   // the triangles of another model
```

- Static colliders (no `RigidBody`, or `Static`) and kinematic ones collide exactly. Dynamic bodies collide with the mesh's convex hull, because Jolt does not simulate concave meshes.
- `Transform.Scale` scales the mesh, and `Center` is not used.
- A model without a collision file (imported before this version) collides as a 1 m cube until you reimport it. The Inspector then says what to do.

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
- **Motor.** Hinges and sliders: `WithVelocityMotor` keeps them turning (rad/s) or sliding (m/s), `WithPositionMotor` takes them to an angle or position and holds it there. `MotorStrength` is the motor's maximum torque (N·m) or force (N), 1000 by default: a weaker motor can be pushed back by players and crates. `Friction` makes a joint without a motor stiff. Change `Motor`, `MotorTarget`, the limits or the spring at any time: the joint follows without being made again.
- **Breaking.** With `BreakForce` (N) or `BreakTorque` (N·m), a joint that has to hold more breaks: `Broken` becomes 1 and the server emits [JointBroken](api:JointBroken). Set `Broken` back to 0 to join the bodies again where they are then.
- **Collisions.** Joined bodies pass through each other (a door and its frame, the links of a chain), unless `CollideConnected` = 1.
- **Reading it.** The server writes `Position`: the hinge's angle, the slider's position or the distance's length. Read it to know whether a door is open.
- **One joint per entity.** A chain is one joint per link, each connected to the link before. A body made again (its collider edited during play) keeps its joint and its start pose.
- **Prefabs.** `Connected` pointing to another entity of the same prefab is pointed to the new entity when the prefab is placed or spawned.

In the editor: Add Component → Physics → Joint. The inspector shows only the fields the type uses and lists the scene's bodies under *Connected to*. The scene view draws a selected joint (all joints while *Show all colliders* is on): its anchor, its axis with the range the limits allow (an arc for a hinge, a bar for a slider) and a line to what it is connected to. AI assistants use the MCP tool `physics_add_joint`. The **Joints** sample has a door, a drawer, a chain and a breaking weld.

## Queries: ray, overlap, sphere cast

All of them work on the world whose code is running (server: the real simulation; client: what it sees), take `ignore` (e.g. one's own character) and a layer mask (`null` = all), and skip zones.

| Query | For |
|---|---|
| [Physics.Raycast](api:Physics.Raycast) | aiming, ground checks, line of sight |
| [Physics.SphereCast](api:Physics.SphereCast) | a sphere moved along a ray: a camera that does not go into walls, thick projectiles, sword hits |
| [Physics.OverlapSphere](api:Physics.OverlapSphere) / [OverlapBox](api:Physics.OverlapBox) | "who is here": area attacks, explosions, the area in front of a character |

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

## Notes

- A body's `Velocity` is written back every tick: read it for effects, set it to throw something.
- `Transform.Scale` scales the collider too (a `Mesh` one as well).
- `LockRotation` keeps a dynamic body upright (e.g. a pushed barrel that must not tip over).
- [Physics.Raycast](api:Physics.Raycast) on the server queries the real simulation; on a client, the colliders that client sees.

## In C++

Joints are the `me::Joint` component (`me/physics/PhysicsComponents.h`); `JoltPhysicsWorld::jointCount()` says how many are simulated now. Other native packages reach the simulation through `me::PhysicsWorld` (`me/physics/PhysicsWorld.h`): `MapInstance::physics()` returns the world's physics (or null with this package off), with raycasts, impulses and the character movement step used by prediction.

The step's `MoveIntent` may carry a `MoveDrive`: movement that replaces walking (`Horizontal`, a velocity in x/z plus `control` × the walking wish) or falling (`Vertical`: no gravity), an impulse (`Impulse`: the velocity is set or gets it added; half a step of gravity follows it, so a launch of v reaches exactly v²/2g), a gravity scale and `NoJump`. [Actions](package:me.actions) fills it from an action's root motion (`rootMotion.drive`), the same on the server and in the owner's prediction.
