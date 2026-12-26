# Surface cache GI and the choice of global illumination

A second live method next to [live light](live-light.md) and [screen-space GI](ssgi.md), and one place where a map, a quality level or the player chooses between them. Builds on live light's cache of places, scene for rays and settings (package `me.livelight`).

Status: done, package ABI 100. Checked on a software driver against a path tracer (section 8). **Not measured on a graphics card yet**.

## 1. Decision

**The light from the surroundings is kept on patches of the surfaces in view. A few rays per patch and frame bring it up to date, and pixels only look it up.** The idea is the one of GIBS (EA SEED, *Global Illumination Based on Surfels*, SIGGRAPH 2021) and of the Surface Cache GI that Unity recently added to its render pipeline.

Why it is cheap: rays follow the number of *patches*, some thousands, and not of pixels, some hundred thousand. And calm: a patch averages its rays over many frames, whatever the camera does.

Why several methods and not the best one: each has a case where it wins.

| | Screen space | Surface cache | Ray traced (live light) | Baked |
|---|---|---|---|---|
| Light from off the screen | no | yes | yes | yes |
| Follows doors, lamps, the sun | yes, on screen | yes, about a second | yes, below a second | no (levels of the day) |
| Small shapes, contact | good | from the screen, short range | best | texel size |
| Grain and blotches | some | least of the live ones | some | none |
| Graphics cards | all | desktop cards, faster with ray tracing units | with ray tracing units | all |

## 2. What it was made from

Only public descriptions: Unity's manual (*Surface Cache GI*, as quoted by search engines: the site itself could not be opened from where this was written), articles about it, and the GIBS talk. No code of another engine was read or copied. What they describe: patches in a grid around the camera, keyed by position and normal; irradiance as L1 spherical harmonics; rays from the patches whose hits are lit by other patches, so bounces add up over frames; smoothing over time and between patches; a lookup at low resolution with jitter.

What is different here:

- **The patches are live light's places.** The hash table, the scene for rays, the lamps and the sun were there. Patches on the screen and places that only rays hit are one table, so a hit needs no second kind of light.
- **Walls.** A cell can hold patches of up to four rooms, and every patch knows how far the next wall is in eight directions along its surface (section 4). Unity's documentation names thin walls as a weakness.
- **Rays know where the light is**: half of them go where the patch found light before.
- **SSGI's accumulation and filter** follow the lookup, so materials, forward, deferred and the debug views need nothing new.

## 3. A frame (`LiveLight.cpp`, `me_patches.slang`)

| Pass | Work |
|---|---|
| Sweep | forgets patches nobody asked for in 180 frames, a 32nd of the table per frame |
| Ask | every low-resolution pixel finds the patch it lies on, or makes it, and puts it on this frame's list |
| Update | per patch: one direction of the walls, the sun and a lamp from points on the patch, and rays into the half sphere (table below), each lit by the patch it hits |
| Gather | per low-resolution pixel: 3 or 4 patches around it at random places within a patch's size, put together; one short way over the screen for what is smaller than a patch |
| SSGI temporal, filter | 12 frames, three filter passes |

| Quality | A patch covers | Rays per patch (first frame) | Pixels |
|---|---|---|---|
| Low | 32 lines of 1080 | 4 (16) | quarter of the resolution |
| Medium | 24 | 8 (24) | half |
| High | 16 | 16 (32) | half |

- **Patches follow the picture, not its pixels.** A patch covers the same part of the picture at 1080p and at 4K, so the rays cost the same and only the lookup grows. Near the camera they are never smaller than *Patch Size* (0.25 m).
- **A patch** is a place (48 bytes) and 32 bytes more: luminance as L1 harmonics, chroma on average, the share of the sky, its walls, a short average. The directions of its light take another 128 bytes (64 parts of the sphere). 212 bytes with its key: 53 MB for 256 k.
- **New patches** begin with what a larger or smaller one at the spot knows, else with more rays.
- **Several views** in a frame (split screen, the editor) share the table; the first one updates it.

## 4. Light through walls

Two rooms can lie in one cell. Live light asks with a ray whether a place's anchor sees the point. A pixel looks at up to four patches, and four rays per pixel is what this method wants to avoid.

So a patch measures the way to the next wall along its surface in eight directions, one per frame. Along a straight wall the inverse of the distance is a cosine of the angle, so two directions give the wall between them exactly. In a corner between two directions the walls of either side are continued until they meet. The distances are stored as logarithms in a byte (steps of 2.5 %).

What did not work: distances on a linear scale (a patch made 2 cm from a wall had it at 0 or 5 cm: light got through), interpolating the distances themselves, and moving a patch's rays away from its anchor by the measured distance. Rays now start at a random point of the patch if a short ray from the anchor gets there, else at the anchor.

## 5. Following changes

A patch averages *Settle Frames* (24). A second, short average runs beside it. When the two are further apart than the noise explains, the long one is cut to six frames and grows again.

Live light's notes say this did not work there, and the reason holds: rare bright rays look like more light. Therefore more light needs a clearer difference (25 % and 1.5 times the noise) than less light (10 % and the noise). It still costs exactness in dim rooms lit through a door: 22 % too bright in the test, 4 % without the detection, but then a closed door leaves light in the room for seconds.

## 6. Cards without ray tracing units

The patches need so few rays that a tree in a compute shader is enough. `LiveTree` builds one compressed 8-wide tree per mesh (the format of `me.raytracing`, read by the shared `me_widetree.slang`) from the vertices read back from the card, on worker threads, and a tree over the objects every frame.

- Until 90 % of the scene's meshes have a tree, SSGI runs.
- **Not in it**: animated characters and soft bodies (they receive the light, and give none back), and live light's reflections.
- Compat and WebGPU have too few storage buffers and no buffer addresses: SSGI runs there.
- `ME_LIVE_LIGHT_TREE=1` uses the trees on a card with ray tracing units too, for tests.

## 7. Choosing (`globalIlluminationOf`)

- **The map** says whether there is live GI and which: the effects *Screen Space GI*, *Surface Cache GI*, *Live Light* as before, or *Global Illumination > Method* for one of them by name.
- **The quality level** (`giMethod`) and **the player** (`GraphicsSettings.GlobalIllumination`) say how, not whether: a map made without GI stays as it was made.
- A named method that cannot run falls to the next simpler one: ray traced, surface cache, screen space, bake. Several effects turned on work the same way.
- Only one runs, and all of them write what SSGI writes. `me_baselight.slang` remains the only place that decides where a surface's light comes from, so nothing counts twice.
- Live Light's reflections and sun shadows go with either ray method when that effect is on.

## 8. Checked and not checked

`livelight_tests --surface-cache` and `--tree`, software driver, 320 x 180, *Medium*, against the path tracer with 8 bounces, in the house of live light's tests:

| | Path tracer | Surface cache | Typical pixel | Own trees | Live light |
|---|---|---|---|---|---|
| Room with a window to the sun | 0.341 | 0.348 | 1.01 of it | 1.01 | 0.97 |
| Room with a red lamp | 0.406 | 0.409 | 1.01 of it | 1.05 | 0.96 |
| Both rooms without light, 5 and 10 cm walls | 0 | 0 | | 0 | 0 |

- **A door**: 44 % of the final light after a quarter of a second, 87 % after one. Shut again, 27 % is left after a second and 6 % after two.
- **A camera cut** into a room never seen: the first frame has 0.7 of its final light. Back in a known room: all of it.
- **Walking**: 3 to 5 % from a picture taken standing there.
- The validation layers are silent with the card's rays and with the engine's trees.

To be measured on a graphics card: the cost of each quality next to SSGI and live light at 1080p and 1440p, of the own trees next to the card's rays, memory, big maps, and how it looks in motion.

## 9. Not covered

- **Reflections of its own**: rough surfaces take theirs from the harmonics, as with SSGI; smooth ones from the screen, probes, or live light's rays.
- **Shapes smaller than a patch** come from the screen only: what hides them there takes their shading away.
- **Transparent surfaces, particles, fog and water** keep the bake or the sky, as with the other live methods.
- **Terrain vegetation** and plants with their own renderer are not in the scene for rays.
