# Simplified copies of models (mesh LOD)

A tree of 20 000 triangles 800 m away covers a few dozen pixels, and the engine used to draw all of its triangles there, in
the picture and in every shadow map. Now a model is drawn with fewer triangles the farther away it is, without anyone
setting it up. This is the first part of large vegetation (stage 2 of [endless terrain](terrain-streaming.md)), and it works
for every model.

## Decision

- **Made at import.** Every importer that writes a `.mesh` file (model import, the modeler) adds up to six simplified copies
  with [meshoptimizer](https://github.com/zeux/meshoptimizer) (`me/assets/MeshLods.h`). Files hold the copies, so games do not
  simplify models while they load. The import settings of a model turn copies off or change them; there is nothing to do by
  default.
- **The same vertices.** A copy is a list of indices into the full mesh's vertices. Colors, texture coordinates and skin
  weights stay what they are, animated characters work like the rest, and a copy costs only its indices: all of them
  together at most about as many as the full mesh has. The exception are leaves that grow ([plants](#plants-and-other-loose-pieces)).
- **Checked with pictures.** What the simplifier calls its error is a distance between surfaces, and says nothing about a thin
  stem that is gone. So the import draws every copy next to the full mesh ([pictures](#pictures)).
- **Chosen by error, not by distance.** The simplifier and the pictures say how large a copy's error is, in meters. The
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

## Plants and other loose pieces

A leaf of two triangles is as simple as it gets, so a crown of loose leaves can only lose leaves. The simplifier did that, and
trees got thin: the copy of a 15 m cypress that was drawn from 67 m on covered 65 % of what the tree does, and the vines of an ivy
all but disappeared 22 m away (3 % left).

A part of a mesh is *loose* when at least 60 % of its area is in 16 or more pieces that touch nothing and are smaller than a
quarter of the part. For those (`thinOut` in `MeshLods.cpp`, after "Stochastic Simplification of Aggregate Detail", Cook,
Halstead, Planck and Ryu, 2007):

1. The pieces are simplified first, up to an error of 0.3 of a typical piece, and none is removed for being small.
2. If that leaves too many triangles, whole pieces go. The order runs along a curve through the plant (Morton code, bits
   reversed), so each branch loses its share, and a copy keeps only pieces the more detailed ones have.
3. The pieces that stay grow until together they have the area all of them had. Leaves grow in every direction. Slim ones
   (stems, needles, blades) only get wider: each vertex goes where the area grows the fastest, so a tube gets thicker and a
   ribbon broader, not longer.
4. Pieces hide each other differently than before, so what the copy covers is measured in the pictures and corrected.

The usual way is tried as well and wins when it is about as good, because grown pieces need vertices:
`MeshData::lodVertices`, which indices of copies reach behind the mesh's own (`.mesh` version 8). Physics, navigation and
everything else that reads `vertices` does not see them. `MeshLodSettings::extraVertices` limits them; a copy that would go over
is left out. Meshes with bones or blend shapes never have any: the skinning pass would move them every frame.

## Pictures

The copy and the full mesh are drawn on the CPU as gray surfaces in one light, from five sides, with pixels of the size at
which the copy's error is one pixel. The copy passes when

- the pixels differ by no more than those of the mesh and *itself moved by half a pixel* (root mean square): that much changes
  all the time as the camera moves. At least 3 % of white, whatever the mesh, and above 10 % only three quarters of it: a stem
  moved by half a pixel differs by more, but so does a row of dashes in its place, which is what the first version let through.
  Meshes that are mostly leaves (loose pieces that are not slim, 70 % of the area) may use all of it: no one sees which of
  many leaves are drawn, and with the stricter limit a crown of 160 000 triangles was still drawn with 40 000 at 100 m;
- it covers as much, within 6 %.

If it does not pass, the pixels get larger (the copy is drawn from farther away) until it does. A copy that still fails with
pixels of 1/12 of the mesh's size is left out, and so are the simpler ones. The result is the same with any number of threads.

Meshes made in code are simplified while the player waits for them, so they skip the pictures, and their open edges stay, so
no pieces go.

## Measured

Intel's Sponza (the photorealistic demo), 1440 lines, 60 degrees, High (1 pixel). Thousands of triangles of its 79 ivy and tree
models, each seen from the same distance:

| | 5 m | 10 m | 20 m | 40 m | 80 m |
|---|---|---|---|---|---|
| without copies (what the demo did, because the old ones got thin) | 1283 | 1283 | 1283 | 1283 | 1283 |
| old copies, thin | 1184 | 935 | 468 | 254 | 48 |
| now | 1184 | 936 | 545 | 336 | 233 |

Memory of these models: 68 MB, 14 MB more for the indices of the copies, 34 MB for grown pieces. The other 373 models of the
scene (138 MB) need 1 MB for grown pieces. They are drawn with as many triangles as before up to 10 m, and with 6 to 14 %
more from 20 m on (651 instead of 603 thousand at 20 m, 241 instead of 211 at 80 m), because copies that did not look like the
model are used later. Shading in blocks of 2 x 2 pixels wastes less too: a leaf model from 29 m shades 2.9 pixels for each one
it covers instead of 3.9. Importing takes longer: about 1 s of one
thread for a plant of 16 000 triangles (0.6 s on an idle machine).

On an RTX 3070 (the demo, 1440p, High, six places, noon and night) the copies change nothing in the time of a whole frame:
14.08 ms without, 13.92 ms with them at the first place, and 0.2 ms is what two runs differ by. Only the shadow passes gain,
0.05 to 0.14 ms. The plants stand 5 to 25 m away, and what costs is light per pixel, not triangles. No plant looked thinner,
and nothing jumped while walking towards the ivy. The card held 95 MB more with them (140 MB while shared mesh buffers still
doubled as they grew, see [mesh-arena.md](mesh-arena.md)).

Copies pay with many plants far away: `render_bench --scene plants` draws 1500 trees up to 200 m away, with leaves of 30 cm or
of 14 cm (`--small-leaves`). `--copies thin` is the way before this one: leaves only go. The same card, 1440p, GPU time of a frame:

| | 30 cm leaves | triangles | in shadows | 14 cm leaves | triangles | in shadows |
|---|---|---|---|---|---|---|
| off | 7.74 ms | 24.0 M | 96.1 M | 28.9 ms | 96.0 M | 384.1 M |
| thin | 3.38 ms | 3.9 M | 15.5 M | 5.4 ms | 5.9 M | 23.6 M |
| dense | 3.70 ms | 5.6 M | 22.4 M | 7.8 ms | 14.2 M | 56.7 M |

What the extra triangles buy shows on plants that stand free and far away. The old copy of a crown with 14 cm leaves covers
16 % of what the crown does at 80 m, the new one 101 % (counted on the CPU). In the benchmark nearer trees hide most of it:
there only the farthest trees at the horizon lost their crowns' shadows with the old copies.

Asking the simplifier for more regular triangles (`meshopt_SimplifyRegularizeLight`) changed neither that waste nor the pictures.

## What it does not do

- Close to a plant all its leaves are drawn: up to about 5 m there is nothing to leave out that would not be seen.
- Pictures do not know the materials: a leaf cut out of a texture counts as its whole card, before and after.
- Far trees could be a picture of the tree (impostors).
- A copy's error is measured in the pose the model was imported in.
- Built-in shapes have no copies.
