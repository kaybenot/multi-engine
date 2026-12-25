# Light baking

Builds on [ray tracing](ray-tracing.md) (the path tracer) and [base light](base-light.md) (light modes, the Light Baking component, how results are drawn).

## Decision

One package, `me.lightbaking`, turns a world into the scene that light is traced in. Everything that bakes (lightmaps, light probes, reflection probes, prefabs) starts from it. Two bakes of the same map can then not disagree about a wall's color or a lamp's strength.

## The scene

- **What is in it** follows `lightBakingOf`: static entities, with the role their Light Baking component gives. Terrains never move, so they need no Static marker.
- **Other packages** add geometry with a function (`addBakeGeometrySource` in `me.rendering`): a mesh and one color texture. Packages do not depend on the baker for it, and the baker does not know terrains.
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

## Stages

1. The scene (this note), tested against light worked out on paper.
2. Denoising, and glowing surfaces picked as lights.
3. Lightmaps and light probes, each with a design note of its own.

## Not covered yet

Vegetation and spline items; skies with "Ambient From Sky" (the caller passes `BakeSceneSettings::sky`).
