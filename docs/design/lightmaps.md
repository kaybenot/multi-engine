# Lightmaps

Part 8 of the lighting plan. Stands on [ray tracing](ray-tracing.md) (the path tracer), [light baking](light-baking.md) (the scene of a map, denoising), [base light](base-light.md) (where shaders take the surrounding light from) and [texture compression](texture-compression.md) (BC6H, BC7).

## 1. Decision

Package `me.lightmaps`: light worked out in the editor and stored in textures over the still parts of a map.

- Baked **on the GPU** with the engine's one path tracer, so lightmaps, probes and later live rays agree. There is no second baker on the processor.
- **Pages** of 1024 x 1024 texels, loaded around the camera within a set amount of memory. Small versions of all pages are always there.
- **Directional by default**: light and how it changes with the normal, two texture reads.
- **One file per bake** ("Day", "Night"). Two of them can be mixed while the game runs.
- Lights choose what is baked with the **modes they already have** (Live, Mixed, Baked); there is no second set of switches.
- Screen-space GI adds only what moving objects change.

## 2. The second UV

`MeshVertex::lightUv` (two unorm16), `.mesh` version 6. 0..1 runs from the middle of the first to the middle of the last texel of an object's rectangle, so filtering never reads the neighbour's light.

- **Built-in meshes** have UVs worked out by hand.
- **Models** get theirs from [xatlas](https://github.com/jpcy/xatlas) in the importer, when "Lightmap UVs" is on in the model's import settings. A bake turns it on for the models that need it. The unwrap runs in the editor only.
- **Simplified versions (LODs)** share the vertices of the full mesh and with them its UVs.
- Skinned meshes and meshes made in code have none, so they get no lightmap.

Considered: an unwrap per object in the scene instead of per mesh. It fits the texel density better to strongly stretched objects, but every copy of a model then needs vertices of its own, which ends instancing.

## 3. Layout

`LightmapLayout` gives every object a rectangle by its surface in the world and the texels per meter (times the Resolution of its Light Baking component). Rectangles are aligned to 4 texels, so a compressed block never holds two objects. Objects are sorted along a Morton curve before they are packed: what is near each other is on the same page, which is what makes loading by distance work. An object too big for a page gets fewer texels, and the bake says so.

An object is known by **its mesh and where it stands**, not by its entity. One that moved after the bake has no light in the file and goes back to the sky and screen-space GI, instead of showing the light of another place.

## 4. The bake

`LightmapBake` runs beside the editor, without UI, so tests and tools use the same code.

1. **Prepare** (job): layout, channels of the shadow masks, the scene for the rays.
2. **Trace**: receivers in chunks of 512 K. The GPU works on one while a job makes the next. A frame gives it 8 ms by default. Each texel looks at n x n points (2 x 2 by default) and shares its samples among them, so shadow edges are smooth.
3. **Finish a page** (job):
   - Texels that mostly see backs of surfaces are inside another object. They count as empty.
   - Noise is taken out per object, light and direction, with Open Image Denoise.
   - Empty texels take the light next to them, within their part of the unwrap first.
   - Seams: where two edges of the unwrap are the same edge of the mesh, both sides are pulled together over a few passes.
   - Compression, the small version, writing.

Memory does not grow with the map: one page is traced, one is being finished.

**The sky.** The bake reads back the light of the sky the renderer has made (`SceneRenderer::readSkyLight`), so the physical sky, a gradient and an HDR panorama are all baked as they are drawn. The sun loses in the air what it loses in the picture.

**Occlusion only** is a scene without lamps under a white sky, one bounce, with rays as long as the chosen distance. It uses the same path from start to end.

## 5. What a texel stores

| Layer | Format | Content |
|---|---|---|
| Light | BC6H | irradiance / pi, x 0.25 |
| Direction | BC7 | rgb: `bend` x 0.25 + 0.5, a: openness to the sky |
| Mask | BC7 | how much of up to four Mixed lights arrives; only in bakes that have any |

At 10 texels per meter that is 2 bytes per texel, 3 with masks.

**Bend.** The light for a normal n' of a normal map on a surface with normal N is `light x max(0, 1 + dot(n' - N, bend))`. With the flat normal it is exactly the traced light, whatever the direction layer lost in compression. `bend` comes from the L1 harmonics of the light at the texel, assuming the share of the light that a cosine lobe has (k = 2/3). Only for light that comes from very low over the surface is it limited, where one direction cannot describe it anyway.

Considered:

- **L1 harmonics in full** (three more textures): keeps color per direction, at twice the memory and reads. Can be added as a layer of the file.
- **Dominant direction as Unity stores it** (direction and a rebalancing factor): the same memory, but the flat surface changes with compression errors in the direction.
- **Spherical Gaussians**: made for reflections out of lightmaps; reflection probes do that here.

**Shadow masks.** Two lights that reach the same place never share a channel; lights far from each other do. So the limit is four Mixed lights *per place*, not per map. The sun is given a channel first, then lights by range. What gets no channel keeps its live shadows, and the bake says so.

## 6. Drawing

- `LightmapRendering` (an extension of the renderer) finds each still object in the file and gives its `DrawItem` a record (`SurfaceLightSource::Lightmap`): the places in the texture arrays and the weights of up to four sources. So instances of one mesh with different light stay one draw.
- Four sources are: page and small version (a page that has just loaded fades in), times two bakes (day to night).
- Bindings 36 (light) and 37 (direction and masks), two texture arrays. No storage buffer is added, since WebGPU has none left.
- **Mixed sun**: beyond the shadow distance its shadow comes from the mask, near the camera from the shadow map. The two go over into each other in the last cascade's fade. **Mixed lamps** without a shadow map take the mask everywhere.
- **Deferred lighting and screen-space GI** read the lightmap's place per pixel from the pass Surface Lights.
- **Screen-space GI** on a surface with a lightmap collects only the light and shadow of what is not baked.
- A bake of **occlusion alone** leaves all light live: the sky is darkened by the openness and bent to the open direction.

## 7. Streaming

A `.lightmap` is a table and then its pages, each readable on its own; content packages keep it uncompressed for that. Pages are ordered by their distance to the camera and loaded until `memoryMB` is used up (256 MB by default; any value works). While one is missing its small version shows, 1/16 of the memory, always loaded. Devices without BC formats get pages unpacked on the job threads.

## 8. In a game

The component `Lightmaps` (`data`, `next`, `blend`, `strength`, `memoryMB`, `fade`) is replicated, so the server decides when the power fails. Additive scenes bring their own. A dedicated server's build leaves out the `.light` folders.

## 9. Checked

`lightmap_tests` (`--gpu [folder]` for the parts that draw), on lavapipe:

- A real bake of a small scene drawn in forward, deferred and with MSAA. An open floor: 0.450 live, 0.452 baked.
- A roof's shadow from the mask: the same as the live one (0.228; 0.452 without a mask).
- Bend: light for a tilted normal against the same light traced for it.
- Seams of the unwrap, a moved object, little memory, day going over into night, damaged files, a cancelled bake.

**Not measured:** a real GPU (time of a bake, cost per frame), a large map, a browser.

## 10. What is left

- Only the open scene is baked: other scenes of the same map and closed cells of a large one do not cast shadows into it yet.
- Terrains shadow and bounce light but get no lightmap; they are to use light probes.
- Baking again only where something changed.
- Glowing surfaces are found by chance (see [ray tracing](ray-tracing.md)): small bright ones need many samples.
- ASTC for phones, together with the other textures.
