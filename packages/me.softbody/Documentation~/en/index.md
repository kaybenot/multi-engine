# Cloth, ropes and soft bodies

Flags, curtains, capes, ropes, jelly and balloons, simulated by the soft bodies of [Jolt Physics](package:me.physics). One component, [SoftBody](api:SoftBody), makes a sheet of cloth, makes a rope, or turns the entity's `Model` soft; [Wind](api:Wind) blows on all of them.

In the editor: **Entity > Cloth and Ropes** has a cloth, a flag, a rope, jelly, a balloon and wind. The **Cloth and Ropes** sample shows everything on this page.

| `Form` | What it is | Drawn with |
|---|---|---|
| `Cloth` | a sheet of `Width` x `Height` meters, made of `Columns` x `Rows` squares | the material of the entity's `Model` |
| `Rope` | `Length` meters in `Segments` pieces | the material of the entity's `Model` |
| `Model` | the mesh of the entity's `Model`: a closed one is jelly or a balloon, an open one is a cloth of any cut, one with bones is a cape or a skirt | the `Model` as it is |

## Usage example

A red flag on a pole, in the wind:

```csharp
// Scripts/Server/FlagSystem.cs
using System;
using System.Numerics;
using MultiEngine;

namespace MyGame;

public sealed class FlagSystem : ServerSystem
{
    public override void OnStart()
    {
        var flag = World.Create();
        World.Add(flag, new Transform { Position = new Vector3(1, 4, 0) });
        World.Add(flag, new Model { Tint = new Color32(200, 45, 45) });
        World.Add(flag, SoftBody.Cloth(width: 2f, height: 1.2f, SoftBodyPins.Left));

        // blows along its forward axis (-Z): turned here towards +X
        var wind = World.Create();
        World.Add(wind, new Transform { Rotation = Quaternion.CreateFromAxisAngle(Vector3.UnitY, -MathF.PI / 2) });
        World.Add(wind, new Wind { Speed = 8 });
    }
}
```

## Who simulates it

`Simulate` decides, for each soft body:

- **Clients** (the default) is for looks. Every client simulates its own, the server does nothing, and only the component is sent. Two players see different folds.
- **Server** is a part of the game: dynamic bodies rest on it, rays and overlaps find it, zones notice it, and its `Transform` goes where it goes. That Transform is all that is sent. Each client simulates its own copy of the shape and keeps it where the server has it.

The Transform of a soft body on the server is where its undeformed `Model` fits it best. Soft jelly is flat underneath, so the origin of a mesh that starts at its bottom lies a little below the floor (0.1 m for a sphere 1 m wide with a `Firmness` of 0.5, more for a moment when it lands). To place something on a soft body, cast a ray at it instead of adding to its Transform.

Characters push soft bodies and are never stopped by them. Things for looks touch every collider the client knows, its own character too.

Game code pushes them with [SoftBodies.AddImpulse](api:SoftBodies.AddImpulse) and [SoftBodies.Push](api:SoftBodies.Push) (a blast). Those the server simulates also feel `Physics.AddImpulse`, `Physics.AddForce` and `Physics.Explode`. Both `SoftBodies` calls act on the world whose code is running: send an RPC to push the flags and curtains on clients.

## What holds it

- **The entity itself** holds the edges, corners or ends in `Pins`. Move the entity, or attach it to something with an `Attachment` (a bone of a character too), and the rest follows.
- **Another entity**, `Attached`, holds those in `AttachedPins`, at `AttachedOffset` from its middle: the second post of a rope, the hand that pulls a curtain.
- **Painted points**: select the cloth or model and choose **Paint What Is Held** in the Inspector or in the Scene view's palette. *Hold* fixes points, *Free* lets them go (also Shift with any brush), and *Reach* says how many meters they may move from where the model has them. The result is a `.softbody` file, which other entities with the same model can share.

A rope does not carry anything. Put a `Joint` of type *Distance* between the same two entities to carry the weight, and let the rope show it.

### A cape

1. Import the character with the cape as a mesh of its own that has the same bones, and attach it to the character as its clothes are.
2. Add a `SoftBody` with `Form` = *Model*. It follows the bones as before, because nothing is painted free yet.
3. Paint: *Hold* along the shoulders, then **Reach by Distance**, which lets every other point move farther the farther it is from a held one.

It lies on the body when the character has hit capsules ([Animation](package:me.animation)): the cape collides with them and not with the character's walking capsule.

## Material

| Field | |
|---|---|
| `Mass` | kg, the whole of it |
| `Stretch`, `Shear`, `Bend` | how much it gives, 0 to 1: canvas is `0, 0.1, 0.5`; silk `0, 0.3, 1`; rubber `0.6, 0.6, 0.7` |
| `MaxStretch` | no point gets farther from what holds it than this many times its distance at rest |
| `Firmness` | closed models: how strongly they go back to their shape (0 = a bag, 0.5 = jelly, 1 = hard rubber) |
| `Pressure` | closed models: pascals inside at the size at rest. A balloon needs a little `Firmness` too, to unfold when it is filled again |
| `Wobble` | closed models: about how many seconds they wobble after a hit |
| `AirDrag` | how much air and wind move it |
| `Thickness` | meters its points keep from what they touch |
| `Iterations` | work of the solver per step: more is stiffer. A high pressure adds what it needs by itself |

## Cost

The work grows with the number of points that move. A cloth of 25 x 15 squares is cheap; a few thousand points are fine; for a detailed model, paint only the part that has to move free. Bodies that have come to rest cost almost nothing, but something in the wind never rests.

**Project Settings > Soft Bodies** has the steps per second on clients (60), the most steps in one frame, and how fast a client's copy follows the server. The server steps soft bodies with its physics.

The Profiler shows the clients' simulation as *Physics: soft bodies*.

## Good to know

- Soft bodies do not touch each other or themselves.
- Belts and one-way surfaces (`PhysicsSurface`) do not move or let through soft bodies, and collision events do not report them. Zones do.
- Only their points collide, not the squares between them: something thin can pass through a coarse cloth. More `Columns` and `Rows` or a larger `Thickness` help.
- A cloth lies at its place at rest when it appears and falls into its folds in the first second.
- Hair: a mesh or cards with bones, held at the roots and free at the tips, works like a cape.
