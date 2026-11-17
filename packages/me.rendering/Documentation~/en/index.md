# Rendering (data)

What the world looks like, as plain data that every process shares. This package has **no graphics code**: it defines the components and asset formats, registers them, and lets them replicate. The dedicated server keeps them too (it has no GPU) so that clients learn what to draw; [Graphics (Vulkan)](package:me.graphics) and a render pipeline such as the [Universal Render Pipeline](package:me.render.universal) draw them on clients and in the editor.

| Component | What it is |
|---|---|
| [Model](api:Model) | a mesh with a material, tint, shadow flags and rendering layers; no mesh = a 1 m placeholder cube |
| [Foliage](api:Foliage) | many copies of one model (grass, bushes, trees) drawn without an entity each: the copies are in a `.foliage` file and drawn as instances of one mesh, up to a distance from the camera. Hierarchy → **Convert to Foliage** makes one from entities that show the same model |
| [DirectionalLight](api:DirectionalLight) | the sun: parallel light with cascaded shadows |
| [PointLight](api:PointLight), [SpotLight](api:SpotLight), [AreaLight](api:AreaLight) | local lights with a range, optionally shadowed |
| [AmbientLight](api:AmbientLight) | sky / equator / ground colors lighting everything a little |
| [Volume](api:Volume) | post-processing, sky, fog and clouds for a place or everywhere, from a `.volume` profile. See [Volumes](volumes.md) |
| [LocalFogVolume](api:LocalFogVolume) | a box of volumetric fog |
| [Camera](api:Camera) | the player's view: perspective or orthographic, field of view, range, priority, background. Clients only (a `ClientOnly` entity or created by client code), nothing is replicated; the camera with the highest priority draws. See [Input and cameras](input-and-cameras.md) |

Light units are physical (lux, lumens, EV100): see [Volumes](volumes.md#units).

Assets: `.volume` (volume profiles), `.mesh` (imported models, see [Model import](package:me.modelimport.assimp)), `.mat` materials and shader graphs ([Shader Graph](package:me.shadergraph)).

## Usage example

Because it is data, game code renders by changing components on the server - no draw calls:

```csharp
// Scripts/Server/LampSystem.cs
using System.Numerics;

public sealed class LampSystem : ServerSystem
{
    public override void OnStart()
    {
        var lamp = World.Create();
        World.Add(lamp, new Transform { Position = new Vector3(2, 0, 0), Scale = new Vector3(0.3f, 2, 0.3f) });
        World.Add(lamp, new Model { Tint = 0xFF40C0FF });          // packed 0xAABBGGRR: orange
        World.Add(lamp, new PointLight { Color = 0xFF40C0FF, Intensity = 4e6f, Range = 8f, CastShadows = 1 });
    }

    public override void OnTick(float dt)
    {
        // flicker: replicated to every client that sees the lamp
        foreach (var e in World.Query<PointLight>())
            World.Get<PointLight>(e).Intensity = 3.5e6f + 0.5e6f * MathF.Sin(Environment.TickCount64 * 0.01f);
    }
}
```

A model asset is usually set in the editor (drag a model into the scene, or pick it in the Inspector), or held in an [AssetRef](api:AssetRef) field of your own component and copied into `Model.Mesh`. The **Orbiting Lights** sample builds a whole scene this way.

Colors are packed sRGB `0xAABBGGRR` (red in the lowest byte), the format the GPU reads directly.

## Rendering layers

`Model.Layers` is a bit mask (layer 0 = 1, layer 1 = 2, ...). It does not hide anything by itself: renderer features use it to pick objects, e.g. draw layer 1 again as an outline or through walls (Project Settings → Rendering → Renderer Features).

## Settings

Project Settings → **Rendering**: background color, field of view, render path, light limits, shadows (cascades, resolution, filtering: hardware PCF or PCSS soft shadows, local light atlas and caching, bias) and the list of **renderer features**. They are stored here, in the data package, so that a dedicated server build carries the same settings file; only clients use them.

## The graphics device (C#)

`Graphics` says what the client draws with: `Graphics.Backend` (`Vulkan`; `None` on the dedicated server), `Graphics.Tier` (`Full`, or `Compat` on older graphics cards), `Graphics.TierReason` (why), `Graphics.Adapter` (the card) and `Graphics.ApiVersion`. On Compat the renderer limits the expensive effects by itself ([Universal Render Pipeline](package:me.render.universal)); a game may also hide options that are not there:

```csharp
if (Graphics.Tier == GraphicsTier.Compat)
    Log.Info($"Older graphics card ({Graphics.Adapter}): {Graphics.TierReason}");
```
