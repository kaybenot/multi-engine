# Light shafts and lens flares

Two effects of volumes, both off by default: cheap light shafts for weak graphics cards and scenes without fog, and lens flares that look like a real lens and that games can shape. The code: `me.rendering` (`Environment.h`, `LensFlare.h`, the component, the editor), `me.render.universal` (`src/LensLight.cpp`, `shaders/lens.slang`). Package ABI 94.

## Decisions

- **Both are physical where that is free.** Shafts are the sunlight that a haze of a given distance scatters towards the camera; the brightness of a flare follows from the lux that reach the lens. So the same profile works at noon and at night, with any exposure, and values above 1 stay.
- **Never two kinds of shafts.** Where the volumetric fog is drawn in a view, its rays are the real ones and the effect does nothing. It is decided by what was drawn, not by the settings: a profile with both on shows the cheap ones on quality levels, cameras and cards without volumetric fog.
- **Nothing is kept between frames.** Every view, render texture and part of a split screen has its own, and a camera cut is right in its first frame.
- **A flare is data.** The renderer knows six shapes; what a lens looks like is a list of elements in an asset.

## Light shafts

Approaches: a second, coarser volumetric fog (still needs the shadow map read in thousands of cells); marching the shadow map in screen space (per pixel, noisy without a filter); the radial blur of what covers the sky (Mitchell, GPU Gems 3). The last is the cheapest and needs only the depth. Its limits are known and accepted: only the sun, only while it is in view or near the edge (faded out over 0.75 picture heights beyond it).

1. *Sky*: a quarter of the size in each direction, 4 depth taps, times the transmittance of the volumetric clouds.
2. *Blur*, three times: 8 taps towards the sun with steps of 1/512, 1/64 and 1/8 of the length. Taps outside the picture are left out, not taken as dark.
3. *Light Shafts*, added to the full picture: sun (after the atmosphere) x intensity x Henyey-Greenstein phase x (1 - exp(-min(distance, range) / haze distance)) x the blurred value.

It runs before temporal anti-aliasing, which then smooths the edges of near things in front of bright haze.

## Lens flares

**Which lights.** Every light with its lux at the camera: the sun after atmosphere and fog, point, spot and area lights from their lumens, distance and direction. A light whose own `lensFlare` is 0 is left out (since 0.10.1): a fill light stands for no lamp, and a star in empty air gives it away. The default stays on, because most lights are lamps. Those whose brightest element would show below 1/2000 of white are left out, the rest is sorted and the brightest `maxLights` drawn; the last ones fade towards the first that is left out, so nothing pops.

**What covers them.** A compute pass takes 48 depth taps over the light's disk (at least a few pixels) and compares them with a depth in front of the lamp. The result stays on the GPU: the vertex shader of the elements reads it. The usual ways, occlusion queries or reading back, are late by a frame or more and WebGPU has no conditional use of them. Transparent things do not cover.

**Drawing.** One rectangle per element, all instances of one texture in one draw, added into a texture of half the size; one pass adds that to the picture. It is a new texture on purpose: the picture may be the history of the temporal anti-aliasing. The place in the frame is after depth of field and motion blur (flares are made in the lens), before exposure and bloom (which see them, as the film would). The tonemapping, the grading and the output encoding know nothing about it.

**How it looks.** The two photographic looks are computed when the engine starts from the prescriptions of real lenses (a 50 mm f/2 double Gauss, a Heliar), following Lee and Eisemann, *Practical Real-Time Lens-Flare Rendering* (2013): for each pair of surfaces the light is followed with 2 x 2 matrices, giving the ghost's place, its size (the picture of the aperture), the circle the front lens cuts it with, and its strength from the reflectance of both surfaces. Quarter-wave coatings give the colors, dispersion the colored edges; red, green and blue are followed apart. Ghosts whose light crosses the aperture three times are left out. The strength is then multiplied (x4 for the photo lens): clean, perfect glass shows less than photographs do. Tracing rays through the lens per frame (Hullin et al. 2011) would give bent ghosts far from the middle, for a grid of rays per ghost and light; the paraxial form is what fits a game.

Elements in the asset: shape, position on the line through the middle, size, stretch, rotation, intensity in nits per lux, color, softness, hollow, shift and size of red against blue, the cutting circle, texture.

## Limits

- The flat Cloud Layer does not weaken a flare (only the volumetric clouds do), and neither do transparent things.
- Shafts do not come from lamps; volumetric fog does that.
- Light behind the camera makes no flare.

## To measure on a real graphics card

- Light shafts at 1080p and 4K (expected well below 0.2 ms at 1080p on an RTX 3070), against volumetric fog in the same view.
- Lens flares: the sun alone, and a night street with 16 lamps near the camera: big ghosts overlap, their cost is fill.
- How strong both look in a real scene, with automatic exposure and with bloom on.
- A browser build on the same card.
