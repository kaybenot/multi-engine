# Plants without the engine's terrain

[Vegetation](vegetation.md) draws forests and grass without entities, but it works them out from a terrain of the engine. A
game that makes its ground in code (meshes from C#, tiles, floating islands) had only entities or the old `Foliage` file.
This is the same vegetation for such worlds. It came out of a study of one such game: every tree near the player was an
entity with a model, and trees took 0.7 ms of GPU and 0.3 ms of CPU time a frame on an RTX 3070.

## Decision

- **The game says where, the engine does the rest.** `Plants.Place` takes a list (position, turn, scale, tint) for one kind of
  plant and one piece of the world. The game knows its rivers and houses; no rule file could.
- **Grass is spread by the engine.** `Plants.PlaceGrass` takes the ground's heights over a rectangle, and optionally how much
  grows where. A list would be hundreds of thousands of tufts per piece, made in C# and mostly never seen.
- **Plants belong to an entity.** Positions count from it, plants follow when it moves (a world shifted back to the origin
  costs nothing), and they go when it is destroyed. There is nothing to clean up when a piece is unloaded.
- **One way of drawing.** Both sources give square cells of plants (`PlantGrid`). Levels of detail, flat pictures, thinning
  out, shadows, wind, collision, `Vegetation.Near` and the pointer of in-game screens do not know where a cell came from.

## Approaches considered

| | Why not |
|---|---|
| A C# callback that answers "how high is the ground here" while scattering | scattering runs in background jobs in C++; a call per tuft across the border is slow, and the game's data would have to be safe to read from any thread |
| Rules (.vegetation) on the game's heights | the rules read layers, curvature and painted maps that such ground does not have. A list says the same with less |
| A hidden terrain made from the heights | heights would be rounded to 16 bits, the terrain would have to be square, and it would appear in physics, navigation and the editor |
| A component with the list | components have a fixed size and are copied and compared by replication |

## How it works

`PlacedPlants` keeps the patches of every world by entity. A patch does not change once it is made, so the renderer, physics
and jobs share it. A list is sorted into cells when it is placed; 24 average spacings a side, but never many
more cells than plants, for a few plants far apart. The `order` that thins plants out comes from the place, so a piece that is
unloaded and comes back shows the same ones.

Grass is made per cell, in the background, when a camera comes near, and dropped 5 seconds after the last one looked. It uses the
random numbers and squares of terrain vegetation, counted from the world's origin at the moment it is placed: pieces side by
side continue each other without a seam or a double tuft. A test spreads the same grass by rules on a terrain and from its
heights, and gets the same tufts.

Physics asks for capsules through `StaticColliders.h` as it does for terrains: bodies exist only around what moves, and when a piece
comes or goes only the squares it touches are made again.

Nothing is sent over the network. Server and client make the same pieces anyway in such games; the server places the plants
that can be bumped into, the client all of them.

## Meshes made in code

Models get simplified copies at import ([mesh LOD](mesh-lod.md)). A tree or a piece of ground made in code had none. The
simplifier is now part of `me.rendering` itself instead of the editor (`me/assets/MeshLods.h`), and `MeshData.Simplify` in C# (on
by default) asks for the copies of a mesh made with `RuntimeMeshes.Set` ([meshes from game code](runtime-meshes.md)).

- **Who draws the mesh makes the copies**, on the background job that loads it. `Set` stays as cheap as it was, the server
  never pays, and the mesh is uploaded once. The price: a new mesh shows a little later, 61 ms for 20,000 triangles on the
  build machine. A mesh that is replaced keeps its old look until then. Turn `Simplify` off for one that changes all the time.
- **Open edges stay** (`MeshLodSettings::keepEdges`). Ground is made in pieces, each its own mesh, and two neighbors may be
  drawn with different copies: an edge that moved in one of them would open a gap. A piece therefore keeps the triangles
  along its edges; 2048 triangles of rolling ground go down to 138, not further.

## What it does not do

- Change one plant of a patch: remove the patch and place the rest again.
- Turn or scale plants with their entity: they stand on the ground.
- Grass on ceilings and overhangs: the ground is one height per place.
