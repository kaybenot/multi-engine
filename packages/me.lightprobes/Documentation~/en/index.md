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
| **Spacing** | meters between probes where they are closest: at walls and objects, and where the light changes. 1 m suits rooms |
| **Widest Spacing** | meters between them where nothing is near, at most (8). As small as *Spacing*: as close everywhere |
| **Placement** | *Everywhere*, or *Near Light Probes* |
| **Intensity** | times the light |
| **Blend Distance** | meters at the sides over which it gives way to other volumes and the sky |
| **Priority** | where volumes overlap. The same: closer probes count |
| **Follow the Day** | the light changes with the sky and the sun while the game runs, see below |
| **Load Distance** | meters from the camera up to which the light is loaded and shown (200). 0: everywhere |

**Samples** (4096) and **Bounces** (8) under them belong to the bake. The Inspector says when the result is noisy, and how long a running bake still takes. On a slow graphics card, fewer samples (512) are enough while you place things; bake with more at the end.

Probes whose light is less certain than **Noise** (5 %) are traced on by themselves, with up to **Most Samples** (16) times as many paths. These are mostly probes in dark places beside bright ones, which would become blotchy otherwise. What is still uncertain then leans on the probes around it. Set *Most Samples* to 1 for a quick look.

## Large places

One volume can hold a whole map. The bake starts with probes *Widest Spacing* apart and puts closer ones wherever something stands that they are too coarse for, or where the light between two of them would be off by more than the **Tolerance** (5 %). An open meadow keeps probes every few meters, the house in it gets one every meter.

While the game runs, only the light around the camera is in memory. The rest of a large file is read as the camera comes near and fades in. Beyond **Load Distance** the sky or a coarser volume with a lower **Priority** gives the light.

## Time of day

With **Follow the Day** the bake also keeps what every probe gets of the sky and of a sun in 16 places of it (**Sun Directions**). As the sky and the sun change in the game, the light of the probes is worked out anew: a room gets orange when the sun is low in front of its window, and dark at night. Lamps keep their baked light.

- Bake at the hour that matters most: one of the places is where the sun stands during the bake, and the light of that hour is exact. Between the places it is a mixture of those around.
- Set the sun's **Mode** to *Mixed*. Its direct light and shadows stay live, and the probes add what surfaces reflect of it. With *Live* they follow only the sky.
- The bake takes several times as long, and the light about twice the memory.
- **Day Samples** (512) are the paths of light for the sky's colors and each place of the sun. **Samples** only covers the lamps.

## Probes placed by hand

In a large open volume only a few places may matter. Set **Placement** to *Near Light Probes* and put **Light Probe** entities where characters go. The volume then bakes and stores probes only within the **Range** of each. Elsewhere the sky or another volume gives the light.

Overlapping volumes work too: a coarse one over the whole map, fine ones in the houses.

## Prefabs

The light belongs to the volume's entity and moves and turns with it. A house prefab with a volume in it brings the light of its rooms wherever it is placed, also when the game creates it. Bake it while you edit the prefab.

A copy of an entity shares the light of the original until you bake the copy: it then gets a file of its own.

**Scope** *Prefab* goes further. The bake then sees only what lies entirely in the box, and keeps what the sky and the sun do apart. The house gets the light of the day wherever it stands and however it is turned, and the light of the cave when a [field of probes](#generated-worlds) says it stands in one.

## Generated worlds

A world that is generated, dug and built in cannot be baked in the editor. Put a **Light Probe Field** into it (**Entity > Light Probes > Light Probe Field**, or from C#): the places around the cameras then get probes while the game runs.

```csharp
// Scripts/Server/WorldLightSystem.cs
using MultiEngine;

namespace MyGame;

public sealed class WorldLightSystem : ServerSystem
{
    public override void OnStart()
    {
        EntityId light = World.Create();
        World.Add(light, new LightProbeField { Range = 96, GpuTime = 1 });
    }
}
```

- One is enough, anywhere in the world. It is replicated to everyone.
- Everything with the **Static** marker counts: models, meshes made in code (`RuntimeMeshes`), and terrains, which need no marker.
- You do not report changes. Digging, building and replaced meshes are noticed within about half a second, and the probes near them are worked out again. Until then the old light stays.
- The time of day goes on without new rays.

| Field of [LightProbeField](api:LightProbeField) | |
|---|---|
| **Spacing** | meters between probes (2). Half of it: eight times the work |
| **Range**, **Height** | meters around a camera that get probes (64 and 32). Beyond, the sky gives the light |
| **Reach** | meters around a change that are worked out again (16) |
| **Quality** | *Full*: the sky, the sun and lamps, with what surfaces reflect of them. *Sky only*: how much of the sky a place sees, with few rays. *Auto*: *Full* on graphics cards that trace rays in hardware |
| **Samples**, **Bounces** | rays per probe (64) and surfaces they visit (4) |
| **Suns** | places of the sun every probe keeps once the sun moves (12) |
| **GPU (ms)** | of a frame while there is something to work out (1.5). Less: the light arrives later |
| **Intensity**, **Priority** | as for a volume. With priority -1 volumes baked in the editor count first |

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
    public override void OnTick(float dt)
    {
        foreach (var (house, blackout) in World.Query<Blackout>())
        {
            if (!World.Has<LightProbeVolume>(house)) continue;
            ref LightProbeVolume probes = ref World.Get<LightProbeVolume>(house);
            probes.Intensity = Math.Max(probes.Intensity - dt / Math.Max(blackout.Seconds, 0.01f), 0);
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
- A field sees lamps of mode *Mixed* and *Baked*: it adds what surfaces reflect of them, and a lamp that is carried around counts once it was put down.
- Doors that open and lamps that move do not change baked light.
- Between two of the baked places of the sun its reflected light goes over from one to the other. A narrow beam that wanders through a room is softened by that.
