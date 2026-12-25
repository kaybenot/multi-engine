# Adaptive light probes

Part 10 of the lighting plan. Builds on [light probes](light-probes.md): the same grid, the same functions in the shaders.

Status: done (package ABI 81). Not measured on a real graphics card.

## 1. Decision

Three things the grid of part 7 could not do, and what does them now:

- **One volume for a whole map.** Probes stand close at walls and objects and far apart in open places. The bake chooses, nobody places them.
- **Maps larger than memory.** The grid is a directory of tiles. Only those around the camera are read, uploaded and shown.
- **Day and night.** The bake keeps what every probe gets of the sky and of the sun, and the light is worked out anew as those change.

| Considered | Why not |
|---|---|
| Tetrahedra between freely placed probes | No answer to walls, and finding the tetrahedron of a pixel is slow (see light probes, section 2) |
| Closer probes by distance to geometry alone | A flat meadow would be as dense as a room, and light that changes in the air would be missed |
| Several volumes of different spacing placed by hand | Works still, and is work for the person |
| Relighting on the GPU | The responses would have to be there: several times the memory of the light itself. The CPU does a tile when the light has changed visibly, on the job system |
| Tracing the sky's light anew while the game runs | That is live light (part 12). This has to run on every machine, browsers included |

## 2. Tiles

`ProbeGrid` holds pointers to `ProbeTile`s of 8 x 8 x 8 of the smallest bricks (`tileBricks`). A tile is never changed. To replace one, copy the grid (it holds pointers), change that entry and show the copy: only the new tile is uploaded.

- **On the GPU** a volume's record leads to its directory, an entry of that to the tile's index, an entry of that to the brick. Everything is in the one table texture. A tile takes slots for its bricks and maps, and gives them back 600 frames after it was last needed.
- **Loading.** A `ProbeTileSource` gives tiles when they are asked for, nearest first. The one for `.lightprobes` files reads them in the background. Files up to 8 MB are read whole.
- **Fading.** A tile that comes late shows over 24 frames. Its entry holds for each of its 8 corners how far the light of all tiles around that corner has come, so there is no line between tiles. At the range's end the light goes over into the next volume or the sky, per pixel.
- Light for generated worlds and live light use the same interface: a source, or grids that are copied and changed.

## 3. Where probes stand closer

The bake starts with the largest bricks (*Widest Spacing*) and goes round: distances, light, choice. A brick is divided into eight when

1. what its probes see within 1.2 of their steps is more than one flat surface (corners, posts, furniture). One flat surface is no reason: the maps of nearness hold it exactly, so a meadow stays coarse;
2. two neighbours in the air do not see each other, or one inside a wall has others on both sides of it: thin walls;
3. reading between probes would be off by more than *Tolerance*: an eighth of how much the light bends from one probe to the next, against the light there, and above the noise of the bake.

Then neighbours are divided until they differ by one level at most. Probes that a larger brick had in the same place keep their light, if they were not moved off a surface.

**Seams.** Where bricks of two sizes meet, the closer probes on the shared side take what is read between the wide ones, from the coarsest level down. Light, lamps and responses alike. Cells that are guarded on the coarse side are left alone.

## 4. The day

With `followDay` each probe stores, besides the light of the lamps, its share of 3 + N sources: the sky's up, horizon and down colors (the engine's sky as light has these three), and what surfaces reflect of a sun in N directions (16, spread evenly over the sky). The sun's direct light stays live, with its shadows.

- A share takes 6 bytes: L0 in color as square roots of a share of the brick's largest, and the luminance of L1 along the three axes.
- The sun of now is a weighted sum of the baked ones, `e^(k cos)` with k from how far they are apart, and goes out in the 6 degrees below the horizon.
- The renderer reads the sky's light back from the GPU without waiting, a few frames late. A tile is lit again when a color changed by 1 % of the brightest or the sun by half a degree, four tiles at a time.
- `relight()` also takes a function of the place, for houses of a generated world that stand in a cave.

## 5. Measured

`lightprobes_tests`, on a software driver. The house of part 7 in a box of 48 x 24 x 48 m, probes every 1 m, average error on surfaces:

| | Probes every 1 m | up to 8 m apart |
|---|---|---|
| probes | 60025 | 7037 |
| size | 3342 KB | 516 KB |
| bake | 4.6 s | 1.1 s |
| rooms (4) | 0.120, 0.000, 0.070, 0.000 | the same |
| the meadow, light 3.6 | 0.332 | 0.350 |
| the air, light 1.4 | 0.236 | 0.236 |

- The largest step on 5 mm outside the house is 0.2 % of the light: no line where sizes meet.
- Other hours worked out from one bake are off by 6 % on average against a bake at that hour, with the sun between two baked places, and by 0.2 % at night.
- A picture drawn with tiles from a file matches the lookup on the CPU as closely as one from memory (0.005).
- A scene without probes, 640 x 360, `render_bench --scene simple` through Dawn: 0.89 s a frame on SwiftShader against 0.67 s before
  light probes, the shader's part for probes alone 0.13 s of it. A processor drawing the picture runs both sides of a branch, so it pays for
  the probes' code in every lit pixel. A graphics card should skip the branch, which depends on the frame only: not measured.
- Not measured: time per frame, time of relighting and of uploads on a real graphics card.

## 6. The file

`.lightprobes` version 2: a head with the volume's settings, the suns and a directory (index, size, place of each tile), then the tiles, each of which can be read alone. A stamp in the head and in every tile tells when a file was replaced while the game had it open. Content packages store it uncompressed, because it is read in parts. Files of version 1 were never in a release and are refused with the advice to bake again.

## 7. Not covered

- The bake keeps all probes of a volume in memory until it is saved.
- A sun beam through a narrow window is softened between two baked places of the sun. More *Sun Directions* help.
- Clouds change the light as far as they change the sky's three colors.
