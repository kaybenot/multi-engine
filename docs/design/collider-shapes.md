# Collision shapes and bodies made of several colliders

Status: done (me.physics). Builds on [physics bodies](physics-bodies.md); the pattern comes from [physics joints](physics-joints.md).

Before this, an entity collided as one box, sphere, capsule or mesh. A barrel was a box or a capsule, a table was one block, and anything concave that moved became its convex hull. Now there are more shapes, a shape can be turned, and one body can have any number of them.

## Decision

- `Collider.shape` gets Cylinder, ConvexHull, TaperedCapsule, TaperedCylinder and Plane; `Collider` gets `rotation` and `topRadius`.
- One more shape of a body is a `Collider` on an entity of its own that names the body in **`Collider.body`**, exactly as `Joint.body` puts a second joint on a body.
- Physics makes one Jolt compound of them; every hit says which entity's collider it was (`RaycastHit::part`).

### Approaches considered for several colliders

| Approach | Why (not) |
|---|---|
| An array of shapes inside `Collider` | Components are flat structs, described field by field for replication, scenes, prefabs and C#. An array means a fixed maximum (a hard limit) or a new kind of field in all of them. |
| A compound asset (a `.collider` file) | Shared and compact, but nothing can change one shape at run time, a hit cannot name an entity, and every table needs a file. |
| Every collider attached (`Attachment`) to a RigidBody joins it | Changes what existing scenes mean: a shield or a sword attached to somebody has its own body today. It also leaves out shapes without an attachment. |
| **`Collider.body`** | Explicit, works with prefabs, undo, replication and C# as they are, and a shape can carry a model, a surface or game data. Costs an entity per shape. |

## How it works

`me/physics/ColliderParts.h` (core, header only) answers three questions for physics, the navigation bake and the editor, so they cannot disagree:

- **Which body.** `Collider.body`, followed to the end; a shape of a shape belongs to the same body. A circle, or a body that is gone, gives nothing.
- **Where.** With an `Attachment` chain to the entity it names: there. Otherwise in that entity's space, by `center` and `rotation` only.
- **How large.** `measureCollider`: sizes times the shape's own `Transform.scale`, measured along the shape's turned axes (exact for quarter turns).

A body needs no Collider of its own. Its layer, `trigger`, `ignore` and mass are its own ones, because Jolt has them per body; a body without a Collider takes the layer of its first shape. A zone that is a shape of a solid body stays a zone of its own.

**Shapes change in place.** The physics world used to make the body again when its collider changed. It now swaps the shape of the living body (`BodyInterface::SetShape`): its speed and body id stay, mass and inertia are worked out again (`applyMass`), and joints are made again from the frames kept since they were first joined. When shapes only move within the body (a turret on a tank), the compound becomes a `MutableCompoundShape` and only its places change. The center of mass then stays where it was: a turning turret must not make the tank jump. Adding, removing or resizing a shape does work it out again.

**Surfaces.** A shape with a `PhysicsSurface` uses its own friction, bounce, belt and one-way direction in place of the body's, through the contact listener. The one exception is the speed at which a belt carries a walking character: Jolt asks for it per body, so only the body's own surface counts.

**Clients** get the same components, so prediction collides with the same compound. Two details came up:

- A shape may have no Transform, and such entities went to every client on the map. They are now sent to the clients that see their body.
- The client used the exact mesh for a dynamic body's Mesh collider, while the server simulated its hull. Both use the hull now.

If a client does not know the body (it stands in another streaming cell), a shape with a Transform stands where it is.

**Cost.** A shape without a Transform is sent once, when the client starts to see it. A shape with a model has a Transform, which is sent while the body moves, like every attached entity's. Syncing 22 000 single-collider bodies takes less time than before (1.9 ms instead of 2.5 ms, median, cloud machine), because a collider is now compared by a faster hash.

**Navigation.** The bake takes every new shape, and the shapes of a body that is marked Static and does not move. The hull comes from a small quickhull in `me/physics/ConvexHull.h`, which the editor's outlines use too; neither links Jolt.

**Editor.** The outline of every shape, an Edit collider tool (dots for sizes, a gizmo for place and rotation), an Add collider button and a list of the body's shapes in the Inspector, and `physics_add_collider` for AI assistants. A shape added in the editor is attached to the body, so it is deleted, copied and saved in a prefab with it.

## What was left out, and why

| Jolt has | Here |
|---|---|
| Layers and mass per body only | The same. A shape that has to collide with other things is a body of its own on a Fixed joint. |
| Density per shape | No. The mass comes from the volume of all shapes or from `RigidBody.mass`; `RigidBody.centerOfMass` moves its center. |
| Convex decomposition (it has none) | A concave model that moves needs several colliders placed by hand. Automatic decomposition needs another library (V-HACD, CoACD) at import and is a feature of its own. |
| Height field | Terrains have it already. |
| Triangle, empty shape, scaled and offset shapes | Used inside, nothing a game would pick. |
| Plane on moving bodies | Jolt only allows planes on static bodies. A moving body gets a thin box, and the Inspector says so. |

## Tests

`tests/collider_tests.cpp` (`engine_tests --only collider`): every shape, scale and rotation, bodies of several shapes, moving, resizing and removing them, zones, joints that survive, replication and relevance. `physics_tests --only "several colliders"`: surfaces per shape, center of mass, waking up. `navigation_tests`: the bake of every shape and the hull.
