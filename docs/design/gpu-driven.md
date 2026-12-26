# Graphics: GPU culling, GPU light assignment, Shader Graph subgraphs, per-entity material values

Roadmap item 4 ("Graphics"). Four independent pieces, done together because they meet in the renderer's frame data
and in the code Shader Graph generates.

## 1. Light assignment in a compute shader

**Before.** `ClusteredLights::build` (CPU) tested every light against the 16 x 9 x 24 clusters of the view and wrote
the index lists into the frame ring. Fine for tens of lights, linear in lights x clusters on one core.

**Decision.** A compute pass ("Light Clusters", `shaders/lightclusters.slang`) does the same work, one thread per
cluster, 64 threads per group, lights loaded through shared memory in chunks of 64. The CPU still culls lights to
the view, sorts them and computes each light's screen-space cluster range (`GpuLightBounds`, 32 bytes: sphere and the
x/y/z cluster range); the shader only intersects. Each cluster owns a fixed slice of `kGpuMaxPerCluster = 256`
indices, so no atomics and no prefix sum are needed: the shader writes `(first, count)` and the indices.

- Output goes to a device-local buffer per frame slot (`FrameRing::driven`), which the frame set binds at bindings 3
  and 4 in place of the ring's CPU lists. The shaders did not change.
- `RenderingSettings::lightAssignment` (Auto / Off / On; Project Settings > Rendering > Light assignment). Auto: from
  `kGpuLightsFrom = 128` lights in view.
- Considered: building the cluster ranges on the GPU too. Not worth it: the CPU already walks every light for culling
  and sorting, and the range is a few multiplications.

**Limit.** 256 lights per cluster on the GPU (the CPU path has no fixed limit, only the total).

## 2. Culling on the GPU with multi-draw indirect

**Before.** `VisibilitySystem` culled on the CPU (camera frustum; per cascade the caster lists), batched consecutive
items of one mesh + material + part into instanced draws and wrote `SceneInstance`s (64 bytes) into the ring.

**Decision.** A compute pass ("GPU Culling", `shaders/culling.slang`) tests every opaque item's bounding sphere
against several views at once: the camera (opaque and prepass draws) and each drawn sun cascade (casters only). Each
visible item is marked in the view's bit field and counted into its batch's indirect arguments (`DrawIndexedIndirect`:
index count, instance count, first index, vertex offset, first instance). A second dispatch (`shaders/cullemit.slang`) copies the marked
instances to the view's output. Draws then use `drawIndexedIndirect` with several records per call.

- **The order is the CPU's.** An instance's place is the number of marked items before it in its batch
  (`shaders/lib/me_cullbits.slang`, with a sum per 1024 bits so that large batches stay cheap), and the same goes for the draws gathered
  by the compaction (section 5). At first both took their places from atomic counters. Then the order followed the GPU's
  threads, and where two surfaces have exactly the same depth, another one could win on every run: up to 10 pixels of
  `testGpuDriven` on an RTX 3070.
- Batches (`CullBatch`) are planned on the CPU exactly like the instanced batches before (same sort), so the result is
  the same set of instances in the same order per batch: the picture is identical (pixel-for-pixel in the tests).
- Consecutive batches with the same mesh and material are merged into one multi-draw call (stride 20). Different
  meshes are merged too since the [mesh arena](mesh-arena.md).
- Items whose material moves vertices (a connected Vertex position: wind, waves) or skinned items with posed bounds
  are never culled on the GPU (flag 2): their bounds are not known there.
- Local light shadow tiles that have to be drawn again are culled the same way, see [section 6](#6-shadows-of-local-lights).
- Stats count submitted instances (the CPU does not read back how many survived).
- With `drawIndirectFirstInstance` instance data is found through `firstInstance`, and with `multiDrawIndirect` one call
  covers many batches (else one call per record): caps `indirectFirstInstance` / `multiDrawIndirect`. Where they are missing
  (WebGPU), see below.
- `RenderingSettings::gpuCulling` (Auto / Off / On). Auto: from `kGpuCullingFrom = 256` items, when the device can.

- The deferred path's G-buffer pass ([deferred-rendering.md](deferred-rendering.md)) draws from the same batches: those of its
  items, which come first in the opaque list; the forward opaque pass draws the rest.

**Memory.** Inputs (item spheres, views, the argument template) go into the frame ring; outputs into `FrameRing::driven`
(Storage | Indirect | Vertex), reserved per `render()` call, at least 8 MB, doubling when a frame needs more.

### WebGPU

WebGPU has neither multi-draw nor, without an optional feature, a first instance in indirect draws. The passes are the same
(the same shaders as WGSL); only drawing differs:

- Every batch is a `drawIndexedIndirect` of its own. Its arguments start at instance 0, and the view's instance buffer is
  bound where the batch's instances start. That needs no feature, so it works in every browser. The feature
  `indirect-first-instance` would save the binding, but not the call, and implementations pay for it with a copy of the arguments.
- The CPU leaves out batches whose bounds are outside the view (`drawCulled`), as before. With occlusion culling (Auto: from 1024
  objects) the camera draws every batch twice, before and after the test, and without multi-draw those are two calls: the
  `many` scene has 98 instead of 49. `Occlusion culling: Off` is worth trying in a browser game with many batches that hide little.
- WebGPU refuses a buffer that is written and an indirect source in one pass, so the backend copies the arguments before a render
  pass. It was a copy per draw; now arguments that lie close together are one copy per pass (`copyDrawArguments`).
- Occlusion culling works too. The number of hidden objects is read back when the browser has mapped the buffer, so the
  statistic may be a few frames older.
- The last dispatch of a depth or occlusion pyramid has fewer mips than bindings. The placeholder in the rest must have the
  shader's format, and no image may be written through two bindings: `ScreenEffects` has one per format, with a mip per binding.
- A binding has a largest size (`Caps::maxStorageBufferRange`, at least 128 MB: about 350,000 objects). Scenes over it are culled
  on the CPU.
- The mesh arena stays off: without multi-draw it would only save binding buffers.

## 3. Subgraphs in Shader Graph

**Decision.** A subgraph is a `.shadersubgraph` file: the same JSON as a graph with `"subgraph": {"outputs": [...]}`.
Its blackboard properties are the inputs, a new master node "Output" (`master.subgraph`) collects the outputs. Every
subgraph of the project becomes a node type `subgraph.<asset id>` (menu category Subgraphs). The asset type stays
`ShaderGraph` (only the extension differs): no new `AssetType` value, which several parallel branches were adding.

Code generation flattens before it runs (`flattenSubgraphs`, `Subgraph.h`): the nodes of every subgraph are copied
into the graph with new ids, a hidden pass-through node (`subgraph.value`) stands at each input and output, nested
subgraphs are expanded the same way (a subgraph inside itself is an error on the node). So a subgraph costs nothing at
run time, every node works inside one (stage rules included) and the generator itself did not change. Errors and the
"which node is on this line" map point back to the subgraph node; values typed on a subgraph node stay live constants
of that node in the editor's preview (no recompile when they change).

Considered: emitting each subgraph as a Slang function. Rejected: textures, fragment-only nodes, live constants and
per-node helper code would all need a second path.

A changed subgraph outdates every graph that uses it (`importOutdatedGraphs` checks the subgraphs a graph uses,
nested ones included). Inputs and outputs match by position.

## 4. Per-entity material values (component `MaterialValues`)

**Decision.** `MaterialValues` (me.rendering, C++ and C#): up to four `{property reference, float4}` slots. For each
draw item that has one, the renderer appends a copy of the material's property block with those values changed to a
per-`render()` buffer (frame set binding 25) and stores the copy's position + 1 in the instance
(`SceneInstance::pad[0]`). Shader Graph's generated code reads every property through `meProperty(k)`, which takes
the instance's copy when there is one. Instances keep batching: one draw still covers entities with different
values, and GPU culling copies the whole instance, so it keeps working too.

- A renderer feature may draw the entity with another material. Generated shaders have a hidden property
  `_MEMaterialId` that the renderer fills with the material handle; a copy is used only when its id matches the
  bound material's.
- The first block of the buffer stays zero so that `meProperty` can read without a branch (`select`), which keeps the
  WGSL uniformity analysis happy around texture sampling.
- Only shader graph materials read the values: the built-in shaders have no properties.

**Textures.** A slot that names a texture property takes its texture (`texture0`..`texture3`). A texture is not a value in the block:
without a texture table it is in the material's resource set. So entities with textures of their own are drawn with a
*material made from theirs* (`MaterialSystem::texturedMaterial`): the same shader and values, other textures.

- They are shared by what they differ in (material, properties, textures), not per entity: 1000 entities with 10 pictures are 10 materials.
- Everything after that is what materials do already. With the texture table (Vulkan, Full tier) materials of one shader are one
  multi-draw, so entities with different textures still are; elsewhere a set of textures is a draw. The entity's other values
  are a copy of the made material's block.
- They are made again when the original changes, dropped with the assets, and dropped after 240 frames without use.
- A texture that is still being read counts as not set: the entity shows the material's own until then, not white.
- Texture sets now come from as many pools as needed, since entities can want more of them than there are materials.

Considered: only writing another place of the texture table into the entity's block. Cheaper with the table, but Compat
and WebGPU would need the made materials anyway, and two ways of doing it would have to give the same picture.

Considered: a material per distinct set of values (Unity's material instances). Rejected: every entity with its own
color would be its own batch and its own descriptor set.

## 5. Occlusion culling

**Goal.** Indoors and in cities most of what is in the camera's frustum is behind a wall. Those objects should cost neither
vertices nor draws, and the picture must stay exactly what it was.

**Decision.** Two steps inside the frame, with a pyramid of the farthest depth (`shaders/occlusion.slang`):

1. "GPU Culling" (`csCull`) tests what is in the camera's frustum against the pyramid of the *last* frame, with the last
   frame's matrix. What it hides is put aside (a flag per item), the rest is drawn.
2. After the first pass that writes the camera's depth, the pyramid is built again from that depth, and "Occlusion Culling"
   (`csCullLate`) tests what was put aside against it. What shows after all is drawn right away by a second, short pass
   ("... (Disoccluded)"), and added to the camera's draws for the passes that come later.

So the last frame only decides what is drawn *first*. An object that comes out from behind a corner, a wall that opens, a camera
that jumps: all are found in the same frame, and nothing pops in a frame late. The first pass is the depth prepass if there is
one, else the lighting path's G-buffer pass (`LightingPath::splitsGBuffer`), else the opaque pass; terrain is drawn in the
first of the two halves, so hills hide things too, and effects in the last one.

- **The pyramid** is an R32F texture with power-of-two sizes. A texel of mip k covers exactly 2^(k+1) x 2^(k+1) pixels, so no
  texel ever misses a pixel (halving 1080 rows would drop some). With MSAA it takes the farthest sample. It is kept per
  render target; a camera cut or a new size skips the first test for a frame.
- **The test** projects the 8 corners of the item's axis-aligned box, takes the finest mip where the rectangle is at most
  4 x 4 texels and compares the box's nearest depth with the farthest depth there. Boxes that reach the camera's plane count as
  visible. So do materials that move vertices, as in section 2.
- **Empty draws.** With most objects hidden, most indirect draws have no instances, and a GPU still walks through them.
  `shaders/cullcompactmark.slang` and `shaders/cullcompact.slang` count and gather the ones that kept an instance, and the new
  `CommandList::drawIndexedIndirectCount` draws only those (`Caps::drawIndirectCount`: Vulkan 1.2). Without it (Compat) the whole
  runs are drawn as before.
- `RenderingSettings::occlusionCulling` (Auto / Off / On; Project Settings > Rendering > Occlusion culling). Auto: from
  `kOcclusionFrom = 1024` opaque items, as the pyramid and the second test cost the same however little they hide, or
  `kOcclusionFromTriangles = 1,000,000` triangles in fewer items: a scanned building comes in a few hundred detailed pieces.
- `RenderStats::occluded` ("Occluded instances" among the performance statistics) says how many objects stayed hidden, read
  back a few frames later.

Considered:

- *Only the last frame's depth*, as many engines do: cheaper by one short pass, but objects appear a frame late. In a
  shooter that is an enemy who is not there for a frame.
- *A coarse depth of chosen occluders* drawn on the CPU or the GPU: needs occluder meshes from the artists.
- *Hardware occlusion queries*: a draw per object, and results a frame late.

### Shadow casters of the sun

**Goal.** With the camera's objects tested, the shadow pass was 75% of the city's GPU frame: the cascades drew the furniture under every
roof, which the sun cannot see.

**Decision.** The same two steps, seen from the sun. A caster that lies behind others in a cascade changes nothing in the shadow map,
so leaving it out keeps the map the same to the last bit, whatever reads it later (surfaces, fog, transparent objects, a cascade
kept for the next frames).

1. "GPU Culling" tests the casters of the cascades drawn this frame against the pyramid of the shadow maps as they were last drawn.
2. After the "Shadows" pass "Shadow Occlusion Pyramid" builds the pyramid of these cascades again, "Shadow Caster Culling" tests what was
   put aside, and "Shadows (Disoccluded)" draws what the sun sees after all.

- **The pyramid** (`ScreenEffects::recordShadowPyramid`) is one R32F texture with a square part per cascade. A texel of its finest mip is
  4 x 4 texels of the shadow map, a quarter of the work of the camera's 2 x 2, and the depth is stored reversed, so both use one test.
  Cascades that are kept keep their part.
- The test needs a caster to be nearer than the pyramid's depth by `1e-5` of the cascade's depth range before it counts as visible for
  sure, against the rounding of the vertex shader's own transform. Materials that move vertices are never put aside.
- It is on wherever occlusion culling of the camera's objects is. Without multi-draw indirect (WebGPU) only with `On`, as it doubles the
  calls of the cascades there. `SceneRenderer::setCasterOcclusionCulling` turns it off alone, for tests and measurements.
- Terrains draw their cascade patches as before: they hide casters, and are not tested themselves.

Considered: *casters whose shadow nothing visible receives* (a mask of what the camera sees, in the light's view). It could leave out more,
such as shadows that fall behind a house. But it needs the camera's depth before the shadows are drawn, a cascade kept for later frames would
miss casters, and fog and transparent surfaces receive shadows without being in the depth. The picture would no longer be the same.

### Terrain patches, and other parts of renderer extensions

A renderer extension draws with its own shaders, so its geometry is not among the scene's items. `ExtensionCulling` (`RendererExtension.h`,
`ExtensionFrame::culling`) lets it take part: in `prepare()` it hands over the parts it chose for the camera (bounds, 16 bytes or more of
instance data, the instanced draw they belong to), and calls `draw()` instead of its own `drawIndexed`. The parts go through the shaders and
the two steps of the scene's items, with buffers of their own, in the extension's order. What shows after all is drawn in the
new `drawDisoccluded()`.

- `me.terrain` hands over the patches its level of detail chose. Their boxes come from the terrain's min / max tree, plus the hair by which
  the edge of a terrain reaches over its neighbor.
- The test works without culling of the scene's items on the GPU too: a landscape with a few objects on it. Auto: from
  `kOcclusionFromParts = 64` parts in the target's last frame (or when the objects are tested anyway).
- The deferred path draws terrains after its G-buffer. Without a prepass (no ambient occlusion, reflections or contact shadows) only
  objects hide patches there, hills do not.
- `RenderStats::occludedCasters` and `occludedParts` ("Occluded shadow casters", "Occluded terrain patches") count what stayed hidden.

## 6. Shadows of local lights

**Before.** For every tile of the atlas (one per spot light, six per point light) the CPU went through every object of the scene,
every frame: tested it against the tile, and hashed those inside to find out whether the kept tile was still right. Cheap for a few
lamps, lights x objects for a town of them.

**Decision.** Two changes, the first of which helps the CPU path as well:

- **What changed, once.** `VisibilitySystem::findCasterChanges` hashes every caster once per frame (mesh, material, shader,
  transform) and compares with the frame before. Casters that came, went or changed leave their old and new bounds; a tile is
  drawn again when one of those is in it, or when the tile itself is drawn differently (its place, matrix, bias). In a scene
  where nothing moves, a lamp costs a comparison with an empty list. Order does not matter, so sorting the scene differently
  redraws nothing.
- **Tiles culled on the GPU.** The tiles to draw again are views of `csCull` like the cascades, with the light's range as an
  extra test. Results of a tile are as large as those of a cascade, so tiles go in chunks that share 16 MB
  (`kTileChunkBytes`): cull some, draw them, cull the next. There is no limit on their number, and a scene with one moving character
  under a lamp uses one chunk.

**One draw per tile.** A shadow map holds only depth, so every material that neither moves nor clips anything is drawn with the same
pipeline. With compaction their draws are put together whatever the material: one call per mesh arena page (and per culling
mode of the materials) covers a tile or a cascade.

### Casters that a lamp cannot see

**Goal.** A lamp's range reaches through walls. In a building every tile drew the furniture of the rooms around the lamp, none of which its light
reaches, and tiles are drawn again in every frame in which something moves under the lamp.

**Decision.** The two steps of the sun's casters (section 5), for the tiles drawn this frame. A caster that lies behind others in a tile changes
nothing in it, so the shadow map stays the same to the last bit.

1. `csCull` tests a tile's casters against the pyramid of the tile as it was last drawn, with the matrix of that time.
2. When all tiles have had their first draw, "Local Shadow Occlusion Pyramid" builds the pyramid of the drawn tiles again, and
   "Shadows (Disoccluded)" tests what was put aside and draws what the lamp sees after all, in chunks like the first draw.

- **The pyramid** is one R32F texture laid out like the atlas at a quarter of its size. Tiles are powers of two and aligned to their size, so the
  mips of a tile stay inside its part. Equal tiles share a dispatch, one group layer per tile: with one dispatch per tile, 64 lamps cost
  1.2 ms more CPU time.
- **The old pyramid is only a hint.** It decides what is drawn first. A tile that moved in the atlas, changed its size or shows another light
  either has no old pyramid (then everything is drawn at once) or a wrong guess, which the second step puts right in the same frame.
- **The margin** by which a caster must be behind grows with the size of the coordinates, because the perspective matrix of a tile rounds more than a
  cascade's.
- On wherever the test of the sun's casters is. `SceneRenderer::setTileOcclusionCulling` turns it off alone.

### Animated characters before they are posed: not built

Hidden characters are already left out of the camera's passes, the cascades and now the tiles, by their posed bounds. What a hidden character still
costs is its pose, and that is too little to be worth what leaving it out would need:

- **The pose on the CPU** takes 1.6 to 5 µs per character (`animation_bench --quick`, 1000 characters: one clip 1.6, a cross-fade 2.4, a blend tree 2.8,
  two layers 5.0). The CPU knows what is hidden only from a result the GPU sends back a few frames later, so whoever steps out from behind a
  corner would show an old pose first. Hit capsules and attached objects need the pose anyway.
- **Skinning on the GPU**: 200 characters of about 1,300 vertices take 0.044 ms on an RTX 3070 ([benchmark](shadows-gi-benchmark.md)). Scaled by the
  number of vertices, an estimate, that is about 3 µs for a character of 15,000 vertices and 10 µs for one of 60,000. One that the camera does
  not see but the sun or a lamp does has to be skinned all the same.

It pays from about a hundred hidden characters of 60,000 vertices (an estimated 1 ms), or with expensive blend shapes. The way to do it then:
cull before skinning, let the skinning shader leave early for instances nobody needs, and skin the rest after the second tests. The
"Object Motion" pass draws posed objects without culling and live light reads the skinned vertices, so both have to count as needing them.

## 7. Tests

- `render_tests --gpu`: `testGpuDriven` (480 x 270, 600+ boxes, two parts of one mesh per box, 300 point lights,
  cascades every frame) compares CPU, GPU lights, GPU culling and both: 0 pixels differ on lavapipe, 1 draw call
  instead of 555. `testMaterialValues` builds a shader graph, compiles it with slangc and draws four boxes of one
  material, three with values (one for a property the material does not have): each shows its color, with and
  without GPU culling. `testMaterialBatching` gives 240 entities textures of their own: the same pixels as with a material made by
  hand for each. Both pass with Vulkan validation on, on the Full and the Compat tier
  (`--driven-only` runs only these). A new renderer whose very first frame assigns its lights on the GPU is a case of its
  own: it used to crash, because the CPU's cluster lists were copied before they were ever allocated.
- `shadergraph_tests`: subgraphs (ports, JSON, nested, textures through inputs, live constants, the preview of a
  subgraph node, errors for a subgraph inside itself and a missing one), every node compiled with the per-entity
  value reads (SPIR-V, SPIR-V 1.3, WGSL).

- `occlusion_test.inl` (`--occlusion-only` runs only these): a walk past house walls with 1200 boxes behind them, a turn, a
  wall that disappears and a jump without a camera cut, 12 frames in each of 7 setups (forward and deferred, with and without the
  prepass, TAA, MSAA): every frame has the same pixels as without occlusion culling (on a software renderer). Lamps over 16,000 boxes: tiles culled on
  the GPU have the same pixels as those culled on the CPU (in several chunks), and kept tiles are drawn again exactly when a
  box in them moves, goes or comes back. On the Full and the Compat tier, with Vulkan validation.
- `testShadowCasterOcclusion` (also with `--occlusion-only`): 1200 boxes and balls under roofs with gaps, a slow sun that jumps once, a roof that
  opens, a box that rises above it, 14 frames each with cascades drawn every frame and in turns, 16 and 32 bit maps, one cascade of an
  odd size: 0 pixels differ. `testTerrainOcclusion`: hills with a few objects and a wall that disappears, forward and deferred, with and without
  the prepass and MSAA, a terrain alone, and objects culled on the CPU: 0 pixels differ. Both on the Full and the Compat tier, with validation.
- `testTileOcclusion` (also with `--occlusion-only`): lamps among walls and boxes that move, with every frame compared to the one without the test: 0
  pixels differ on the Full and the Compat tier, with validation, and with WebGPU (Dawn over Vulkan). With the second step switched off by hand up to 4,396 pixels are wrong, so the test notices it.
- Mesa's lavapipe (25.2 at least) has a bug these tests ran into: a `vkCmdDrawIndexedIndirect` after a `vkCmdDrawIndexedIndirectCount` still takes the
  earlier call's count. `ExtensionCuller::draw` always gives a count where the device can.
- `testCullingOrder` (also with `--occlusion-only`): 1200 places with six boxes of other colors at exactly the same depth, as instances and
  as draws of their own. Every frame has the CPU's pixels, with occlusion culling on and off. Places from atomic counters got
  up to 58,000 pixels wrong.

**Measurements** (RTX 3070, Vulkan, Full tier, Release, 1920 x 1080, another program running, so the CPU times are noisy).
`render_bench --scene city`: 144 houses full of furniture seen from a street, 24,649 objects of which about 17,130 are hidden, 40
lamps of which 16 have shadows at a time, people walking under some of them.

| ms, median (10th percentile) | GPU | CPU |
|---|---|---|
| `--gpu-culling off` | 10.03 (9.21) | 10.22 (9.26) |
| `--occlusion-culling off` | 10.26 (9.14) | 10.34 (9.27) |
| occlusion culling (Auto) | 4.98 (4.94) | 9.89 (8.69) |
| deferred, occlusion culling off / on | 9.35 / 5.55 | |

- Per pass, off and on: Depth Prepass 2.342 and 0.050 ms, Opaque 2.635 and 0.317, G-Buffer (deferred) 1.963 and 0.072. Occlusion
  culling itself: the pyramid 0.019, the second test 0.020, the second prepass 0.004 ms.
- Shadow draw calls: 454 with culling on the CPU, 21 on the GPU. The shadow pass still takes about 3.7 ms, 75% of the frame: its
  casters are not tested for occlusion.
- Where little is hidden it costs a nearly fixed 0.03 to 0.05 ms (10th percentile, off and on: outdoor 2.985 and 3.035, crowd
  2.335 and 2.365, interior 1.264 and 1.303), and larger scenes gain (forest 1.510 and 1.427, many 5.236 and 5.074). Nothing between
  300 and 6000 objects was measured, so the 1024 of Auto is an estimate.
- The GPU tests pass on this card too, with 0 pixels different in 10 of 10 runs since the order is the CPU's (section 2).
- The stable order costs 0.02 ms of the GPU frame in the forest (1.845 to 1.861) and 0.05 ms in the city (5.928 to 5.975), medians of 8 runs. The
  culling passes take about 0.01 to 0.02 ms of it; the city's shadow pass is 0.07 ms slower for a reason not found yet.

**Shadow casters** (city, on a software renderer, 4 CPU cores, so only the ratio means something; on a graphics card: below): 24,020 of the casters
of the four cascades are hidden from the sun, and the "Shadows" pass takes 152 ms instead of 1712, the frame 228 instead of 1776. The new passes: pyramid 2.0,
second test 3.7, second draw 0.3 ms. Of the 152 ms about 60 are the tiles of lamps (3.9 ms each). Where nothing is hidden the new passes
cost 1.7 to 1.9 ms of 440 (`outdoor`) and 2560 (`many`). The threshold of 64 terrain patches is an estimate.

"Shadow triangles" in the statistics are the submitted ones: higher with tiles on the GPU, as the CPU does not know what was culled.

**Shadow casters on a graphics card** (RTX 3070, Windows, 1920 × 1080, Full tier, 200 frames after 60 of warm-up; the median GPU time of a frame in ms, two runs agree):

| scene | casters culled | off |
|---|---|---|
| **city** (24,023 casters hidden) | 2.13 | 5.02 |
| outdoor | 3.03 | 3.04 |
| crowd | 2.36 | 2.36 |
| many | 5.73 | 5.62 |
| forest | 1.77 | 1.64 |

Where buildings hide casters the frame takes less than half the time. Where nothing is hidden the test costs about 0.1 ms, which does not call for another threshold of Auto.

**Casters of lamps** (`render_bench --scene rooms`: 64 rooms full of furniture, a lamp and a walking person in each; on a software renderer, 4 CPU cores,
so only the ratio means something; **not measured on a graphics card yet**), without (`--caster-occlusion sun`) and with the test:

| ms | without | with |
|---|---|---|
| Shadows | 2865 | 1169 |
| Local Shadow Occlusion Pyramid | | 1.9 |
| Shadows (Disoccluded) | 0.3 | 9.7 |
| Frame, GPU | 3121 | 1428 |
| CPU | 3.88 | 4.04 |

Casters hidden: 16,515 and 31,494; tiles drawn per frame: 76; shadow draw calls: 84 and 160, as every drawn tile has a second draw. In the `city` scene, whose lamps stand
outside the houses, only 125 more casters of 24,000 are hidden: no gain is to be expected there.

## 8. Follow-ups

- (Done) A shared mesh arena, so that multi-draw covers different meshes: [mesh-arena.md](mesh-arena.md).
- (Done) Local light shadow tiles culled on the GPU, occlusion culling.
- (Done) Occlusion culling of the sun's shadow casters and of terrain patches.
- (Done) The same for the tiles of local lights ([section 6](#casters-that-a-lamp-cannot-see)).
- Occlusion culling of terrain in the cascades.
- Leaving out the skinning of hidden characters, once it pays ([section 6](#animated-characters-before-they-are-posed-not-built)).
- Occlusion culling of grass and trees drawn by `me.vegetation` itself, and effects.
- Measurements of the terrain patches and of the casters of lamps on a graphics card.
- (Done) Culling on WebGPU, textures in `MaterialValues`.
- (Done) The pointer on in-world UI whose texture comes from `MaterialValues`: [game-ui-stage6.md](game-ui-stage6.md).
