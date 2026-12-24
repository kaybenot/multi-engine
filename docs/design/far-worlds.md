# Worlds hundreds of kilometers wide

The last part of [endless terrain](terrain-streaming.md): things far from the origin move, collide, are sent and are drawn as
exactly as near it. Touches the core (`WorldPosition` in `me/core/Types.h`), C# and every package that keeps a place in the
world.

## The problem

A 32-bit float has steps of 1 mm at 16 km, 8 mm at 100 km and 6 cm at 1000 km. A character that walks at 1 m/s moves 17 mm in a
frame: at 1000 km it stands still or jumps. Cloth, foot placement and stacks of boxes break much earlier. The renderer
subtracted the camera's place, but from positions that were already rounded.

## Approaches

| | Why not |
|---|---|
| Moving the origin with the player | One server has players in many places at once. Each client would have its own origin, prediction would have to convert, and every position a game keeps would silently be wrong after a move |
| A cell number and a local position | Exact, but every subtraction, comparison and assignment in games has to know the cells |
| `double` x, y, z in `Transform` | Every C# game does `Vector3 p = t.Position` and `t.Position.Y += 1f`. With doubles `ref float`, `Position.X = f` in generated code and saved component layouts change; nearly every line of every game would be touched |
| **Floats plus what rounding left out** (chosen) | The first 12 bytes are what they always were. Code that does not care keeps working and is off by half a step of a float at most |

## Design

`WorldPosition` is `x, y, z` and `rest`, 24 bytes. The exact place is their sum: about 48 bits, a nanometer at 1000 km.

- Adding a step and subtracting two places go through doubles. The difference is a `Vec3`, and so are all short-range
  calculations: they happen relative to something near (the body, the blast, the camera, the terrain's corner).
- Code may write `x` on its own. A `rest` longer than half a step of the float cannot belong to it and counts as zero.
  What this cannot see: writing another `x` of the same size leaves the old rest, at most half a step (what a float would be off by).
- **Physics** is Jolt with double precision positions (`ME_PHYSICS_DOUBLE_PRECISION`, on by default).
- **Network:** positions are quantized from the exact value, with up to 48 bits per axis. World size and precision are still
  project settings, and the defaults still take 24 bits. Snapshots, history, interpolation and prediction keep the exact place.
- **Scenes** write a longer number only where the rest matters (0.01 mm), so existing files do not change.
- **Drawing:** what is drawn is placed relative to the camera from the exact places.
- **Packages** that keep places in the world do so exactly: soft bodies, terrain and digging, water, sound, projectiles, actions,
  interactions, hit capsules, agents, ragdolls.
- **C#:** `Transform.Position` is a `WorldPosition` that converts to and from `Vector3`. The native API passes six floats
  (version 33). Compiled packages have to be built again.

`distanceSq` takes places and vectors in any mix. The mixed one is a template so that `distanceSq(position, {1, 2, 3})` has
one meaning.

### Visual effects

The GPU has no doubles to rely on, and particles have to stay where they are while the camera travels. So every playing effect has
an **anchor**: a multiple of 1024 m next to it, zero for effects near the origin. Its transform, particles and trails count
from there.

- The anchor and the render origin are both whole meters, so their difference is exact, and shaders add it when they draw.
- An effect that gets more than 1024 m away from its anchor takes the next one. The update pass of that frame moves its particles
  and trails over.
- Values of a graph in world space are absolute, as before: nodes convert from and to the anchor.
- Noise is read at a place that does not depend on the anchor. It repeats every 8192 m, so its coordinates stay exact too.
- Lights of particles are in render space. With two views of a frame the second moves them to its own render origin.
- The random numbers of an effect with a seed depend on how many frames it has played, not on the frame number of the renderer: it
  plays the same way each time.

### Navigation

Detour does its geometry in floats, and paths, corridors and links go from tile to tile, so the coordinates of a tile cannot be
relative to that tile without changing all of it.

| | Why not |
|---|---|
| One origin per mesh | A server's players are in many places, and tiles made while playing are where they are |
| One mesh per region | Paths, corridors and the flow field would have to cross from mesh to mesh |
| **Detour in doubles** (chosen) | It is plain C++ with `float` written out. CMake makes a copy with `double` when it configures the engine, so the source stays the pinned download and an upgrade needs no merging |

- Recast (voxels, contours, polygons) stays in floats: a tile is built relative to its corner and moved to its place at the end.
  The same ground gives the same tile anywhere.
- Queries, corridors, the graph for long ways, carving, links, destinations and events take and give a `WorldPosition`.
- Files of tiles have version 2. Version 1 is still read, and converted while loading. The next bake writes all tiles again.

## What stays in floats

- What a VFX graph calculates with a position in the world (a *World* space input, *Get Attribute: Position* in a world space system):
  steps of 8 mm at 100 km, 6 cm at 1000 km. Particles that only move, turn and collide are exact.
- Editor overlays, gizmos and picking, and pointing at UI on meshes.
- World-space anchors of joints and pulleys, points in events (`CollisionStarted.Point`), and the `out Vector3` overloads kept
  for source compatibility.
- What the editor bakes into terrain files (roads, rivers and other volumes, brushes).
- Where wind and ocean noise is sampled.

## Cost

Measured on 4 cores (-O1), against the same engine with float positions:

| | Floats | Exact |
|---|---|---|
| `Transform` | 40 bytes | 52 bytes |
| Physics step, 3000 boxes in a pile (three runs) | 7.5 to 7.7 ms | 7.6 to 8.1 ms |
| A raycast into them | 0.54 µs | 0.68 µs |

The server tick of the crowd test (300 NPCs) takes the same time within the noise of the runs.

Navigation in doubles (`navigation_bench --scene open1k --agents 1000 --threads 1`, -O2, the fastest of five runs each):

| | Floats | Exact |
|---|---|---|
| Tick, 1000 agents, one thread | 2.40 ms | 2.65 ms |
| Plan over the graph (250 m and more) | 0.091 ms | 0.103 ms |
| Mesh of 1 km² in memory | 1.7 MB | 2.1 MB |

Particles cost the same: an anchor is three additions per vertex.

With the default world size nothing changes on the network: that test sends the same number of bytes. A world of ±1000 km at 2 mm takes 30 bits per axis instead of 24.

## Tests

The same scene is run at the origin and far away and compared: physics (up to 14 000 km), cloth, a whole session with prediction
at 1200 km, an agent that walks 5 mm in a tick at 100 km, terrain made at 1200 km with its collision, scene files and the
network encoding, and pictures at 50 km. A navigation mesh baked 1000 km away has the same polygons, and agents that go around an
obstacle and over a link there take the same steps. Effects 1000 km away are compared as pictures, and so is one that changes its anchor
on the way.
