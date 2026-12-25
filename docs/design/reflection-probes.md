# Reflection probes

Status: done (package ABI 72). Part 6 of the graphics plan; it answers in the place [base-light.md](base-light.md) made for it.

## 1. The task

Shiny surfaces indoors reflected the sky, or with SSGI a blur in the color of the room. They should reflect the room: also what is not on screen, at any time of day, in rooms made while the game runs, with no seam between two rooms and without counting any light twice.

## 2. Decision

A **ReflectionProbe** is a box with a prefiltered cube of what is around one place in it. All cubes are in one cube array; the shader finds the probes of a pixel through the light clusters that are there already. The picture is taken by the renderer itself: from a file baked in the editor, once in the game, or again and again.

| Question | Choice | Instead of |
|---|---|---|
| Which probes does a pixel see? | the light clusters: probes are records of their own type in the light list, first in each cluster | one or two probes per object (a seam on big meshes, wrong on terrain); a list of their own (one more storage buffer: lit materials already use the 8 WebGPU allows) |
| The room's shape | the reflected ray is cut with the box, and roughness shrinks with the distance to what it hits | planar or voxel proxies: more data and authoring for few cases |
| Brightness | scaled by the light of the place, where it is known (section 5) | the probe's brightness everywhere: glowing metal in dark corners |
| The sky in a picture | alpha: how much stands in front of the sky; the sky is added while drawing | the sky in the picture: a baked window shows noon at night |
| Format | RGBA half floats, nits x 0.001 | BC6H: it has no alpha, and 1 MB a probe at 128 is little |
| Filtering | GGX with filtered importance sampling, mips spread so that rough ones do not waste resolution | one roughness step per mip: blocky at half roughness |

## 3. Order

Best first; each covers what the next one would add, so nothing is added twice:

1. **Screen-space reflections**, as far as they are confident.
2. **The probes**, by priority, then the smaller box first. A probe covers with its weight (1 in the box, fading over *Blend distance* outside); what is left goes to the next one.
3. **SSGI's blur of the surroundings and the sky**, for what no probe covers. In a closed room SSGI's visibility darkens the sky here, as before; it does not darken a probe, which saw the walls itself.

`meBaseReflection` in `me_baselight.slang` is this order without SSGI; the branch with SSGI is in `meApplyLight` of `me_lighting.slang`.

## 4. One picture

`SceneRenderer::updateReflectionProbes` runs before the view: while the frame has sides left (*Probe sides per frame*), it draws the next side of one probe, as a small view of its own with the scene's lights and shadows, twice as large as the cube's side. It leaves out what belongs to a camera (anti-aliasing, AO, SSR, SSGI, exposure, fog, renderer features) and, unless the probe is live, effects and animated meshes. Six sides later the cube is filtered into the array. A probe shows its old picture until the new one is complete.

A first picture is taken twice: the second time, shiny things in it reflect the first.

Which probe is next: those without a picture (nearest first; they wait up to 120 frames for models still being read), then asked for (`RequestRefresh`, a probe that moved), then live ones, the oldest picture first.

The array grows by doubling. A probe nobody saw for 120 frames gives its place away. Devices promise 2048 layers (341 probes in sight at once; WebGPU 256: 42); beyond that the farthest have no picture. This is a limit of the hardware, not a setting.

## 5. Brightness

A probe saw the room from one place. A surface knows how much light reaches *its* place from around the reflected direction when something better than the sky says so: SSGI, light probes, a lightmap. The reflection is multiplied by that light over the probe's own most blurred light in the same direction (at most 8 times), mixed by *Brightness adaptation*. Without such light the probe is shown as it is.

SSGI may only darken. In directions that are not on screen it guesses the sky, and a mirror ball in a closed room then glowed: found in the tests, where the ball reflected the wall behind the camera one and a half times too bright. Light probes and lightmaps know those directions, so with them a reflection also gets brighter next to a lamp.

## 6. Files

`.reflectionprobe`: "MERP", version, resolution, then every mip. The picture is along the box's own axes, so the same baked room can stand anywhere, turned. What roughness a mip holds depends on its size alone: a file of another resolution than the quality level's needs only its sharp mips left out or made.

The editor (**Entity > Reflection Probe**, *Bake*, *Bake all*, the tool `reflection_probes_bake`) writes them to `Assets/Lighting/<scene>/`. When the scene has entities marked Static, only those are in a baked picture; else everything is. *Bake all* goes twice over all probes, for shiny things that reflect another probe's room.

## 7. Limits

- One box, one place: furniture away from the walls is reflected as if it were on the wall. SSR covers most of it.
- Transparent things in front of the sky are not in a picture (alpha comes from the depth); fog is not either, the camera's own fog lies over the reflection.
- Emission in materials is not pre-exposed in this engine, so its brightness in a picture depends on the exposure while the picture was taken.
- The surroundings in a picture are lit by the lights and by the sky, not by SSGI: a closed room without lamps is reflected as bright as the sky would light it. Light probes will tell the pictures better, as they answer in the same base light.
- On demand and baked pictures do not follow lights that change; the brightness adaptation hides a part of it, `RequestRefresh` the rest.
- A turning Live probe shows its picture turned until the next one is complete.

## 8. Tests

`render_tests --gpu <out> --reflection-probes-only`; the files and the clusters are checked without a GPU. Everything was tried on a software renderer (lavapipe); the time on a real graphics card has not been measured.
