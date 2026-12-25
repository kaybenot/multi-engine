# Live Light

Light from the surroundings and reflections, found with rays in every frame. A door that opens lights the room behind it, a lamp can move, the sun can set, and mirrors show what is behind the camera. Nothing has to be baked.

It needs a graphics card with ray tracing. Everyone else sees the map's bake, light probes, screen-space GI and reflections, so set those up as well if your game is not only for strong cards.

## Turning it on

1. In the map's environment (a Volume or an environment profile) add **Live Light** and turn on **Enabled**.
2. Choose the quality per quality level: **Project Settings > Quality > Live light**. It is off on *Low*.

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

`null` gives the choice back to the quality level.

## With the other light

- **Screen Space GI** does not run at the same time: live light does its work, also for what is not on screen.
- **Baked lights** reach opaque surfaces live while it runs. Lightmaps and light probes then serve glass, particles, fog and water, and light probes also help where a ray comes to a place for the first time.
- **Screen Space Reflections** stay on. Rays add what they do not find.
- **Reflection probes** serve surfaces below *Min Smoothness*.

## Good to know

- After a change, most of the light follows within a second. In closed bright rooms it takes longer, because light goes from wall to wall.
- Off the screen, rays see simple materials: the properties `_BaseColor`, `_BaseMap`, `_EmissionColor`, `_EmissionMap`, `_Smoothness` and the alpha clip. Name the properties of your shader graphs like this. What a graph computes itself shows in reflections only while it is on screen.
- Transparent objects do not show up in traced reflections.
