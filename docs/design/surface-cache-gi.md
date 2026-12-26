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
| Sweep | forgets patches nobody asked for in 180 frames, a 32nd of the table per frame; dims all of them when the day grew darker (section 10) |
| Ask | every low-resolution pixel finds the patch it lies on, or makes it, and puts it on this frame's list |
| Update | per patch: one direction of the walls, the sun and a lamp from points on the patch, and rays into the half sphere (table below), each lit by the patch it hits |
| Gather | per low-resolution pixel: 3 or 4 patches around it at random places within a patch's size, put together; one short way over the screen for what is smaller than a patch, unless ambient occlusion is on: it then does that, no farther than a patch reaches |
| SSGI temporal, filter | 12 frames, three filter passes |

| Quality | A patch covers | Rays per patch (first frame) | Pixels |
|---|---|---|---|
| Low | 32 lines of 1080 | 4 (16) | quarter of the resolution |
| Medium | 24 | 8 (24) | half |
| High | 16 | 16 (32) | half |

- **Patches follow the picture, not its pixels.** A patch covers the same part of the picture at 1080p and at 4K, so the rays cost the same and only the lookup grows. Near the camera they are never smaller than *Patch Size* (0.25 m).
- **A patch** is a place (48 bytes) and 32 bytes more: luminance as L1 harmonics, chroma on average, the share of the sky, its walls, a short average. The directions of its light take another 128 bytes (64 parts of the sphere). 212 bytes with its key: 53 MB for 256 k.
- **New patches** begin with what a larger or smaller one at the spot knows, or one beside it, else with more rays. In a pixel's sum they weigh little for their first eight frames.
- **What only rays see is coarse** (`liveCoarse`): a hit looks its light up in patches of 2 m and larger, a quarter of the ray's way. The sun is asked for at every hit with a ray of its own, because a sunlit spot is smaller than that. Section 10 says why.
- **When more patches are asked for than a frame can update**, chance decides, weighted by need: new patches on the screen first, settled ones and those only rays see last. A full bucket of the table gives the place that was unused longest to the new patch.
- **A pixel's direction is that of the surface, not of its normal map**: the mean of 4 x 4 normals around it that lie in one plane. One woven cloth would otherwise be split over patches of every direction.
- **Several views** in a frame (split screen, the editor) share the table; the first one updates it.

## 4. Light through walls

Two rooms can lie in one cell. Live light asks with a ray whether a place's anchor sees the point. A pixel looks at up to four patches, and four rays per pixel is what this method wants to avoid.

So a patch measures the way to the next wall along its surface in eight directions, one per frame. Along a straight wall the inverse of the distance is a cosine of the angle, so two directions give the wall between them exactly. In a corner between two directions the walls of either side are continued until they meet. The distances are stored as logarithms in a byte (steps of 2.5 %).

What did not work: distances on a linear scale (a patch made 2 cm from a wall had it at 0 or 5 cm: light got through), interpolating the distances themselves, and moving a patch's rays away from its anchor by the measured distance. Rays now start at a random point of the patch if a short ray from the anchor gets there, else at the anchor.

## 5. Following changes

A patch averages *Settle Frames* (24), and two to four times as many while its light does not change. A second, short average runs beside it (6 to 16 frames, the more the fewer rays a patch has). When the two are further apart than the noise explains, the long one is cut to the length of the short one and grows again.

Live light's notes say this did not work there, and the reason holds: rare bright rays look like more light. Therefore more light needs a clearer difference (25 % and 1.5 times the noise) than less light (10 % and the noise). Without the detection a closed door leaves light in the room for seconds.

Lamps get more than that, because they are switched often and the engine knows when:

- **What lamps send straight to a patch** has little noise and is averaged on its own, over four frames (its color takes the spare word of the patch).
- **A lamp that was just switched** is on a list of up to eight, with how much of its light is news. A patch compares what that lamp can give it with the light it has, and shortens its average by as much. Walls are not asked, so a room next door is a little less calm for half a second.

**A trap: numbers that fill the square evenly over many frames.** The guide learns from the rays of a frame. When the next frame's numbers continue the same sequence, they depend on what the guide learned from, and the result is no longer right on average: a dim room behind a door came out 12 % too bright. Every frame now starts at a random place, and the numbers are even within a frame only.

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

`livelight_tests --surface-cache` and `--tree`, software driver, 320 x 180, *Medium*, against the path tracer with 40 bounces (with 8, as live light was measured first, the reference is up to 13 % too dark), in the house of live light's tests, after 80 frames, with the irradiance formula of [SSGI](ssgi.md), section 20 (before it, all of these rooms came out 4 to 18 % darker):

| | Path tracer | Surface cache | Typical pixel | Own trees | Live light |
|---|---|---|---|---|---|
| Room with a window to the sun | 0.351 | 0.350 | 0.98 of it | 0.93 | 1.06 |
| Room with a red lamp | 0.421 | 0.391 | 0.93 of it | 0.94 | 1.00 |
| Both rooms without light, 5 and 10 cm walls | 0 | 0 | | 0 | 0 |

- The last bounces take a few seconds: after 250 frames typical pixels are at 1.05 and 1.02.
- **A dim room lit only through a door**: 0.0202 of 0.0209, typical pixels 1.01, after five seconds. 89 % is there after a second, 98 % after two. Shut again, a fifth is left after a second and 4 % after two.
- **A lamp that is carried around** (1 m/s and faster): 0.1 % flicker from frame to frame, 2.3 % off the settled picture. Switched off, 13 % of the picture's light is left after half a second and 6 % after one (49 and 26 % before section 5's lamps). Switched on, 93 % is there after a second.
- **A camera that turns 150 degrees in a quarter of a second**: 3 % off when it stops.
- **A camera cut** into a room never seen: the first frame has three quarters of its final light. Back in a known room: all of it.
- **Walking**: 3 to 5 % from a picture taken standing there.
- The validation layers are silent with the card's rays and with the engine's trees.

To be measured on a graphics card: the cost of each quality next to SSGI and live light at 1080p and 1440p, of the own trees next to the card's rays, memory, big maps, and how it looks in motion.

## 9. Not covered

- **Reflections of its own**: rough surfaces take theirs from the harmonics, as with SSGI; smooth ones from the screen, probes, or live light's rays.
- **Shapes smaller than a patch** come from the screen only: what hides them there takes their shading away.
- **Transparent surfaces and lit particles** take the light of the surfaces around them, from a coarse grid ([ssgi](ssgi.md), section 24). **Fog and water** keep the bake or the sky, as with the other live methods.
- **Terrain vegetation** and plants with their own renderer are not in the scene for rays.

## 10. Flicker in detailed scenes (found with Intel's Sponza)

The house of the tests has a dozen boxes. In Sponza (1.1 million triangles without its plants) the picture flickered, and three faults came out.

**The table ran over.** Every hit of a ray asked for a patch of the smallest size, 0.25 m, wherever it was. Each of those sends rays and asks for more. About 100 000 patches wanted new light in a frame, 16 000 got it, and 95 % of the table's buckets were full, so patches that came into view had no place at all. With coarse patches for hits:

| 640 x 360, *Medium* | before | 1 m | 2 m |
|---|---|---|---|
| Patches in use | 155 000 | 59 000 | 26 000 |
| Full buckets | 95 % | 0 | 0 |

A camera that moves 1 cm per frame, against the same view settled, in blocks of 16 x 16 pixels, software driver:

| | typical block off by | a tenth of them more than |
|---|---|---|
| before, *Medium* | 6.1 % | 28.8 % |
| now, *Low* | 3.6 % | 13.4 % |
| now, *Medium* | 2.1 % | 8.1 % |
| now, *High* | 1.8 % | 7.0 % |

Live light uses 1 m for its hits: it asks for no exact sun there, and 2 m made the rooms of the tests up to 19 % too bright.

**Black areas with square edges grew from the edge of the picture.** The normal made from depth took the neighbor outside of the picture, which is the pixel itself, and came out as not a number. Accumulation and filter then carried it on. `meScreenNormalFromPositions` now leaves such a neighbor out.

**The light of noon stayed through half of the night.** Averages of 24 frames, passed on from patch to patch, take hundreds of frames to forget light that is 4000 times brighter. `csPatchArguments` now compares how bright the sun and the sky are with the frame before, and `csPatchSweep` dims every patch in the table by as much and shortens its average. The lamps' share stays. When the day grows brighter only the averages get shorter: lamplight must not flash. `livelight_tests --only night`: the room is at its night level within 120 frames, before it was seven times too bright after 240.

**At *Low* the light rose and fell with a still camera.** The short average that notices changes (section 5) covered six frames. With four rays per patch that is too few: noise passed for a change, the long average was cut, and the patch began anew. The short one now covers 16 frames at *Low*, 8 at *Medium* and 6 at *High*, and a patch whose light does not change averages four, three and two times *Settle Frames*. Slow unevenness in `ssgi_quality --scene contact` at *Low*: 5.4 % before, 1.7 % now (*Medium* 1.7 %).

**Without ray tracing units the table began with whatever was in its memory.** The order to clear it was lost while the scene's trees were still being built.

`livelight_tests --only crowded` moves a camera past 400 boxes with a table and a budget that are too small.

What is left: dim corners take a second or two until every bounce is there, and *Low* in motion is off by twice as much as *High*.
