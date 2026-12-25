# Memory of meshes and collision shapes

A game that streams its own ground (a new model ahead, an old one removed behind) used more memory the longer it ran. Three
places keep what is made from a model:

| What | Kept by | Before | Now |
|---|---|---|---|
| Mesh data read from `.mesh` files | `AssetManager` (`MeshData`) | budget of 32 MB (simplified copies were not counted) | the same, with them |
| Meshes on the GPU | each renderer (`GpuResources`) | until the mesh was imported again | *Mesh memory*, 512 MB |
| Collision shapes from `.col` files | `AssetManager` (`MeshShapeAsset`, `HullShapeAsset`) | for ever | *Collision shape memory*, 256 MB |

Both limits are project settings (`RenderingSettings::meshMemoryMB`, `PhysicsSettings::shapeMemory`); 0 means no limit, as
before. What is in use is never dropped, so they do not limit what a game can show or collide with ([limits](limits.md)).

## Collision shapes

`AssetManager` already drops assets beyond a budget when nobody holds them. Bodies, however, keep Jolt's shape, not the asset
it came in. To the `AssetManager` every shape therefore looked unused: a budget alone would have dropped shapes that bodies
still use, which frees nothing, and made them a second time for the next body.

A loader can now say that something uses what is *in* an asset (`registerLoader(..., held)`); for shapes that is Jolt's own
reference count. Budgets and `trim()` (a map change) ask it. Scaled shapes and compounds hold the shape inside them, so they
count as well.

The limit is of the process, like the shapes: the server and the client of one process, and all map instances, share them.

## Meshes on the GPU

- **Used** is a mesh that `meshFor()` was asked for or that an item was drawn with. World code asks for every model in the
  world every frame, also behind the camera, so turning around loads nothing.
- Beyond the limit, meshes not used for 5 seconds of drawing go, least recently used first. The wait keeps something that
  blinks, or a camera that cuts back and forth, from loading a model again and again. Time in which nothing was drawn (a
  minimized window) does not count: nothing could be used in it.
- **Handles are used again**, or the renderer's table would still grow by an entry per mesh. A dropped mesh's handle waits a few
  frames before another mesh gets it. What is kept of a mesh for longer (the state of shadow casters, pictures of
  far plants) goes by `meshSerial()`, a number no two uploads share.
- A mesh that comes back is loaded like the first time: in the background where the renderer loads that way.
- Meshes of `addMesh()` (previews) belong to whoever added them and stay.

With the [mesh arena](mesh-arena.md) the room of a dropped mesh goes to the next ones, so the shared buffers stop growing
instead of getting smaller; a page without meshes frees its buffers.

**For code that draws with the renderer:** ask `meshFor()` every frame. A handle kept from earlier frames and neither asked for
nor drawn may be gone.

## Approaches considered

- **Counting references to meshes** from entities. Exact, but models are named in many places besides `Model` (plants, splines,
  effects, previews), each would have to let go at the right moment, and one that forgets leaks as before.
- **Dropping as soon as nothing uses a mesh.** The least memory, but a model that leaves and returns (projectiles, enemies
  that respawn) would be read from disk each time. With a limit this only starts when memory is actually taken.
- **Bodies holding the asset** instead of `held`. Every holder of a Jolt shape (compounds, scaled shapes, bodies, characters)
  would need the asset next to it.

## Measurements

**A loop of ground** (container, software Vulkan, a Debug build): a server and a client physics world and a renderer, one new
piece of 2401 vertices ahead and one old piece removed behind about every third frame, 48 s, about 1000 pieces.

| | Resident memory at the start | after 48 s | Asset cache | Meshes on the GPU |
|---|---|---|---|---|
| no limits | 233 MB | 499 MB, still rising | 97 MB | 1017, 137 MB |
| both limits 8 MB | 230 MB | 303 MB, unchanged since 14 s | 40 MB | 64, 8.4 MB |

(Software Vulkan keeps GPU memory in the process, so resident memory includes it. The asset cache includes the 32 MB of mesh
data.)

**A real game** (engine 0.7.0, private bytes):

| Run | Growth |
|---|---|
| driving, 120 s | 211 MB (1.75 MB/s) |
| driving, the client loads no new meshes, 97 s | 119 MB (1.2 MB/s) |
| car parked, 97 s | 108 MB (1.1 MB/s) |

The model files written in 150 s of driving, at the start included, were 65.7 MB of `.mesh` and 21.5 MB of `.col`, so meshes and
shapes explain at most 87 MB of the 211 MB. More than half of the growth is there with the car parked and has another cause, not
found yet. The loop above does not show it, nor does a small game with C#, a local server and an almost empty map on this engine
(4.5 MB in 54 s at 68 frames a second, while .NET still compiles). The game has not been measured with this change.

## Tests

`engine_tests` (an asset used through its contents), `physics_tests --only memory` (a drive over 60 pieces of ground, with and
without a limit), `render_tests --gpu out --driven-only` (`testMeshMemory`: a way past 80 meshes, kept handles, a pause).
