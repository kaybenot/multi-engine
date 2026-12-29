# Light probes

Part 7 of the lighting plan. Builds on [base light](base-light.md) (where surfaces ask), [ray tracing](ray-tracing.md) (the path tracer) and [light baking](light-baking.md) (the scene of a map).

Status: done (package `me.lightprobes`, package ABI 77). [Adaptive probes](adaptive-probes.md) (ABI 81) split the grid into tiles, with probes that stand closer where they are needed, and made the light follow the day. Bakes of prefabs for generated worlds and live light are to use the same grid.

## 1. Decision

**One sparse grid of probes on the graphics card, asked per pixel, with a map of what every probe sees.** Everything without baked light of its own takes its surrounding light from it by position: characters, particles, fog, water, glass, terrains, small props.

- Probes placed by hand are not a second system: they choose which parts of a grid exist.
- Nothing is sampled per object. A long corridor, a train or a large creature gets the right light in every place, and nothing pops when an object crosses from one probe to the next.
- Light may not pass walls. That decided most of the design (section 4).

## 2. What was considered

| Way | Why not |
|---|---|
| Tetrahedra between hand-placed probes, one sample per object | The common older way. One light over a whole object, tetrahedra through walls, and placing probes by hand everywhere |
| A dense 3D texture per volume | Memory goes to air and to the inside of walls; no answer to walls |
| Moving probes until none is near a wall, no visibility (validity masks) | Helps with walls thicker than a cell. A 10 cm wall in a 1 m grid still leaks |
| Mean distance and its variance per direction (Chebyshev, as DDGI) | Built first. With 6 x 6 texels a dark room next to 3.7 of light got 0.07 to 0.33 of it: the variance test never says a clear no |
| Distance fields | The withdrawn probe GI ([shadows-gi.md](shadows-gi.md) §9): thin walls are thinner than its voxels |

## 3. The grid

- **Bricks** of 4 x 4 x 4 probes cover 3 x 3 x 3 cells; neighbours store their shared outer probes twice, so the GPU's own filtering works inside a brick. Bricks in which every probe is inside a wall are left out, and with hand-placed probes those near none of them.
- `level` in a brick: it covers 2^level bricks a side with probes as many times farther apart. The bake chooses it ([adaptive probes](adaptive-probes.md)).
- **Light**: L0 and L1 of the irradiance in color, 12 half floats (24 bytes) in three blocks of one RGBA16F 3D texture. A surface reads it with Geomerics' nonlinear reconstruction, which keeps light from one side on that side.
- **Volumes** place grids in the world with a position and a rotation. Moving one costs nothing: its light and its directions turn with it.
- **Finding the volume**: a coarse grid of 16 m cells and larger around all volumes lists those in each cell, in order (priority, then closer probes, then smaller boxes). At its sides a volume gives way to the next one, at the end to the sky.

Three textures in the frame set (bindings 26 to 28): a table (RGBA32F: cells, volumes, bricks, probes), the light, the maps. No storage buffer, because WebGPU's 8 per stage are used up.

## 4. Keeping light out of rooms

**Guarded cells.** The bake asks every pair of neighbours whether they see each other. A cell whose 8 probes all do is read with three filtered fetches. Only the others (typically a third) take their probes one by one.

**Maps of nearness.** For each probe of a guarded cell an octahedral map says how near what stands that way is: 1 / (|x| + |y| + |z|) of the place a ray meets. In this measure a plane is *linear* over every face of the octahedron. Bilinear filtering then puts a wall exactly where it is, where a map of distances bends it. The map has an odd side and its outer texels lie on the octahedron's edges, so that the planes between the faces, where walls along the grid bend, fall on texels.

- The texels are fitted to all rays by least squares: filtered, the map comes as close to the rays as it can.
- 13 x 13 texels. 7 x 7 left a visible strip of light under the ceiling of dark rooms.
- Bricks share the maps of probes they have in common, and probes of unguarded cells have none.

**Weights.** A probe counts with its trilinear weight times e^(-40 x), x = how far the place lies behind what the map holds (as a share of the way there), plus how far the probe lies under the surface that asks. Nothing is cut off: where no probe sees a place, the one that is hidden least speaks for it, so no black spots appear.

**Probes at walls and in them.**

- A probe closer to a surface than 0.2 cells is measured a little off it. A wall 2 cm away is a cliff between two texels: which side a place is on was lost there, and corners of rooms showed bright dots.
- A probe inside a wall takes the light of its neighbours, so that filtered cells may read it. If those stand on both sides of the wall, or are not alike (the brightest has over four times the light of the darkest, for the lamps or any light of the day), its cells are guarded, and it is asked last. Around a pillar or beside an arch the probes of the sunlit and of the shaded side see each other past it: their mixture inside the pillar made the shaded side up to 16 times too bright.
- Surfaces ask from 0.2 cells in front of them, and from 0.3 cells nearer to the camera (at most half the way). What the camera sees has free air before it: that tells the sides of a curtain or a leaf apart where the normals of its folds point to both. Places that a ray met are asked without it.
- "In front of" goes by the surface's shape (`mePlaceNormal`): a normal map bends it by 11 degrees at most, and only the direction of the light uses the whole bump.
- What shines through leaves and cloth is asked for behind them: along the shape's normal turned round, and away from the camera. With the bumped normal and the step towards the camera both, single threads of a curtain took it from the wrong side: 5 stops between neighbours, like torn foil (`testWoven`).

## 5. Measured

A house of 8 x 6 m with outer walls of 10 cm and an inner one of 5 cm, light of 3.7 outside, two rooms without any light (`lightprobes_tests`). Average and worst light on the surfaces of the dark rooms, where 0 is right:

| Probes every | Without visibility | With it | Worst place |
|---|---|---|---|
| 0.6 m | 0.16, 0.27 | 0.0000 | 0.0000 |
| 1.0 m | 0.32, 0.42 | 0.0000 | 0.0000 |
| 1.0 m, turned by 0.5 rad | 0.25, 0.52 | 0.0000 | 0.0054 |
| 1.5 m | 0.28, 0.73 | 0.0001 | 0.0388 |

- The house takes 227 KB at 1 m (1183 places) and 846 KB at 0.6 m.
- The picture that is drawn matches the same lookup on the CPU to 0.005 (forward, deferred, 3000 km from the origin and turned).
- Probes whose light is still uncertain (*Noise*, 5 %) get 4 times and then 16 times as many paths (*Most Samples*). A probe that found no light knows nothing of its error, so the errors of its neighbours count too. What is uncertain after that leans on the probes it sees, the more its error is of how much they differ.
- Paths per probe: with 512 neighbouring probes differ visibly (blotches on plain walls), with 4096 they do not. On an RTX 3070, 6076 probes took 3.3 s with 4096 and 11.8 s with 32768 (the editor at 120 frames/s), so 4096 is the default. The time on the card grows with the paths, but the bake keeps to its portion of every frame, shows the time that is left and can be cancelled.

### Against the path tracer: Intel Sponza at noon

14 258 probes every 1 m, followDay, places of the photorealistic demo without ambient occlusion. Stops from the path tracer: middle, mean of the darkest and of the brightest tenth of the picture (blocks of 4 x 4 pixels out of the sun).

| Place | Before (128 day samples, 16 suns) | Now (512, up to 16 times as many, the sun of the bake) |
|---|---|---|
| arcade | +0.44, -1.39, +2.11 | +0.38, -0.54, +1.69 |
| aisle with curtains | +0.81, -1.14, +3.83 | +0.14, -0.69, +2.15 |
| gallery | +0.17, -1.41, +1.48 | +0.18, -0.83, +1.28 |
| under the tree | +0.78, -2.33, +5.37 | +0.30, -1.87, +2.77 |
| a door deep inside | +0.02, -3.76, +3.01 | +0.16, -0.93, +1.52 |

What is left on folds and leaves is not a leak: with exact rays from every place to its probes it stays the same. A fold is darker than the probe a meter in front of it, which is the part of ambient occlusion and screen-space GI. The test `testCurtain` holds a curtain between sun and shade and a dark dead end against the path tracer, spot by spot.

## 6. The bake

`ProbeBake` (render/ProbeBake.h), a portion of GPU time per frame:

(A volume with *Widest Spacing* goes through steps 1 to 3 several times, see [adaptive probes](adaptive-probes.md).)

1. distances of all probes: which are in walls, which see each other;
2. those at walls are moved off them and measured again;
3. light of all that are not in walls, by the path tracer;
4. packing into bricks, on another thread.

The scene comes from `collectBakeScene`, the sky from what the renderer drew last. The result is a `.lightprobes` file next to the map (`<map>.light/probes/`), relative to the volume's entity, so every copy of a prefab shares it.

## 7. With the other light

- **Records win.** An object with a lightmap or a light of its own never asks the probes.
- **Screen-space GI** brings the near surroundings with their occlusion; the probes fill the directions the screen says nothing about, in place of the sky. No light counts twice.
- **Lights by mode**: *Baked* lights are in the probes entirely, *Mixed* ones with what surfaces reflect of them, *Live* ones not at all.

## 8. Asked once for the screen

Asking is dear where something stands between the probes of a cell: a pixel there reads up to eight visibility maps. On an RTX 3070 at 1440p the tech demo's probes cost 2.4 to 3.5 ms with the deferred path and 8 to 13 ms with Forward+, 60 % of it for that test; what they hold is read in 0.2 to 0.5 ms. Forward+ asked for every layer of every curtain, the deferred path for every pixel.

So a compute pass (*Light Probes*, `probescreen.slang`, `ProbeScreen.cpp`) asks after the prepass or the G-buffer, once or twice for every block of 2 x 2 pixels, and surfaces only read what it was told:

- It stores the answer itself (the light and its direction, the weight), not a finished color: each pixel still evaluates it for its own normal, so normal maps stay sharp.
- The first question is that of the block's first pixel, with its place and the normal of its shape. The second is asked where another pixel of the block lies on another surface (the edge of something), and where the blocks beside it were told clearly different things (the end of a volume, a wall's foot): then by its last pixel, so that hard borders stay within a pixel of where they were.
- A pixel takes the answer whose plane and normal fit it best. Only what is not in the prepass asks the probes itself.
- Not covered: transparent surfaces and hair-thin things that are not in the prepass, light from behind leaves, objects with a record of their own (they never ask), the Compat tier, and views with screen-space GI, whose own passes ask at their own resolution.

**No pixel of a surface may ask.** The first version let pixels at edges, and those between different answers, ask the probes themselves, and mixed up to four answers for the others. The picture was nearly exact (0.0052 off on average, 0.09 % of the pixels by more than 10 of 255), and on the RTX 3070 it saved nothing: one to twenty pixels in a hundred asked, but the card shades them in groups that wait for each other, and in a courtyard with a tree almost half of the groups had one that did. Taking the walls out of those questions was fast and let light through walls.

`lightprobes_tests --gpu` compares the drawn house with the CPU's answers for every pixel: 0.0061 off on average with the pass, 0.0051 without; 0.33 % of the pixels differ by more than 10 of 255, nearly all where the light changes hard, by a pixel. In the tech demo by day single pixels of leaves and edges differ, with both paths.

The weight is stored as what it lacks to 1: a half float knows nothing between 0.9995 and 1, and that much of a noon sky is grain on the walls of a dark room.

Measured on the RTX 3070 at 1440p (the tech demo, High, probes as the only GI; median card time of a frame in ms; Deferred three times, both versions in turns, Forward+ twice):

| Place | Deferred before | with the pass | Forward+ before | with the pass |
|---|---|---|---|---|
| 3, noon (a tree close by) | 12.55 / 12.21 / 13.17 | 11.60 / 11.61 / 12.36 | 19.08 / 19.23 | 18.09 / 17.20 |
| 6, noon (the courtyard) | 11.45 / 11.28 / 11.40 | 10.64 / 11.02 / 10.75 | 18.61 / 18.59 | 17.31 / 16.47 |
| 4, night | 12.04 / 11.57 / 11.74 | 11.07 / 11.12 / 11.18 | 12.88 / 12.90 | 12.83 / 12.11 |
| the door, noon | 6.41 / 6.15 / 6.24 | 6.10 / 6.13 / 6.09 | 6.17 / 6.21 | 6.39 / 5.91 |

Deferred was faster in all twelve pairs: 0.6 to 0.9 ms at the first three places, 0.1 ms at the door. The lighting gets 0.5 to 1.4 ms cheaper, the pass costs 0.4 to 0.7 ms. Forward+ gains 1 to 2 ms where it is dear. The first run after a change of the shaders was slower by up to 1 ms (the first Forward+ column shows it): measure in turns, after a run to warm up. The leaves' second question (what shines through from behind) is most of what surfaces still ask: about 0.5 ms beside a tree.

Tried before and dropped, at most 0.1 to 0.2 ms each: fewer reads of the brick table, skipping probes that the map hides anyway, two rows of the table packed in one.

## 9. Not covered

- **Pictures in reflections.** Where probes stand, `meBaseReflection` keeps the sky's reflection as far as the sky is as bright as what the probes measured from there, and fills the rest with the probes' light: a dark room no longer reflects the sky, but a mirror in it shows soft light, not the room. That is what reflection probes and screen-space reflections are for.
- **Grass** does not shadow the bake (see light baking).
- **Doors.** The maps are baked: a door that opens lets no light in. [Live light](live-light.md) does that on cards with ray tracing.
- **Hairlines at corners.** In a closed, black room with 8 cm walls, automatic exposure can make single pixels right in the corners show light from outside.
