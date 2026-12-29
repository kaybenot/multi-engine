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
| Update | per patch: one direction of the walls, a lamp from points on the patch, and rays into the half sphere (table below), each lit by the patch it hits |
| Filter | per updated patch: its light smoothed with the 5 x 5 patches around it, and over six updates (section 12) |
| Gather | per low-resolution pixel: the 3 x 3 patches around it, weighted by a spline, without chance; two sizes where one gives way to the next. One short way over the screen for what is smaller than a patch, unless ambient occlusion is on: it then does that, as far as three patches |
| SSGI temporal, filter | 12 frames, three filter passes |

| Quality | A patch covers | Rays per patch (first frame) | Pixels |
|---|---|---|---|
| Low | 32 lines of 1080 | 12 (48) | quarter of the resolution |
| Medium | 24 | 16 (64) | half |
| High | 16 | 24 (64) | half |

- **Patches follow the picture, not its pixels.** A patch covers the same part of the picture at 1080p and at 4K, so the rays cost the same and only the lookup grows. Near the camera they are never smaller than *Patch Size* (0.25 m).
- **A patch** is a place (48 bytes) and 80 bytes more: luminance as L1 harmonics, chroma on average, the share of the sky, its walls, a short average, and the smoothed light pixels see. The directions of its light take another 128 bytes (64 parts of the sphere). 260 bytes with its key: 65 MB for 256 k.
- **New patches** begin with what a larger or smaller one at the spot knows, or one beside it, else with more rays. In a pixel's sum they weigh little for their first eight frames.
- **What only rays see is coarse** (`liveCoarse`): a hit looks its light up in patches of 1 m and larger, a quarter of the ray's way. The sun is asked for at every hit with a ray of its own, because a sunlit spot is smaller than that. Section 10 says why.
- **Settled patches rest.** On the screen a settled patch is updated in every fourth frame, one that only rays see in every sixth. Section 11 says what wakes them.
- **When more patches are asked for than a frame can update**, chance decides, weighted by need: new patches on the screen first, settled ones and those only rays see last. A full bucket of the table gives the place that was unused longest to the new patch.
- **A pixel's direction is that of the surface, not of its normal map**: the mean of 4 x 4 normals around it that lie in one plane. One woven cloth would otherwise be split over patches of every direction.
- **Several views** in a frame (split screen, the editor) share the table; the first one updates it.

## 4. Light through walls

Two rooms can lie in one cell. Live light asks with a ray whether a place's anchor sees the point. A pixel looks at up to four patches, and four rays per pixel is what this method wants to avoid.

So a patch measures the way to the next wall along its surface in eight directions, one per frame. Along a straight wall the inverse of the distance is a cosine of the angle, so two directions give the wall between them exactly. In a corner between two directions the walls of either side are continued until they meet. The distances are stored as logarithms in a byte (steps of 2.5 %).

What did not work: distances on a linear scale (a patch made 2 cm from a wall had it at 0 or 5 cm: light got through), interpolating the distances themselves, and moving a patch's rays away from its anchor by the measured distance. Rays now start at a random point of the patch if there is surface under it and a short ray from the anchor gets there, else at the anchor (section 11).

## 5. Following changes

A patch rests once it has averaged *Settle Frames* (24, *Low* times 2, *Medium* 1.5), and goes on averaging up to four times as many while its light does not change. A second, short average runs beside it (8 to 16 frames, the more the fewer rays a patch has).

How far the two are apart, in what single frames are off, says how fast the long one follows: not at all when they agree, as fast as the short one when they are clearly apart, smoothly between. Beyond half of that the patch also forgets what it gathered. More light needs a clearer difference than less light, because rare bright rays look like more light. All this only where something moved, a lamp was switched or the sun jumped in the last 120 frames. Elsewhere nothing is taken for a change: in a dark hall a rare bright ray looks like one (section 13). Section 12 says why there is no threshold.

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

**At *Low* the light rose and fell with a still camera.** The short average that notices changes (section 5) covered six frames. With four rays per patch that is too few: noise passed for a change, the long average was cut, and the patch began anew. The short one now covers 16 frames at *Low*, 8 at *Medium* and 6 at *High*, and a patch whose light does not change averages longer than *Settle Frames* (section 5). Slow unevenness in `ssgi_quality --scene contact` at *Low*: 5.4 % before, 1.7 % now (*Medium* 1.7 %).

**Without ray tracing units the table began with whatever was in its memory.** The order to clear it was lost while the scene's trees were still being built.

`livelight_tests --only crowded` moves a camera past 400 boxes with a table and a budget that are too small.

What is left: dim corners take a second or two until every bounce is there, and *Low* in motion is off by twice as much as *High*.

## 11. Patches that rest, and light that was not there

**Cost.** On an RTX 3070 at 2560 x 1440 the patches' update was more than half of the method (*Low* 2.0 of 3.8 ms, *Medium* 3.2 of 6.0), with a still camera as much as in motion: every patch in view was updated in every frame. Now one whose average is full is updated in every fourth to sixth frame. Sponza at *Low*, 480 x 270: about 15 000 updates a frame while the camera moves, about 6500 once it stands. In motion the update costs what it did. The times on a card with this change are still to be measured.

A patch that is looked at less often notices less. With nothing else, the closed door of the tests left half of its light in the room after a second. So patches rest late and are woken:

- around what moved (five times its size), around a lamp that was switched or carried (its range), and everywhere when the sun jumps, for 120 frames (`LiveLight::wakePatches`);
- everywhere, for a while, when one in 14 of the updated patches that knew their light sees it change (`csPatchArguments`). New ones do not count: a moving camera makes them all the time, and kept every patch awake;
- a patch rests in full only when its average is full: with less, light that goes from wall to wall came too late, and a room with a lamp was 2 to 4 % darker after 80 frames;
- a patch whose new light looks half like a change looks again in the next frame.

What did not work:

| Tried | Result |
|---|---|
| Asking from one pixel in 16 per frame | what a moving camera uncovers had no patches in time: a tenth of the blocks off by 26 % instead of 11 %, 7 % too bright on average |
| New patches forget their first frames faster (a half or a whole frame's growth instead of a quarter) | in motion a tenth of the blocks off by 14 % and 17 % |
| Twice the rays until a patch has 24 frames | no difference after a move |

So after a move the light still takes about two seconds to come to rest.

**Sky in the shade.** Rays started anywhere in a patch's cell, in the plane of its anchor. Next to a round pillar or a fold of cloth that is a point in the air, and from there a ray sees the sky the pillar never does. A short ray now looks for the surface under the point; without one the ray starts at the anchor. A pillar that sees next to no sky, only the sky's direct light: 4.1 thousandths before, 2.5 now, where about 1.3 are right (the path tracer's light and the renderer's own reflections and black level). The purple floor in the shade by day is in the path tracer's picture too.

**White squares on dark cloth.** The short way over the screen adds a noisy difference, and on very dark cloth it could take away more light than there was. Screen-space GI's accumulation made squares of 8 pixels out of that, brighter and brighter, and they stayed. The light a pixel gathers is now never below nothing, and has no more direction or color than light can have. On the RTX 3070, three starts: none, where up to 913 white pixels were before.

## 12. Coloured stains (Sponza's arcade)

After section 11 the dark arcade still showed red, green and violet stains of half a metre on its walls, at other places after every turn of the camera, and they stayed for a second with the camera at rest. The measurements until then looked at brightness per block of the screen and never at the colour of one place, so they did not show it. Now places fixed in the world are followed, their colour apart from their brightness, and the path tracer says what each should be.

**Why.** The wall gets a nine-hundredth of the light in the sun, most of it from few directions: a slit of courtyard, a lit fold of cloth. A patch finds those with one ray in a hundred. Each patch averaged its own rays only, so each had its own colour until its average was long.

**What changed.**

- **Patches are smoothed with the patches around them** (`csPatchFilter`). How much a neighbour counts follows from how unsure both are: where the light really changes from patch to patch, it stays. Two patches count for each other only when each sees the other past its walls, and only as far as their walls are known (three sizes). The smoothed light is stored beside the patch's own and never averaged again, so nothing spreads further than two patches.
- **Pixels blend patches without chance.** Random lookups looked right on average, but left noise for the accumulation on the screen, which starts anew wherever the camera uncovers something. A quadratic spline over 3 x 3 patches has neither noise nor lines.
- **The guide keeps what it knew.** Every direction faded in every frame in which no ray went there. With few rays the small bright spots were forgotten and found again, each time as a stain. Now a direction changes only when a ray went there.
- **More rays**: 12, 16 and 24 per patch instead of 4, 8 and 16. This is the part that costs, and the first to look at again.
- **The cache starts when the scene is there.** With ray tracing units the meshes are built over several frames, and light was gathered from the first one: rays saw the sky where walls were still missing, and the halls kept that light for about a hundred frames, hundreds of times too bright at first. Until everything is built, the light now comes from the screen, and its accumulation starts anew when the rays take over.
- **The grid lies a third of a cell off the world's origin.** A floor at height 0 lay on the border of two layers of cells and belonged to either by rounding.
- **Hits look their light up in patches of 1 m instead of 2 m.** Cells of 2 m reached far into the next room and brought its light through a thin wall.
- **No threshold for changes.** Until now a patch whose short average left the long one by more than a set difference was cut back to the length of the short one, 6 frames. On a dark wall chance alone did that again and again, each time with a new stain while the camera stood still. Now it follows smoothly and remembers four times as long (section 5).
- **The limit for bright rays no longer follows the eye alone.** A ray's light was cut at 12 after exposure. The more the eye opened in a dark hall, the more of the sun's bounced light was cut: the arcade was 0.65 stops too dark at EV 5. What the sun can light is now never cut.
- **Ambient occlusion reaches as far as three patches** (0.75 m near the camera). Up to one patch it could hardly be seen. At a place in Sponza with many edges, 50 % of the path traced picture's fine shading was there without it, 44 % with the short reach, 77 % now.

Points on the walls of Sponza's arcade, averaged over 15 cm, 100 frames with the camera at rest after a turn (*Low*, 320 x 180, software renderer, one run each; two runs of the same code differ by up to a half):

| | light wanders (typical, a tenth more than) | colour |
|---|---|---|
| before | 3.7 %, 8.3 % | 0.8 %, 2.9 % |
| smoothed patches, more rays | 1.4 %, 3.4 % | 0.4 %, 0.8 % |
| and no threshold | 0.7 %, 2.3 % | 0.2 %, 0.8 % |

**Right after a turn** the walls uncovered are lit by patches that are new. They now shoot six times the rays until they have averaged 16 frames (twice until 8 before). Between 20 and 45 frames after the turn, light wanders by 0.9 % typically and 1.9 % at the worst tenth of places (three runs), against 1.3 % and 2.9 to 4.6 % (two runs).

What did not work: a wider filter for new patches, eight times the rays for the large patches that rays hit, and more rays for patches with few neighbours (door frames, the edges of walls), all within the difference between two runs of the same code.

Leaves that lie a few centimetres under others in the shade are up to two stops too bright: a patch cannot tell them apart. That is left to ambient occlusion.

Walls come out 0.3 to 0.5 stops brighter than the path tracer's. The cost on a card has not been measured with this change, and will be higher.

**Compared with Unity's surface cache** (its manual, version 6000.7, its authors' talk and its published source, read to understand the method; nothing of it was copied or translated). The smooth following of changes and the long memory are its idea. The same: patches fixed in the world and keyed by position and direction, rays from patches and not from pixels, hits that read the cache, a filter between patches, blending at a low resolution, fine detail left to ambient occlusion. Different here: directions are guided (theirs are uniform), patches know the walls around them (theirs do not, so light can leak along a floor), sizes grow with the distance in a hash table (theirs are cascades), and there is still a short accumulation on the screen.

## 13. Spots that come and go in dark halls

With section 12 the spots were still there. On an RTX 3070, in Sponza by the red door at noon, between 59 and 63 % of the picture moved by more than 3 L* within 24 seconds with the camera at rest, and the worst place by 47. The numbers of section 12 missed it: they were taken at brighter places, and as medians. From now on a picture counts as calm only when its **worst** places are, in a dark hall, on the picture as the eye sees it (blocks of the tonemapped picture in L*, also brightened four times).

**Why.** The wall by the door gets a ten-thousandth of what a wall in the sun sends. One ray in thousands brings nearly all of it. Three things made a spot out of each such ray:

1. **A lucky ray looked like a change of the light.** The short average jumped, the long one followed it, and forgot what it knew. Section 12's smooth following only made that less sudden.
2. **The filter kept spots.** It let neighbours count less where the light really differs. A patch that no lucky ray has found yet looks surely dark, and one just found surely bright.
3. **The guide forgot.** It learned the mean of what a direction sent, so a small bright gap in a dark direction hardly counted, and a few rays that missed it wiped it out.

**What changed.**

- **Light of rare bright rays is kept apart and spread.** What a frame brings a patch above twice the light it shows goes into a second store (`rare`). It is averaged as long as the rest, but shown only through `wide`: light that wanders from patch to patch over the wall and is renewed from `rare` by a thirty-second in every update (a quarter where something moved). Neighbours count by how alike their shown light is, so a wall in the sun does not light the hall behind it. Nothing is cut off, so rooms are as bright as before. Rays that hit a patch find the same sum (`liveWide`).
- **No single ray colours a wall.** A sunlit leaf seen by one ray brought thousands of times the light of the wall, and spread over it, it turned the wall green for half a minute. An update brings at most 64 times the light a patch shows (not while something changes), and the rare light is averaged over up to 512 updates.
- **Narrow and round things**, ribs of a vault and columns, have no patches beside them in their plane. They take the wide light from the larger patches at the spot.
- **Following a change needs a reason**: something moved, a lamp was switched or the sun jumped nearby (`liveAwake`). Elsewhere the long average just goes on.
- **The filter counts neighbours whatever their light is.** Walls between them still separate them.
- **The guide learns the root of the mean square** per direction, keeps 98 % of it at every ray that way, and takes a tenth of a neighbour's in every update, so a gap that one patch found is soon known to the wall.

A patch's record grew from 48 to 80 bytes: 260 bytes with place, guide and key.

- **A start is a start.** When the surface cache was not in use for five seconds, its ray scene had let the meshes go. Chosen again, it gathered light at once, before the walls were back, and the long averages kept that for minutes: the dark arcade began 7.6 times too bright. Now the scene counts as incomplete after any such pause, and the cache begins anew when its last wall has come.

On an RTX 3070 at 2560 x 1440, with the door and a dark aisle of Sponza at rest and in pictures brightened eight times, the coloured spots that came and went are gone at all three levels. The settled light is within 0.12 stops of the path tracer's in the middle (0.55 too dark before). That was measured before the last item above.

In the cloud, at the same place (320 x 180, software renderer, picture brightened four times, from the 60th frame after a cut on):

| part of the picture off by 4 L* or more, worst | *Low* | *Medium* |
|---|---|---|
| before | 25 %, 27 L* | |
| now | 1.0 %, 11 L* | 1.3 %, 8 L* |

What is left there is light that still settles, not spots that come and go.

## 14. Rays side by side, and black folds of cloth

**Cost.** On an RTX 3070 at 2560 x 1440, by the door, all of GI took 8.8 ms (*Low*) and 12.4 ms (*Medium*), 14 and 21 while the camera turned. Nearly all of it was one step: 6500 patches, each shooting its 12 to 72 rays one after another in one thread. So few threads leave most of the card idle, and all wait for the longest. Now `csPatchPlan` gives every patch its *looks* of four rays from one point, `csPatchShoot` runs a thread per look, and `csPatchUpdate` adds up what they found (80 bytes per look, 5 MB). When all patches together want more looks than the limit (16000, 24000 and 40000 for *Low*, *Medium* and *High*), each gets fewer, and never less than one. For 120 frames after a cut the limit is the whole list (59000): everything is new then, and with a small one the spots of the first two seconds are more than twice as many.

RTX 3070, 2560 x 1440, by the door, all of GI, still and turning at 40 degrees a second:

| | *Low* | *Medium* |
|---|---|---|
| a thread per patch | 8.8 ms, 14.2 ms | 12.4 ms, 21.4 ms |
| a thread per look | 4.2 ms, 5.3 ms | 5.3 ms, 6.5 ms |
| with the limit, neighbors ask once | 3.1 ms, 3.4 ms | 4.8 ms, 5.6 ms |

**Black folds.** After a fresh start, folds of Sponza's curtains stayed black for seconds, and single round holes for minutes:

- A patch keeps the spot of the pixel that made it. When that lies a hair behind the cloth, every ray ends at once. Rays now start from the surface the ray scene has there, and a patch whose spot has none takes a new one once.
- A fold has no patches beside it in its plane, so nothing helped a patch that found no light by itself. Now the larger patches at the spot count too, with the light they show and not only the wide one, and only when nothing stands between the two: larger than a wall is thick, they know the room behind it as well.
- While a map loads, the first objects make a whole scene, but not all of it. When it has stopped growing and is a quarter larger, light begins anew.
- Without ray tracing units, a mesh's tree comes some frames after the mesh. Only then does the light change, so only then the patches around it wake.

What the card showed next: with the limit of one update at 1000 times the light a patch shows, a wall beside sunlit cloth turned orange within
half a minute, so it was 64 again. And a limit that is a multiple of what is shown keeps a patch that shows nothing black for good: folds of cloth
were past their first updates before any light had bounced to them. Such a patch now counts as one the eye can just see (`LIVE_FAINT`).

## 15. Woven cloth, and two starts that end in two places

- **Color and brightness of rare light have limits of their own.** With 64 for both, the wall by the door stayed more than a stop darker after a start straight into the surface cache than after one with another method first: a patch that settled low could not take the rays it lives on. Brightness may now be 256 times what is shown, color 64 times; the rest takes the color of the light known there. Both hold from the 16th update on. (Holding them from the first made new patches dark for a minute, and white where a bright ray came first. A new patch also shows next to nothing, and a color over next to nothing has no limit: on the card one such value reached every patch within seconds and all of GI went black. Light too faint to see now has no color, and nothing that is not finite is ever stored.)
- **A patch lies as the surface does.** The normal of a pixel has the threads of a woven cloth in it (the normal map). Rays that left along it went into the cloth's own surface and found darkness: black, ragged blots on Sponza's curtains. A patch now turns to the normal of the triangle that rays meet at its spot, as far as it stays on its side of the cell, and a direction into the surface is mirrored out of it.
- **Rays of a patch start from one thing.** Their starts are spread over the cell, onto whatever surface is there. Beside the narrow red curtain a turquoise one hangs in the sun; its light, shown on red cloth, was the black hole. A start now has to be on the same object, facing the same way.
- **The spot is looked for from the spot.** It was looked for from a little above, along the normal: with another fold in between, the patch came to stand on that one's far side, in the sun. The light of the sunlit side then lay on the shaded cloth in gray and black patches. Now the nearest surface along the normal counts, seen from the spot itself.
- **Folds that still lack light borrow it.** A patch with few neighbors that has less than a third of the light, in any of the three colors, of a larger patch at the same spot shows what that one does. Not on whole walls (dark corners came out 8 % too bright) and not while light changes there (a door that shut stayed lit).

The test scene in the cloud had smooth normals and showed none of this. Tilting the normals of its red cloth at random did.

## 16. Colored spots after a move

Kamil's last complaint: where a move uncovers places the cache knows nothing about, colored spots show for a moment. A turn of 75 degrees in 25 frames shows them in the cloud: on a dark wall, each new patch met one bright ray or none, and showed it. Compared with the settled picture, brightened six times, the worst color error right after the turn was 21, half a second later 11.

- What new patches found of rare light is averaged with what the patches around them found, until they are 64 updates old.
- A new patch takes the light of a larger one up to four sizes above it (rays keep those where nobody looks), and for 12 updates instead of 8.
- The color of rare light counts for a third at first and fully after 12 updates.

Now it is 6 and 3, and what is left changes smoothly.

## 17. Very Low, and numbers of its own

Kamil asked for a way to have the effect very cheaply. *Very Low* (patches of 48 pixels, 8 rays, at most 32,000 rays a frame, one of four pixels asks for its patch in a frame) comes before *Low*, so the other qualities are 2 to 4 now. In the cloud, after the turn of section 16, its worst color error is 8, less than *Medium* had before that section. Times on the RTX 3070 are still to be measured.

Kamil then compared them in the demo: Very Low looks very good for its price, and what the finer ones add is not worth the frames they take. So every quality level starts with it (until then Very Low, Low, Medium and High on the levels Low to Ultra). A project that has saved its levels keeps its numbers. In the test rooms Very Low is as exact as Medium (typically 0.98 and 0.93 of the path traced light, Medium 0.96 and 0.93). It follows changes more slowly: a second after a door opened 59 % of the light is there (Medium 78 %), two seconds after it shut 24 % is left (Medium 9 %).

A quality level, and a game for its player, can also set the numbers one by one: patch size, rays of a patch, rays of a frame, resolution. The way a quality is made of them stays the engine's.

## 18. Light through a thin wall, now and then

The test of a house with thin walls failed about once in 20 runs: a dark room kept some light of the bright one next door. With an empty cache before every room it showed in 28 % of the starts within 4 frames, so changes could be judged in minutes. A patch knows the walls around it in eight directions, and two things went wrong with that:

- A patch that a ray has just made has not looked for its walls yet, and counted as one without any. Now a ray asks.
- Beside a corner, or where a wall ends, eight directions allow more than one reading, and the wrong one looked past a wall of 10 cm. A new patch then began with the light of the other side, and what lives on many bounces kept it for minutes. Light that is carried on (what a ray finds at its hit, what a new patch begins with) now asks a ray where the readings differ. Pixels do not: they ask far more often, and show a mistake only where they are.

The spot a patch shoots from is also looked for from a hair above the surface. A ray from the surface itself can miss it and find the other side of a thin wall.

One start in 128 is left, with a thousandth of the bright room's light.

## 19. Light through curtains and leaves

On the graphics card the big red curtain of the demo changed its brightness 13 times with the method: 6.3 cd/m² with light probes, 0.9 with screen space, 0.5 with the surface cache, 0.2 with rays. What the material lets through (35 %) times the light on its sunlit side gives 3 to 14. The light on its front was right with all of them. What came through it was missing: the material took the sky for the light behind it, and as much of it as the *front* is open. Under a vault that is next to nothing.

Harmonics over the whole sphere in the patches or in the shared picture were no way out: a pixel that gathers light does not know its material, and every other surface would pay for them. But the memory of light that screen space keeps ([its §26](ssgi.md#26-light-that-is-not-in-the-picture)) is a grid of probes in the world that know the light from all sides, and what each of them can see.

- Leaves and cloth now take the light behind them from the probes of that grid that stand on the far side (`meLightBehind`). Light probes a map has go first, and where the grid knows nothing all is as before.
- The surface cache and the ray traced method fill the same grid, but only in a scene with a material that light shines through (`ExtensionFrame::leaves`). The light on the front stays that of their rays (`lightMemoryCorner[0].w`), so nothing is counted twice.
- Beside them a quarter of the grid's rays is enough: 384 of the 12,288 probes have their turn in a frame, 25,000 rays. New and changed ones have it in every frame, as with screen space ([why](ssgi.md#29-a-probe-that-starts-again-is-seen)). A change is noticed later: a lamp that is switched shows through a curtain after one to two seconds.

**Test**: `livelight_tests --only curtain`, a curtain in the doorway of a dark room, the room behind it in the sun. Against the light the path tracer finds on both sides of the cloth:

| method | before | now |
|---|---|---|
| ray traced | -5.7 stops | -0.1 |
| surface cache, with ray tracing units or its own tree | -5.7 | -0.1 |
| screen space | -0.8 | +0.5 |

**Limits.** Light that shines through is in the picture, but not in the rays: they take a curtain for a wall, so it does not light the room behind it. The probes stand 1 m apart near the camera, so a fold does not have its own light behind it. What the grid costs beside the surface cache on a graphics card is not measured yet.

## 20. In a moving car

Patches on what moves as one, a car with all that is in it, are kept in a space that moves along: [moving-light.md](moving-light.md).

## 21. Where the time goes, and five levels (0.11.0)

*Very Low* was good enough to be the default everywhere, and still took more than the 2 ms we want to spend on GI at 1440p: 3.5 to 4.4 ms on the RTX 3070 with all that belongs to it, 1.9 to 2.5 of them for the patches. *Low* took the same time as *Very Low*. The numbers below are of the photoreal demo (Sponza with plants and curtains), 2560x1440, High.

### The passes wait for their longest thread

What one would try first saves nothing. A third of the patches, half of the rays, a quarter of the rays a frame may have: the same time. With a cap on the patches that get new light in a frame:

| patches | rays | Rays | Update | Filter | patches together |
|---|---|---|---|---|---|
| 128 | 1536 | 0.34 | 0.11 | 0.09 | 1.03 |
| 1330 | 7250 | 0.44 | 0.16 | 0.14 | 1.23 |
| 4240 | 7090 | 0.41 | 0.23 | 0.23 | 1.48 |
| 5710 | 8000 | 0.44 | 0.28 | 0.27 | 1.52 ms |

There are only a few thousand threads, the graphics card holds all of them at once, and a pass ends with the thread that takes longest: many rays, or many looks into the table of patches, one after the other. (Software rendering shows the opposite, time in proportion to the work. Measurements of this have to come from a card.) So:

- **The work of a thread was split.** Where a patch's rays start is worked out first (`csPatchStart`), then every ray has a thread of its own (`csPatchShoot`). What stands around a patch and the light of its neighbors are shared among eight threads (`PATCH_THREADS`). GI took 0.7 to 0.8 ms less, with the same picture.
- **Rays run side by side.** The light around the camera, for what shines through leaves and curtains (section 19), has nothing to do with the patches. Its rays run beside theirs, without a barrier between: 0.13 to 0.19 ms less.
- **Work whose result is known is not done again.** The tree over all objects that rays look through is built only when an object appeared, went, moved or changed its shape. The sweep over the table of patches (which of them nobody asked for lately) goes over a part of it in every frame, and over all of it only when the hour of the day changed the light of everything. A patch without walls around it does not ask in which direction they are.

What was tried and dropped: rays that pass through many cut-out leaves are the longest of all. With every leaf solid the rays took 0.27 to 0.54 ms less, but the light under plants was wrong; with at most 4, 8 or 16 looks at leaves for a ray and solid ones after that, at most 0.1 ms was left of the gain.

### The levels

| level | resolution | new light | patches | was in 0.10 | GI, ms, at three places |
|---|---|---|---|---|---|
| Very low | an eighth | over two frames | 48 pixels, 8 rays | | 1.9 / 1.6 / 2.0 |
| Low | an eighth | every frame | 48 pixels, 8 rays | | 2.5 / 2.2 / 2.6 |
| Medium | a quarter | every frame | 48 pixels, 8 rays | Very low | 3.5 / 2.8 / 3.6 (0.10: 4.3 / 3.5 / 4.4) |
| High | a quarter | every frame | 32 pixels, 12 rays | Low | 0.1 to 0.3 more than Medium |
| Very high | half | every frame | 16 pixels, 24 rays | High | 2.8 to 3.5 more than Medium |

(RTX 3070, the photorealistic demo at 1440p, level *High*: a hall by day, columns in its courtyard by day, the hall at night. All passes of GI together, with those that filter it.)

The resolution at which pixels look the light up is what saves time without a visible difference. Below that only passes that do not run save any: *Very low* shoots its rays in one frame and works out what they found in the next (`QualityLevel::surfaceCacheFrames`). The picture at rest is the same; the light of a lamp that was switched off takes twice as long to go. After a cut both halves run in every frame.

The old *Medium* is gone: it took as long as *High* and looked the same.

**Projects that were saved before** keep what they had. The level is stored under a new name, `surfaceCacheLevel`; where only the old `surfaceCacheQuality` is found, 1 to 4 become 3, 4, 5 with the patch size and the rays of the old *Medium*, and 5. In C# the names of `SurfaceCacheQuality` moved: `VeryLow` is cheaper than it was, what it meant is `Medium`.

### Light that fed itself

In about one of eight runs along the arcade ([in motion](gi-in-motion.md)), a pillar that has to be nearly black began to glow, up to nine times too bright, and stayed so. The rays were right: with every light they carry on checked by another ray, it happened as often. The light came from patch to patch. That of rare bright rays is averaged with the neighbors, each counted by how much its light is like the patch's own: `min / max` of the two. A dark patch beside one a thousand times brighter then took a thousandth of a thousand times its light: about as much as it has itself, with every update, and passed that on. With the square of that ratio (`patchLikeness`) it takes a thousandth of its own. In 140 runs since (20 of them on the graphics card) none glowed, walls, cloths and leaves kept their brightness, and it costs nothing.

### Light from behind

While the camera turned, the shaded sides of pillars and columns went black in a band beside the lit side: 30 pixels wide at 1440p on *Medium*, 50 to 60 at an eighth of the resolution. A thin black line stood there at rest as well. This is as old as the passes of screen-space GI that the surface cache uses ([ssgi.md, section 33](ssgi.md#33-light-carried-around-a-corner)), the lower resolution only made it wider. The patches mix their light with those around them in the same way, and turn it the same way now.

A last cause of black lines and dots at edges, which a moving camera drew out into streaks, was the normal of the texels there: [ssgi.md, section 35](ssgi.md#35-a-texel-at-an-edge-takes-one-of-its-sides).
