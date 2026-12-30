# Temporal anti-aliasing

Sections 1 to 4: flashes with a still camera. Section 5: bloom that pulsed when the camera moved.

In the photorealistic demo small spots flashed with nothing moving, 7 to 8 times a second at 60 frames, with every method of global illumination and also without any. This note says why, what changed in the resolve (`shaders/taa.slang`, `csTaa`) and what was measured.

## 1. Why it flashed

- Every frame moves the picture by another part of a pixel, and after 8 frames the offsets repeat. A detail thinner than a pixel (the edge of a fold, a railing, a leaf) is hit by some of the 8 and missed by the others.
- The history knows such a detail. The resolve clips the history to what the 3 × 3 pixels around look like in this frame, so that nothing old leaves a trail. When the offset misses the detail, its color is not among the 9 pixels, and clipping takes it for something old: the pixel jumps, and it does so in the same frame of every cycle.
- Found by recording the pictures before the resolve and running the resolve on them outside the engine: the same flashes as in the engine, and none without the clipping. The pictures before the resolve repeat exactly every 8 frames.

It also cost details at rest: thin bars were drawn broken, because the history could never hold them whole.

## 2. What changed

**What repeats every 8 frames stands still, and still pixels keep their history whole.** For every pixel of the output a buffer (`TAA Cycle`, 8 bytes a pixel: 29 MB at 1440p) holds how bright its surroundings were in each of the last 8 frames, 7 bits each, and for how many frames in a row that was the same as 8 frames before.

- After 8 such frames the history is not clipped any more, and the new frame counts for less and less, down to 5 % (it was 8 % always, 12 % with a render scale below 1). Less would be steadier still, but light that settles slowly lags behind: with 1/32 the room of `render_tests --ssgi-only` was settled 178 frames after its window closed, with 5 % after 167, with the old resolve after 149.
- One frame that differs from the one 8 frames ago starts the count again: the resolve is then the old one for the next 8 frames. So a shadow, a lamp, a particle or plants in the wind, none of which has motion vectors, leave no more of a trail than before.
- Any motion vector above 0.05 pixels does the same. While the camera moves nothing is different from before.
- "The same" is within 2 % of the root of the brightness or a quarter of the spread of the 9 pixels, whichever is more: noise of soft shadows, occlusion and global illumination passes, and a change that slow is followed within about a third of a second.

## 3. Considered and dropped

- **A wider box** (twice the spread): fewer flashes, not none, and longer trails behind everything.
- **Less of the new frame** alone: does not touch the jumps, they come from the clipping.
- **Learning per pixel how much it flickers** and widening the box by that: needs about a second after every stop, and a pixel that something just crossed looks the same as one that flickers.
- **No sharpening of the new frame**: halves the rest, but the picture gets softer.

## 4. Measured

Sponza of the demo, 640 × 360, software driver, still camera, 32 frames after 89. Blocks of 12 × 12 pixels that rise or dip by more than 2 of 255 in the same frame of every cycle, and the largest such step; single pixels by more than 4 of 255:

| View | before | after | pixels before | after |
|---|---|---|---|---|
| arcade, no global illumination | 1.64 % / 4.7 | 0.00 % / 0.6 | 6.54 % | 0.60 % |
| tree, no global illumination | 0.19 % / 4.0 | 0.00 % / 0.3 | 4.59 % | 0.23 % |
| arcade, screen-space GI | 5.41 % / 14.3 | 0.19 % / 4.0 | 9.95 % | 2.40 % |
| shaded aisle, screen-space GI | 1.45 % / 9.4 | 0.13 % / 3.3 | 1.81 % | 0.35 % |

What is left with screen-space GI is its own light still settling, at places that change by more than the resolve takes for the same.

`render_tests --gpu <prefix> --taa-only`: bars of a third of a pixel to a whole one, still camera: 5032 of 57,600 pixels moved by more than 20 of 255, now 12; with a render scale of 0.67 9845, now 10. A shadow that comes and goes without motion vectors is gone as fast as before, or faster.

Limits: a lamp that blinks with a period of exactly 8 frames counts as still and is shown at its mean. The steps of the first 16 frames after the camera stops are those of before. An upscaler of a card maker (DLSS, FSR, XeSS) takes the place of this resolve and is not touched.

## 5. Bloom of thin, very bright things

In a dark car the glow around the thin lit marks of a dashboard came and went with the car's speed: strong while it stood, almost gone while it drove. Without anti-aliasing, or with SMAA, the glow was steady.

**Why.** Bloom reads the resolved picture, and the resolve does not keep light.

- It blends bounded colors, c / (1 + brightness). A mark 14 times brighter than white that fills a third of a pixel ends far below a third of its light, which nobody sees in the picture itself: it is close to white either way. While something moves, the history is also cut to its surroundings, and those often miss the mark.
- With nothing moving it can end far above: where the sharpened, bounded color comes close to 1, the way back to linear light makes it up to 1000 times white.
- So the energy that bloom gets differs by a factor of 20 and more between standing and moving, for the same marks.

**What changed.** The resolve stays as it is. Bloom gets an average of its own (`csTaaGlow` in `shaders/taa.slang`, `PostProcess::recordTemporalGlow`): the picture before the resolve, in linear light, at the size bloom starts with (a quarter or half of the picture) and through the same filter, reprojected with the motion of the brightest of the pixels. Bloom's first step adds the difference between that average and the resolved picture, with its sign. The difference, not the average itself, because depth of field and motion blur work on the resolved picture in between.

- The new frame counts for 5 % at rest and up to 50 % in motion. The history is read with the Catmull-Rom filter: a bilinear one spread moving marks until they were below bloom's threshold.
- The average may not be brighter than the brightest place around it in the new frame (12 x 12 pixels, 8 x 8 with high quality bloom). That takes away what is switched off, and what the motion vectors bring from a wrong place: without it a shaking dashboard left streaks of light below its dials.
- What is new does not wait: light over 4 to 8 times that of the average, in the new frame and in the resolved picture, is taken at once. So a muzzle flash blooms in its first frame.

It runs only with the engine's TAA and bloom on. Memory at 1440p: 4 MB, 15 MB with high quality bloom.

**Not done.** Bloom from the picture before the resolve, without an average: the offsets of the 8 frames hit such marks or miss them. The resolve itself in linear light: single bright pixels would win over everything around them, which is what the bounded colors are there against.

**Tried and dropped.**

- Taking whatever is brighter in the new frame than in the average: the glow at rest rose and fell by a sixth, once in the 8 frames.
- Cutting the average to 16 times the resolved picture at the same place, and the new frame to 8 times what was there (against sparkles): both took about half of the light of a shaking dashboard, because single places miss a thin mark for a frame.
- The new frame alone once something moves: a little stronger, but less even.

**Measured** with `render_tests --gpu <prefix> --taa-only`: 24 marks of a fifth of a pixel to a whole one, 14 times white, in front of a dark wall. Light of the wall around them (linear, thousandths), lowest and highest frame, bloom from a quarter of the picture:

| | before | after |
|---|---|---|
| without TAA, camera moving | 10.7 to 13.7 | the same |
| still | 390 to 743 | 12.2 to 12.5 |
| 0.3 pixels a frame | 26 to 425 | 10.9 to 12.8 |
| 1.2 pixels a frame | 24 to 90 | 9.5 to 12.7 |
| the 24 frames after a stop | 22 to 394 | 9.5 to 10.3 |

In a game, a car's dashboard at night (1280 x 720, software driver at a few frames a second, so with more movement from frame to frame than on a card), the glow between the marks in sRGB, 0 to 255: standing 35 before, 36 after; driving 6 to 9 before, 25 to 31 after; without anti-aliasing 33.

On an RTX 3070 at 2560 x 1440, the same game at night (two runs each; how much the mean brightness of the dials differs between pictures taken at least 0.25 s apart, as standard deviation over mean, so faster flicker would not show):

| | before | after | without anti-aliasing |
|---|---|---|---|
| driving, about 85 km/h | 9.0 %, 10.8 % | 0.6 %, 0.6 % | 0.5 to 0.6 % |
| standing | 0.6 %, 1.2 % | 0.1 %, 0.1 % | 0.1 % |

The pass (`TAA Glow`) takes 0.38 to 0.39 ms there, about as much as the resolve itself (0.39 to 0.44 ms), by day and by night alike.

That was with over 40 texture reads a pixel. The places neighbors read are the same ones, two texels apart, so a group of 8 x 8 pixels now reads each of them once into shared memory: 6 reads a pixel where bloom starts at half the size, 10 at a quarter. The average is the same (`render_tests --taa-only`: equal to the last digit but one).

The resolve does the same when the frame is as large as the output (`csTaaShared`): the 3 x 3 pixels around each one are read once for a group, 3 reads a pixel instead of 18. With upscaling every pixel reads places of its own, and `csTaa` stays. And where nothing changes the picture between the resolve and bloom (no depth of field, motion blur or lens flares), bloom's first step takes the average itself, one read instead of 14: that step gave the resolved picture the average's brightness anyway. On an RTX 3070 (2560 x 1440, The Road, means of three runs at three places) the resolve went from 0.42 to 0.37 ms and bloom's first step from 0.11 to 0.04.

(Together with what [reflections](reflections.md) and [ambient occlusion](ambient-occlusion.md) save, a frame got 0.5 ms shorter: 8.7 to 8.2 ms in the cabin and 8.0 to 7.5 in the street by day, 9.5 to 9.0 in the street in rain at night. The two builds ran in turns, after a first round to warm up.)

The same goes for everything that shines, not only for thin marks: at night a street's neon signs had next to no glow with TAA, and a small lit sign far away had a ball of light many times its size. Their glow is now close to the one without anti-aliasing; the signs themselves stay a little less white (software driver, 1280 x 720: mean difference from the picture without anti-aliasing 11.4 before and 2.6 after, of 255).

Limits: the marks themselves are still drawn dimmer in motion than at rest, as before. Where a small bright thing jumps away quickly (a needle of a dial), what it leaves can stay tinted with its glow for a moment. An upscaler of a card maker takes the place of the resolve, and bloom then reads its picture as it did.
