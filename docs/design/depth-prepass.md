# Depth first: lighting only what one sees

**Status:** built and measured on a graphics card.

## The problem

In forward rendering an opaque surface is lit when it is drawn, also when something nearer covers it later. Draws are sorted by
shader, material and mesh, so that few calls cover many objects, not from near to far. The depth prepass solves this, but it only ran when an
effect needed the depth: ambient occlusion, reflections, contact shadows, global illumination on the screen. With all of them off (the
settings a player picks to go *faster*) every hidden layer was lit in full, with every lamp and shadow.

It hurts most with alpha-clipped surfaces. A graph with alpha clip decides in its fragment stage what stays, so leaves lie over leaves, and
their light also comes through from behind, which makes them the most expensive surfaces of a scene.

Counted for the photorealistic demo (Intel Sponza with curtains, ivy and a tree, 22 lamps, 2560 x 1369, MSAA 2x) with a small rasterizer on the
CPU: fragments lit per pixel of the screen, helper pixels of the 2 x 2 blocks included. The order of the draws within a material group is taken as random.

| | walls and stone | leaves and curtains | together |
|---|---|---|---|
| no prepass, stone first | 2.93 | 2.20 | 5.13 |
| no prepass, leaves first | 1.34 | 2.70 | 4.04 |
| prepass without alpha-clipped surfaces | 0.82 to 1.72 | 2.08 to 2.20 | 2.90 to 3.92 |
| **prepass with everything** | 0.82 | 1.08 | **1.90** |

The third row is what the prepass was until alpha-clipped surfaces joined it, which is why turning contact shadows on made that scene only 0.3 ms faster.

## The design

- `SceneRenderer::setDepthPrepass`, `RenderingSettings::depthPrepass` (Project Settings > Rendering > Depth first): Auto, Off, On. It is about
  views in which no effect asks for the prepass; where one does, that prepass runs as before.
- The pass writes the depth alone: no normals, no color target, and no fragment stage except for alpha clip (`PipelineCache::depthPipelineFor`; the
  graph's `psShadow`). Materials that do not write depth, or whose depth test would refuse the same depth a second time, are left out.
- Auto: with an alpha-clipped material in the frame or from 4 lamps in the scene. A few plain objects under the sun are cheap to light twice, and there the
  geometry would be drawn twice for nothing. Both limits are estimates.
- It is also the first step of occlusion culling, as the other prepass is: the pyramid comes from it and what was hidden wrongly is added before anything is lit.
- With a lighting path (deferred) it holds what that path leaves to the forward pass, before the G-buffer.
- Terrain, water and vegetation packages draw as before, after it. With a terrain, occlusion culling still splits the opaque pass.

## Considered

- **Sorting from near to far**: breaks up the shared draws, does nothing within a mesh (a tree is one), and leaves lie in no order.
- **Only the alpha-clipped surfaces first**: 1.3 million triangles in place of 5.7, but 2.4 to 2.6 fragments per pixel in place of 1.9. On the RTX 3070
  a shadow cascade with nearly all of these triangles takes 0.45 ms, so the rest of the geometry is cheap next to its light.
- **Always**: costs plain scenes a second pass over their geometry.

## Tests and measurements

- `testDepthPrepass` (`render_tests --gpu <out> --occlusion-only`): boxes and leaves in no order under lamps, forward and deferred, MSAA, culling on the CPU and on the
  GPU, with occlusion culling: 0 pixels differ with and without, on the Full and the Compat tier, with validation. And what Auto decides.
- `render_bench --depth-prepass auto|off|on`.

**On a graphics card** (RTX 3070, Vulkan, the demo above from its first place, 2560 x 1369, Low without effects, forward, MSAA 2x; occlusion culling off; ms, one recording each,
the card's clock was not fixed):

| | GPU frame | Opaque | Depth Prepass |
|---|---|---|---|
| night, 22 lamps, without | 23.04 | 21.74 | |
| night, with | 17.75 | 16.82 | 0.70 |
| noon, without | 11.05 | 9.02 | |
| noon, with | 8.90 | 6.19 | 0.69 |

What is left at night is mostly lamps that overlap: with a range of 6 m in place of 9 (and a few small shadow casters less) the same frame takes 12.91 ms.

With the depth drawn first, occlusion culling neither saves nor costs in this scene (range 6 m, 2560 x 1440, off / on / off): night 12.49 / 12.65 / 12.67 ms, noon 9.39 / 9.47 / 9.42 ms.
The shadow maps are drawn 0.2 to 0.3 ms faster and its own passes take 0.28 ms. It stays on in Auto from 1 million triangles, for scenes that hide more.

`render_bench --no-prepass --no-images --size 2560x1440`, the same card, GPU frame in ms, one run each:

| scene | off | on | off again |
|---|---|---|---|
| forest | 2.14 | 2.07 | 2.07 |
| many (8.7 million triangles, 400 lamps) | 6.63 | 7.00 | 6.65 |
| city (40 lamps) | 2.66 | 2.44 | 2.60 |

`many` is a case Auto gets wrong by 0.35 ms (5 %): it has 400 lamps, so Auto turns the pass on, but small objects seen from above hide little, and the second pass over
the geometry (1.34 ms) costs more than the light it saves (1.0 ms). How much is hidden is not known before drawing, and the number of triangles does not tell either: the
demo has 5.7 million and gains 5 ms. Auto therefore stays as it is, and such a game sets Off.
