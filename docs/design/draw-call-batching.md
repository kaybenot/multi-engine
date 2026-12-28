# Draw call batching: many materials, animated characters

Follow-up of the [mesh arena](mesh-arena.md) and [GPU culling](gpu-driven.md). One multi-draw already covered different
meshes, but every material ended it (its textures and values are bindings of its own), and every part of every animated
character was a draw of its own, posed by a dispatch of its own.

## Decision

A draw covers everything that uses the same **shader** and the same buffers. What differs between objects is read per
instance.

### Materials

- **Values.** `SceneInstance::pad[0]` already pointed to the entity's own values (`MaterialValues`). Now every instance of a
  shader that can read them (`ShaderRenderState::instancedMaterials`: shader graphs) points to its material's block in the
  same buffer (frame set, binding 25). For such draws a block of -1 is bound as "the material": its id is below 0, which
  tells the shader to believe the instance. A renderer feature that draws objects with another material binds that
  material's own block, whose id matches no instance, so the override wins.
- **Textures.** Where the device has *resource tables* (`rhi::Caps::resourceTables`: Vulkan, Full tier, descriptor indexing)
  the textures of all materials are in one array, set 3 (`TextureTable`). A material block holds the places of its textures
  in hidden properties (`_METextures0`, four per `float4`). A place holds a texture with its sampler and is counted, so
  materials that share a texture share the place; free ones go back once the GPU is done with them. The table starts with
  1024 places and doubles, up to what the device allows.
- **Variants.** A shader graph with textures is compiled once more, with `ME_TEXTURE_TABLE=1` (section `TTBL` of the
  `.shader` file), which makes importing it about a third longer. The editor compiles a project's graphs again by itself, as
  the shader library changed; a `.shader` file without these stages works as before.
- **Which materials.** `MaterialSystem::batchKey()`: the same shader, the same handling of missing pipelines, and either a
  table shader or the same textures. Each frame the first material of a key stands for all of them when items are sorted
  and draws are merged (`SceneRenderer::batchMaterial_`).

### Animated characters

- **Skinning.** The instances of a mesh get palettes and output ranges one after another, and one dispatch poses them all.
  This helps on every backend.
- **Drawing.** All posed vertices of a frame are in one buffer, so a character is a vertex offset into it, not a binding.
  The indices of skinned meshes are in the mesh arena. With GPU culling, posed meshes of a shader are therefore one
  multi-draw, in the camera passes, in the G-buffer and in shadow maps. Auto also culls on the GPU from 64 animated objects
  (`kGpuCullingFromSkinned`), as each is a draw on the CPU path.
- **Motion vectors.** The Object Motion pass merges its draws the same way.

### Setting

Project Settings > Rendering > **Material batching** (`RenderingSettings::materialBatching`, on by default;
`render_bench --material-batching off`). The picture is the same either way.

## What each device gets

| | Values differ | Textures differ | Animated characters |
|---|---|---|---|
| Vulkan, Full tier with descriptor indexing | one draw | one draw | one dispatch per mesh, one multi-draw |
| Vulkan without it, Compat tier | one draw | a draw per set of textures | one dispatch per mesh, one multi-draw (where the device has it) |
| WebGPU | an instanced draw per mesh, indirect when the GPU culls | a draw per set of textures and mesh | one dispatch per mesh, a draw per character |

## CPU time per object

Fewer draws do not make every scene faster. In the bench scene `city` (24649 objects) recording the draws took 0.3 ms of a
24.6 ms frame on the software renderer's machine. Two other steps took 17 ms: sorting (whole items were moved, and the
comparison looked up materials and shaders) and finding the objects that moved (a hash map with a node per object, built
every frame). Now keys and places are sorted, starting from the last frame's order, and transforms are compared with a list
in last frame's order. A map is built only when the order changed. The frame takes 7.3 ms there. (Objects that stand still have
become cheaper since: [still-objects.md](still-objects.md).)

## Approaches considered

- **Texture arrays or atlases** instead of a table: every texture would need the same size and format, or a repacking step.
- **A storage buffer with material indices** in place of pointers to values: one more indirection and a binding more (the
  frame set is at WebGPU's limit of storage buffers per stage).
- **Instanced draws of characters with vertex pulling** (one instanced draw per mesh, the shader reads posed vertices by
  instance). It would merge characters without multi-draw too (WebGPU), but every shader needs a second vertex input path.

## Limits

- Materials of different shader graphs stay separate draws. So do transparent objects that are not next to each other in
  depth order.
- Graphs that read *Bind Pose Position* or *Bind Pose Normal* draw animated characters one by one: the undeformed vertices
  have to be bound at the posed ones' place.
- Hand-written shaders and the visual effects bind their materials as before.
- A material whose textures a renderer feature changes while the frame is recorded shows them a frame later on devices
  without a table.
- Mesa's lavapipe keeps the count buffer of an earlier `drawIndexedIndirectCount` for the indirect draws after it that have
  none. The Vulkan backend gives those a count there (`VulkanContext::fillCaps`), and `indirect_draw_tests` checks it. Before
  that, particles were missing whenever the last culled pass before them had nothing to draw.

## Tests

`render_tests --gpu --driven-only`: `testMaterialBatching` (60 materials, 40 textures, own values, objects drawn again by a
feature with and without another material, textures and materials that go and come back) and `testAnimatedBatching` (112
characters of two meshes, parts, five materials, one mesh without a pose, with and without TAA) compare every path with a
draw per material or character: 0 pixels differ on lavapipe, on both tiers and without validation errors.
`shadergraph_tests` compiles the table variant of every node.

## Results

`render_bench`, 1920x1080, lavapipe (a CPU: its GPU times say nothing about a graphics card):

| Scene | | Camera draws | Shadow draws |
|---|---|---|---|
| `materials`: 4000 objects, 500 textured materials | off | 1002 | 8 |
| | on | 4 | 8 |

| Scene | CPU per frame before | after |
|---|---|---|
| `city`: 24649 objects | 24.6 ms | 7.3 ms |

On a GeForce RTX 3070 (Vulkan, Full tier, Release, Windows, 1920x1080). Another program was running, so the runs alternated
and the times are median / 10th percentile in ms; the second is the more reliable one:

| Scene | | CPU | GPU | Camera draws | Shadow draws |
|---|---|---|---|---|---|
| `city` | before | 11.04 / 10.20 | 5.88 / 5.44 | | |
| | after | 2.69 / 2.23 | 5.81 / 5.23 | | |
| `many`: 6001 objects | before | 2.64 / 2.24 | 6.49 / 5.62 | | |
| | after | 1.04 / 0.89 | 6.51 / 5.63 | | |
| `materials` | batching off | 0.87 / 0.79 | 2.32 / 1.88 | 1002 | |
| | batching on | 0.75 / 0.68 | 2.11 / 1.90 | 4 | |
| `characters`: 1041 objects | GPU culling off | 1.79 / 1.66 | 6.85 / 6.44 | 1001 | 6682 |
| | GPU culling on | 0.98 / 0.87 | 6.98 / 6.49 | 2 | 96 |

The gain is CPU time, and most of it comes from the cheaper sorting and search for moved objects, not from fewer draws: a
thousand draws cost this processor about 0.1 ms. The GPU time stays the same. The pictures are the same, and
`render_tests --driven-only` passes there on both tiers. Not tried yet: WebGPU.
