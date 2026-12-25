# Light Probes

Baked light for everything that moves. A volume of probes holds the light that reaches the places in it, with its direction. Characters, particles, fog, water, glass and small props take theirs from it, pixel by pixel. Light does not leak through walls and floors, because every probe knows how far it sees.

## Baking a volume

1. Mark what never moves as **Static**.
2. Choose the **Mode** of the lights: *Baked* or *Mixed*. *Live* lights are not in the bake. The table is in [Shadows and GI](shadows-and-gi.md).
3. **Entity > Light Probes > Light Probe Volume**. Set its **Size** so that the box holds the rooms or the street.
4. Press **Bake** in the Inspector. You can go on working meanwhile.

The selected volume shows its probes in the Scene view: before the bake where they will be, after it in their light. **Gizmos > Show light probes** hides them.

The result lies next to the map, in `Assets/Maps/<map>.light/probes/`. The Inspector says when the box changed since the bake. After moving walls or lamps, bake again yourself: it does not notice those.

| Field of [LightProbeVolume](api:LightProbeVolume) | |
|---|---|
| **Baked Light** | the file with its light |
| **Size**, **Center** | the box, along the entity's axes |
| **Spacing** | meters between probes. 1 m suits rooms, 2 to 4 m open places. Half of it means eight times the probes |
| **Placement** | *Everywhere*, or *Near Light Probes* |
| **Intensity** | times the light |
| **Blend Distance** | meters at the sides over which it gives way to other volumes and the sky |
| **Priority** | where volumes overlap. The same: closer probes count |

**Samples** (4096) and **Bounces** (8) under them belong to the bake. The Inspector says when the result is noisy, and how long a running bake still takes. On a slow graphics card, fewer samples (512) are enough while you place things; bake with more at the end.

## Probes placed by hand

In a large open volume only a few places may matter. Set **Placement** to *Near Light Probes* and put **Light Probe** entities where characters go. The volume then bakes and stores probes only within the **Range** of each. Elsewhere the sky or another volume gives the light.

Overlapping volumes work too: a coarse one over the whole map, fine ones in the houses.

## Prefabs

The light belongs to the volume's entity and moves and turns with it. A house prefab with a volume in it brings the light of its rooms wherever it is placed, also when the game creates it. Bake it while you edit the prefab.

A copy of an entity shares the light of the original until you bake the copy: it then gets a file of its own.

## From C#

```csharp
// Scripts/Server/BlackoutSystem.cs
using System;
using MultiEngine;

namespace MyGame;

public struct Blackout : IComponent
{
    public float Seconds;   // until it is dark
}

public sealed class BlackoutSystem : ServerSystem
{
    public override void OnUpdate()
    {
        foreach (var (house, blackout) in World.Query<Blackout>())
        {
            if (!World.Has<LightProbeVolume>(house)) continue;
            ref LightProbeVolume probes = ref World.Get<LightProbeVolume>(house);
            probes.Intensity = Math.Max(probes.Intensity - Time.DeltaTime / Math.Max(blackout.Seconds, 0.01f), 0);
        }
    }
}
```

The component is replicated: change it on the server and everyone sees it. A new file in `Data` changes the light at once.

## With the other light

- **Lightmaps** win: a surface that has one does not ask the probes.
- **Screen Space GI** adds the near surroundings, and the probes give what the screen does not show. No light counts twice.
- **Reflections** get the probes' light, soft and without a picture: a metal in a closed room reflects the light of the room instead of the sky, but not the things in it.

The **Light sources** draw mode of the Scene view paints what the probes light violet.

## For AI assistants

`lightprobes_bake` bakes one volume or all and waits for the end. `lightprobes_status` tells what is baked, what is out of date and how much memory it takes.

## Limitations

- Walls should be at least a tenth of the spacing thick. With probes every 1.5 m, a 10 cm wall lets about a hundredth of the light through in its worst place.
- Once a volume is baked, *Baked* lights are no longer drawn anywhere. One that shines outside every volume and lightmap gives no light: make the volume larger, or the light *Mixed*.
- Doors that open and lamps that move do not change baked light.
