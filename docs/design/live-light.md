# Live light

Part 12 of the lighting plan. Builds on [screen-space GI](ssgi.md) (accumulation, filter, how materials read it), [light probes](light-probes.md) (what is known of a place before any ray went there) and the renderer extensions.

Status: done (package `me.livelight`, package ABI 87). Measured on an NVIDIA RTX 3070 (section 8); AMD and Intel cards were not tried.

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
2. **The cache**: a hash table of *places* in the world, 0.25 m and larger with the distance (about 24 pixels), one per side of a surface. A place keeps the light of lamps and bounces and how much of the sun reaches it, in nits, so exposure and a turning sun do not spoil it. What a ray hits off the screen asks for places of 1 m and larger, a quarter of the ray's way ([why](surface-cache-gi.md#10-flicker-in-detailed-scenes-found-with-intels-sponza)). Places that rays asked for in a frame are updated in the next: a few points of its whole cell, and for each the sun, one lamp out of 16 picked by what it would give, and four rays further that read the cache again (eight while the place is young).
3. **A place nobody asked for yet** begins with what the same spot has in another size. Without one: rays to the sun and a lamp right there, and either the probes of the place or one more bounce.

The points must not be spread around the place's anchor, which is where the first ray happened to hit. At the edge of a sunlit spot the place's light then depended on which of the GPU's threads was first, and a room's light differed by 5 % and more from run to run.

**Walls.** Two rooms may share a cell of the cache. A place counts only for points its anchor sees, which costs one short ray. The second room gets a second place, and a third one lights its hits by itself.

**Settling.** A place averages 12 frames and a pixel 32. Both windows start at 4 frames and grow by a quarter of a frame per frame: the first frames did not know the later bounces yet, and with a plain average they would stay in the picture for seconds.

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

## 9. Not covered

- **Particle lights** light hits only where the hit is on the screen.
- **Probes hold baked lights**: a place that starts with their light has those lights twice for its first frames.
- **Plants with their own renderer** are not in the scene for rays; terrain vegetation neither shadows nor reflects.
- **Cards without ray queries.** A ray per pixel through a tree in a compute shader is too slow. The [surface cache](surface-cache-gi.md) needs far fewer rays and runs there.
