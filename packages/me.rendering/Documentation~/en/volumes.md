# Volumes: post-processing, sky, fog and clouds

How a camera's image looks - its exposure, tonemapping, bloom, color grading, lens effects, the sky, fog and clouds - comes from **volumes**, like Unity's Volume framework, but as plain ECS data:

- a [Volume](api:Volume) component on an entity: a shape (**Global**, **Box** or **Sphere**), a blend distance, a weight, a priority, a layer mask and a **profile**;
- a **volume profile** (`.volume` asset, Create → Volume Profile): the effects it overrides and their values.

Every frame each camera blends the volumes that reach it: first the project's **default volume profile** (Project Settings → Quality), then every volume whose layers match the camera's `VolumeLayers`, lowest priority first, each with its weight (box and sphere volumes fade out over their blend distance). Numbers and colors are interpolated; switches, modes and textures change as soon as a volume counts. The renderer only sees the blended result - blending a few volumes costs microseconds, the GPU time is in the effects themselves (and an effect that is off adds no pass at all).

**Entity → Volume** creates volumes; *Global Volume (sky, fog, auto exposure)* starts a new outdoor scene with a physically based sky, height fog, automatic exposure and ACES tonemapping.

## The effects

| Group | Effect | What it does |
|---|---|---|
| Camera | Exposure | Fixed EV100, **Automatic** (histogram, adapts like an eye, limits and speeds), or Physical Camera (aperture, shutter, ISO). Compensation in EV. |
| Camera | Bloom | Light bleeding around bright parts; threshold, scatter, tint, clamp, lens dirt texture. |
| Camera | Vignette, Chromatic Aberration, Lens Distortion, Film Grain | Lens effects. |
| Color | Tonemapping | None, **Neutral** (Khronos PBR Neutral: keeps colors as authored), **ACES**, **AgX** (base / punchy), Reinhard. |
| Color | Color Adjustments, White Balance, Lift Gamma Gain, Shadows Midtones Highlights, Split Toning | Color grading. Baked with the tonemapper into a lookup table only when the values change. |
| Sky | Visual Environment | Which sky (none, gradient, cubemap, physically based); ambient light and reflections from the sky. |
| Sky | Gradient Sky, Cubemap Sky, Physically Based Sky | The skies. |
| Fog | Fog | Height fog, optionally volumetric (lit by the sun with shadows and by local lights). |
| Clouds | Volumetric Clouds, Cloud Layer | Ray-marched 3D clouds and a cheap 2D layer. |
| Lens | Depth Of Field, Motion Blur | |
| Lighting | Ambient Occlusion, Screen Space Reflections | |

Hover a parameter in the inspector for its meaning and unit. The editor tool `render_volume_profile` lists them all for AI assistants.

## Units

Light is physical, like HDRP: the sun ([DirectionalLight](api:DirectionalLight)) and the [AmbientLight](api:AmbientLight) in **lux**, point / spot / area lights in **lumens**, sky brightness in **nits**, exposure in **EV100** (a sunny day ~15, overcast ~12, indoors ~7, night ~0). The image is rendered in HDR and *pre-exposed*; automatic exposure measures it on the GPU. Scenes saved before physical units are converted when they are loaded (1 old sun = 100000 lux).

Default values: a sun of 100000 lux, point lights of a million lumens - bright enough to be seen at daylight exposure. Real lamps (a 60 W bulb is ~800 lm) need a darker scene, or automatic exposure.

## Volumes, the server and weather

Volumes are usually **ClientOnly** entities (Entity → Volume adds the marker): every client has them, the server does not. A volume the **server** owns instead is replicated to every client regardless of distance - change its `Weight` on the server and every player sees the same storm, fog bank or night. Together with the sun (also replicated to everyone), that is the shared time of day and weather of an MMO, without a protocol of its own:

```csharp
// Scripts/Server/WeatherSystem.cs
public sealed class WeatherSystem : ServerSystem
{
    EntityId _storm;
    float _target;

    public override void OnStart()
    {
        _storm = World.Create();
        World.Add(_storm, new Transform());
        World.Add(_storm, new Volume { Profile = Assets.Storm, Weight = 0, Priority = 10 });
    }

    public void StartStorm() => _target = 1;

    public override void OnTick(float dt)
    {
        ref var v = ref World.Get<Volume>(_storm);
        v.Weight += (_target - v.Weight) * MathF.Min(1, dt / 30f);   // 30 s fade
    }
}
```

## Zones that follow the player

Box and sphere volumes are picked by the camera's position, or by the entity in `Camera.VolumeTrigger` - set it to the local player in a third-person game so caves, interiors and underwater zones follow the character, not the camera behind it.

## Changing profiles from code

[VolumeProfiles](api:VolumeProfiles) changes a profile's values at run time on this process (the file stays as it is):

```csharp
VolumeProfiles.Set(lowHealth, "colorAdjustments.saturation", -100f * (1 - hp / maxHp));
VolumeProfiles.Set(lowHealth, "vignette.color", new Vector3(0.4f, 0, 0));
VolumeProfiles.Reset(lowHealth);
```

## Quality levels

Project Settings → **Quality** lists what the GPU may spend (Low, Medium, High, Ultra by default): post-processing, bloom quality, the grading LUT size, anti-aliasing, render scale, volumetric fog resolution, clouds and water quality, ambient occlusion, reflections, depth of field, motion blur. Games offer them as graphics options with [GraphicsSettings.QualityLevel](api:GraphicsSettings). Volumes say how things look; quality levels say how much it may cost.
