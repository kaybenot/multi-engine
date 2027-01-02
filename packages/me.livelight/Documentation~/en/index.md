# Live Light

Light from the surroundings and reflections, found with rays in every frame. A door that opens lights the room behind it, a lamp can move, the sun can set, and mirrors show what is behind the camera. Nothing has to be baked.

The package has two ways to find that light:

- **Live Light** (experimental) traces rays from the pixels. Light down to small shapes, and reflections. It needs a graphics card with ray tracing.
- **Surface Cache GI** keeps the light on patches of the surfaces in view and needs far fewer rays. It is calmer, softer, and runs on desktop cards without ray tracing too.

Start with the surface cache. With both on, cards with ray tracing run Live Light and the others the surface cache. On the rest (browsers, old cards) the map's bake, light probes, screen-space GI and reflections show. [Shadows and global illumination](shadows-and-gi.md) says which method suits what, and how a quality level or the player chooses another.

## Turning it on

> **Experimental.** Ray traced light is not finished. Known faults: halls that get their light through a small opening come out up to about a stop too dark, their light shifts slowly in soft patches with the camera at rest, and leaves flicker while the camera turns. For a game choose the [surface cache](#surface-cache); use ray traced light to try it out.

1. In the map's environment (a Volume or an environment profile) add **Live Light** and turn on **Enabled**.
2. Choose the quality per quality level: **Project Settings > Quality > Live light (experimental)**. It is off on *Low*.

| Setting | |
|---|---|
| **Intensity** | times the light from the surroundings |
| **Range** | how far rays reach, and how far around the camera objects count. 100 m |
| **Bounce** | the light surfaces give back. Below 1 when closed bright rooms get too bright |
| **Detail** | how fine the light of surfaces off the screen is kept near the camera. 0.25 m |
| **Settle Frames** | fewer: light follows changes faster. More: it is calmer |
| **Reflections**, **Min Smoothness** | smooth surfaces reflect what is not on screen |
| **Sun Shadows** | the sun's shadows with a ray per pixel. Turn on TAA or an upscaler with it |

The quality level also says how many places in the world keep their light, how many of them get new light per frame, and how many characters rays see.

Objects that stand still are joined into groups for rays, which makes rays through detailed buildings cheaper. An object that moves leaves its group at once. **Live light groups** is the most triangles a group has: larger groups make rays cheaper and the one frame that builds a group longer. 0 leaves every object on its own.

## Surface cache

1. In the map's environment add **Surface Cache GI** and turn on **Enabled**.
2. Quality per quality level: **Project Settings > Quality > Surface cache**. The levels *Low* and *Medium* start with *Very low* and *Low*, *High* and *Ultra* with *Medium*; the finer ones add little and take much longer. Over how many frames new light is worked out, the size of the patches, their rays and the resolution can also be set one by one ([the numbers](shadows-and-gi.md#surface-cache-gi)).

| Setting | |
|---|---|
| **Intensity**, **Range**, **Bounce** | as for Live Light |
| **Patch Size** | the smallest patches, near the camera. 0.25 m |
| **Settle Frames** | how many frames a patch averages. 24 |
| **Small Detail** | how much things smaller than a patch shade what is next to them |

On cards without ray tracing, animated characters receive the light but give none back, and smooth surfaces reflect the screen and reflection probes. With ray tracing, turn on **Live Light** as well for its reflections and choose *Surface Cache* in **Global Illumination > Method**.

## Quality for the player

```csharp
// Scripts/Client/RayTracingOption.cs
using MultiEngine;

namespace MyGame;

public static class RayTracingOption
{
    // the "Ray tracing" switch of the graphics menu
    public static bool Available => GraphicsSettings.LiveLightSupported;

    public static void Set(bool on) => GraphicsSettings.LiveLight = on ? LiveLightQuality.Medium : LiveLightQuality.Off;
}
```

`null` gives the choice back to the quality level. `GraphicsSettings.SurfaceCache` does the same for the surface cache, and `GraphicsSettings.GlobalIllumination` chooses between the methods.

## With the other light

- **Screen Space GI** does not run at the same time: these methods do its work, also for what is not on screen.
- **Baked lights** reach opaque surfaces live while one of them runs. Lightmaps and light probes then serve glass, particles, fog and water, and light probes also help where a ray comes to a place for the first time.
- **Screen Space Reflections** stay on. Rays add what they do not find.
- **Reflection probes** serve surfaces below *Min Smoothness*.

## Good to know

- After a change, most of the light follows within a second. In closed bright rooms it takes longer, because light goes from wall to wall.
- Off the screen, rays see simple materials: the properties `_BaseColor`, `_BaseMap`, `_EmissionColor`, `_EmissionMap`, `_Smoothness` and the alpha clip. Name the properties of your shader graphs like this. What a graph computes itself shows in reflections only while it is on screen.
- Rays through many cut-out leaves are the most expensive ones. A material whose shader cuts by itself can have a `_Cutoff` above 1: its leaves and grass are then left out for rays, neither block light nor reflect it, and cost the rays nothing.
- Transparent objects do not show up in traced reflections.
