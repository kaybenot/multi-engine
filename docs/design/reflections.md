# Screen-space reflections of rough surfaces

In the photorealistic demo screen-space reflections put hard green and white patches, a picture of the sunny yard, on a rough wall in the shade and stains on the floor, and both flickered. With reflection probes alone the place looked right. This note says why, what changed (`shaders/screenfx.slang` `csSSR`, the new `shaders/reflections.slang`) and what was measured.

## 1. Why it was wrong

- A rough surface reflects light from a wide cone. One ray per texel went along the middle of it, and its hit stood for the whole cone. The picture was blurred by the roughness afterwards, but a wall that fills 5 % of the cone still counted for all of it.
- The rays also went through things. The depth buffer knows only front sides: a ray that starts behind a curtain or a column leaves it on the visible side, and what it met after that was taken for a hit. That is how the wall got the tree.
- Every frame starts its steps somewhere else, so the hits at edges changed from frame to frame, and nothing averaged them before TAA.

The path tracer (roughness 0.7, the demo's place) gives the wall 0.000025 of reflected light in the units of the test, the old reflections 0.00043: 17 times too much.

## 2. What changed

In the Deferred path the G-buffer says how rough a surface is before its reflections are looked up, so there:

1. **Rays spread over the cone.** Each texel sends its ray into another part of it in every frame (the visible normals of GGX, Heitz 2018, with directions that other facets block taken more rarely). The last tenth of the cone is left out: few rays find it and it would only be noise. Smooth surfaces get the mirror's ray (section 6).
2. **A ray that leaves a surface through its front from behind stops there.** Where the depth jumps at that place, the ray passed an edge, and it goes on.
3. **Doubtful hits of rough surfaces count for less**: after steps behind something, off the ray's direction, or beside an edge with something farther behind it, whose light the filtered picture would mix in. A mirror keeps them, a hole in a mirror looks worse.
4. **The pass "Reflected Light" averages them**: 8 texels of the same surface around each one, then up to 16 frames, following motion vectors and compared by depth. Rays that found nothing are averaged too: the share that did is the confidence, and the rest is left to the probes and the sky. A mirror's texels are passed on as they are.

Light more than 4 times brighter than white counts for less in the average, so that a few rays that find the sun's light do not flicker. That loses some energy. Weighing every ray by its brightness, the usual way, made the reflection of an ordinary lit wall 3.5 times too dark.

The confidence is kept in the state texture, not only in the light's alpha: there it stands next to 2, where a half float has steps of 0.002, and a few rays' light never faded.

## 3. Forward

The depth prepass does not know the roughness, so the rays stay those of a mirror, and materials fade them out on rough surfaces (smoothness 0.5 to 0.3), which take probes and the sky instead. Drawing the smoothness in the prepass would need the materials' whole surface code there.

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

Forward blurs in its materials without this check (`meReflectionsResolve`); it was not looked at here.

The fine grey noise on the same windows was not a reflection but film grain: it was added to linear light before the sRGB encoding, where a step of the same size shows seven times more on a dark window than on a grey wall. It is now added to the encoded picture (`post.slang`, `testFilmGrain`); a grey surface keeps the grain it had.

## 7. Open

- The time on a graphics card was not measured. The new pass runs at half resolution with 9 rays, their depth and normals, and 4 texels of history per texel.
- Light that changes at once stays in rough reflections for up to about 40 frames.
- Together with reflections found with rays (Live Light) it was not looked at.
- Where a rough and a smooth surface meet, the smooth one's reflection is weaker for a pixel: they share a texel of half the resolution.
