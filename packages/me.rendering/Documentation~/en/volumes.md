# Volumes: post-processing, sky, fog and clouds

How a camera's image looks - its exposure, tonemapping, bloom, color grading, lens effects, the sky, fog and clouds - comes from **volumes**, which are plain ECS data:

- a [Volume](api:Volume) component on an entity: a shape (**Global**, **Box** or **Sphere**), a blend distance, a weight, a priority, a layer mask and a **profile**;
- a **volume profile** (`.volume` asset, Create → Volume Profile): the effects it overrides and their values.

Every frame each camera blends the volumes that reach it: first the project's **default volume profile** (Project Settings → Quality), then every volume whose layers match the camera's `VolumeLayers`, lowest priority first, each with its weight (box and sphere volumes fade out over their blend distance). Numbers and colors are interpolated; switches, modes and textures change as soon as a volume counts. The renderer only sees the blended result - blending a few volumes costs microseconds, the GPU time is in the effects themselves (and an effect that is off adds no pass at all).

**Entity → Volume** creates volumes; its first entries are the ready-made looks below, and *Global Volume (sky, fog, auto exposure)* starts a new outdoor scene with a physically based sky, height fog, automatic exposure and ACES tonemapping.

## Ready-made looks

A new project starts with a sun and a **Sky** volume that uses the *Day* look, and has four profiles in `Assets/Volumes/`:

| Look | The sun | The picture |
|---|---|---|
| **Day** | 100000 lux, about 49° high | blue sky with thin clouds |
| **Sunset** | 100000 lux, about 5° high (the air makes it weak and red) | warm light, long shadows |
| **Night** | a moon: 0.3 lux, bluish | dark, but readable; lamps glow |
| **Interior** | stays as it is | for a room: less light from the sky (walls do not stop it by themselves), light bounced off floors and walls (Screen Space GI) |

All of them have the physically based sky, automatic exposure, AgX tonemapping, ambient occlusion and bloom. Choose one with the buttons in the inspector of a `Volume`, or in **Entity → Volume**: *Day*, *Sunset* and *Night* change the profile of the scene's global volume (a new one if there is none) and turn the sun (a new one if there is none); *Interior* adds a box volume to fit around a room. AI assistants have the tool `render_look`.

The profiles are files of your project: change them as you like. A project made with an older engine gets a look's file when you choose it, and nothing changes in it before that.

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
| Fog | Light Shafts | Rays around the sun without volumetric fog: cheap, see [below](#light-shafts). |
| Clouds | Volumetric Clouds, Cloud Layer | Ray-marched 3D clouds and a cheap 2D layer. |
| Wind | Wind | What moves grass and trees (package Vegetation): speed, direction, gusts. |
| Lens | Depth Of Field, Motion Blur | What is out of focus and what moves is blurred, see [below](#focus-and-motion). |
| Lens | Lens Flare | Ghosts, glow and rays around the sun and lamps, see [below](#lens-flares). |
| Lighting | Ambient Occlusion, Screen Space Reflections | |

Hover a parameter in the inspector for its meaning and unit. The editor tool `render_volume_profile` lists them all for AI assistants.

## Fog

**Simple fog** (Fog without *Volumetric*) gives distance: what is far fades into the sky's color. It costs next to nothing. **Volumetric fog** is air that light falls through: beams of the sun between columns and through windows, halos around lamps, shadows in the haze.

Fog takes the light of the place it is in. In a room, an arcade or a cave that light comes from the map's [light probes](package:me.lightprobes), or from the global illumination that runs (screen space, surface cache or ray traced; not in browsers). Without either, nothing tells the fog that it is indoors: it glows with the whole sky, and dark places look milky. So give a map with interiors light probes or one of those methods before you turn the fog down.

Where to start:

| | Attenuation Distance | Volumetric | Anisotropy |
|---|---|---|---|
| Clear day, depth only | 1500-5000 m | off | |
| Beams in a courtyard, a hall, a forest | 150-400 m | on | 0.4-0.7: strongest when looking towards the light |
| Mist, smoke | 20-100 m, better a **Local Fog Volume** in one place | on | 0-0.3 |

- Beams need a contrast: a dark background behind sunlit air. If they are weak, make the fog thicker (a smaller Attenuation Distance) before you raise *Sun Intensity*.
- *Ambient Intensity* is the light from the surroundings in the volumetric fog, *Sun Intensity* and *Local Lights Intensity* that of the lights. 1 is what the scene's light gives; lower the ambient light for harder beams.
- Every light has a *Fog Intensity* of its own (C#: `FogIntensity`), 1 by default. Lower it on a lamp whose glow in the air is too much, and set it to 0 on a light that stands for no lamp and only brightens a place, or a bright point hangs in the haze:

```csharp
World.Add(tail, new SpotLight { Intensity = 9, Range = 5.5f, OuterAngle = 1.35f, FogIntensity = 0.5f });
```

- *Volumetric Distance* is how far beams reach; beyond it the fog is the simple one. A shorter distance makes them sharper.

## Volumetric clouds

A layer of clouds between **Bottom Altitude** and **Bottom Altitude + Thickness** above the planet's surface. Its shape: a weather map (coverage and cloud type at each place, procedural or from a texture) and 3D noise whose threshold depends on the height: a cloud has a flat base and gets narrower upwards, ending in a dome (cumulus); type 0 is a low, flat sheet (stratus), type 1 reaches the top of the layer. The defaults give fair-weather clouds seen from the ground.

| Parameter | What it does | Sensible range (default) |
|---|---|---|
| Coverage | how much of the sky is cloudy | 0.2–0.7 (0.45); 1 = nearly the whole sky |
| Density | how dense (opaque) the clouds are | 0.3–1 (0.6) |
| Bottom Altitude (m) | the height of the flat bases | 600–2000 (1000) |
| Thickness (m) | from the base to the highest tops | 800–3000 (1800); more = towering storm clouds |
| Shape Scale | bigger = smaller billows (3D noise: a 4.5 km tile / scale) | 0.5–2 (1) |
| Erosion, Erosion Scale | fine noise eating at the edges (ragged rims) and its size | 0.3–0.8 (0.6), 0.5–2 (1) |
| Wind Speed, Wind Direction | moves the clouds; the tops lean a little with the wind | 0–100 km/h (30) |
| Ambient / Sun Dimmer | brightness from the sky and from the sun | 0.5–1.5 (1) |
| Powder Effect | darker edges facing the sun | 0–1 (0.5) |
| Shadows, Shadow Opacity | the clouds' shadows on the ground (the same shape as the clouds) | (on, 0.8) |
| Weather Map, Weather Map Size | a texture: red = coverage, green = type (0 flat .. 1 towering); without one the map is procedural | (none), 10–100 km (40) |

Volumes with saved values keep them; profiles that do not override them use the defaults above.

## Light shafts

There are two ways to rays of light:

- **Volumetric fog** (Fog → Volumetric) is the real thing: the fog is lit through the shadow map, so rays come from every side, also from lamps and into rooms with the sun out of view.
- The **Light Shafts** effect finds them in the picture: what covers the sky darkens the way from the sun to the pixel. It costs a small part of that, needs no fog and no shadow map, and works on weak cards and in browsers. It shows rays of the sun only, and only while the sun is in the picture or near its edge.

Where the volumetric fog is drawn, the effect steps back, so both can be on in one profile: players on a quality level without volumetric fog see the cheap ones.

| Parameter | Meaning |
|---|---|
| Intensity | 0 = off (the default). 1: as strong as the haze makes them. |
| Haze Distance | how far one sees in the haze that shows the rays: 2500 m is a slightly hazy morning, 500 m a misty one |
| Range | how much of the air in front of a surface counts; near things get less light than far ones |
| Anisotropy | higher: stronger close to the sun |
| Length | how far shadows reach towards the sun and away from it |
| Tint | multiplied with the sun's color (which already has its evening red) |

The haze is only light added to the picture: it does not hide far things as Fog does.

## Lens flares

A bright light in the picture mirrors between the glasses of a lens (**ghosts**), bends at the blades of its aperture (**starburst**) and scatters (**glow**). The **Lens Flare** effect draws them for the sun and for lamps. A light that something covers shows as much of its flare as is seen of it; clouds and fog weaken it too. It is off until a volume sets its *Intensity*.

How bright a flare is follows from the light that reaches the camera and from the exposure, as with a real lens: the sun flares by day, a street lamp at night, and the same lamp at noon does not. *Sun* and *Lamps* change that for all lights of a kind.

| Parameter | Meaning |
|---|---|
| Look | a **Lens Flare** asset; none = a real 50 mm photo lens |
| Lights | *All*, or *With Component*: only lights with a `LensFlare` component. A light whose own *Lens Flare* is off never shows one |
| Max Lights | the brightest ones get a flare (16) |
| Reach | how far outside the picture a light still counts, in heights of the picture |
| Scale | the size of the elements |

**A look of your own.** Create → Lens Flare makes a `.lensflare` file from one of the engine's looks: *Photo Lens* and *Old Lens* are worked out from the glass of real lenses, *Anamorphic Lens* has oval ghosts and a blue line across, *Glow and Halo* is quiet. In its inspector you add, hide, sort and change elements: a shape (ghost, ring, glow, starburst, streak or a **texture**), its place on the line from the light through the middle of the picture, size, color, colored edges. The views show every change at once. The file is JSON, so tools and AI assistants can write it.

**A light without a star.** Every light has a *Lens Flare* checkbox, on by default. Turn it off (C#: `LensFlare = 0`) on lights that stand for no lamp and only brighten a place, so no star hangs in the air:

```csharp
World.Add(fill, new PointLight { Intensity = 300, Range = 4, LensFlare = 0 });
```

**One light.** The [LensFlare](api:LensFlare) component next to a light gives it a look, a strength and the size of its lamp.

```csharp
// client: blinded for a moment
VolumeProfiles.Set(flash, "lensFlare.intensity", 4f);
VolumeProfiles.Set(flash, "lensFlare.look", Assets.WetLens);
```

Lamps have to be uncovered: a light inside a closed mesh is behind that mesh. *Size* of the component says how far in front of the light's middle things do not count (10 cm without one), so the glass of a bulb needs a light of its size.

## Focus and motion

**Depth Of Field.** *Mode* chooses the look: *Gaussian* is a soft haze, *Bokeh* makes discs of lights like a photograph. *Focus* says what is sharp:

- *At A Distance*: a place you know, in a cutscene or a dialogue. Bokeh focuses on *Focus Distance*, Gaussian blurs by its two ranges (near and far, start and end).
- *Middle Of The Picture*: what the player looks at, like the autofocus of a camera. *Focus Speed* is how fast it follows. Both modes then blur by *Aperture* and *Focal Length*.

The defaults (f/5.6, 50 mm) blur little, as a real camera does in a room. For a blur everybody sees take f/1.8 to f/2.8, 70 to 85 mm and a *Max Blur* of 12 to 16.

**Motion Blur.** *Intensity* is how much of a frame the shutter is open, *Made For (FPS)* how long such a frame is: 0.5 at 30 FPS is a film's blur, 1 is strong. It looks the same whether the game runs at 40 or at 300 frames a second, needs no TAA, and blurs moving objects as well as the picture of a moving camera. *Max Blur* is the longest way in pixels of a picture 1080 pixels high.

On the quality level Low both are off. Players decide in the game's menu:

```csharp
// client: null = what the quality level says
GraphicsSettings.MotionBlur = false;
GraphicsSettings.DepthOfField = true;
```

## Units

Light uses physical units: the sun ([DirectionalLight](api:DirectionalLight)) and the [AmbientLight](api:AmbientLight) in **lux**, point / spot / area lights in **lumens**, sky brightness in **nits**, exposure in **EV100** (a sunny day ~15, overcast ~12, indoors ~7, night ~0). The image is rendered in HDR and *pre-exposed*; automatic exposure measures it on the GPU. Scenes saved before physical units are converted when they are loaded (1 old sun = 100000 lux).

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

Project Settings → **Quality** lists what the GPU may spend (Low, Medium, High, Ultra by default): post-processing, bloom quality, the grading LUT size, anti-aliasing, render scale (above 1: supersampling), [upscaler and frame generation](upscaling.md), volumetric fog resolution, clouds and water quality, ambient occlusion, reflections, depth of field, motion blur, glass layers (how many times a frame the picture is copied for what shows through [glass](package:me.shadergraph)). Games offer them as graphics options with [GraphicsSettings.QualityLevel](api:GraphicsSettings). Volumes say how things look; quality levels say how much it may cost.

**A level changes more than a menu usually shows.** It sets about 45 values at once. If the menu offers a level and a few switches, a player who picks Low and turns every switch up still has Low's fog, models and particles. So either give the level a row of its own, apart from the game's presets, or offer its values one by one: every value can be read and changed with [QualityOption](api:QualityOption), named as in `ProjectSettings/Rendering.json`.

```csharp
// "Particles" in the menu shows what is drawn now, whoever set it
particles.Value = GraphicsSettings.GetQuality(QualityOption.VfxSpawnScale);
GraphicsSettings.SetQuality(QualityOption.VfxSpawnScale, 0.75f);   // null: as the level has it

// a preset: the level alone, without what the player changed before
GraphicsSettings.ResetQuality();
GraphicsSettings.QualityLevel = 0;

// what a level would change, for a list beside the menu or a log
foreach (QualityOption option in Enum.GetValues<QualityOption>())
    if (GraphicsSettings.GetQuality(option, level: 0) is var low && low != GraphicsSettings.GetQuality(option))
        Log.Info($"{option}: {GraphicsSettings.GetQuality(option)}, {GraphicsSettings.QualityLevelNames[0]} has {low}");
```

These values cost the most or show the most, and have no property of their own in `GraphicsSettings`:

| `QualityOption` | Low | Medium | High | Ultra | In a menu |
|---|---:|---:|---:|---:|---|
| `FogSlices`, `FogTileSize` | 32, 16 | 48, 16 | 64, 8 | 128, 8 | Fog quality |
| `LodPixelError` | 2 | 1.5 | 1 | 0.5 | Model detail |
| `VfxSpawnScale`, `VfxDistanceScale` | 0.5, 0.6 | 0.75, 0.8 | 1, 1 | 1, 1.5 | Particles |
| `CloudsQuality` | 0 | 1 | 2 | 3 | Clouds |
| `WaterQuality` | 0 | 1 | 2 | 3 | Water |
| `ContactShadowSteps` | 6 | 8 | 12 | 16 | Contact shadow quality |
| `ReflectionProbeResolution` | 64 | 128 | 128 | 256 | Reflection quality |

The game's choices are not saved by the engine: keep them with `Prefs` and set them again at start, like the level. The shadow settings (`ContactShadows`, `CascadeUpdate`, `FitShadowsToDepth`, `SunDirectionStep`) and `RenderPath` belong to the project, not to a level.
