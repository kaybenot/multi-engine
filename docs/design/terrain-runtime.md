# Terrain made and changed while playing

Stage 3 of [endless terrain](terrain-streaming.md): a world that is generated around the players, ground that game code digs, raises and
paints, and saves that hold only what the players changed. Packages `me.terrain`, `me.terrain.graph`, `me.physics`, `me.navigation`,
`me.vegetation`. Status: **in progress 2026-12-24**: parts 1 to 4 (graphs in games, terrains around players, changing the ground, saving).

## What is missing

- The terrain graph runs only in the editor. A game ships the heights it made: 2 MB and more per terrain, so an endless world cannot ship.
- Nothing can change a terrain in a game: the data of a game process is read only, shared by everything that names the asset, and a
  client would not hear of a change.
- The navigation mesh is baked in the editor for the whole map.
- A plant has a name (`PlantKey`), but nothing can remove one.

## Decision

- **The server sends how a terrain is made, not its heights.** Generator, source, seed and place are a few bytes; every process
  generates the terrain itself, in the background, as it would load a file.
- **Changes are sparse and belong to a world, not to the asset.** They are kept as the difference to the terrain as it was loaded or
  generated, in blocks of 16 x 16 samples. A terrain nobody touched has none. In Play mode the project's
  files and the terrain in the edited scene are never written.
- **A block is an ordinary entity** (`TerrainPatch`). Replication by distance, late joiners, lost packets and saved games then need no code of
  their own, and an empty world costs nothing.
- **The server decides.** Game code changes the ground on the server. Clients get whole values, not brush strokes.

## Approaches considered

| | Why not |
|---|---|
| Send generated heights to clients | 2 MB per terrain and player; generating takes less time than the download |
| Send brush strokes and repeat them | the result depends on order and on having all of them; a late joiner repeats hours of digging |
| Copy the whole terrain on the first change | tens of MB of server memory for a hole; the save grows with the world, not with what was done |
| Voxels, for caves and overhangs | another renderer, collision and editor. Holes in the terrain with models under them cover cave mouths. It can come as its own package |

## The same ground everywhere

The server's collision and a client's prediction and picture need the same heights. The graph gives the same result for any number of
threads, but it was only compared on one kind of machine. `sin`, `pow` and `exp` differ between C libraries, and compilers may
fuse a multiplication and an addition.

1. A test compares hashes of a set of graphs between Windows, Linux, macOS (ARM) and the browser in CI.
2. Nodes that differ get functions of our own for those operations.
3. Heights are rounded to 1/65535 of a range that the graph states, as in files. That hides small differences but not all
   (a value near the middle between two steps), so it comes on top of 1 and 2, not in place of them.
4. The server sends a hash of the terrain it generated. A client that got another one says so in the log and asks for the blocks
   that differ.

Done so far: only five functions of the C library were in the way (`sin`, `cos`, `tan`, `atan`, `pow`). `me/core/PortableMath.h` has
them with exactly defined operations, and `terrain_graph_tests` compares every node and an eroded mountain with fixed hashes.
GCC and Clang, optimized for AVX2 or not at all, agree bit for bit. Windows, macOS and the browser are checked when it goes through CI.

## A generated terrain is a file that is made when it is first read

Everything that uses terrains reads files: the store, coarser copies, collision, navigation, sound. So a generated terrain gets
an id made of its recipe (generator, contents of the source, seed, place, size, resolution, material) and a folder in the
player's or the server's cache. Whoever reads one of its files first has them all made: `.terrain`, `.hcol`, `.tlod`. Then
nothing else in the engine needs to know, the second visit costs a file read, and a changed graph gives another id. The
coarser copies come from the full terrain, so they fit it exactly, also with erosion.

## Who has which terrain

`TerrainWorld` (graph, seed, size of a terrain, material, vegetation) is replicated; its terrains are not. Each side makes terrain
entities for itself: the server `ServerOnly` ones around players, a client local ones around its cameras, as far as it
draws. That way a client sees farther than the server simulates, and nothing about a terrain crosses the network until somebody
changes it.

## Changed ground

- `TerrainPatch`: 16-bit height steps from the original ground (4 mm, doubled where it is dug deeper than they reach, so there is no
  limit), 2 bits for holes, a layer with its strength. Fields of 4 x 4 samples, so a small hole sends 32 bytes, not the patch.
  A sample on the edge of two terrains belongs to one patch that lies over both, so edges cannot open.
- `LiveTerrains`: a terrain under a patch gets an in-memory copy with an id of its own, and the world's `Terrain` component names it.
  The renderer, collision, plants and queries need not know about patches, and the server and client of one process do not see each
  other's. `originalAsset()` says what such an id stands for: replication and saved games write that one.
- Every sample is worked out as original + steps whenever a patch changes, never added up: the server and the clients get the
  same float whatever came in which order.
- The renderer goes on with the images of the original and copies only the changed rectangle; coarser copies are kept in step.
- Collision: `LiveHeightFields` in the core tells physics the changed rectangle. It changes a clone of the Jolt height field (0.2 ms for 1025 x
  1025 samples), as queries may be reading the old one. For that, height fields have 8 bits per sample also on flat ground
  and 64 m of room above and below; digging deeper makes the shape anew once. Jolt keeps a height in 1/255 of the range of its 4 x 4 block: on a
  cliff of 300 m between two samples collision is off by up to half a meter.
- Terrains a `TerrainWorld` made are marked (`GeneratedTerrainTile`) and left out of saved games.

Not done: an event when the ground changes, removing single plants.

## Navigation

`LiveNavMesh` (`packages/me.navigation/src/NavLive.h`), one per map instance, made when the world has a `TerrainWorld` or its baked ground changes.

- The instance gets meshes of its own: copies of the baked ones with the same references, so agents keep their paths, and room for more tiles.
  Everything else (searches, areas switched off, carving obstacles) works on them as on baked ones.
- Which tiles: on generated terrain those within 100 m of players and anchors (a setting), nearest first. On changed ground those that touch a patch.
  A tile remembers which terrains it was made from; a neighbor that appears later has it made again.
- A tile needs the heights around it, the `Static` colliders there, trunks of a forest, volumes, links and water. The colliders and the like are gathered on the
  instance's thread for up to four neighboring tiles at once, changed heights are copied when the job starts. The physics package
  and this one read changed ground through the same interface (`LiveHeightFields`).
- A tile that comes out as it was is not put in: nobody plans again because of it.
- An agent whose way ends where tiles are still missing goes as far as it can and looks again.
- Measured on 4 cores (`live_ground_tests`, -O1): 10 ms per tile and agent type in the background, 0.1 to 0.6 ms of the tick that gathers or puts tiles
  in; 43 tiles for one player.

Approaches not taken: the tile cache's layers alone cannot be used, because they are made from the same heights that changed. One mesh shared by the instances of a map
does not work, because each has its own changes.

Not done: noticing by itself that a `Static` entity was spawned (`Navigation.Rebuild` says so), a mesh of generated ground on clients, long ways
beyond the tiles around players.

## Parts, each its own pull request

1. **Graphs in games.** The evaluation moves out of the editor library into one for games. A Terrain component with a
   generator and no `.terrain` file is generated where it is needed and kept in a cache that may be deleted.
2. **Terrains around the players.** `TerrainWorld` component: one graph, one material, one vegetation, terrains of a given size made and
   removed around players and cameras.
3. **Changing the ground.** C# on the server: `Terrain.Raise`, `Lower`, `Flatten`, `Smooth`, `Paint`, `SetHole`, `Restore`.
4. **Saving.** Comes with the entities.
5. **Navigation.** Tiles of the navigation mesh made in the background around players and where the ground changed. Done.

## Open

- How long the first view of a new place takes: terrains to the horizon are all made at full resolution. Measured on 4 cores (`terrain_world_tests
  --measure`, build with -O1): 1025 x 1025 samples of the default graph 0.1 s, of the sample graph with 1.5 drops of hydraulic erosion per
  sample 4.6 s. That took more than 110 s before (stopped there): erosion was computed in blocks of 64 samples that overlapped by half, each with the length of
  a drop's path around it, 21 times the area that came out. Blocks are now 128 samples that overlap by 32, and drops that cannot reach their
  block any more end early. Graphs with erosion give slightly other heights than before (existing terrains only when they are generated again).
- Rivers and roads across terrains made while playing.
