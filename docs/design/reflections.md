# Screen-space reflections of rough surfaces

In the photorealistic demo screen-space reflections put hard green and white patches, a picture of the sunny yard, on a rough wall in the shade and stains on the floor, and both flickered. With reflection probes alone the place looked right. This note says why, what changed (`shaders/screenfx.slang` `csSSR`, the new `shaders/reflections.slang`) and what was measured.

## 1. Why it was wrong

- A rough surface reflects light from a wide cone. One ray per texel went along the middle of it, and its hit stood for the whole cone. The picture was blurred by the roughness afterwards, but a wall that fills 5 % of the cone still counted for all of it.
- The rays also went through things. The depth buffer knows only front sides: a ray that starts behind a curtain or a column leaves it on the visible side, and what it met after that was taken for a hit. That is how the wall got the tree.
- Every frame starts its steps somewhere else, so the hits at edges changed from frame to frame, and nothing averaged them before TAA.

The path tracer (roughness 0.7, the demo's place) gives the wall 0.000025 of reflected light in the units of the test, the old reflections 0.00043: 17 times too much.

## 2. What changed

In the Deferred path the G-buffer says how rough a surface is before its reflections are looked up, so there:

1. **Rays spread over the cone.** Each texel sends its ray into another part of it in every frame (the visible normals of GGX, Heitz 2018, with directions that other facets block taken more rarely). The last tenth of the cone is left out: few rays find it and it would only be noise. Smoothness above about 0.95 keeps the mirror's ray.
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

## 5. Open

- The time on a graphics card was not measured. The new pass runs at half resolution with 9 rays, their depth and normals, and 4 texels of history per texel.
- Light that changes at once stays in rough reflections for up to about 40 frames.
- Together with reflections found with rays (Live Light) it was not looked at.
- Where a rough and a smooth surface meet, the smooth one's reflection is weaker for a pixel: they share a texel of half the resolution.
