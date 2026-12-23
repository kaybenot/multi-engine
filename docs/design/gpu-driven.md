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
against several views at once: the camera (opaque and prepass draws) and each drawn sun cascade (casters only). For
each visible item it appends the instance to that view's output (`atomic add` on the batch's instance count) and the
indirect arguments (`DrawIndexedIndirect`: index count, instance count, first index, vertex offset, first instance)
are counted in place. Draws then use `drawIndexedIndirect` with several records per call.

- Batches (`CullBatch`) are planned on the CPU exactly like the instanced batches before (same sort), so the result is
  the same set of instances in the same order per batch: the picture is identical (pixel-for-pixel in the tests).
- Consecutive batches with the same mesh and material are merged into one multi-draw call (stride 20). Different
  meshes cannot be merged yet: every mesh has its own vertex and index buffers (a shared mesh arena is follow-up work).
- Items whose material moves vertices (a connected Vertex position: wind, waves) or skinned items with posed bounds
  are never culled on the GPU (flag 2): their bounds are not known there.
- Local light shadow tiles are still chosen on the CPU: their caching (redraw only when something in range moved)
  lives there.
- Stats count submitted instances (the CPU does not read back how many survived).
- Needs `drawIndirectFirstInstance` (instance data is found through `firstInstance`) and `multiDrawIndirect` (else one
  call per record). New caps `indirectFirstInstance` / `multiDrawIndirect`; WebGPU has no first-instance in indirect
  draws, so it keeps CPU culling.
- `RenderingSettings::gpuCulling` (Auto / Off / On). Auto: from `kGpuCullingFrom = 256` items, when the device can.

- The deferred path's G-buffer pass ([deferred-rendering.md](deferred-rendering.md)) draws from the same batches: those of its
  items, which come first in the opaque list; the forward opaque pass draws the rest.

**Memory.** Inputs (item spheres, views, the argument template) go into the frame ring; outputs into `FrameRing::driven`
(Storage | Indirect | Vertex), reserved per `render()` call, at least 8 MB, doubling when a frame needs more.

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
- Textures cannot be changed (they are in the material's descriptor set). Only shader graph materials read the values:
  the built-in shaders have no properties.

Considered: a material per distinct set of values (Unity's material instances). Rejected: every entity with its own
color would be its own batch and its own descriptor set.

## 5. Tests

- `render_tests --gpu`: `testGpuDriven` (480 x 270, 600+ boxes, two parts of one mesh per box, 300 point lights,
  cascades every frame) compares CPU, GPU lights, GPU culling and both: 0 pixels differ on lavapipe, 1 draw call
  instead of 555. `testMaterialValues` builds a shader graph, compiles it with slangc and draws four boxes of one
  material, three with values (one for a property the material does not have): each shows its color, with and
  without GPU culling. Both pass with Vulkan validation on, on the Full and the Compat tier
  (`--driven-only` runs only these). A new renderer whose very first frame assigns its lights on the GPU is a case of its
  own: it used to crash, because the CPU's cluster lists were copied before they were ever allocated.
- `shadergraph_tests`: subgraphs (ports, JSON, nested, textures through inputs, live constants, the preview of a
  subgraph node, errors for a subgraph inside itself and a missing one), every node compiled with the per-entity
  value reads (SPIR-V, SPIR-V 1.3, WGSL).

## 6. Follow-ups

- A shared mesh arena (one vertex and index buffer) so that multi-draw covers different meshes.
- Local light shadow tiles culled on the GPU (with their cache).
- Occlusion culling (a depth pyramid from the prepass).
- WebGPU: culling via per-batch indirect draws without first-instance (instance data through a storage buffer).
- Textures in `MaterialValues` (bindless or per-entity descriptor sets).
