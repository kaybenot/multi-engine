# Audio, stage 6: acoustic probes along the navigation mesh

Design note of the last open point of roadmap item 11, after [audio-stage5.md](audio-stage5.md) (probes placed by hand, baked
reflections).

## 1. Decisions

| Part | Decision | Why |
|---|---|---|
| Choosing it | *Probes* in the inspector of an `AcousticProbes` volume: *On every floor*, *Along the navigation mesh*, *Only placed by hand*; a new flag (`Navigation`) in the component | The three exclude each other; the component's layout and old scenes stay |
| Default | *On every floor*, as before | A project may have no navigation mesh |
| What the probes promise | Every place on the mesh reaches a probe in a straight line; probes that reach each other lead everywhere one can walk to | Those are what the reverb and the paths need |
| Which agent types | All, the tallest first; a smaller one adds only what the taller ones do not reach | No setting to get wrong, and a crawl space has probes that fit into it |
| How the packages meet | `WalkableGround` in the core: the editor part of me.navigation sets the source, me.audio asks | Neither depends on the other, like static colliders and the physics |
| The bake | The probes are placed by me.audio and go in like those placed by hand | The spatializer, the file and the tiles did not change, nor did the package ABI |

## 2. Approaches considered

- **A grid over the mesh, no more**: open ground is fine, but a door narrower than the spacing gets a probe only by luck, and
  without one the rooms on its two sides have no path between them.
- **The corners and middles of the mesh's polygons**: polygons are as large as the ground allows, so a hall gets one probe and
  the ground around a pillar ten.
- **Detecting doors** (short edges between polygons): the borders of tiles and the cuts around obstacles look the same.
- **me.navigation as an editor dependency of me.audio**: a project without navigation would have to have it.

## 3. Design

`acousticProbesOnGround()` (`me/audio/AcousticGround.h`) runs at the start of the bake, on its thread, in two passes:

1. *A grid* of the volume's spacing over every polygon, along the volume's axes. On open ground nothing else is needed: no
   place is farther than 0.71 spacings from the nearest probe.
2. *The ways of every polygon*: from its middle to its corners and to the edges it shares with its neighbours, looked at every
   half spacing. A probe goes where none is reached in a straight line within 0.8 spacings, and where the probes reached from
   two places next to each other do not lead to each other yet. Polygons are convex, so these ways never leave the mesh, and
   both neighbours look at the middle of the edge they share: whatever is connected on the mesh ends up connected by probes.

"In a straight line" is a walk over the mesh (Detour's `raycast`), which ends at the same height: a probe on the floor above
does not count. Which probes lead to each other is kept as sets that are merged when a probe is added.

A probe is `height` above the ground, or as high as the agent type is tall. Its radius is the spacing, as on the floors.

In the editor the mesh is the one on disk of the scene's map, so all cells of a streaming map have probes, open or not. The
inspector says when there is none and when it is out of date.

## 4. Measurements

The house of the tests (16 x 8 m, two rooms, a corridor, a table, a closed closet) baked in the editor, reverb and paths,
2 m apart: 29 probes and 279 KB along the mesh, 45 probes and 428 KB on every floor (some of them in the closet, over the
table and at the walls).

Placing them takes no time next to the bake: a yard of 120 x 120 m with 160 obstacles, 3 m apart, 1476 probes in 9 ms
(Release, GCC, a cloud machine).

## 5. Tests

`probe_placement_tests` bakes navigation meshes and checks both promises with queries of its own: a house with a door, a table,
a closet and a corridor around a corner at three spacings, two floors with stairs, two sizes of agents, and a yard with 160
obstacles over many tiles of the mesh.

## 6. Open

- Navigation links (ladders, jumps) are not followed: a shaft with a ladder needs a probe placed by hand.
