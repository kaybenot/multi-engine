# Lightmaps

Light worked out in the editor and stored in textures over the still parts of a map. Any number of lamps, soft shadows and light that bounces many times cost two texture reads in the game. Normal maps stay visible in it.

## Baking a scene

1. Mark what never moves as **Static**.
2. Choose the **Mode** of the lights: *Baked* for lamps that never change, *Mixed* for the sun, *Live* for everything that moves or blinks. The table is in [Shadows and GI](shadows-and-gi.md).
3. Open **Tools > Lightmaps** and press **Bake**. You can go on working meanwhile; what you change is in the next bake.

The first bake adds an entity with the component [Lightmaps](api:Lightmaps) to the scene. Save the scene to keep it. The result lies next to the map, in `Assets/Maps/<map>.light/lightmaps/<name>.lightmap`.

Models need lightmap UVs. The bake turns them on in the import settings of the models that lack them.

An object that you move after the bake loses its baked light and takes that of the sky until you bake again.

## Settings

| Setting | |
|---|---|
| **Name** | one bake per light the place can have: Day, Night |
| **Contents** | *Light*, or *Occlusion only*: how open every place is to the sky, for scenes whose light changes all the time |
| **Directional** | also where the light comes from, for normal maps. Off: half the memory |
| **Shadow masks** | the shadows of Mixed lights: the sun's beyond the shadow distance, those of lamps without a shadow map |
| **Texels per meter** | how fine the light is. Twice as many take four times the time and memory |
| **Samples** | more: less noise. 32 are enough for a quick look, 256 for the final bake |
| **Bounces** | bright closed rooms need more, open places hardly notice |
| **Denoise** | takes the rest of the noise out (Open Image Denoise; not on Linux with an ARM processor) |

Under **Advanced**: points per texel (smoother shadow edges), the size of pages, and how much time a frame of the editor gives the bake.

The component **Light Baking** on an entity makes its lightmap finer or coarser, or leaves it out.

Up to four *Mixed* lights can reach the same place with a shadow mask. More than that keep their live shadows, and the window says so.

## In the game

| Field of [Lightmaps](api:Lightmaps) | |
|---|---|
| **Data** | the bake that is shown |
| **Next**, **Blend** | another bake of the same place, and how far the light has gone over into it. Both need the same page size |
| **Strength** | times the baked light |
| **Memory (MB)** | graphics memory for pages (256). The nearest ones are loaded, the others are shown from small versions |
| **Fade** | seconds a page that has just loaded takes to appear |

The component is replicated: change it on the server and everyone sees it.

```csharp
// Scripts/Server/PowerSystem.cs
using System;
using MultiEngine;

namespace MyGame;

public struct PowerFailure : IComponent
{
    public AssetRef Dark;   // the bake without the lamps
}

public sealed class PowerSystem : ServerSystem
{
    public override void OnUpdate()
    {
        foreach (var (hall, failure) in World.Query<PowerFailure>())
        {
            if (!World.Has<Lightmaps>(hall)) continue;
            ref Lightmaps light = ref World.Get<Lightmaps>(hall);
            light.Next = failure.Dark;
            light.Blend = Math.Min(light.Blend + Time.DeltaTime * 2, 1);
        }
    }
}
```

## With the other light

- **Screen Space GI** adds only what moving objects change on surfaces with a lightmap: their shadow and the light they reflect.
- **Moving objects** have no lightmap. *Baked* lights do not reach them directly, so give a hall with characters a *Mixed* or *Live* lamp as well.
- **Terrains** shadow and reflect light in the bake, but get no lightmap.

The **Light sources** draw mode of the Scene view shows which objects have a lightmap.

## For AI assistants

`lightmaps_bake` bakes and waits for the end, `lightmaps_status` tells what is baked, the progress and the graphics memory used.

## Limitations

- Only the open scene is baked, not other scenes of its map.
- Meshes made in code and skinned meshes get no lightmap.
