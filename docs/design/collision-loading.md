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
  of a second. If one of them touches the box of a missing shape, the shape is made in this tick, several of them on all cores.
- **When the box is not known.** It is read at once for an entity within 64 m of something that moves, which is cheap. A mesh that
  reaches further from its entity is found in the next sync: then boxes within 512 m are read.
- A body whose mesh, layer or kind of motion changes keeps what it has until the new shape is there. A dynamic body
  does not exist until then, so it does not fall. A zone reports nothing.
- With several colliders on one body the field of one is enough: the body comes as a whole.
- The field is replicated. Each side waits for what is near its own characters, so a client's prediction finds the same ground.

## Limits

- A ray through a shape that is not ready passes. Geometry that must stop bullets the moment it appears should be preloaded, or
  not use the field.
- A shape that was preloaded and that nobody uses may be dropped again when shapes take too much memory.
- Without threads (the web build) shapes are made where they are asked for, as before.
