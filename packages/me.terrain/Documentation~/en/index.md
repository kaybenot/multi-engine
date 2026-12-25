# Terrain

Large heightmap terrains: level of detail without seams or popping, a layered material with procedural rules under hand painting, sculpting brushes with erosion, non-destructive **Terrain Volumes** (plateaus, ramps, roads, rivers, mountains...) and Jolt collision on the server and the clients. [Terrain](api:Terrain) is a component like any other: the Universal Render Pipeline draws it, physics makes a height field of it, and `Terrain.Sample` in C# answers the same on the server and on clients.

Entity → Terrain → Terrain (1 km, 1 m detail) creates a terrain with its files in `Assets/Terrains/`:

| File | What it holds |
|---|---|
| `.terrain` | heights (generated, sculpted and final, volumes included), painted layers, holes |
| `.terrainmasks` | the masks of a generator (editor only: never in a game build) |
| `.terrainmat` | the layers (textures, tint, tiling) and their rules; several terrains may share it |

The terrain's corner (not its center) is at the Transform's position; rotation and scale are ignored, so terrains tile side by side (Settings → Neighbors makes a neighbor with a matching edge and the same material). Saving the scene saves the terrains too.

## From a graph to the final terrain

The heights are built in layers, each one on top of the previous, and changing one never loses the others:

| Layer | Where it comes from | Kept when the layer below changes |
|---|---|---|
| **generated** | a generator (a terrain graph, package Terrain Graph) or an imported heightmap | - |
| **sculpting** | the Sculpt brushes (erosion, smoothing and flattening included): the difference they made | yes |
| **volumes** | Terrain Volumes over the terrain | yes |
| **material** | layer rules, hand painting, masks of the generator | yes |

So the usual workflow: *graph → generated → brushes → volumes → material*. Generate again with another seed or an edited graph and every stroke, volume and painted layer stays where it was. Settings → Sculpting shows how much was sculpted, **Bake Into Generated** makes the sculpting part of the generated layer and **Clear Sculpting** removes it (each one undo step).

Settings → **Generator** picks what makes the generated layer: the generator (packages register theirs, e.g. Terrain Graph), its source file and seed, **Regenerate On Save** (generated again whenever the source is saved) and **Generate** (one undo step). Generators work in world space: terrains side by side with the same source and seed meet without seams. Without the generator's package the terrain keeps the heights and masks it was last generated with; the inspector says the package is not enabled.

### Heightmaps

Settings → **Heightmap** imports a 16-bit RAW / R16 (World Machine, Gaea, ...) or a PNG (16-bit grayscale; 8-bit and color files are read by brightness) into the generated layer, resampled to the terrain's resolution; the sculpting stays on top. **Height Range** is what value 0 and 65535 mean in meters, **Flip** mirrors files made the other way around (rows run along z: the first row is z = 0). Export writes the generated layer or the final heights (sculpting and volumes included), as RAW or 16-bit PNG by the file's extension, with the range of the heights or the one given. Relative paths are relative to the project.

## Level of detail

CDLOD: a min / max height quadtree picks 32 × 32 grid patches for every view; farther away, bigger patches with the same number of triangles. Vertices morph smoothly into the next level's grid before it begins, so levels meet without cracks and nothing pops. Level ranges adapt to the view's resolution and field of view (always the same detail on screen); `Detail` > 1 keeps full detail farther. Normals, curvature and holes come from a full-resolution map, so lighting stays detailed even on distant, coarser geometry. The sun's shadow cascades draw the same patches.

Gizmos → Terrain View shows: slope (green walkable < 35°, orange < 50°, red too steep for characters), levels of detail, layers and the wireframe.

## Large worlds

A world is as many terrains side by side as you like: there is no limit to their number or to the size of the world they make. Memory and time follow what is near the camera, not how large the world is.

- **Far terrains are drawn from coarser copies** of their data, with half the samples a side per step. The copies are files the editor writes when a terrain is saved (`Library/Imported`, also in game builds) and they have the same heights where they have samples, so terrains meet whatever copy each one uses. Within *Full detail distance* (1000 m) a terrain is drawn from all of its data, twice as far from the next copy, and so on.
- **They load in the background** as the camera moves and go to the graphics card in slices, a few megabytes per frame. Until the right copy is there the nearest one is drawn: there are no holes.
- **Collision is there where it is needed.** When the collision of all terrains of a map takes more than *Terrain collision memory* (Project Settings → Physics, 256 MB), physics keeps only the terrains around characters and moving bodies, and those that rays and overlaps reach. Game code does not have to know: every query answers as if everything were loaded.
- `Terrain.Sample` and `Terrain.SampleHeight` find the terrain under a point just as fast in a world of thousands, and load it when it is not in memory. The next terrain is read ahead near an edge.
- The first question about a terrain far from everything waits until its file is read (some 15 ms for a terrain of 1025 samples a side). Before code asks about a whole area at once (filling it with objects, a teleport), call `Terrain.Load(position, reach)` every tick until it returns true: the terrains are read in the background.

Project Settings → **Terrain** has the full detail distance, how much unused terrain data stays in memory, how much disk space generated terrains take and how much goes to the graphics card per frame. The camera's **Far Clip** (2000 m by default) decides how far the ground is seen at all.

In the editor only the terrains around the camera and those you edit are in memory. A project fresh from version control has no copies and collision files yet: they are made in the background when a scene is opened.

## Endless terrain

Entity → Terrain → **Endless Terrain** makes ground that is generated while the game runs, around the players, without an end. The entity has two components: a **Terrain** without data whose generator (a [terrain graph](package:me.terrain.graph)), source and seed say what the ground is like, and a **Terrain World** that says how it is cut up:

| Field | What it is |
|---|---|
| Terrain Size, Resolution | one terrain: 1024 m with 1025 samples a side by default. The world is as many of them as somebody needs |
| Min Height, Max Height | the range heights are kept in (65536 steps, so 2000 m are steps of 3 cm); what the graph makes beyond it is cut off |
| Server Distance | how far around players the server has ground (collision, `Terrain.Sample`, plants) |
| Client Distance | how far around cameras clients have it to draw |
| Extent | how far the world reaches from the entity to each side; 0: no end |

- **Every computer makes the same ground.** The server and all clients compute it from the graph and the seed, bit for bit the same on Windows, Linux, macOS and in browsers, so nothing of it is sent. Another seed (`Terrain.GeneratorSeed`, also changed by game code) is another world.
- **Terrains are made in the background**, the nearest first, and appear when they are ready. Only the ground right under a player is waited for, so nobody falls through a place that is not there yet: the first moment at a new place takes as long as one terrain does, which depends on the graph (erosion is by far the slowest node).
- **Once made, a terrain is a file** in the player's cache folder, and coming back reads it. Project Settings → Terrain has the disk space for them (4 GB). The files can be deleted at any time.
- Each terrain is an entity of its own that looks and collides like the Terrain component of the world's entity and gets a copy of its **Vegetation**, so forests and grass cover the endless ground too. On the server these entities are server-only.
- `Terrain.Sample` finds nothing where nobody is. A **Terrain Anchor** component keeps the ground around an entity on the server without a player: a caravan, a base that is attacked while nobody is there.

The edit scene shows nothing of it: look at the shape in the graph's preview, and at the world in play mode. Terrain files placed by hand and an endless terrain can be in one scene, but nothing joins their edges. Positions are exact at any distance, but replicated within *Network → World size* (16 km from the origin by default): a game that lets players go farther raises that setting.

## Material

Up to 16 layers in a stack. Each has textures (albedo, normal map, mask map: R metallic, G occlusion, B height, A smoothness; normal maps have green pointing up, the OpenGL kind, as everywhere in the engine), a tint, tiling in meters and a **rule**: the product of masks on height (with a jittered border - a natural snow line), slope, curvature (ridges vs gullies) and noise. The top layer takes what its rule wants, the next one what is left, and layer 0 (the ground) the rest. Painting overrides the rules where painted; the Restore Rules brush brings them back.

A rule can also read a **mask** of the terrain (Rule → Mask: its name, the range of values where the layer grows, blend and strength): generators make masks along with the heights - where water flowed, where sediment lies, where it is steep. Masks are edit-time data, so layers that use one are baked into the final paint whenever the terrain is composed (the whole layer stack where such a layer shows); the renderer, the server and `Terrain.Sample` see painted weights. A mask the terrain does not have is ignored (the rule works without it). Changing such a rule recomposes the terrains that use the material.

The default material (grass, dirt on slopes and in patches, rock on cliffs, snow above 140 m) looks right without any texture. When drawn, the four strongest layers blend by the heights of their textures (stones poke through sand), layers marked *Triplanar* project from the sides on cliffs (no stretching), a 4× larger copy of the textures is mixed in far away (no visible repetition), and large patches of brighter, darker, warmer ground break the monotony.

## Sculpting and painting

The **Terrain** group of the Scene view's tool palette (the strip on the left of the view): **Sculpt** (Raise, Lower, Smooth, Flatten, Set Height, Noise, Terrace, Erosion - hydraulic, Thermal - scree, Ramp - drag from the bottom to the top, Stamp - a shape in one click), **Paint** (a layer, target weight, slope and height filters), **Holes** (cave entrances: no ground, no collision). They can be picked whenever the scene has a terrain and work on every terrain under the brush; their options (the brush, the layer) are at the top right of the Scene view, and Esc or Q goes back to moving entities. The terrain's inspector keeps **Settings** (the generator, sculpting, size, resolution, heightmap import / export, neighbors) and the material's layers. Shift inverts the brush, Ctrl+click takes the target height from the terrain, `[` and `]` resize it. Brush masks: soft, hard, square, noise, rocky, ring, streaks, dots or any texture. Every stroke is one undo step.

## Terrain Volumes

Entity → Terrain → Terrain Volume. A volume shapes the terrains under it **without destroying** what was sculpted: move it, change it, delete it - the terrain comes back. The editor bakes the result into the terrain file, so the game pays nothing for volumes (the server and every client read the same heights; volumes never reach clients).

| Shape | What it does |
|---|---|
| Plateau | a flat top at the Transform's height, embankments no steeper than `Slope` (under the characters' limit they are walkable) |
| Ramp | rises `Size.y` over its length `Size.z` (towards local +Z), with embankments like a plateau |
| Road | a flat band `Width` wide along the points (a spline), cuts and fills under `Slope`, paints the road layer |
| River Bed | a bed `Size.y` below the points, banks under `Slope` (put a Water → River in it) |
| Hill, Mountain, Crater, Ridge, Valley | shapes `Size.y` high / deep; mountains with ridges and gullies from noise |
| Terraces, Noise, Smooth | steps every `Step` meters, fractal bumps, smoothing |

`Blend` is how the shape meets the ground (Auto: plateaus, ramps and roads cut and fill, rivers only dig, the rest adds), `Priority` the order (a road on a plateau: higher priority), `Paint Layer` the layer painted under the shape. A road or river follows the [Spline](api:Spline) of its entity, with any number of points, or of another entity (*Follows* in the inspector: a road beside rails). Its points are edited with the palette's **Curve points** tool (or **Edit Points** in the volume's inspector): drag them over the ground, Ctrl+click adds a point, Alt+click removes one, a drag of the diamond between two makes one; the inspector shows the steepest grade. The curve can be of any kind (with handles for a bend you shape yourself, straight, closed); new roads have the even kind that all roads had. Roads of older scenes have their points in the volume: they get a Spline when you edit the points, and the ground stays the same. *Bake Into Terrain* melts a volume into the sculpted ground and removes it.

## Game code

```csharp
// server or client: the ground under a point
if (Terrain.Sample(position, out var ground))
{
    position.Y = ground.Height;
    var surface = Terrain.LayerName(ground.Entity, ground.Layer);  // "Grass", "Rock", ... - footstep sounds
    if (ground.Slope > 45) Log.Info("too steep");
}
float y = Terrain.SampleHeight(new Vector3(100, 0, 40), fallback: 0);
```

### Changing the ground while playing

Server code digs, builds up, paints and cuts holes. Every player near it sees and stands on the changed ground, also those who join later, and saved games keep it:

```csharp
// in a command handler, on the server: a shovel
float dug = Terrain.Lower(point, radius: 1.5f, meters: 0.4f);  // m³ taken away: what the player gets for it
Terrain.Raise(point, 1.5f, 0.4f);                              // and put back
Terrain.Flatten(foundation, radius: 8);                        // to the height of `foundation`, for a house
Terrain.Smooth(point, 6);
Terrain.Paint(point, 2, layer: 3, strength: 0.2f);             // a path that is trodden a little more every time
Terrain.SetHole(entrance, 2);                                  // no ground, no collision: a cave mouth with a model under it
Terrain.Restore(point, 10);                                    // as it was made
```

- It works on every terrain, placed by hand or part of an endless one, and across the edges of neighbors. The terrain's file never changes: stopping play mode or starting a new game brings the original back.
- Only what differs is kept, as **Terrain Patch** entities of 16 x 16 samples. A hundred square kilometers with one hole in it save one hole.
- Detail is that of the terrain: with samples 1 m apart, a hole of 30 cm does not show. Heights are kept in steps of 4 mm (coarser where something is dug more than 128 m deep).
- Collision, plants and `Terrain.Sample` follow at once. Bodies that lie on the ground fall or are lifted; plants stand on the new height, and vanish where their rules no longer allow them (too steep, another layer).
- Players are sent changes within *Project Settings → Terrain → Changed ground visible from* (500 m).
- The first change to a terrain makes a copy of its data in memory (about 16 MB and 15 ms for 1025 x 1025 samples), later ones take a fraction of a millisecond.
- With package Navigation, NPCs walk around what was dug and over what was filled: the server makes the tiles of the navigation mesh there again.

Characters and bodies collide with terrains without any code (package Physics, `Collision` on the component). AI assistants in the editor get the tools `terrain_create`, `terrain_create_world`, `terrain_add_volume`, `terrain_sculpt`, `terrain_sample`, `terrain_view` and `terrain_save` (and `terrain_generate_from_graph` with the Terrain Graph package).

## Generators in C++

A package adds a generator by implementing `me::TerrainGenerator` (`me/terrain/TerrainGenerator.h`) and registering it with `TerrainGenerators::instance().add()` while it is on: it gets where the terrain is (corner, size, resolution, paint resolution, seed, its current generated layer) and returns heights and named masks. The terrain editor is the host (`TerrainGenerators::instance().host()`): it generates terrains as one undo step, shows live previews without keeping them and regenerates terrains when their source is saved.

With a runtime library the generator also works in games (Terrain World): `generate()` is then called on any thread, for several terrains at a time, and must give the same heights on every platform (`me/core/PortableMath.h` has the functions of the C library that differ between them). `version()` goes up when the same source gives other heights than before, so that files made earlier are not used.
