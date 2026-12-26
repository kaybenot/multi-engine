# Texture streaming

A photorealistic scene uses many 4096 x 4096 textures: 21 MB each in BC7, three or four to a material. Before, every texture a
drawn material used was loaded whole and stayed on the graphics card until the game ended. Fifty such materials are 4 GB.

Now a texture starts with its small levels, and the sharp ones are loaded in the background when something near or large on the
screen shows them. How much memory textures take is a setting of the quality level, which the player can change.

## Decision

- **Whole mip levels, per texture.** Every texture has a sharpest level on the card, and that level moves.
- **The CPU works out what is needed**, from distances and the meshes' uvs, not from what pixels sampled.
- **Another sharpness is another image.** No sparse textures, no feedback from the GPU: it works the same with Vulkan, WebGPU and in
  a browser.
- **On by default** in games and in the editor's views; off for tools that draw single pictures (thumbnails, tests).

### Approaches considered

| Approach | Why (not) |
|---|---|
| **Mip levels per texture, planned on the CPU** | chosen: simple shaders, every backend, no frame of delay from the GPU |
| Feedback from the GPU (which level did each pixel want) | exact, also behind walls, but a pass and a read-back, a write in every material shader, and nothing for what is just outside of the view |
| Sparse textures (`minResourceLodClamp`) | saves the copy between images, but WebGPU has nothing like it, and drivers differ in how well binding works |
| Virtual textures (tiles) | the least memory for huge single textures; indirection in every sample, borders in every tile, a cooker. A project of its own |

## What a texture needs

`SceneRenderer::lookAtTextures` (`packages/me.render.universal/src/TextureWants.cpp`) goes over a view's items, at least 2048 and at
most an eighth of them per frame:

1. **Two pixels, in meters**: the distance from the camera to the item's box, and the field of view.
2. **In the mesh's uvs**: a mesh knows how many uvs lie on a meter (worked out when it is uploaded, for each part; the densest areas
   count, not the average), and the item's scale stretches that.
3. **In the texture's uvs**: the material's shader may tile, scroll or place its textures in the world. The CPU's shader interpreter
   ([in-game screens](game-ui-stage6.md)) samples the material's shader at a few points and sees how fast each texture's uvs move with
   the mesh's uvs and with the position. This is done once per material, and again when its values change (at most every second).
4. The logarithm of that times the texture's size is the level.

A texture whose uvs move with neither (a mask over the screen, a reflection) takes the size of the screen. A shader that chooses its
level itself (*Sample Texture 2D LOD*, texel fetch) or that the interpreter cannot follow gets the sharpest level. The needs of the
last half to one second count together, so something that blinks does not make textures jump. What is out of the view counts too:
turning around shows no blurry walls. It only gives way first when memory is short.

Not followed: the tiling of one entity's `MaterialValues`. Its material's own values decide.

## Who gets it

`planTextureLevels()` is a function of numbers alone (`render_tests` tests it without a card). When everything that is needed fits
within the limit, everybody gets it. Else all textures lose the same number of levels, found by halving; textures out of view lose
twice as many. So a limit that is too small gives an evenly softer picture and no texture that is blurry next to a sharp one. Sharp
levels that are no longer needed stay as long as there is room, and the longest unused go first.

The limit is the smallest of the quality level's **Texture memory** and what the graphics card has room for (92 % of the budget the
driver reports for the process). Render targets, meshes and lightmap pages are not counted in the setting.

Two margins keep it still: a texture gets sharper only for at least a tenth of a level, and a limit that binds must give way by a
quarter of a level before levels move.

## Without hitches

A load is a background job. It reads the missing levels, unpacked and converted where the device needs that, straight into memory
the GPU copies from. Then `uploadMB` megabytes per frame (8 by default) are copied, in rows of blocks, so a level of 16 MB
takes two frames. The levels both images have are copied on the GPU. The materials change to the new image when all of it is there,
in the same frame; the old one is destroyed when the GPU is done with it. No pipeline and no shader changes.

At most half of the job threads read textures, and at most 64 MB wait to be copied. Without threads (a browser page without the two
headers) the page itself reads 1 MB per frame.

## Files

`.tex` files already keep each level by itself, so nothing has to be imported again. `readTextureFile` gives the header and the
**tail**: levels up to 128 x 128, or all of a texture of at most 128 KB. `readTextureRows` reads the rest in pieces.

In a [content package](content-packages.md) a texture was one zstd frame, which has to be unpacked from the start. Textures over
256 KB are now packed in **parts of 256 KB**, each a frame of its own, after a skippable frame with their sizes. Readers that know
nothing of parts still read such a file as a whole. Packages made earlier still work, but a sharper level then unpacks its whole file.

In a browser the package of a map is downloaded whole, as before. Streaming saves memory of the graphics card there, not the
download. WebGPU cannot make a compressed texture whose sides are not multiples of 4; levels like that are skipped, and the next
sharper one is taken.

## Is it sharp yet

`textureStreamingInfo()` (`me/rendering/TextureStreaming.h`; C#: `TextureStreaming`) says after each frame of the game's view whether
everything around the camera has the textures it needs, as far as the limit allows. A cut of the camera (a new map, a teleport)
makes it false at once, and it stays so until the renderer has looked at all items from there and the loads are done. A loading
screen waits for this and for `loadingAssets() == 0`.

## Who needs whole textures

| Who | What it does |
|---|---|
| UI, editor previews (`textureView`) | the texture is loaded whole and stays |
| Decals and light patterns (`textureAtLeast`) | the levels their atlas has room for |
| Pictures of far plants (`me.vegetation`) and of reflection probes baked in the editor | wait for `materialTexturesAtLeast` |
| Assets loaded ahead (`Assets.PreloadAsync`, `Maps.PreloadAsync`) | small levels on the card; the sharp ones come when they are seen |
| Reflection probes on demand | wait for the probe's surroundings, two seconds at most |
| Editor screenshots | wait until the view is sharp, 300 frames at most |
| A texture with **Always sharp** in its import settings | is never streamed |
| Layers, cube maps, lightmap pages, terrain layers | not streamed here |

## Settings

| Setting | Where | Default |
|---|---|---|
| Texture streaming | Project Settings > Rendering | on |
| Texture upload per frame | the same | 8 MB |
| Texture memory | each quality level | 512 MB, 1, 2 and 4 GB (Low to Ultra); 0: no limit |
| `GraphicsSettings.TextureMemoryMB` | C#, for the game's menu | the quality level's |
| Always sharp | a texture's import settings | off |

"Textures on the GPU" and "Textures getting sharper" in the performance statistics say how it goes. "Textures needed" is what the
picture would take without the limit: while it is below the limit, another limit changes nothing.

## Tested, and not

`texture_tests` reads files level by level with every kind of block support, `content_package_tests` packs in parts,
`render_tests` tests the plan, and draws a small project (`--textures-only`): near and far levels, the same picture as with whole
textures, the upload limit, a jump of the camera, the memory limit, whole textures on request, files that change or vanish.

All of that ran on a software renderer. To be measured on a graphics card: frame times while moving through a scene of many 4K
textures, how long a new place takes to get sharp, and whether 8 MB per frame is the right default.
