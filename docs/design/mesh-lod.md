# Simplified copies of models (mesh LOD)

A tree of 20 000 triangles 800 m away covers a few dozen pixels, and the engine used to draw all of its triangles there, in
the picture and in every shadow map. Now a model is drawn with fewer triangles the farther away it is, without anyone
setting it up. This is the first part of large vegetation (stage 2 of [endless terrain](terrain-streaming.md)), and it works
for every model.

## Decision

- **Made at import.** Every importer that writes a `.mesh` file (model import, the modeler) adds up to six simplified copies
  with [meshoptimizer](https://github.com/zeux/meshoptimizer) (`packages/me.rendering/editor/MeshLods.h`). Games contain no
  simplifier. The import settings of a model turn copies off or change them; there is nothing to do by default.
- **The same vertices.** A copy is a list of indices into the full mesh's vertices. Colors, texture coordinates and skin
  weights stay what they are, animated characters work like the rest, and a copy costs only its indices: all of them
  together at most about as many as the full mesh has.
- **Chosen by error, not by distance.** The simplifier says how far a copy's surface is from the real one, in meters. The
  renderer turns that into pixels (scale, distance, field of view, resolution) and draws the simplest copy whose error is
  below `QualityLevel::lodPixelError` (1 pixel on High, 2 on Low, 0: always the full model). No distances to set for each
  model, and a zoomed-in view gets the detail it needs.
- **No cross-fade.** A switch changes the picture by less than the allowed error, so there is little to hide. Fading would
  draw both copies for a while and needs another variant of every shader.

## Approaches considered

| | Why not |
|---|---|
| Models with hand-made LODs only | most models on the internet have none, and vegetation needs them |
| A distance for each LOD, set by the developer | wrong as soon as the scale, the field of view or the resolution changes |
| Clusters with a continuous LOD (Nanite, meshlets) | needs mesh shaders or a software rasterizer; far more than this needs, and no use on the Compat tier |
| Choosing the copy on the GPU | the draws are planned on the CPU, one per copy; a scene of 25 000 objects spends little time on it (below) |

## How it works

`MeshData::lods` holds the copies, each with its error, its indices and a range for every part (`SubMesh`) of the mesh. The
`.mesh` file has them after the parts (since version 4; older files load, and the editor imports their models once more).
`MeshData::indices` is still the full mesh: colliders, navigation and acoustics do not change.

Each part is simplified on its own, from the full mesh. Vertices that two parts share are locked, so the line where two
materials meet stays closed. The simplifier also weighs normals, texture coordinates and vertex colors, and removes pieces
that are too small to see (leaves, bolts).

On the GPU the copies follow the full mesh's indices in the same range of the mesh arena. `SceneRenderer::chooseLods()`
picks the copy for every item and view before sorting, `DrawItem::lod` keeps it, and `GpuResources::itemIndices()` is the
one place that turns an item into a range of indices. Items of one mesh with different copies are different draws, which the
multi-draw covers like different meshes. Motion vectors know an item by its part, not by its copy: switching is no motion.

Shadows are drawn with the camera's copy, so an object never shadows itself with another shape. A shadow map kept from an
earlier frame is drawn again when a caster in it changes its copy. Two cameras in one frame (split screen) that see an
object with different copies therefore redraw the shadow maps of lamps near it every frame.

## What it does not do

- Clouds of separate leaves cannot be simplified much without getting thin: far trees need pictures of the tree instead
  (impostors, the next part).
- A copy's error is measured in the pose the model was imported in.
- Built-in shapes and meshes made while playing have no copies.
