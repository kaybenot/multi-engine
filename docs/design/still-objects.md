# Objects that stand still

Most objects of a game do not move, yet the renderer worked everything out about them again in every frame and for every
camera: their bounds, the order of the draws, which of them moved, which shadow maps they are in. In a game with about 4500
objects and a mirror that took 0.43 ms of CPU time per frame (culling plan 0.19, sorting 0.13, shadow planning 0.11), about a
third of the frame on a fast desktop processor.

## Decision

A view keeps what it worked out in its last frame, **next to what it was worked out from**, and compares. Nobody has to tell the
renderer that something changed, so nothing can be forgotten: an object that moves, a mesh that is imported again, a shader
graph that turns transparent and a mesh handle that is used again all simply differ from what is kept.

What is kept (`VisibilitySystem::ItemCache`, one per render target) goes by the place in the list handed to `render()`. That
list hardly changes from frame to frame, whatever order the items are drawn in.

- **Bounds** (`updateBounds`). Sphere, half extents and the hash of the instance, with the instance and mesh bounds they
  are from. They used to be worked out three times per item and view (level of detail, shadow casters, culling), each time
  with six sines and cosines.
- **Drawing order** (`sortItems`). The sort key of every item. Items whose key is the last frame's are still in order among
  themselves, so only the others are sorted, and merged in. Before, one tree that changed its level of detail meant sorting
  everything again. Two cameras also shared one order, and each found the other's. What a lighting path draws first is part
  of the key now, not a partition afterwards.
- **Last transforms** (`findMovingItems`, for motion vectors). Kept in the list's order instead of the drawing order, which
  changes with every level of detail, and only written for items that moved. From the first item that is not where it
  was, the rest is looked up by key, as before.

Sorting also writes a **compact list** in drawing order (`VisibilitySystem::DrawnItem`: bounds, flags, hash). The culling
plan, the batches and the shadow casters read that instead of each going through the draw items, which are over three
times as big.

Animated and deformed objects are not kept: their bounds change every frame (`finishDrawnItems`).

## Approaches considered

- **A "static" flag on objects**, set by the game or the editor. Cheaper still, as nothing would be compared. But it is one
  more thing to know and to get wrong, and a flagged object that moves anyway would leave its shadow and culling behind.
- **Change notifications** from the world and the asset caches. The same risk: every place that changes a mesh, a material or
  a shader would have to remember to say so.
- **Keeping the culling's input on the GPU** and uploading only changes. The upload is not what costs, and the input is in
  drawing order, which changes whenever a level of detail does.
- **Keeping the sorted items themselves.** They have to be compared to be kept, which reads as much memory as copying them.

## Tests

`render_tests --gpu <prefix> --still-only` (`tests/still_test.inl`): a renderer with two views draws a scene in which one
thing after another changes (objects come, go, swap places, move, get another mesh, material, color or shadow, or vertices of
their own; 30 at once leave and 30 others come). After each change every view is compared with a renderer that has never
drawn it: the same drawing order and 0 different pixels, forward and deferred, culled on the CPU and on the GPU. With temporal
anti-aliasing the objects given motion vectors are exactly those that moved.

## Results

`render_bench --scene road --zones`: a road with 4500 objects that stand still, a mirror and a camera that drives. Software
renderer in a 4-core container, 320x180, 10th percentile of CPU time per frame in ms. The machine is slow and noisy, so only
the ratios mean something:

| Zone | Before | After |
|---|---|---|
| Bounds (new) | | 0.10 |
| Model detail | 0.29 | 0.10 |
| Sorting | 0.32 | 0.32 |
| Moving objects | 0.12 | 0.07 |
| Culling plan | 0.49 | 0.17 |
| Draw batches | 0.10 | 0.13 |
| Shadow planning | 0.54 | 0.10 |
| Shadow caster changes | 0.18 | 0.04 |
| The whole `Render: scene` | 3.92 | 2.45 |

Sorting takes as long as before because it now also writes the compact list.
