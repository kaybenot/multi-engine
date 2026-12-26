# Light baking

Builds on [ray tracing](ray-tracing.md) (the path tracer) and [base light](base-light.md) (light modes, the Light Baking component, how results are drawn).

## Decision

One package, `me.lightbaking`, turns a world into the scene that light is traced in. Everything that bakes (lightmaps, light probes, reflection probes, prefabs) starts from it. Two bakes of the same map can then not disagree about a wall's color or a lamp's strength.

## The scene

- **What is in it** follows `lightBakingOf`: static entities, with the role their Light Baking component gives. Terrains never move, so they need no Static marker.
- **Other packages** add geometry with a function (`addBakeGeometrySource` in `me.rendering`): a mesh and one color texture. Packages do not depend on the baker for it, and the baker does not know terrains.
- **Plants and things along curves** are a model at many places. The scene has the model once and an instance per plant, as the renderer does, so a tree costs 112 bytes on the graphics card and its share of the tree over the scene. Bent models are meshes with materials of their own.
- **What may move** counts only when its entity is Static: placed plants go with their entity, and so does what stands along a curve. Plants of a terrain never move.
- **Grass** is left out. Its blades are millions of triangles that would mostly give back the color of the ground.
- **Terrains** use a coarser level of their own (triangles of about 2 m by default, any size can be set) and a 256 x 256 picture of the layers' average colors. Light that bounces off the ground does not show more detail.
- **Materials** are read by the names of their properties, as shaders of the engine have them. A Shader Graph that computes its color cannot be evaluated here; it counts as its tint.
- **Positions** count from an origin near what is baked, because rays are floats and maps may be large.
- **Units** are the renderer's, converted once: the result is what a white surface shows, in nits.

| Light | Lamp color in the scene |
|---|---|
| Directional, ambient | lux / pi |
| Point, spot | lumens / (4 pi^2) |
| Rect, disc | lumens / (pi^2 x sides) |

## Where results are kept

`Assets/Maps/<map>.light/`, next to the map as navigation meshes are, with a folder per kind.

## Denoising

A path tracer's result is grainy until it has thousands of samples; a denoiser gives a clean lightmap from far fewer.

- `denoise()` takes an image and its mask of valid texels and returns one of the same size. Empty texels get the light around them first, so they do not darken the edges of surfaces.
- The denoiser itself is set from outside (`setDenoiser`). The editor library of the package brings [Open Image Denoise](https://www.openimagedenoise.org/) with its network trained for lightmaps, both for light and for its direction (L1 harmonics divided by L0). Games ship without it: about 55 MB they would never use.
- It is a prebuilt library, loaded at the first bake, on the processor only. Its parts for graphics cards need another 40 MB and drivers of their own.
- Platforms without a build of it (Linux on ARM) and a denoiser that fails leave the image as traced, with an error that says so.

Considered: a denoiser of our own in compute (a-trous wavelets). It would run anywhere, but blurs what the network keeps, and lightmaps are baked where the library exists.

Measured: with an error of 40% added to every texel, the error against the true image falls to about a tenth (`denoise_tests`). Time for a page on a Ryzen 7 5800X (8 cores, `denoise_tests --measure`): 512 x 512 about 0.1 s, 1024 x 1024 0.34 s, 2048 x 2048 1.4 s.

## Stages

1. The scene (this note), tested against light worked out on paper.
2. Denoising, and glowing surfaces picked as lights ([ray tracing](ray-tracing.md), Glowing surfaces).
3. [Lightmaps](lightmaps.md) (done) and light probes, each with a design note of its own.

## Not covered yet

The color of grass on the ground under it; skies with "Ambient From Sky" (the caller passes `BakeSceneSettings::sky`).
