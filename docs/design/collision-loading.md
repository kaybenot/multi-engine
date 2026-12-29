# Collision shapes made in the background

A game that builds its world around the players adds ground while they move. The shape of a mesh collider is made from its
collision file (`Library/Imported/<id>.col`), and the tick that first saw the collider read the file and built Jolt's tree of
triangles before it went on. This note covers how that work leaves the tick. Package `me.physics`.

## What was measured

An endless road whose ground is made while driving, 45 s: 28 frames in which physics took more than 2 ms, every one of them at a
new piece of ground, 6.4 ms on average and 11.6 ms at most. Nothing else in physics came near.

## Approaches

- **Every mesh collider in the background.** No setup, but existing games count on a collider that is there after one tick: a
  ray in the next tick, a spawn on a new platform, a test.
- **Load when something comes near**, as terrains do with a memory limit ([terrain streaming](terrain-streaming.md)). Queries load
  what they reach, so they would bring the hitch back at every long ray, and the body count would depend on where players look.
- **A field of the collider, and preloading** (chosen). `Collider.background` = 1 says that the body may come later.
  `Physics.Preload` serves games that know what comes next, with or without the field.

## Design

- The triangle mesh, the convex hull and the box around the vertices of a collision file are three assets of the `AssetManager`.
  The box needs only the head of the file and its vertices, so it is known long before the shape.
- `JoltPhysicsWorld::sync` asks for all three when it sees a collider with the field and no body. While the shape loads there is
  no body: nothing collides with it, and queries do not find it.
- **Who cannot wait.** Characters and simulated bodies that are awake, each with a margin of 2 m and what it passes in a quarter
  of a second. If one of them touches the box of a missing shape, it gets collision in this tick, several shapes on all cores:
  a part of a large mesh ([below](#parts-of-a-mesh)), otherwise the whole shape.
- **When the box is not known.** It is read at once for an entity within 64 m of something that moves, which is cheap. A mesh that
  reaches further from its entity is found in the next sync: then boxes within 512 m are read.
- A body whose mesh, layer or kind of motion changes keeps what it has until the new shape is there. A dynamic body
  does not exist until then, so it does not fall. A zone reports nothing.
- With several colliders on one body the field of one is enough: the body comes as a whole.
- The field is replicated. Each side waits for what is near its own characters, so a client's prediction finds the same ground.

## Parts of a mesh

The first version made the whole shape as soon as something touched its box. In an endless world that is nearly always the case: the
pieces of ground overlap or are much larger than what drives on them, so each new one already had the car in its box. The Road's
pieces (256 m, 8,192 triangles) cost the tick 7 to 11 ms on a desktop PC, every few seconds of driving, although the car touches a
few dozen of the triangles.

- `cutMeshShape()` reads the collision file and makes a shape of the triangles in the boxes of what moves there, each 8 m larger
  than needed now. The body gets it in the same tick. They are the same triangles as in the whole shape, so what is on them moves
  as it would there.
- What leaves its boxes before the whole shape is ready gets the next part.
- When the whole shape is ready the body changes to it. The body, its joints and contacts stay, and no collision events are sent.
- No triangles near: no body, and nothing is made. The boxes are remembered, so the file is not read again every tick.
- Meshes of up to 1,024 triangles, convex hulls, bodies of several colliders, and parts that would hold more than half of the
  triangles are made whole, as before.

| A tick in which a mesh of 20,000 triangles appears under a rolling ball | at most |
|---|---|
| without the field | 15 to 18 ms |
| with it, the whole shape at once (the first version) | 18 to 23 ms |
| with it, a part first | 0.9 to 1.8 ms |

(Build machine: a cloud CPU with 4 threads, five runs, other work on one of them. `collider_loading_tests` prints these numbers.)

Considered and dropped: letting what stands on other ground wait a few ticks (a wall in the new piece would come late), and a shape
that is built faster but collides slower (Jolt's `FavorBuildSpeed`: only a third less time).

A tick that does wait for a load on another thread (`AssetManager::loadNow`) is now woken when it ends. Before it slept in steps of
0.2 ms, which Windows rounds up to one or more milliseconds.

## Limits

- A ray through a shape that is not ready passes, except where a part of it is there. Geometry that must stop bullets the moment it
  appears should be preloaded, or not use the field.
- A shape that was preloaded and that nobody uses may be dropped again when shapes take too much memory.
- Without threads (the web build) shapes are made where they are asked for, as before.
