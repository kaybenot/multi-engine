# Light of generated worlds and of prefabs

Part 11 of the graphics plan. [Light probes](light-probes.md) are baked in the editor for a map that stays as it is. Two kinds of games get nothing from that: worlds that are generated, dug and built in, and houses that the game puts somewhere. This note covers both:

- **A field of probes** (`LightProbeField`): the places around the cameras get probes while the game runs, baked on the graphics card a little every frame, and again where the world changed.
- **A prefab with a bake of its own** (`LightProbeVolume` with scope *Prefab*): baked alone in the editor, placed and turned anywhere, lit there by the light of the place.

## 1. What was considered

| Approach | Why (not) |
|---|---|
| Real-time probes that every frame trace a few rays and blend them in (DDGI) | Built and withdrawn once ([shadows and GI](shadows-gi.md), section 9): flicker, leaks, a permanent cost. A dug world is still nearly all the time |
| Light propagation through voxels on the CPU, as block games do | Only worlds of blocks. Our ground is terrains and meshes from C# |
| The path tracer and the probe grid of the editor's bake, tile by tile, only where something changed | **Chosen.** The same probes, the same shaders and the same protection against leaks. When nothing changes it costs nothing |

For the change of the day: a probe keeps what it gets of the sky's three colors and of the sun in several places (`ProbeTile::response`), so a new time of day is a sum on the processor and no ray.

## 2. The world, kept up to date (`LiveScene`, me.lightbaking)

Rays need a scene of triangles. In the editor `collectBakeScene` makes it once and may take seconds. A game may not wait, so `LiveScene` splits the work:

1. **Looking** (main thread, a few thousand models a frame): a number per static model, terrain piece and lamp, made from everything that decides what it looks like to light. Their sum does not depend on the order. Another sum means that something changed.
2. **Collecting** (main thread): instances, materials and lamps. Meshes it knows already are only named; for new ones a piece of work is noted down. Nothing is waited for: a file that is not in memory is left out until it is.
3. **Making** (a job): new meshes are prepared (`PreparedMesh`: packed vertices, triangles in the order of a tree over them) and kept for the next scene, the scene is compared with the one before, and the data for the card is put together.

**Nothing has to be reported.** A game that replaces a mesh from C# does not call anything: the mesh's revision changes, the sum changes. The comparison also says *where*: boxes of what came, went or moved. For a mesh that was replaced by one with the same number of vertices, the boxes are around the vertices that differ, so digging at one corner of a large piece of ground does not count as all of it.

- Terrains come in pieces of 64 x 64 cells with a stamp each.
- Plants come a cell at a time, things along a curve per component. Their stamps say what stands there, not when it was made, so a cell that was dropped from memory and made again is no change. Measured in the cloud with 10,000 plants in range: 1.7 ms in the frame a change is collected, less than 0.01 ms for a look that finds none.
- When many plants came or went, their boxes are joined per 8 m, so a felled wood is a few dozen changes and not thousands.
- Large meshes use their simplified copies when these are off by no more than a tenth of the probes' spacing.
- A lamp that flickers keeps the light it had. One that is carried around gives none until it was put down for 3 s. Otherwise a torch in a hand would make the scene new every frame.
- The scene is around the camera and moves on in steps of a quarter of its range. What only came into range is not a change.

## 3. The field (`ProbeField`, me.lightprobes)

Tiles of a grid that stands still in the world: 4 x 4 x 4 bricks of 3 x 3 x 3 cells, 24 m a side with probes every 2 m. A tile is one small bake (`ProbeBake`), with the random numbers of its place in the grid, so neighbours agree at the probes they share.

- **Order:** nearest to a camera first. A tile whose surroundings changed keeps its old light until the new one is there and is queued by its distance too, a bit later than one without light unless the change is inside of it.
- **Several at once:** up to twelve bakes run side by side. Each has one portion of work on the card or waits for the processor, and a portion comes back after two or three frames, so a single one would leave the card idle. They share one pace (`RayPace` in me.raytracing): together they hand in no more than the frame's share, in the order they matter, and what a ray costs is known from the bakes before.
- **Changes while a tile is baked** do not throw the work away: it is shown and baked once more. Otherwise someone who digs without a break would never see new light.
- **The sun:** a sun that stands still is one direction, exactly. When it has moved by a degree, all tiles are made again with several directions over the sky, and the old ones stay until the new ones are there.
- **In the renderer** (`ProbeLights`) a tile that takes the place of another shows the old one until the new one is lit by the day, and one that comes where nothing was known fades in without dimming its neighbours. Without that, a dark cave flashed bright each time something was dug.
- **Cameras** that stand close together share a region; split screen makes one each.
- **Empty space** takes one brick of 64 probes a tile, 8 m apart. Tiles inside of the ground take nothing.

**Weak cards** (no ray tracing hardware) get *Sky only* with quality *Auto*: no lamps, no sun, two bounces and at most 32 rays. That is what matters most in a generated world: caves and rooms are dark, and it is gradually darker on the way in.

Lamps whose mode is not *Live* add what surfaces reflect of them. Their own light is drawn as always, since the field does not claim that light is baked (`SceneLighting::baked`).

## 4. Prefabs

The bake of scope *Prefab* sees only what lies entirely in the volume's box (`BakeSceneSettings::only`) and always keeps the sky and the sun apart. So it does not know a time or a place.

In the game, the renderer multiplies it with the light of the day. That is right under the open sky and wrong in a cave. When there is a field, the light far away is therefore asked from it at every probe of the prefab (`PlaceLight`):

- **From above, from the sides, from below:** what the field has for surfaces facing there, compared with what they would get under the bare sky. The sides are asked by the way the light comes in, since a prefab in a hall that is open to one side gets its horizon from there only. Less: that share of the sky's color. More: the rest on top, from a lamp in front of the window or a wall in the sun.
- **The sun:** by how much of the sky around it can be seen from the place. The field's probes know that only softly, so the edge of a cave's shadow is soft too.

The field leaves out what lies in such boxes (`BakeSceneSettings::without`), so that nothing is counted twice and the probes know the place as it is without the house. The price: a prefab does not darken the ground around it in the field. The renderer's shadows and ambient occlusion do that.

A job works the light out again when the day has moved by half a degree or two hundredths of its brightness, when tiles of the field around the prefab changed, or when it was moved. At most two prefabs are worked out at the same time, the one that has waited longest first, so that a carriage that drives (and wants a new light all the time) does not keep a town waiting when the day goes on. One that leaves the field while it waits gives its turn back.

## 5. Limits

- Only what has the **Static** marker is seen. A door that opens does not let light in, unless the game removes the marker while it moves and sets it again.
- Beyond the field's range there is the sky's light, as without probes.
- Noise: 64 rays per probe are few for a small bright window in a dark room. More `Samples` help.
- A tile that takes the place of another does so in one step: after digging, the light in a cave changes at once, not gradually.

## 6. Measured

In the cloud on a CPU, the card emulated by lavapipe. So the times on the processor say something, those of the card do not.

| What | Result |
|---|---|
| Looking at 20 000 static models and 49 pieces of ground | 0.05 ms a frame; 2 ms in the frame that collects a change |
| A new scene after digging | about 0.2 s, on another thread; the first one 0.8 s |
| Field, by itself: 32 tiles, then a wall torn down | 8 of the 32 tiles are made again |
| Main thread of the field | under 3 ms a frame, without the first one, which creates the pipelines |
| Prefab under the open sky | light 0.433, off by 0.052 from a bake at its place (without the field 0.154) |
| Prefab in a hall, towards its open side | light 0.137, off by 0.063 (without the field 0.147) |
| Prefab in a hall, away from its open side | light 0.012, off by 0.010 (without the field 0.245) |

On a real card (RTX 3070, a generated world with 4000 still boxes): [measurements](generated-light-benchmark.md).
