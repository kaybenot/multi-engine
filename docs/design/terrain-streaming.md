# Worlds of many terrains

A world larger than one terrain is made of terrains side by side. This note covers what makes any number of them work: data,
drawing and collision that follow what is near, not how large the world is. It is the first of four parts of "endless terrain"
(next: foliage, generating and changing terrain while playing, distances beyond the precision of 32-bit positions).
Packages `me.terrain` and `me.physics`. Status: **implemented 2026-12-23**.

## What was missing

- Every terrain of a map was loaded whole when the map started, on the client and on the server.
- The renderer uploaded every terrain to the GPU before it looked at which are in view (24 MB of maps for 1025 samples a side,
  so 6 GB for 16 x 16 km), and stopped drawing after 64.
- `Terrain.Sample` looked at every terrain of the world: 0.2 µs with one, 68 µs with 1024.
- Physics made a height field of every terrain at the first step.
- The editor asked for the data of every terrain several times a frame.
- On the way: a paint resolution of 8192, which the editor offers, was saved but could not be loaded again.

## Approaches

- **One virtual terrain with a clipmap or virtual textures.** One draw and constant memory, but a different asset, editor and
  physics from the terrains that exist, and generated or sculpted tiles would have to be stitched into it.
- **Unloading entities far away** (the maps' cell streaming). Works already for things in the world, but the ground must be
  visible to the horizon, and the server needs it wherever a player or a body is.
- **Terrains stay entities; their data streams** (chosen). A scene of a thousand terrain entities is small. What is large is
  their data, and each user (drawing, collision, queries, editing) needs another part of it.

## Listing terrains without their data

`me/terrain/TerrainTiles.h`: `terrainTiles(world)` gives entity, place, size and height range, read from the head of the file.
`terrainTileAt(world, x, z)` uses an index per world and thread (a grid as coarse as the largest terrain) that checks itself
against the world, so entities that come, go or move are seen at once. `sampleTerrain` and `raycastTerrain` use it and load
only the terrain they look at; near an edge the neighbor is read ahead.

## Coarser copies

`TerrainData::lod(level)` has every 2^level-th sample, exactly, and the painted weights averaged, down to 129 samples a side.
`TerrainStore::save` writes them next to the collision file (`Library/Imported/<id>.<level>.tlod`, final layers only). All copies
of a terrain are rounded within the same height range, so a height that two copies share is the same number.

That makes cracks impossible by construction: the CDLOD geometry of a terrain at level *k* only reads every 2^k-th sample, so
copy *k* gives the same vertices as the whole terrain wherever the geometry is at level *k* or coarser. The renderer uses a copy
only at such distances: from *full detail distance* x 2^(k-1), and never nearer than where geometry level *k* begins. What does
change is the normal map (from the samples of the copy), at a distance where a texel is far below a pixel.

Files that are missing or older than the terrain (a fresh clone, a pull, a project of an older engine) are made in the
background when a scene opens, and before a game is built. A terrain without copies is drawn from all of its data, as before.

## Drawing

Per frame `TerrainRenderer::prepare` lists the terrains in view (or in a shadow cascade), nearest first, and picks a copy for each:

1. The one for its distance, if it is on the GPU. A finer one that is there is kept up to 15 % farther (no loading back and forth).
2. Otherwise it is asked for (`AssetManager`, a background job) and goes up in rows, within a budget per frame (8 MB) shared
   by all terrains; meanwhile the nearest other copy is drawn.
3. If there is none, the coarsest one is loaded at once (about 1 ms): a hole in the world is worse than a long frame. After
   100 ms of that in one frame the farthest terrains wait for the next.

Heights are rounded to 1/65535 of the range of their own file, so the edges of neighbors can be a millimeter apart, and now and then a
single pixel showed what is behind. The vertex shader lets the edge of a terrain reach half a pixel over its neighbor.

Terrains around the camera that are not in view stay ready, and the coarsest copies of the others are kept in memory, for when it
turns. Only the painted planes that are used go to the GPU (4 layers each); before, all four did. What was not drawn for 600 frames is
freed. What a brush changes still goes up in the same frame.

`RenderStats::terrainsLoading` and `terrainBytes` show it.

The renderer holds the data of the terrains it draws. When one leaves the view its maps stay for a while (600 frames), its data is
up to the memory limit; read again from the same file, the maps are used on.

## Collision

`packages/me.physics/src/TerrainBodies.*`. If the shapes of all terrains of a map fit into
`PhysicsSettings::terrainCollisionMemory` (256 MB; 0: no limit), they are loaded with the map as before. Otherwise a terrain has
a body only while something needs it:

- **Characters and awake bodies**: what is under them and where they go within the step is loaded before the step; what they reach within
  3 s (at least 48 m around) is asked for in the background, so normally nothing waits.
- **Queries**: an overlap loads what its box touches. Rays and sweeps for the nearest hit load terrains in the order they reach
  them and stop at the first hit nearer than the next terrain, so a shot at a wall loads nothing behind it. The collision file's
  header now has the height range (version 2; version 1 is still read), so a level ray over the hills loads nothing at all.
- **Sleeping bodies** need nothing: the ground returns before the step in which they wake up. A body that another one wakes in
  the middle of a step falls for the rest of that step (a few millimeters).

Queries of several threads: Jolt lets bodies be added while others look at them, but by reading and writing the same memory without
a lock. A query holds a shared lock while it looks at the bodies, and the one that adds a terrain waits for them (the file is read
before that).

Terrains needed at once by many bodies (objects spawned all over the map in one step) are read on all cores.

Over the limit, terrains not needed for 5 s go, the longest unused first; bodies sleeping on them are not woken. Game code sees no
difference: `terrain_bodies_tests` compares rays, sweeps, overlaps, falling bodies and running characters with a world that has
everything loaded.

## Editor

Tools load only the terrains they touch, and what is only drawn (the outlines of volumes) none at all. Terrains without unsaved
changes that nobody asked for in 20 s are let go of, and sooner while they take more than *Memory for unused terrains*: also in play
mode, where a camera that flies fast passes gigabytes of them. As long as the coarser copies of a project are still being made, whole
terrains are drawn in their place, read in the background. Material rules that read generator masks are baked into the paint, so changing them still goes
through every terrain that uses the material.

## Measured

Container (4 cores, software Vulkan), terrains of 1025 samples unless noted:

| | before | now |
|---|---|---|
| `SampleHeight` with 1 / 16 / 256 / 1024 terrains | 0.17 / 1.15 / 16 / 68 µs | 0.26 / 0.31 / 0.35 / 0.40 µs |
| loading a terrain (normals and curvature on all cores) | 46 ms | 15 ms |
| maps on the GPU, 144 terrains of 513 samples (12 x 12 km), 100 in view, full detail to 700 m | 227 MB | 23 MB |
| the same picture, pixels that differ | | 0.00 % |

On a GeForce RTX 3070, flying over the terrains: median frame 6.1 ms, 99th percentile about 10 ms.

## Open

- The depth buffer: with a far clip of tens of kilometers distant surfaces flicker (standard depth). Reversed depth comes next.
- The navigation mesh is baked for the whole map and loaded whole on the server.
