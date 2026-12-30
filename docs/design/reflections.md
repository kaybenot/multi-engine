# Screen-space reflections of rough surfaces

In the photorealistic demo screen-space reflections put hard green and white patches, a picture of the sunny yard, on a rough wall in the shade and stains on the floor, and both flickered. With reflection probes alone the place looked right. This note says why, what changed (`shaders/screenfx.slang` `csSSR`, the new `shaders/reflections.slang`) and what was measured.

## 1. Why it was wrong

- A rough surface reflects light from a wide cone. One ray per texel went along the middle of it, and its hit stood for the whole cone. The picture was blurred by the roughness afterwards, but a wall that fills 5 % of the cone still counted for all of it.
- The rays also went through things. The depth buffer knows only front sides: a ray that starts behind a curtain or a column leaves it on the visible side, and what it met after that was taken for a hit. That is how the wall got the tree.
- Every frame starts its steps somewhere else, so the hits at edges changed from frame to frame, and nothing averaged them before TAA.

The path tracer (roughness 0.7, the demo's place) gives the wall 0.000025 of reflected light in the units of the test, the old reflections 0.00043: 17 times too much.

## 2. What changed

In the Deferred path the G-buffer says how rough a surface is before its reflections are looked up, so there (and since section 8 in Forward too):

1. **Rays spread over the cone.** Each texel sends its ray into another part of it in every frame (the visible normals of GGX, Heitz 2018, with directions that other facets block taken more rarely). The last tenth of the cone is left out: few rays find it and it would only be noise. Smooth surfaces get the mirror's ray (section 6).
2. **A ray that leaves a surface through its front from behind stops there.** Where the depth jumps at that place, the ray passed an edge, and it goes on.
3. **Doubtful hits of rough surfaces count for less**: after steps behind something, off the ray's direction, or beside an edge with something farther behind it, whose light the filtered picture would mix in. A mirror keeps them, a hole in a mirror looks worse.
4. **The pass "Reflected Light" averages them**: 8 texels of the same surface around each one, then up to 16 frames, following motion vectors and compared by depth. Rays that found nothing are averaged too: the share that did is the confidence, and the rest is left to the probes and the sky. A mirror's texels are passed on as they are.

Light more than 4 times brighter than white counts for less in the average, so that a few rays that find the sun's light do not flicker. That loses some energy. Weighing every ray by its brightness, the usual way, made the reflection of an ordinary lit wall 3.5 times too dark.

The confidence is kept in the state texture, not only in the light's alpha: there it stands next to 2, where a half float has steps of 0.002, and a few rays' light never faded.

## 3. Forward

The depth prepass does not know the roughness. Drawing the smoothness in it would need the materials' whole surface code there. So the rays stayed those of a mirror, and materials faded them out on rough surfaces (smoothness 0.5 to 0.3), which took probes and the sky instead. Section 8 replaces that: Forward uses the smoothness of its last frame. The old way is left for surfaces whose shader does not say how smooth it is, and for the first frame.

## 4. Measured

Cloud (llvmpipe), 640 × 360, Deferred, TAA, surface cache, a rough stone texture; brightness against the same picture without screen-space reflections:

| | Before | Now |
|---|---:|---:|
| The wall in the shade, at rest | +68 % | -1 % |
| The floor, at rest | +11 % | +4 % |
| Wall, change per frame while the camera turns, worst tenth of 8 × 8 blocks | 40 % | 0.9 % |
| Floor, the same | 7.9 % | 2.0 % |
| Wall, the same at rest | 15.9 % | 0.4 % |

`testReflectionsOfGBuffer` (`render_tests --gpu <prefix> --deferred-only`) holds the strength, the grain, the change from frame to frame, and how fast the reflection fades away from a wall: 7.2 times weaker where the wall fills 3.4 % of the cone instead of 32 %.

## 5. Things that move

A hit's light is read from last frame's picture, at the place where the thing it met was then. That place used to come from the camera's movement alone, as if everything stood still. In a car at 70 km/h the door and the seat were a third of a meter behind where that said, so a door's ledge mirrored the lit road ahead: bright streaks in the cabin that grew with the speed, and red flashes of the tail lamps on the road behind (The Road, RTX 3070, 2026-12-28).

- `csSSR` now takes the motion vector at the hit's pixel. They are made before the reflections in both render paths, also when nothing else wants them.
- The history of "Reflected Light" follows the surface. The part that lets a mirror's picture move like the world behind it is left out on a surface that moved by itself, and last frame's depth may also be this frame's: that of a surface the camera rides along with. Before, the cabin's history was thrown away in every frame.
- `testReflectionsWhileDriving` (`--reflections-only`) compares the driver's view of a dark cabin at 0, 3 and 20 m/s, in both render paths, with and without TAA. Up to 0.094 off the parked car's picture before (linear light, squares of 10 pixels), 0.002 now.

- A thing that turns comes from places the camera did not see: the tread of a wheel from behind the bumper, and the wet road showed the tail lamp in its place, two red spots below the car. So for a hit that moved by itself the picture's depth there has to fit (the colour history keeps it in its alpha). Where it does not, the hit's own place on the screen is asked, which shows the wheel of a car the camera follows; where that does not fit either, the hit does not count. The test's square wheel turns by a quarter in every frame and so looks the same in all of them: 0.45 off the picture of one that stands before, 0.006 now.

A hit that stands still is not compared by depth: where something else covered it last frame, its colour is one frame wrong.

## 6. Glass

The averaging (section 2, point 4) grows with the roughness: at smoothness 0.88, the shop windows of The Road, it was no neighbours and one and a half frames, because the reflection in a pane has to follow at once what moves in it. The rays were spread over the cone all the same, from smoothness 0.95 down. So every texel showed one random ray, and a red car in front of a dark window became a cloud of red grains (2026-12-29).

`meReflectionSpread` (me_screen.slang) now says how much of the cone the rays cover: none of it above smoothness 0.88, all of it below 0.72. The rest of the cone blurs the picture where the ray hits, as in Forward. Nine lit posts in a dark floor, Deferred, no anti-aliasing, change of the reflection from one frame to the next:

| Smoothness | Before | Now | Reflected light |
|---:|---:|---:|---:|
| 0.95 | 5.2 % | 0.0 % | +6 % |
| 0.88 | 12.3 % | 0.0 % | +5 % |
| 0.80 | 5.1 % | 2.0 % | +6 % |
| 0.70 | 2.6 % | 2.5 % | +5 % |

The clean picture showed another fault. The road beside a neon tube, as the camera sees it, took the tube's light where the picture was blurred, or where anti-aliasing had mixed the two: a dashed red line through every window that mirrored the road. The picture's alpha is its view depth, so the blur now ends where the blurred depth is not that of the hit (`rpBlurred`), and `csSSR` reads the picture right beside an edge 1.5 pixels further into the thing the ray hit. That is also where the added light in the table comes from: the edges of the posts no longer take the dark behind them. A tube 40 times brighter than white in a floor of glass leaves 0.022 on the mirrored wall behind it instead of 0.12, with 0.99 in its place.

Forward blurred in its materials without this check (`meReflectionsResolve`); since section 8 it has it too.

The fine grey noise on the same windows was not a reflection but film grain: it was added to linear light before the sRGB encoding, where a step of the same size shows seven times more on a dark window than on a grey wall. It is now added to the encoded picture (`post.slang`, `testFilmGrain`); a grey surface keeps the grain it had.

## 7. Open (before section 8)

- The time on a graphics card was not measured. The new pass runs at half resolution with 9 rays, their depth and normals, and 4 texels of history per texel.
- Light that changes at once stays in rough reflections for up to about 40 frames.
- Together with reflections found with rays (Live Light) it was not looked at.
- Where a rough and a smooth surface meet, the smooth one's reflection is weaker for a pixel: they share a texel of half the resolution.

## 8. A wet road at night

The Road at night, in front of a bar with neon signs (2026-12-29). In Forward the wet asphalt (smoothness 0.5 to 0.7) showed a patch of the sign with hard edges and black pieces in it. In Deferred the reflection was soft, but it pulsed, and where it was weak it fell apart into single dots.

**Why.** The signs are about 16 times brighter than white in a scene that is nearly black, and small.

- Forward sent one mirror ray per texel (section 3) and blurred the picture where it hit. Whether a ray hits the sign or passes it is yes or no, so the edge between the two was the sign's, however rough the road.
- Deferred averaged 9 rays and up to 16 frames, all within 1.5 texels. At the edge of the reflection one ray in some hundred finds the sign. A place where one did was bright for the next 16 frames, and the one beside it was not.

**What changed.**

1. **Forward knows the smoothness from its last frame.** Opaque surfaces write `2 + smoothness` into the alpha of the HDR color (`meOpaqueAlpha`; nothing else reads it), the pass *Surface Smoothness* keeps it at half the resolution with its depth, and *Normals and Smoothness* finds each pixel's again in the next frame (motion vectors, compared by depth) and puts it beside the prepass's normal, where the G-buffer has it. From there on both paths are one: rays spread over the cone, *Reflected Light*, the same result. This runs only while the reflections are on.
2. **The average is as wide as what is reflected.** Its size follows the hit's distance times the roughness, instead of a fixed one: up to 12 texels, and small where a thing touches the surface. It is an ellipse along the normal's direction on the screen, because roughness draws a lamp in a wet road out into a streak.
3. **A second average for the materials** (*Reflected Light Filter*, up to 20 texels). It does not go into the history, or the light would spread from frame to frame.
4. **Rays of neighbours differ evenly**, not by chance (the sequence SSGI uses, `meScreenSequence`).
5. Each ray reads the picture blurred by a quarter of the cone instead of an eighth.
6. Where nothing asks for a reflection (the sky, surfaces rougher than *Min Smoothness*) both averages are skipped, not only the rays.
7. A step of a ray gets the view depth with one dot product instead of going to the world and back, the averages do the same for the texels around, and the filter reads the depth kept with the light. Rough surfaces take a third fewer steps: many rays are averaged there, and the light is 1 % less.

8. **Rings of rain in a puddle** are finer than a texel some way off. Deferred has them in its normals, so single rays of the mirror-like water found a neon tube from anywhere in the puddle: dots that came and went. So a ray of a smooth surface takes the mean of the normals around its texel (`fxTexelNormal`), and where they differ the surface is averaged like a slightly rougher one (`rpRoughness`). Still water stays a mirror. Averaging alone, with each ray on its own slope, made the tubes wide and ragged. In the test 25 pixels a frame stood alone, now 3, as many as in still water. (Forward's prepass does not know such normals: its puddles mirror as if they lay still.)
9. **Forward's normals are made at the size of the reflections.** The rays and both averages read the normal and smoothness of one pixel for each of their texels, so *Normals and Smoothness* writes only those: a quarter of the pixels at *Medium* and *High*, a sixteenth at *Low*. (All of them where traced reflections run beside screen-space ones of another size.) And its rays start from that normal directly: the mean of the normals around is there to look past the normal map, which a prepass's normal does not have in it. On an RTX 3070 at 2560 x 1440 the normals went from 0.23 to 0.07 ms and the rays from 0.35, 0.44 and 0.57 to 0.25, 0.32 and 0.42 (a car's cabin and a street by day, the street in rain at night).

**Quality levels** (`QualityLevel::ssrQuality`, `GraphicsSettings.ScreenSpaceReflections`):

| | Resolution of each axis | Steps of a ray, up to | Texels averaged, first and second |
|---|---:|---:|---:|
| Low | 1/4 | 24 | 5, 8 |
| Medium | 1/2 | 24 | 8, 8 |
| High (default) | 1/2 | 48, rough surfaces 32 | 8, 12 |
| Ultra | 1 | 64, rough surfaces 43 | 8, 12 |

The presets Low, Medium and Ultra take the level of their name.

**Measured** in the cloud (llvmpipe), 960 × 540, TAA, asphalt of smoothness 0.62, `testReflectionsOnWetRoad` (`render_tests --gpu <prefix> --wet-road-only`). Grain: how far single pixels stand out from those around them where little is reflected. Pulse: how much the light of places 11 pixels wide comes and goes within 16 frames where much is.

| | Grain | Pulse | Off Deferred's picture |
|---|---:|---:|---:|
| Forward, before | 38 % | 0.8 % | 231 % |
| Deferred, before | 22 % | 5.3 % | |
| Forward, High | 12 % | 1.3 % | 1 % |
| Deferred, High | 11 % | 1.3 % | |
| Forward, Low | 11 % | 3.4 % | 7 % |

It also holds with the camera moving at 8 m/s, without anti-aliasing and with MSAA 4x (looked at, not part of the test).

**On a graphics card**: The Road in a test copy, 2560 × 1440, RTX 3070, 2026-12-29. Milliseconds of all passes of the reflections, at High:

| | Before | Now |
|---|---:|---:|
| Forward, wet road at night in front of the bar | 0.37 | 1.03 |
| Forward, wet street at night | 0.42 | 0.95 |
| Forward, dry street by day | 0.42 | 0.76 |
| Deferred, wet road at night in front of the bar | 0.73 | 0.84 |
| Deferred, wet street at night | 0.74 | 0.91 |
| Deferred, dry street by day | 0.64 | 0.70 |

Forward pays for what it did not do before: the smoothness of the last frame (0.17) and the two averages (0.43 at the bar). Of the 1.03 the rays are 0.42. Without point 6 it was about 1.45, without point 7 about 1.2.

The levels in front of the bar, Forward, measured before point 7: Low 0.7, Medium 1.0, High 1.2, Ultra 3.7. In one of three rounds with point 7 the rays took 0.67 instead of 0.42, the first time those shaders ran on that computer; two later rounds gave 0.42 and 0.43. The cause is not known.

**Reflection probes** fill in what is not on screen, as before: a hit's confidence says how much of the cone the rays found, and probes give the rest. A probe in front of the test's bar brings back the sign above the edge of the screen and the lanterns, with no seam on the asphalt. In a puddle, a mirror, a neon tube shows a second time, faintly and a little beside the first: the probe's box is not the wall the tube hangs on.

**Open.**

- Ultra costs three times as much as High: every pixel sends a ray.
- A light found by very few rays still leaves a faint, slowly changing spot at the far edge of its reflection.
- Surfaces with clear coat and shaders that write their own alpha keep the mirror's ray in Forward.
- A surface that comes into view has no smoothness in Forward for one frame.
