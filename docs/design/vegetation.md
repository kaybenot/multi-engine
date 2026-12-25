# Vegetation

Forests on terrains of any size (stage 2 of [endless terrain](terrain-streaming.md)), in the package `me.vegetation`. Before
it, plants were either entities (a forest of 100 000 trees is 100 000 of everything) or the `Foliage` component: a list of
instances in a file, all of them looked at every frame, without collision.

## Decision

- **Rules, not lists.** A `.vegetation` file says what grows where. Where every single plant stands is a function of the
  file, the terrain and the painted map, so nothing is stored or sent, and the server and every client agree.
- **Worked out in cells, near whoever asks.** The renderer asks around its cameras, physics around what moves. Cells are
  made by background jobs, shared by everything in the process and dropped when they are not needed.
- **Painting changes the rules' result, not a list of plants.** A `.vegmap` file has a byte per texel for every painted plant:
  less than 128 removes some, more adds some.
- **Near plants are objects of the scene.** They go through the same path as entities with a `Model`, and get its levels of
  detail ([mesh LOD](mesh-lod.md)), culling on the GPU, batching and shadows.
- **Physics does not know plants.** It asks "what stands in this square" through an interface of the core and makes a static
  body of it.

## Approaches considered

| | Why not |
|---|---|
| Scatter once in the editor, save the instances | 20 bytes per plant: a 16 x 16 km forest with undergrowth is gigabytes, in every build and every download; changing a rule means scattering everything again |
| An entity per plant | components, replication, the hierarchy and the scene file all pay for things that never change |
| Scatter on the GPU every frame | the server has none, and collision has to stand where the picture is |
| Poisson disk sampling | the result depends on the order of the points: neighbors cannot be made independently. A jittered grid can |

## Scattering

The ground is a grid of squares of `spacing`, counted from the world's origin. Every square is one place. Everything about it
comes from random numbers made of the plant's id, the square and the seed: where in the square, a number that is compared
with the density there, scale, turn, tint, and an `order` for thinning out. The density is the product of the rules (terrain
layers, height, slope, patches of noise) and the painted map. So any part of the world can be made alone, in any order and on
any thread, and neighboring terrains continue each other. A plant has a name (`PlantKey`: kind and square) without being
stored: what "this tree was felled" will refer to in stage 3.

A plant with `radius` keeps the kinds below it in the list away. A place asks the squares around it whether one of the kinds
above stands there; this only goes up the list, so it ends.

Far from the camera the terrain is in memory only as a coarser copy. Plants there stand on that copy, and their cell is made
again when the full data arrives. Which places are taken hardly changes.

## Drawing

`ExtensionType::items` is a new hook of renderer extensions: once a frame, a package adds objects that are no entities, for
all cameras of the frame together. The vegetation walks the cells within reach and appends their plants. Over the last third
of its draw distance a kind gets sparser: a plant is drawn while its `order` is below the share for its distance, so plants go
one by one. Cells are sorted by `order`, and a far cell is left after its first few plants.

## Grass

A place of a grass kind is a tuft: position, turn, scale and tint, 28 bytes on the GPU. Whole cells are uploaded once and
drawn instanced; the vertex shader makes the blades (`grass.slang`), so a blade costs no memory. With distance there are
fewer of them, wider, with fewer joints. Blades keep the terrain's order of thinning, so moving forward adds some and swaps
none.

## Wind

`me_wind.slang` is one function of the place and the time, from the volume effect *Wind*. Grass, models of plants
(`SceneInstance::wind`) and flat pictures use the same one, so a tree does not jump when its picture takes over.

## Flat pictures (impostors)

Beyond the distance where a model is as big on the screen as in its picture (128 pixels), a plant is one square. Its pictures
are taken from 8 x 8 directions of the upper half (a hemi-octahedral grid) in one G-buffer pass with the model's own
materials (`SceneRenderer::recordSurfaces`), so any shader graph works, and nothing is baked in the editor or stored in a
build. The square faces the camera, and the shader mixes the three nearest pictures.

- **The surface, not the light**: far plants are lit, shadowed and fogged like the models.
- **Normals as seen by the picture's camera.** An octahedral normal jumps where its lower half folds, and mixing two pixels
  across that line gave bright and dark lines on far trees. Seen from its camera every visible normal faces it, so two numbers
  without a jump are enough.
- **Whole cells are one draw.** Only cells that have near plants too are sorted out plant by plant.
- Few triangles (200 and less) stay a model: a picture would save nothing.

In the render test (6 300 trees) the frame takes 0.55 million triangles instead of 15 million, and its
colors differ by 0.8 of 255 on average.

## Collision

`me/physics/StaticColliders.h` in the core: a source gives a *field* (what is in a world now, unchangeable and usable from any
thread), and the field gives the capsules of a rectangle. `me.physics` keeps a static compound body per 32 m square and entity
(`PlacedBodies`), made in the same places where it already asks for terrains: before a step around moving bodies, around
characters, and for queries. A ray first looks at the ground, then makes the squares on its way up to what it hit, a few at a
time. Squares that nothing needed for 10 s go. Queries of several threads see a consistent world: they share a lock, and a
query that adds a body takes it alone.

Navigation meshes take the same capsules when they are baked, so agents walk around trunks.

## Without a terrain

Games whose ground is not a terrain place plants themselves: [plants without the engine's terrain](vegetation-without-terrain.md).

## What it does not do yet

- Pictures of far plants hold color, normal, smoothness and occlusion, but no metalness, glow or depth: far crowns that touch
  cut each other along a plane.
- Felling a tree: a plant has a name, but nothing removes one while playing (stage 3).
