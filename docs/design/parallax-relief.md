# Reliefs from height maps (parallax occlusion mapping with silhouettes)

A flat wall, pillar or ground shows bricks, stones or bark with real depth, a shadow of their own and a real outline, from a height map
and without more triangles. Status: **implemented 2026-12-29**, measured on an RTX 3070 2026-12-30.

## What was missing

A normal map changes the light on a surface, not where things are: from the side a cobbled road is a printed picture. The Shader Graph
node *Parallax Offset* moves the UV once by the height, which slides and tears at more than a few millimeters. Modeling the bumps costs
millions of triangles, and the engine has no tessellation or mesh shaders (browsers and the Compat tier could not have them either).

Parallax occlusion mapping has a bad name for its artifacts: layers that show at flat angles, a relief that swims when the camera moves,
a flat outline. So the work was measured against meshes that really have the bumps, and is only worth having where it holds up to them.

## Decision

- **A node and a graph that is ready to use.** *Parallax Occlusion Mapping* gives the UV at which the view meets the height map; every graph
  can read its textures with it. *Standard Relief* is Standard Lit with that node before every map, a file of the project with a fixed id.
- **The mesh is the outside.** White lies on the mesh, black is *Depth* meters below. A pixel can only show what is behind the mesh, never
  what sticks out of it, so nothing has to be drawn larger than it is.
- **Silhouettes by cutting.** Where the view leaves the relief without meeting anything the pixel is discarded, in the picture, the depth prepass and
  shadow maps: on curved surfaces over their edge, and at the sides of a rectangle in the mesh's UVs for walls that end.
- **Silhouettes are a switch of their own**, in the material (`_Silhouettes`), in the quality level (`reliefSilhouettes`) and for the player
  (`GraphicsSettings.ReliefSilhouettes`). Off is not a branch: the renderer takes a form of the shader that never discards, so the card
  rejects hidden pixels before it shades them and shadow maps need no fragment stage. The relief inside the surface stays.

## Approaches considered

| | Why not |
|---|---|
| Relief outwards from the mesh (shells, prisms) | Needs more geometry around every mesh, and draws each pixel several times |
| Cone step or distance maps | Fewer steps, but another map for every height map, made at import, 8 times the memory of a height map for the good ones. Can come later behind the same node |
| Writing the depth of the relief | Things that stand in the relief would be cut by its stones, and AO would see it. But the card then cannot reject pixels early at all, and the prepass, motion vectors and decals compare depth exactly. Left out; see *Limits* |
| Tessellation, displaced meshes | Not in browsers, the Compat tier or Metal the way Vulkan has it; for large shapes model them |

## How it works

`shaders/lib/me_relief.slang`, one function for the node.

- **The ray** goes in the space of the surface: its slope from the normal and the view, its UV per meter from the slopes of position and UV between
  pixels. No tangents are needed, and stretched UVs come out right.
- **The surface bends away** below the ray by its curvature, read from how the normal turns between pixels. The depth along the ray is a parabola,
  and a ray that turns back before the bottom leaves the relief: that is the silhouette of a pillar.
- **As many steps as the way has texels**, at the sharpness the pixel sees along the *sharper* of its two directions, at least 4 and at most `reliefSteps`.
  Where the limit is lower, a softer mip of the heights is read, so that no stone is stepped over. Between the last step above and the first
  below two secant steps find the crossing. This is what removes the layers.
- **Textures are read with the surface's slopes** (`SampleGrad`), because the UV jumps from stone to stone and the card would take a blurred mip there.
- **The relief's own shadow** is a second, shorter march towards the main light, with half the steps; the penumbra widens with the way. It is combined with the
  shadow map by the darker one. The surface bends away below this ray too, so past the line where a pillar turns away from the sun the light still
  reaches the tops of the stones, and nothing else. In the deferred path it travels in the metallic channel of the G-buffer (`meGBufferPackRelief`).
- **Far away** it fades out once *Depth* is about three pixels and costs nothing below one.

Decals lie on the relief: they are placed at the point the view meets.

### In the renderer

A shader whose graph can cut has `ShaderRenderState::silhouettes`, and goes where alpha-clipped ones go (`clips()`): `psShadow` in the prepass and in shadow maps,
then an equal depth test. Its *flat form* (`PipelineCache.h`) is the same code with the specialization constant 70 off and without that state. A material gets
the flat form when its `_Silhouettes` is 0 or the quality level says so; changing the quality level moves the materials and clears the shadow caches.
WebGPU has one form and decides in the shader.

## Measured against real bumps

`render_tests --relief-only`: a wall of 2 x 2 m and a pillar of 1 m with stones (soft) and bricks (steep), 60 mm deep, 512 x 512 maps, against meshes of a million
triangles with the same bumps. Every pixel's place on the surface is compared, in millimeters. *Wrong* are pixels more than 10 mm off from everything the
real bumps show within one pixel; 32 steps (High).

| | without a relief: wrong | median error | 95 % below | wrong |
|---|---|---|---|---|
| Stones, wall from 40° / 20° / 10° | 61 / 68 / 71 % | 0.0 mm | 2.3 / 3.6 / 6.1 mm | 0.01 / 0.04 / 0.33 % |
| Bricks, wall from 40° / 20° / 10° | 15 / 17 / 19 % | 0.0 mm | 3.8 / 6.7 / 17 mm | 0.16 / 0.44 / 1.4 % |
| Stones, pillar | 51 % | 0.0 mm | 8.4 mm | 0.5 % |
| Bricks, pillar | 13 % | 0.0 mm | 6.9 mm | 0.45 % |
| Stones, pillar from near | 56 % | 0.0 mm | 8.4 mm | 1.8 % (more steps do not help) |
| Bricks, pillar from near | 16 % | 0.0 mm | 5.3 mm | 0.6 % |

- **Swimming:** while the camera goes from 75° to 12°, the mean shift of the whole surface against the real one stays between 0.0 and 0.2 mm.
- **Outline:** the whole pillar's is more than a pixel off in 3 to 12 pixels of a 640 x 480 picture (without silhouettes 165 to 1500), from near in 90 to 190 (700 to 4000).
- **Lit:** a pillar in low sun, mean difference to the one with real bumps in steps of 255: 0.7 with the relief, 3.5 without; around the line where it turns away
  from the sun 0.6 and 4.3. The shadow it throws on the ground 0.3 and 0.7.
- **Flicker:** in the film of `--relief-film` (270 pictures, TAA) the uneven change from picture to picture is 4.1 of 255 with the relief (the same without outlines) and 4.9 with real bumps.
- **Steps:** bricks from 10°: 8 steps 8.5 % wrong, 16 3.6 %, 32 1.4 %, 64 0.7 %. From 40° on 16 are enough.

## What it costs

`render_bench --scene relief` on an RTX 3070, 2560 x 1440, no upscaling: a street of cobbles between brick walls with 16 stone pillars, and a wall seen from near at
a flat angle. Reliefs cover nearly the whole picture, so this is close to the most they can cost; a scene pays for the pixels they cover. Milliseconds of
the GPU's frame over the same scene with normal maps alone (2.3 forward, 2.2 deferred), street / near:

| | Forward+ | Deferred |
|---|---|---|
| Low: 8 steps, no shadow of its own | +0.69 / +0.55 | +0.39 / +0.31 |
| Medium: 16 steps | +0.96 / +0.70 | +0.67 / +0.50 |
| High: 32 steps, silhouettes off | +1.22 / +0.88 | +0.92 / +0.71 |
| High: 32 steps, with silhouettes | +1.55 / +1.28 | +1.16 / +1.00 |
| Ultra: 64 steps, silhouettes off | +1.45 / +1.23 | +1.19 / +1.08 |
| Ultra: 64 steps, with silhouettes | +1.87 / +1.70 | +1.46 / +1.39 |

- **Silhouettes** cost 0.25 to 0.5 ms of that. More than half is the shadow maps (two cascades drawn a frame: 0.06 to 0.23 ms in the street, 0.05 to 0.27 near),
  because every caster runs `psShadow`, also the flat ones that nothing is cut from. In Forward+ the depth prepass adds 0.2 to 0.3 ms and gives
  0.04 to 0.1 back in the opaque pass.
- **The relief's own shadow** is 0.1 to 0.25 ms, twice the steps 0.2 to 0.4 ms. CPU time does not change.
- Two rounds, each scene twice in each: the rounds differ by at most 0.02 ms.
- Not done: flat casters in shadow maps could use the flat form when nothing can be cut from their mesh.

## Limits

- **The depth buffer keeps the mesh.** Things that stand in a relief meet it in a straight line, as they would a flat wall, and ambient occlusion, screen space
  reflections and GI do not see the bumps.
- **Shadow maps hold the mesh's outside** where the light meets something, so where the foot of a pillar is cut a line of ground beside it, a pixel or two wide, is in shadow.
- **At the near edge** of a wall real bricks would stick out in front of the flat mesh's outline; the relief ends there.
- **Steep sides at flat angles** (bricks below about 15°) are where single pixels are wrong; more so on Low and Medium.
- A mesh that closes around (a pillar) must not cut its edges across the seam: give *Edges* a range beyond it in that direction (for U: -100 and 100).
- Only the main light throws the relief's own shadow. Material type *Leaves* does not keep it in the deferred path.
- The curvature is that of the place the ray enters: on surfaces that bend sharply within a relief's depth the outline is approximate.
- Ray tracing, lightmaps and the physics see the flat mesh.
- A height map is read by its own sharpness, so texture streaming keeps it sharp earlier than color maps.
