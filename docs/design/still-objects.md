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

`render_bench` at 1920x1080 on a Ryzen 7 5800X with an RTX 3070, the old and the new build in turns, median CPU time per frame
in ms (in brackets the lowest and highest round). A game was running on the machine at the same time, so the differences say
more than the values. GPU time did not change.

| Scene | Before | After | |
|---|---|---|---|
| road: 4500 still objects, a mirror, a driving camera | 2.68 [2.53-2.75] | 1.71 [1.60-1.79] | -36% |
| many: 6000 objects | 1.22 [1.21-1.29] | 1.06 [1.04-1.09] | -13% |
| city: 24,600 objects | 2.78 [2.63-2.81] | 2.85 [2.75-2.87] | the same |

Median per zone (`--zones`):

| Zone | road before | road after | city before | city after |
|---|---|---|---|---|
| Bounds (new) | | 0.07 | | 0.12 |
| Moving objects | 0.48 | 0.05 | 0.29 | 0.15 |
| Shadow planning | 0.31 | 0.08 | 0.33 | 0.25 |
| Culling plan | 0.29 | 0.13 | 0.28 | 0.08 |
| Shadow caster changes | 0.08 | 0.05 | 0.13 | 0.19 |
| Model detail | 0.25 | 0.22 | 0.06 | 0.05 |
| Sorting, with the compact list | 0.30 | 0.30 | 0.51 | 1.10 |

In the city, making the compact list ate what the other zones saved: items and bounds are read in drawing order, so nearly
every one is a cache miss. Since that measurement, threads share the keys and the list (`sortItems`). In a 4-core container
with a software renderer that took sorting in the city from 3.2 to 1.6 ms and the whole `Render: scene` from 8.5 to 6.7; it
has not been measured on the RTX 3070 yet.
