# Mesh arena: one multi-draw for different meshes

Follow-up of [GPU culling](gpu-driven.md). There, a multi-draw indirect call covered the parts of one mesh; every mesh had
a vertex and an index buffer of its own, so a scene of many different models still cost one call per model and pass.

## Decision

Static meshes live in shared buffers. A **page** is one vertex buffer and one index buffer; a mesh is a range in each
(`GpuMesh::firstVertex`, `firstIndex`). Draws of meshes in one page need the same bindings, so consecutive batches of one
material and page become one `drawIndexedIndirect` with several records, whatever meshes they draw.

- **Pages grow.** A page starts at 1 MB per buffer (material previews and thumbnails have renderers of their own with a few
  small meshes) and doubles with a GPU copy when a mesh does not fit, up to the page size. Then another page is added. One
  buffer that grows keeps everything in one page, which is what merges the draws.
- **No limit on meshes.** The page size is a setting (Project Settings > Rendering > **Mesh arena**, 128 MB by default, any
  value; 0 switches the arena off), the number of pages is not limited, and a mesh that is bigger than a page gets a page
  of its own size. On the Compat tier a page is at most 128 MB: visual effects bind it as one storage buffer there, and
  that is the range every device supports.
- **Free ranges** (`RangeAllocator`: best fit, neighbours joined) come back when a mesh is dropped (re-import, the
  modeler's live edits), after the GPU is done with the frames that draw it. A page without meshes frees its buffers.
- **Sorting.** Opaque items sort by queue, shader, material, *page*, mesh, part. Within a material, everything of a page is
  consecutive.
- **Shadow cascades.** Batches without casters no longer cut a multi-draw in two: the culling pass counts no instances into
  them, so their records draw nothing.
- **The CPU path** draws the same ranges with one call per mesh, as before, but binds the buffers only when they change.

Skinned meshes keep buffers of their own. Their draws read this frame's posed copy, one call per character, and the
skinning pass binds the mesh as a storage buffer from offset 0.

The arena is used where multi-draw exists (`Caps::indirectFirstInstance` and `multiDrawIndirect`). On WebGPU it would gain
nothing, so meshes there have their own buffers.

## For code that draws with the renderer

`GpuResources::meshBuffers()` returns shared buffers with `firstVertex` / `firstIndex` (`vertexOffset()` / `indexOffset()`
in bytes). Ask every frame: a buffer that grows is replaced, and the old one is destroyed after the frames that use it.
This changed the package ABI (20).

## Approaches considered

- **One buffer per page, never copied** (a new page when the last is full). No copies, but small first pages mean many
  pages, and big first pages waste memory in every preview renderer.
- **Vertex pulling** (one storage buffer for everything, vertices read in the shader). It would also merge skinned
  meshes, but every shader graph and built-in shader would need a second vertex input path.
- **Sparse buffers** that grow without a copy. Optional in Vulkan and missing on many devices.

## Limits

- A material still ends a multi-draw: its textures are in its own descriptor set. Bindless textures would remove that.
- The Frame Debugger cannot replay a pass captured before a page grew: the buffer is gone, as after a re-import. It says
  so; capture the frame again. A merged draw is listed as "N meshes" with all its entities.
- While a page grows, the old and the new buffer exist together for a few frames.
- Local light shadow tiles are drawn from the CPU list (see gpu-driven.md).

## Tests

`render_tests` checks the range allocator without a GPU. `testMeshArena` (`--gpu`, also in `--driven-only`) draws 61
different meshes in 400 objects with cascades and compares the pictures of own buffers, arena on the CPU path, arena with
GPU culling and 1 MB pages, then re-imports one mesh 40 times and checks that the buffers stop growing.

## Results

`render_bench --scene meshes` (4000 objects, each with a mesh of its own, one material, four cascades), Release, three
runs each. The machine has no GPU: Mesa's lavapipe renders on the CPU, so the GPU column only shows that nothing got
slower. On a real GPU this still has to be measured.

| Arena | CPU per frame | Camera draw calls | Shadow draw calls | GPU (software) |
|---|---|---|---|---|
| off (`--mesh-arena 0`) | 15.1 - 15.3 ms | 4001 | 16004 | 279 - 284 ms |
| 128 MB | 2.3 ms | 1 | 4 | 250 - 266 ms |

The scene `many` (few meshes, many materials) keeps its 49 camera and 98 shadow draw calls: there the materials end the
multi-draws, not the meshes.
