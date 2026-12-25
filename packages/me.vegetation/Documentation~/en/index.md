# Vegetation

Forests, bushes and stones without an entity for any of them, on terrains and on ground a game makes itself ([below](#without-a-terrain)). A **vegetation file** lists the plants and says where each grows; the server, every client and the editor work out the same plants from it. Nothing is stored per plant, so a forest of millions costs a few lines, and a world of any size takes the memory of what is near the cameras and near what moves.

Select a terrain and use Entity → **Vegetation on Terrain** (or add the component [Vegetation](api:Vegetation)). It makes a `.vegetation` file next to the terrain's; neighboring terrains can share it, and with the same **Seed** their forests continue each other across the border.

## Plants

The Inspector of the terrain (or of the `.vegetation` file) lists the plants. **Add Plant** adds one that shows a model; a model dropped on the button brings its own name. The plants at the top come first: with **Keep Clear** the ones below keep out of their way, so ferns do not grow through a trunk.

| Group | What it says |
|---|---|
| How many | **Spacing** between neighbors, the **Amount** of places that are taken, how **Irregular** they stand (0: an orchard) |
| Where | the terrain's **layers** (how much on each), **Slope**, heights, **Patches** (clearings and thickets) |
| Each one | scale, **Follow Ground**, **Tilt**, **Sink** (into the ground, so that nothing floats on slopes), a **Tint** between two colors |
| Drawing | how far it is drawn (it gets sparser over the last third), how far it casts shadows, from where a **flat picture** stands for the model, how much the **wind** moves it |
| Collision | an upright capsule: the trunk |

Every rule works together with the others: a place that is too steep stays empty whatever its layer. The rules read the final terrain: paint a layer, move a road, sculpt a cliff, and the plants follow.

## Painting

The **Plants** tool of the Scene view's palette (group Terrain) adds and removes plants on top of the rules: **Add** grows them also where the rules want none, **Remove** thins them down to nothing, **Restore** erases what was painted. Its options say which plants it works on. Shift turns Add into Remove, `[` and `]` change the size, a stroke is one undo step.

What is painted lies in a `.vegmap` file next to the terrain, made with the first stroke. It holds a value per 2 m or so for every painted plant, not the plants themselves: change a rule later and everything painted still counts.

## Drawing

Plants near the cameras are drawn as objects of the scene: with the model's own materials and its automatic levels of detail, culled on the GPU and batched into a few draws. They cast shadows within the plant's **Shadows** distance.

Far away, where a plant is small on the screen, a flat picture stands for its model: two triangles instead of thousands. The pictures are taken by the graphics card the first time a plant is seen that far, from 64 sides, with the model's own materials, and hold its surface, not the light on it: the sun, shadows and the time of day go on as before. **Flat Pictures** sets the distance by hand (-1 turns them off). Metallic and glowing materials do not show as such in a picture; a renderer without a G-buffer stage for a material keeps the model.

Project Settings → **Vegetation** multiplies the distances of all plants, thins them out (**Density**, for slower computers: what characters bump into stays the same) and sets how much memory plants may keep when nothing shows them.

## Baked light

Plants shade and reflect light in a [bake](package:me.lightbaking), and in the light probes a game works out while it runs. Those of a terrain are always in it, plants placed from C# when their entity is **Static**. A **Light Baking** component on the terrain or the entity can exclude them. Grass is left out.

## Grass and wind

**Add Grass** adds blades instead of a model: a few in every place, their height, width, bend and two colors. They are drawn only near the camera (80 m unless you change it), get simpler with distance and cast no shadows unless **Shadows** says so. The rules and the brush work on grass as on every plant.

The volume effect **Wind** (Add Effect on a volume profile) moves grass and plants: speed, direction and gusts. A plant's **Wind** says how much it gives way. It is only for the eye: trunks to bump into do not move.

## Collision

With the package Physics, characters and bodies bump into the plants that have **Collision**, on the server and on clients (also in prediction), and rays, sweeps and overlaps hit them. The capsules exist only where something needs them; game code does not have to know. A hit names the terrain the plant grows on. To learn which plant it was:

```csharp
if (Physics.Raycast(origin, direction, 3, out var hit) &&
    Vegetation.Near(hit.Point, 1, out var plant, collidingOnly: true) && plant.Name == "Oak")
    GiveWood(player, plant.Scale);
```

[Vegetation.Near](api:Vegetation.Near) finds the plant that stands nearest to a point, the same on the server and on clients. `plant.Id` names it for good: it stays the same after a restart, as long as its kind and spacing do.

A dedicated server works out plants from the terrain's data, so a map with colliding plants keeps the terrains around its players in memory there (Project Settings → Terrain → Memory for unused terrains).

## Without a terrain

Worlds whose ground is not the engine's terrain (meshes made in code, tiles, islands) place plants from C#. The game says where they stand, for each piece of its world, and they are drawn like the ones above: no entities, levels of detail, flat pictures far away, wind, trunks to bump into.

```csharp
// a piece of 64 x 64 m has just been made; HeightAt is the game's own function
var trees = new PlantPlace[200];
for (int i = 0; i < trees.Length; ++i)
{
    float x = random.NextSingle() * 64, z = random.NextSingle() * 64;
    trees[i] = new PlantPlace(new Vector3(x, HeightAt(x, z), z), yaw: random.NextSingle() * 6.28f, scale: 0.8f + 0.4f * random.NextSingle());
}
Plants.Place(piece, new PlantModel(OakModel) { Name = "Oak", CollisionRadius = 0.3f }, trees);
Plants.PlaceGrass(piece, new GrassLook(), GroundHeights.Sample(0, 0, 64, 64, 1, HeightAt));
```

- `piece` is an entity, usually the one with the ground's mesh. Positions count from it. The plants follow when it moves, and go when it is destroyed. [Remove](api:PlantPatch.Remove) takes them away earlier.
- [Plants.Place](api:Plants.Place) takes one kind of plant at a time. Large pieces are fine: far parts of them are left out on their own.
- [Plants.PlaceGrass](api:Plants.PlaceGrass) spreads blades over the heights of the ground, in the background and only near the camera. Use the samples of the ground's mesh, or the grass floats over it. An amount per sample keeps roads clear, and `float.NaN` as a height means there is no ground.
- Plants are not sent over the network. The client places what is seen. The server places the plants that have a `CollisionRadius`, with the same places as the client.
- The distances and the density in Project Settings → **Vegetation** count here too, and `Vegetation.Near` finds these plants: `plant.Id.Terrain` is the piece and `plant.Id.X` the index in the list.

The sample **Woods from Code** makes such a world: ground, firs, grass, and balls that roll into the trunks.

## With entities

Trees that do something (burn, grow, hold an owl's nest) are better as entities or prefabs. The component *Foliage* of the package Rendering stays for a fixed list of instances placed by a tool.

AI assistants use `vegetation_set` (what grows on a terrain), `vegetation_paint` (clear a road, thicken a forest) and `vegetation_near`.
