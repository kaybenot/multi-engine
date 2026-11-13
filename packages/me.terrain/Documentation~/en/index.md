# Terrain

Large heightmap terrains: level of detail without seams or popping, a layered material with procedural rules under hand painting, sculpting brushes with erosion, non-destructive **Terrain Volumes** (plateaus, ramps, roads, rivers, mountains...) and Jolt collision on the server and the clients. [Terrain](api:Terrain) is a component like any other: the Universal Render Pipeline draws it, physics makes a height field of it, and `Terrain.Sample` in C# answers the same on the server and on clients.

Entity → Terrain → Terrain (1 km, 1 m detail) creates a terrain with its files in `Assets/Terrains/`:

| File | What it holds |
|---|---|
| `.terrain` | heights (sculpted and final, volumes included), painted layers, holes |
| `.terrainmat` | the layers (textures, tint, tiling) and their rules; several terrains may share it |

The terrain's corner (not its center) is at the Transform's position; rotation and scale are ignored, so terrains tile side by side (Settings → Neighbors makes a neighbor with a matching edge and the same material). Saving the scene saves the terrains too.

## Level of detail

CDLOD: a min / max height quadtree picks 32 × 32 grid patches for every view; farther away, bigger patches with the same number of triangles. Vertices morph smoothly into the next level's grid before it begins, so levels meet without cracks and nothing pops. Level ranges adapt to the view's resolution and field of view (always the same detail on screen); `Detail` > 1 keeps full detail farther. Normals, curvature and holes come from a full-resolution map, so lighting stays detailed even on distant, coarser geometry. The sun's shadow cascades draw the same patches.

Gizmos → Terrain View shows: slope (green walkable < 35°, orange < 50°, red too steep for characters), levels of detail, layers and the wireframe.

## Material

Up to 16 layers in a stack. Each has textures (albedo, normal map, mask map like HDRP's: R metallic, G occlusion, B height, A smoothness), a tint, tiling in meters and a **rule**: the product of masks on height (with a jittered border - a natural snow line), slope, curvature (ridges vs gullies) and noise. The top layer takes what its rule wants, the next one what is left, and layer 0 (the ground) the rest. Painting overrides the rules where painted; the Restore Rules brush brings them back.

The default material (grass, dirt on slopes and in patches, rock on cliffs, snow above 140 m) looks right without any texture. When drawn, the four strongest layers blend by the heights of their textures (stones poke through sand), layers marked *Triplanar* project from the sides on cliffs (no stretching), a 4× larger copy of the textures is mixed in far away (no visible repetition), and large patches of brighter, darker, warmer ground break the monotony.

## Sculpting and painting

The terrain's inspector: **Sculpt** (Raise, Lower, Smooth, Flatten, Set Height, Noise, Terrace, Erosion - hydraulic, Thermal - scree, Ramp - drag from the bottom to the top, Stamp - a shape in one click), **Paint** (a layer, target weight, slope and height filters), **Holes** (cave entrances: no ground, no collision), **Settings** (size, resolution, 16-bit RAW import / export from World Machine / Gaea, neighbors). Shift inverts the brush, Ctrl+click takes the target height from the terrain, `[` and `]` resize it. Brush masks: soft, hard, square, noise, rocky, ring, streaks, dots or any texture. Every stroke is one undo step.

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

`Blend` is how the shape meets the ground (Auto: plateaus, ramps and roads cut and fill, rivers only dig, the rest adds), `Priority` the order (a road on a plateau: higher priority), `Paint Layer` the layer painted under the shape. Road and river points are dragged in the scene view (Ctrl+click adds a point, Alt+click removes one, a click on a segment's middle inserts one); the inspector shows the steepest grade. *Bake Into Terrain* melts a volume into the sculpted ground and removes it.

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

Characters and bodies collide with terrains without any code (package Physics, `Collision` on the component). AI assistants in the editor get the tools `terrain_create`, `terrain_add_volume`, `terrain_sculpt`, `terrain_sample`, `terrain_view` and `terrain_save`.
