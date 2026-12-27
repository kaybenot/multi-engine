# Temporal anti-aliasing with a still camera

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
