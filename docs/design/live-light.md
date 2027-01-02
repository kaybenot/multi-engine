# Live light

Part 12 of the lighting plan. Builds on [screen-space GI](ssgi.md) (accumulation, filter, how materials read it), [light probes](light-probes.md) (what is known of a place before any ray went there) and the renderer extensions.

Status: works, **experimental** since 2026-12-27 (package `me.livelight`, package ABI 87): the [surface cache](surface-cache-gi.md) is calmer and cheaper, and the faults in section 11 are left as they are for now. Measured on an NVIDIA RTX 3070 (section 8); AMD and Intel cards were not tried.

## 1. Decision

**An option for cards with ray tracing units: a ray per pixel at half the resolution, lit from what is known already.** The order is the one of idTech 8: the screen, then a cache of light in the world, then rays and probes on the spot.

- It is an addition. A map keeps its bake, probes, SSGI and reflections, and every card without ray queries shows them. Nothing changes until a map turns the *Live Light* effect on.
- It takes the place of SSGI's *trace pass* only. Accumulation, filter, the harmonics materials read and the debug views are SSGI's, so forward, deferred, normal maps and Shader Graph need nothing new.
- While it runs, opaque surfaces take nothing from a bake: *Baked* lights reach them live, or their light would count twice. Glass, particles, fog and water have no rays and keep the bake.

## 2. What was considered

| Way | Why not |
|---|---|
| Probes updated with rays (DDGI) | Built and withdrawn earlier ([shadows-gi.md](shadows-gi.md) §9): flicker and leaks. Light on a surface came from points in the air. Here the rays start at the surface itself, so a wall separates two rooms by being there |
| Light kept in textures of the objects (Lumen) | Needs a second set of UVs or cards for every mesh, and pages of textures to manage |
| ReSTIR GI | The best single-frame result, and the most work per pixel. Its reservoirs can take the place of the trace pass later |
| Rays lit fully at every hit, no cache | A ray per lamp at every hit, and only one bounce |

## 3. The scene for rays (`LiveScene`)

The renderer's own meshes: structures are built over the vertex buffers that are drawn (they get the `AccelerationStructureInput` usage where the card has ray queries), so there is no second copy of geometry.

- **Meshes** get their structure when they are first near the camera, 500,000 triangles a frame, near ones first.
- **Characters and soft bodies**: the nearest ones (*Live light characters* of the quality level) get theirs every frame from the vertices the skinning pass wrote.
- **Terrain** is not a mesh of the renderer. It comes through `BakeGeometry.h`, the way a bake gets it, in tiles of 32 m (`LiveGround`), and the oldest tile is asked for again every 8 frames, so an edited terrain follows within seconds.
- **Materials** at a hit are simpler than on screen: base color, emission, their textures and the alpha clip, found by the names of the properties (`MaterialSystem::materialLook`). What a graph computes from other inputs is not followed. That only shows off the screen: where a hit is visible, its real color of the last frame is taken.
- **Still objects share structures**, up to 500,000 triangles each (*Live light groups* of the quality level, 0 turns it off): [section 9](#still-objects-in-groups).
- Transparent objects are not in it. (They take its light from the surfaces around them: [ssgi](ssgi.md), section 24.)
- **What did not change is kept.** Every item's transform, mesh and look stay from frame to frame, and only items that differ from the last frame are worked out again, on several threads. Before that, a forest of 29,000 objects cost 3.6 ms of CPU time per frame on the RTX 3070's computer.

## 4. The rays and the light they find

**Directions.** A window the sun shines through is a few percent of all directions and most of the light. With a ray in any direction, one pixel in twenty finds it, and the filter turns those pixels into blotches on walls and ceilings (seen on the RTX 3070, not in the averages of the tests).

- **Guided rays**: each 8 x 8 pixels remember from which of 64 directions (equal parts of the sphere) their light came. Half of the rays go there, the others as before: half of them even over the hemisphere, half by the cosine. A ray counts by the chance of both ways together, so a wrong memory makes the light slower to find, never wrong. Every direction keeps a chance.
- **Spread**: neighbors take different directions (Roberts' R2 sequence along a Hilbert curve), so a few pixels together see the whole hemisphere.
- **Four filter passes** (SSGI: three).

A guided ray can count for up to 2, its share of the sky too. The mark of pixels with a complete base light in SSGI's visibility channel is 4 for that reason. With the former 2, the filter took such pixels for lightmapped ones and left them out: a wall beside open ground came out 39 % too bright.

**At a hit:**

1. **The screen**: last frame's color where the hit is on it (depth and normal agree). This brings every further bounce, particle lights and what graphs compute. The sun's highlight is taken out of that color: it goes toward the eye, not to the surface that asks. With it, a room with a sunlit floor came out 9 % brighter.
2. **The cache**: a hash table of *places* in the world, 0.25 m and larger with the distance (about 24 pixels), one per side of a surface. A place keeps the light of lamps, the sky and bounces in nits, so exposure does not spoil it. The sun is not in it: every ray asks for it where it arrives ([why](#noon-in-the-shade)). What a ray hits off the screen asks for places of 1 m and larger, a quarter of the ray's way ([why](surface-cache-gi.md#10-flicker-in-detailed-scenes-found-with-intels-sponza)). Places that rays asked for in a frame are updated in the next: a few points of its whole cell, and for each one lamp out of 16 picked by what it would give, and four rays further that read the cache again (eight while the place is young).
3. **A place nobody asked for yet** begins with what the same spot has in another size. Without one: rays to the sun and a lamp right there, and either the probes of the place or one more bounce.

The points must not be spread around the place's anchor, which is where the first ray happened to hit. At the edge of a sunlit spot the place's light then depended on which of the GPU's threads was first, and a room's light differed by 5 % and more from run to run.

**Walls.** Two rooms may share a cell of the cache. A place counts only for points its anchor sees, which a short ray finds out. The second room gets a second place. Where both are on the other side of a wall, the ray's hit takes a place of half and then of a quarter the size, and only after those it is lit by rays of its own. [Section 9](#9-detailed-buildings) has the reasons.

**Settling.** A place averages 12 frames and a pixel 32. Both windows start at 4 frames and grow by a quarter of a frame per frame: the first frames did not know the later bounces yet, and with a plain average they would stay in the picture for seconds.

**Day and night.** When the sun and the sky change by more than a third from one frame to the next, every place grows darker by as much and begins a new average, and for 30 frames the pixels neither look at the last picture nor keep a long history. Without that, the light of noon went from place to place through half of the night. A slower change (a time lapse, clouds) only shortens the averages.

What did not work:

- **Detecting changes in the cache** (a short average against a long one). It made nothing faster, because light between walls dies out bounce by bounce, and it made a dim room 40 % too bright: rare bright rays were taken for changes.
- **SSGI's limit for bright samples.** With a single ray per pixel a small sunlit patch is always a rare bright sample. Rooms lit by one lost light of their light, so the limit is higher here.
- **A pixel's own noise as the filter's tolerance.** Pixels whose rays all missed the bright thing had no noise, and stayed dark specks. The noise of the pixels around counts too.

## 5. Reflections and the sun

- **Reflections**: screen-space reflections stay. Where they are not sure, and the surface is smooth enough (*Min Smoothness*), a ray brings the color. How smooth a pixel is only its material knows, so a short ray to the pixel's own surface asks for the `_Smoothness` property. Shaders without one count as 0.5.
- Rough surfaces take reflections from the harmonics, as with SSGI. The sky shows in them only as far as rays reached it.
- **The sun's shadows** (off by default): a ray per pixel within the sun's disc. Grainy without TAA or an upscaler. The shadow maps are still drawn, for fog, transparent objects and the lit air.

## 6. Settings

The *Live Light* effect of a volume holds what belongs to a map: intensity, range, bounce, detail, settling, reflections, sun shadows. The quality level holds what belongs to a computer: quality, places kept, updates per frame, characters. None of them is a hard limit. A player chooses with `GraphicsSettings.LiveLight`, and between the methods with `GraphicsSettings.GlobalIllumination` ([surface-cache-gi.md](surface-cache-gi.md), section 7).

Memory: 52 bytes per place (256 k places: 13 MB), 8 bytes per ray for its directions (two frames, 7 MB at 1440p), and the structures of the meshes.

## 7. Measured (`livelight_tests`)

On a software driver at 320 x 180, against the path tracer of `me.raytracing` with 8 bounces (with 40, which the test takes since, the two rooms have 0.351 and 0.421 and live light typically 1.05 and 0.99 of it, the same within 1 % from run to run, with SSGI's newer irradiance formula). A house of 8 x 6 m, outer walls of 10 cm, an inner one of 5 cm, lit by the sun through a window and by a lamp upstairs. Nothing baked, no probes. After 80 frames:

| | Path tracer | Live | Typical pixel | Changes from frame to frame |
|---|---|---|---|---|
| Room with a window to the sun | 0.341 | 0.337 | 0.97 of it | 0.3 % |
| Room with a red lamp | 0.406 | 0.390 | 0.96 of it | 0.2 % |
| Both rooms without light | 0 | 0 | | 0 |

- **A door** between the bright and a dark room: half of the light is there after a quarter of a second, 80 % after a second. Shut again, a quarter is left after a second and a tenth after two.
- The dim room behind the door comes out within 5 % here, less exactly on a graphics card (section 8).
- **Camera cuts**: the first frame in a room never seen has 0.7 of its final light, back in a known one 0.9.
- **Walking**: the picture differs by about 3 % from one taken standing there.
- **A mirror** shows a wall behind the camera to 3 %.
- **A dense forest** (`render_bench --scene forest`): the shaded trunks and crowns are much darker than with SSGI. A picture with whole paths (five bounces, no cache, no screen) shows the same as live light, within the last digit. SSGI does not know what is off the screen and takes sky for it.
- The Vulkan validation layers are silent in the test and in four scenes of `render_bench` (terrain, 200 animated characters, a forest, an interior).

## 8. On a graphics card

NVIDIA RTX 3070, driver 616.92, Windows, `render_bench --size 2560x1440 --no-images`, the best of three runs of 200 frames. Times of the whole frame on the GPU in ms, and of recording it on the CPU in brackets. *High* is `--ssgi 3`; the levels of live light are `--live 1`, `2` and `3`, the last column `--live 2 --live-sun`.

| Scene | Neither | SSGI *High* | Live *Low* | Live *Medium* | Live *High* | *Medium*, sun by rays |
|---|---|---|---|---|---|---|
| `interior` | 2.4 (0.3) | 5.4 (0.4) | 3.1 (0.4) | 4.7 (0.5) | 5.3 (0.5) | 4.5 (0.5) |
| `forest` | 2.8 (2.2) | 5.5 (2.1) | 4.1 (2.9) | 5.3 (3.0) | 6.4 (3.0) | 5.8 (3.0) |
| `crowd` | 3.9 (0.4) | 6.7 (0.6) | 5.4 (0.8) | 6.5 (0.8) | 7.1 (0.8) | 6.6 (0.7) |
| `outdoor` | 5.3 (0.6) | 6.8 (0.6) | 5.5 (0.6) | 6.1 (0.7) | 6.1 (0.6) | 6.1 (0.6) |
| `city` | 3.3 (2.3) | 5.8 (2.3) | 4.3 (2.9) | 5.4 (2.9) | 6.0 (2.9) | 5.7 (2.9) |
| `interior`, 1080p | 1.5 (0.2) | 3.1 (0.2) | 2.0 (0.3) | 2.6 (0.3) | 2.8 (0.3) | 2.7 (0.3) |
| `city`, 1080p | 2.3 (2.1) | 3.7 (2.3) | 3.2 (2.7) | 3.8 (2.8) | 4.1 (2.8) | 3.9 (2.8) |

- *Medium* costs 0.8 to 2.6 ms at 1440p, about what SSGI *High* costs or less. The aim of 2 ms is not reached everywhere. Runs in the interior and the forest differ by up to 0.6 ms, so smaller differences there mean nothing.
- Of the passes on *Medium*, the rays take 0.2 to 0.9 ms, the filter 0.4 to 0.6, the scene 0.1 to 0.4, the places 0.03 to 0.5 and reflections 0.1 to 0.2 (once 0.4).
- The first version, measured on the same card, took 3.6 ms more CPU time in the forest and 2.3 ms in the city. Now it is 0.8 and 0.6 ms (section 3).
- Video memory at 1440p on *Medium*, first version: 308 MiB more than with neither in the interior, 357 MiB in the city.
- `livelight_tests --gpu --validation`: 59 checks, none failed, no messages. The dim room behind the door settled at 0.83 of the truth in one run and 1.21 in another.
- **Seen in the pictures**: no blotches; very faint, large unevenness on a white ceiling. Contact shadows under furniture are weaker than with SSGI. The sun's shadows by rays are grainy at wide edges.
- Not looked at yet: flicker while the camera moves, and a room in the editor.

## 9. Detailed buildings

In Intel's Sponza (5.5 million triangles, ivy, curtains; 1440p, RTX 3070, before the changes of this section) the rays of *Medium* took 7.6 ms and those of *High* 15.0, ten times as long as in the scenes above. A program that follows the same rays through the same scene on the CPU showed what a pixel's ray really costs there. Shares are of the hits:

| | No usable place: about 5 more rays | Short rays to anchors |
|---|---|---|
| Places as they were | 15 to 17 % | 1.4 |
| Places of 1 m and larger where rays arrive | 38 % | 2.0 |
| The short ray 0.1 of the size above the surface | 14 % | 1.4 |
| and then places of half and of a quarter the size | 2 % | 1.7 |
| and what the short rays found is remembered | 2 % | 0.9 |

- **Walls that were none.** The short ray ran along the surface, and moldings, leaves and the surface's own bumps stopped it. It now runs a little above (at most 0.2 m).
- **Remembered walls.** A place keeps two bits for each of 4 x 4 parts of its cell: whether its anchor was seen from there, and whether something was in between. A part with both is asked every time, the others once in eight times, because doors move. That needs no memory: the word was only used by the surface cache.
- **Materials that could cut but do not.** Ivy and curtains use a shader with alpha clipping and a threshold of 0. For rays such a surface is solid, so no texture is read for the triangles a ray passes. The other end is a cutoff above 1, for leaves and grass that are to let every ray pass: they are not in the scene for rays at all, and cost nothing there.
- **A second ray everywhere is not worth its price.** With a moving camera, two rays per pixel came 5 % closer to the settled picture than one, for twice the cost. *High* now takes four rays where the last picture did not show the surface, and one elsewhere.
- **Tried and left out**: two rays in place of four for places that have settled. After a fast turn of the camera the picture was twice as far from what it settles at.

On a software driver (640 x 360, Sponza without the tree's leaves) a frame's work for the light went from about 1.7 to 1.1 seconds, with the same brightness and the same steadiness from frame to frame. On the RTX 3070 (Sponza, one viewpoint, 1440p, *High*, ms of GPU time):

| Pass | Noon, before | Noon | Night, before | Night |
|---|---|---|---|---|
| Rays from the pixels | 15.0 | 6.8 | 17.5 | 6.4 |
| Places | 2.1 | 2.6 | 2.6 | 3.0 |

All of the light with accumulation and filter takes 11.1 ms at noon and 11.3 at night (18.5 and 21.5 before). That is still a lot for a card of this class.

### Still objects in groups

What was left is the walk through the scene itself: a ray enters 14 objects on average, because the parts of a building overlap. The same program counted what a bounce's ray does with other ways to divide Sponza's 539 parts:

| | Structures entered | Nodes visited |
|---|---|---|
| Every object on its own | 14 | 176 |
| Groups of up to 500,000 triangles | 6 | 131 |
| One structure for everything | 1 | 91 |

One structure would be the fastest to walk, but anything that changes in it means building all of it again, in one frame. Groups are the middle: a group is not more work for a frame than the new meshes that are allowed there anyway.

- **Who joins.** An object that has not moved for 60 frames. The set is cut in halves with the least surface times triangles until every part is small enough. Then one group is built per frame, after all new meshes. Copies of a model share a structure while they are alone and have their own triangles in a group, so only small models with few copies join, a million extra triangles at most.
- **An object that moves, changes or goes away** leaves in the same frame. Its triangles stay in the structure, and the group is marked: a ray that ends on such a triangle goes again and asks at every one. Groups without a missing object pay nothing for this. A group that lost a quarter of its triangles is built again without them.
- **An object that comes back** gets a structure of its own at once and may join a group later.
- **Memory.** A group's structure is about as large as those of its meshes together. Meshes that only groups use give theirs back after 60 frames; until then both are there. In Sponza on the software driver that is 151 MB, 302 MB for those frames.
- **The same picture**: `livelight_tests --only groups` compares a room with and without groups while an object stands, moves, is taken away and comes back. Blocks of pixels differ by 0.2 to 0.3 %, as much as two runs do. On the card the pictures with and without groups differ by 0.10 to 0.50 L*, two runs of the same by 0.15 to 0.39.
- **What it saves.** RTX 3070, Sponza demo, 1440p, *Ray traced High*, median of the GPU's time, two runs each, without groups → with them:

| Place | Whole frame | Trace pass |
|---|---|---|
| 1, noon | 25.9 → 24.3 ms | 7.2 → 6.0 ms |
| 1, night | 27.7 → 26.1 ms | 6.6 → 5.6 ms |
| 4, noon | 19.7 → 18.9 ms | 3.9 → 3.4 ms |
| 4, night | 21.5 → 20.7 ms | 3.4 → 3.0 ms |

The update of the places in the world takes 0.3 to 0.5 ms less, the scene's own structure the same (0.08 ms). The longest frame in the five seconds after a jump to another place is no longer than without groups. Other scenes and the memory on the card were not measured.

### Against whole paths

Sponza without textures, one color per part, against the path tracer (24 bounces, software driver, *Medium*), averages over blocks of 8 x 8 pixels:

- **At noon, in a side aisle.** The shade comes out up to 1.3 times too bright, most of it within 1.15; what made it worse before is in the next part.
- **At night, 22 lanterns, no sky.** Half of the blocks are within 0.9 and 1.3 of the truth, the typical one at 1.06, at different exposures. What is dark there is dark: a fixed ambient light would show more, but it would be made up. Exposure or more lamps are the way to a brighter night.

### Noon in the shade

Sponza without textures (one color per part), a side aisle, against the path tracer with 24 bounces. Light in the shade, times the truth, on a software driver:

| | EV 4, before | EV 7 to 8, before | EV 4 | EV 7 |
|---|---|---|---|---|
| Wall in the shade | 0.96 | 1.33 to 1.55 | 1.12 | 1.14 |
| Dark side of a pillar | 1.58 | 1.70 to 1.85 | 1.28 | 1.31 |
| Vault | 0.56 | 1.32 to 1.39 | 0.98 | 1.03 |

- **The light depended on the exposure.** A ray's light was cut at 12 times white, after exposure, so that a rare bright ray shows no speck. With an eye open for a dark aisle, a sunlit floor is far above that. Now light as bright as the day itself always passes.
- **The sun leaked into the shade.** A place kept how much of the sun it gets, as an average over a cell of 1 m and more. Rays from an aisle end mostly on the shaded part of a cell that the edge of the shade runs through, and were given the average. Now a ray to the sun is sent from where the ray ends. The places need none any more, so there are about as many rays as before.
- What is left is partly not a fault: the path tracer knows no highlights, and dark stone gives back up to a quarter more that way.
- A still picture became a little less calm (blocks of 16 pixels at 256 x 144: 0.8 to 1.0 % typically). In motion nothing changed (`gi_motion`, paths `columns` and `turn`).
- At night, with 22 lanterns and no sky, the light was right before too: the typical block at 1.06 of the truth, at different exposures. What is dark there is dark.

### Dark halls

A closed corner of Sponza (the red door), which the sun reaches only after several bounces, came out 1.4 to 1.9 stops too dark on a graphics card. The surface cache was right there. Light by regions of the picture over the path tracer's, stops (sky and sun as in the demo, *High*, EV 4, software driver, 140 frames, then 40 measured):

| limit for a bright sample | left wall | right wall | floor | vault | wavering at rest, typical / one in 100 |
|---|---|---|---|---|---|
| 5 x mean + 8 x noise (before) | -1.05 | -0.86 | -0.35 | +0.70 | 3.4 / 30 % |
| **9 x mean + 16 x noise** | -0.38 | -0.09 | +0.08 | +0.79 | 5.3 / 29 % |
| 17 x mean + 32 x noise | -0.19 | -0.03 | +0.11 | +0.79 | 6.6 / 36 % |
| none | -0.02 | -0.04 | +0.20 | +0.50 | 9.1 / 84 % |

- **The accumulation cut the light off.** It limits a sample that stands far out of what the pixel knows, against dots. Where one ray in some hundreds brings home most of the light, that is most of the light. The noise it goes by is that of samples already cut, so it never learns. The limit is now twice as wide for a ray per pixel (`ExtensionTracing::brightSample`); screen space and the surface cache keep theirs.
- **The typical block hid it**: the vault is too bright, the walls were too dark, the middle looked right. Compare regions.
- **Test**: `livelight_tests --only spot`, a dark room with a 25 cm hole in its roof: 0.70 of the path tracer's light (0.55 before, 0.76 without any limit), and it stands as still as before.
- The vault is still up to 0.8 stops too bright; why is open.
- Not the cause, each worth 0.2 stops at most: the size of the picture, the quality, ambient occlusion, light taken from the last picture.
- Tried and dropped: averaging bright rays of the cache on their own over 128 frames (0.1 stops more, and a slow start); letting the noise learn from uncut samples (calm, but a third of the light; with the wider limit, squares on a step).

## 10. Not covered

- **Particle lights** light hits only where the hit is on the screen.
- **Probes hold baked lights**: a place that starts with their light has those lights twice for its first frames.
- **Plants with their own renderer** are not in the scene for rays; terrain vegetation neither shadows nor reflects.
- **Cards without ray queries.** A ray per pixel through a tree in a compute shader is too slow. The [surface cache](surface-cache-gi.md) needs far fewer rays and runs there.

## 11. Known faults (2026-12-27)

Why the method counts as experimental. All measured in the photorealistic demo at noon, High, 2560 × 1440, RTX 3070, against the path tracer, unless it says otherwise.

- **Halls lit through a small opening are too dark**: the red door by 1.2 stops in the middle of its places (1.8 before the wider limit of *Dark halls* above), the aisle by 0.5. On a software renderer the same view is only 0.3 to 0.6 stops too dark at its walls. The difference is not explained; TAA, the size of the picture, exposure and ambient occlusion are not the cause.
- **Their light shifts slowly at rest**, in soft patches of 30 to 100 pixels between reddish and pale: 13 % of the picture at the door, 19 % in the aisle, brightened. The wider limit made this worse (3.6 and 10.2 % before): the two faults pull against each other.
- **The vault above the door is too bright** by about 0.5 stops on the software renderer, and too dark on the card.
- **Leaves flicker while the camera turns**: 12 % from frame to frame in `gi_motion --path turn` (software renderer).
