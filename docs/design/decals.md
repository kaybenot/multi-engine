# Decals

Status: done (package ABI 78). Part 9 of the graphics plan. For users: the manual's [Decals](../manual/en/17-decals.md).

## 1. The task

Dirt, cracks, marks and blood on any surface, placed in the editor and from C#, in every render path and in a browser, with a limit the project sets.

## 2. Decision

A **Decal** is a box that changes the *surface* (color, normal, smoothness, metal, emission) of the pixels in it **before they are lit**, in the shader that draws the surface. Which decals a pixel is in comes from the light clusters: decals are records of their own type in the light list, after the reflection probes and before the lights in every cluster.

| Approach | Why not |
|---|---|
| Boxes blended into a G-buffer | only the deferred path; no MSAA in it, nothing on transparent surfaces |
| A buffer of decals drawn after the depth prepass (DBuffer) | three more render targets and three more textures in every lit shader (a browser gives 16 per stage), a prepass for everything, not on transparent surfaces |
| Meshes cut from the surface | work on the CPU for every mark, z-fighting, nothing on skinned meshes |
| **Clustered** | one more texture; lit once; the same picture in forward, deferred, MSAA, on glass and terrain. A pixel tests every decal of its cluster: the price (section 7) |

No storage buffer was added: lit fragment stages already use the 8 that WebGPU allows.

## 3. A material in the cluster shader

One lit draw meets decals of any material, so their shader graphs cannot run. Decals read the properties of Standard Lit by name. The maps are brought to one size and format and put into the layers of **one texture array** (`shaders/decal.slang`), with mips:

| Layer | RGB | A |
|---|---|---|
| color | sRGB-encoded, multiplied with alpha | alpha |
| surface | normal x, y; roughness | metallic |
| emission | sRGB-encoded | |

A layer exists only for the maps a material has. Alpha is multiplied in, so neither filtering nor mips bring in the color of transparent texels. Pictures larger than a layer are averaged down from 4 x 4 samples of a finer mip.

The array begins with 8 layers when the first decal is seen and doubles; at most 12 layers are filled in a frame (a decal shows when its maps are there). A material nobody saw for 600 frames gives its layers back. Without room for more, the material unseen for longest goes first.

The numbers of a material are one more record of the light list, which no cluster names and all its decals share.

## 4. The shader

`meApplyDecals` (`shaders/lib/me_decals.slang`), called by the entry points of lit shader graphs, the default material and the terrain between the surface and its light. Per decal of the cluster: in the box? on the object's layers? then angle fade (over 0.2 of the cosine before *Max Angle*), depth fade, and the maps with gradients worked out once from the pixel's position. Implicit derivatives would break at the edges of the boxes.

- **Order.** Records are sorted by priority, then in the order they came (components, then placed ones, the newest last), and a cluster keeps that order, on the CPU and in the compute shader. So the pixel loop is a plain "over".
- **Normals** bend the normal that is there, so the bumps below stay.
- **Emission** of the surface is covered along with its color.
- **Glass** becomes as opaque as the decal is.
- **Layers.** The object's mask travels in `SceneInstance::layers` (one of its spare fields) and reaches the pixel in the flat varying of the instance. Terrain is layer 0.
- Surface pictures for UI and VFX (`SurfaceJob`) pass layers 0: no decals.

Not covered: grass, water, particles, unlit graphs, impostors.

## 5. Which decals a view shows

`Decals::beginView`: in the frustum, within *Draw Distance* (fading over its last tenth), larger than a pixel; the nearest *Quality → Decals*. The clusters' places per cluster are counted from the number of records, so many decals in one place do not push lights out.

## 6. Placed decals

`Decals.Place` makes no entity. `PlacedDecals` (me.rendering) keeps a list per client world; `collectLighting` adds it after the components. The limit (*Project Settings → Rendering → Placed decals*) starts to fade out the oldest when a new one goes beyond it; a burst may exceed it by a quarter while they fade. Attached ones keep their place relative to the entity and go when it does.

On the server, `Place` sends an unreliable message to the players in range: a lost bullet hole does not matter, and nothing is remembered for those who join later. What everyone must see is an entity.

## 7. Tests and measurements

- `render_tests --gpu <out> --decals-only` (half a minute on a software renderer): directions, edges, steep sides, order with 400 in one place, limits, layers, normals, smoothness, emission, glass, a growing array, a world with terrain, placed and attached decals; forward against deferred, MSAA, GPU culling and GPU light clusters; also with `--tier=compat` and `--rhi=webgpu-vulkan` (Dawn on a software renderer: the same colors).
- `placed_decal_tests`: lifetime, fading, the limit.

Not measured yet: the time on a graphics card (many decals in one cluster, many over one pixel), and a real browser.

## 8. Left out

- Tiling and texture atlases (a part of an image per decal).
- Live render textures as a map: the picture is made once per upload.
- Decals that follow the bones of a skinned mesh.
- Occlusion from the ORM map.
