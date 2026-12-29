# Mesh arena: one multi-draw for different meshes

Follow-up of [GPU culling](gpu-driven.md). There, a multi-draw indirect call covered the parts of one mesh; every mesh had
a vertex and an index buffer of its own, so a scene of many different models still cost one call per model and pass.

## Decision

Static meshes live in shared buffers. A **page** is one vertex buffer and one index buffer; a mesh is a range in each
(`GpuMesh::firstVertex`, `firstIndex`). Draws of meshes in one page need the same bindings, so consecutive batches of one
material and page become one `drawIndexedIndirect` with several records, whatever meshes they draw.

- **Pages grow.** A page starts at 1 MB per buffer (material previews and thumbnails have renderers of their own with a few
  small meshes) and grows with a GPU copy when a mesh does not fit, up to the page size: it doubles until it has 16 MB, then
  16 MB at a time (doubling to the end left up to half of a big page empty). Then another page is added. One buffer that
  grows keeps everything in one page, which is what merges the draws.
- **No limit on meshes.** The page size is a setting (Project Settings > Rendering > **Mesh arena**, 128 MB by default, any
  value; 0 switches the arena off), the number of pages is not limited, and a mesh that is bigger than a page gets a page
  of its own size. On the Compat tier a page is at most 128 MB: visual effects bind it as one storage buffer there, and
  that is the range every device supports.
- **Free ranges** (`RangeAllocator`: best fit, neighbours joined) come back when a mesh is dropped (re-import, the
  modeler's live edits, [unused meshes](mesh-memory.md)), after the GPU is done with the frames that draw it. A page without meshes frees its buffers.
- **Sorting.** Opaque items sort by queue, shader, material, *page*, mesh, part. Within a material, everything of a page is
  consecutive.
- **Shadow cascades.** Batches without casters no longer cut a multi-draw in two: the culling pass counts no instances into
  them, so their records draw nothing.
- **The CPU path** draws the same ranges with one call per mesh, as before, but binds the buffers only when they change.

Skinned meshes keep a vertex buffer of their own, which the skinning pass binds as a storage buffer from offset 0. Their
indices are in the arena, and their draws read this frame's posed copy ([draw call batching](draw-call-batching.md)).

The arena is used where multi-draw exists (`Caps::indirectFirstInstance` and `multiDrawIndirect`). On WebGPU it would gain
nothing, so meshes there have their own buffers.

## For code that draws with the renderer

`GpuResources::meshBuffers()` returns shared buffers with `firstVertex` / `firstIndex` (`vertexOffset()` / `indexOffset()`
in bytes). Ask every frame: a buffer that grows is replaced, and the old one is destroyed after the frames that use it.
This changed the package ABI (20).

## Uploads do not wait

A game that builds its world while it is played (roads, towns, terrain from C#) hands over new meshes and textures in many frames. Each upload
used to be a submission of its own that the main thread waited for, and such a wait ends only when the graphics card has finished *everything*
submitted before it: with a frame or two in the queue one new mesh cost most of a frame, and ten of them were ten round trips.

Uploads (`GpuResources::upload`, `render::createTexture`, the copy when a page grows) now go through `rhi::Device::submitAsync`: the same
submission, without the wait. The order of submissions and a barrier behind the copy are what the frame that draws the mesh needs; staging
memory is freed as all other memory, when no frame can use it any more. Builds of ray tracing structures read vertices too and are part of
the barrier where the card has them. Fences nobody asks about are taken back at the start of each frame, and after 64 lists between two
frames (a loading map).

Measured on an RTX 3070 (1440p, High), driving through a game that builds its road and towns from C#, two drives each: in rain, where a mesh
changes in every third frame, a frame takes 10.4 ms instead of 11.0 on average and 13.2 instead of 14.1 at the 99th percentile. The main
thread's work at the 99th percentile fell from 14.1 to 8.1 ms there and from about 10 to 7 ms on dry roads, where the graphics card sets the
pace and the average frame stays the same.

## Approaches considered

- **One buffer per page, never copied** (a new page when the last is full). No copies, but small first pages mean many
  pages, and big first pages waste memory in every preview renderer.
- **Vertex pulling** (one storage buffer for everything, vertices read in the shader). It would also merge skinned
  meshes, but every shader graph and built-in shader would need a second vertex input path.
- **Sparse buffers** that grow without a copy. Optional in Vulkan and missing on many devices.

## Limits

- (Done) Materials of one shader share a multi-draw: [draw-call-batching.md](draw-call-batching.md).
- The Frame Debugger cannot replay a pass captured before a page grew: the buffer is gone, as after a re-import. It says
  so; capture the frame again. A merged draw is listed as "N meshes" with all its entities.
- While a page grows, the old and the new buffer exist together for a few frames.
- (Done) Local light shadow tiles are culled on the GPU too (see [gpu-driven.md](gpu-driven.md#6-shadows-of-local-lights)).

## Tests

`render_tests` checks the range allocator without a GPU. `testMeshArena` (`--gpu`, also in `--driven-only`) draws 61
different meshes in 400 objects with cascades and compares the pictures of own buffers, arena on the CPU path, arena with
GPU culling and 1 MB pages, then re-imports one mesh 40 times and checks that the buffers stop growing.

## Results

`render_bench --scene meshes`: 4000 objects, each with a mesh of its own, one material, four cascades, 1920x1080, Release.
The arena takes the forward path from 4001 camera draw calls to 1 and from 16004 shadow draw calls to 4.

On an RTX 3070 (Vulkan, Windows):

| Path | Arena | CPU per frame | GPU per frame |
|---|---|---|---|
| Forward | off (`--mesh-arena 0`) | 3.01 ms | 1.63 ms |
| Forward | 128 MB | 0.82 ms | 0.98 ms |
| Deferred | off | 3.03 ms | 1.72 ms |
| Deferred | 128 MB | 0.83 ms | 1.06 ms |

The other bench scenes show no consistent difference in time. Their pictures with and without the arena are identical or
differ in at most 0.03% of the pixels, about as much as two runs of the same build (the `vfx` scene was not compared).

On a software renderer (Mesa's lavapipe) the CPU time goes from 15.1 - 15.3 ms to 2.3 ms.

The scene `many` (few meshes, many materials) keeps its 49 camera and 98 shadow draw calls: there the materials end the
multi-draws, not the meshes.
