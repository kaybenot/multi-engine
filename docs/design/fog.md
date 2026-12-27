# Fog takes the light of its place

`Fog.cpp`, `fog.slang`, `fogapply.slang`, `lib/me_fog.slang`, `lib/me_lighting.slang` (`meAirLight`). Test: `render_tests --gpu <prefix> --fog-only`.

## The fault

In the photorealistic demo (Intel's Sponza) simple and volumetric fog looked the same: a gray veil over the whole picture, thickest in the dark arcades, with no beams to be seen, though the air was as clear as on a fine day (Attenuation Distance 2500 m).

The fog's surroundings were always the open sky. That is right in a field and wrong under a roof. A wall in the arcade shows about 1/900 of the light of the sunlit wall across the courtyard. Of the sky's light 20 m of clear air scatter a little under 1 %, and that is as bright as the wall behind it. The exposure is set for the dark wall, so the veil fills the picture. The sun's beams were there in the volumetric fog, but lay in air that was gray already. Light probes would have told the volumetric fog better; the map had none, and the simple fog never asked them.

## What others do

- Unity's HDRP lights volumetric fog with its probe volumes, or with the sky's ambient probe where there are none (the *GI Dimmer* of its Fog override scales either).
- Unreal's Lumen also works out global illumination for translucent surfaces and volumetric fog, at a lower quality than for opaque ones.

The engine has the same two sources: light probes, and the grid that a live GI method fills for transparent surfaces ([ssgi.md, section 24](ssgi.md)).

## What was built

**One question for all fog**: `meAirLight(position)` returns the average light in the air there and how open the place is to the sky (0..1). Light probes come first, then the GI's grid, then the sky for what is left.

- *Volumetric fog* takes the average light, in every cell.
- *Simple fog* keeps its color, the sky in the direction of the view, and multiplies it with the openness, in 8 steps along the ray (4 on transparent surfaces). Without probes and GI it is one step, as before. A constant color stays as it was set.

**How open a place is.** The first attempt compared the average light in a cell with the sky's average. In the open that made dark clouds around dark houses: the grid knows what is on the screen, and a dark house far away counted as if it were all around. Now each place on the screen says how much of the light it would get in the open its surface *receives*. A dark house in a field receives all of it, a white wall in a cellar nothing.

**No sun through walls.** A cell of the grid near a wall reached through it, and the sunlight outside showed as stripes on the inside. The fog's passes now run after the opaque objects and know the depth: light is only taken from places the camera sees. A cell that is all behind a surface takes the place in front of it, because cells are blended.

**Edges of beams.** The sun's shadow is taken at four places of a cell, others every frame, and the history is read at the cell's middle, not at the place that moves. When the sun changes by more than four times in one frame (day to night, a cut), the history is dropped: it would show the beams of a sun that is gone.

## Measured (software renderer, the test's scenes)

Light of a pixel, 1 = white.

| | clear | simple | volumetric |
|---|--:|--:|--:|
| Dark hall, the wall 23 m away (Attenuation Distance 300 m) | 0.030 | 0.035 | 0.034 |
| The same without a GI grid or probes (Compat tier) | 0.030 | 1.0 | 1.0 |
| Where the sun comes through the window | 0.014 | 0.019 | 0.155 |
| In the open, a house 190 m away (400 m) | 0.025 | 0.073 (0.084 before) | 0.091 |

A still camera: the fog adds at most 3 of 255 to how much a pixel changes from frame to frame (10 without fog, the noise of screen-space GI).

## Limits

- The Compat tier and browsers have no GI grid: only light probes light their fog.
- The grid knows what is on the screen. The air of a room whose walls are out of the picture falls back to the sky.
- Lightmaps alone do not light the air: bake light probes with them.
- The simple fog does not get brighter than the sky's: lamps show in the volumetric fog only.
