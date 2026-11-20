# Shadows and global illumination

How the engine draws the shadows of the sun and of local lights, how to set them up, what they cost and how to fix the usual problems. Technical details and measurements: `docs/design/shadows-gi.md` and `docs/design/shadows-gi-benchmark.md` in the engine's repository.

## Sun shadows

The sun (the first `DirectionalLight` with `castShadows`) casts its shadow through **cascades**: the camera's view up to the *Shadow distance* is cut into 1-4 slices, each with its own depth map of *Cascade resolution* texels per side. Nearer slices are smaller, so near the camera a shadow texel covers less of the world.

Project Settings → Rendering → **Shadows**:

| Setting | What it does | Cost |
|---|---|---|
| **Fit cascades to the visible depth** (on by default) | the GPU measures at which depths the pixels are (range and histogram) and the cascades split where the pixels really are. Indoors with a window three cascades stay in the room and the fourth takes the view outside: the near cascade's texel is several times smaller. Outdoors with a far horizon the same as without. | one small compute pass (~0.02 ms) |
| **Cascade updates**: *Every frame* / *Staggered* (default) | *Staggered*: the nearest cascade every frame, the farther ones in turn (one per frame). Every frame costs the same (no spikes); sun shadows cost about a third of the farther cascades less on average. | less than *Every frame* |
| **Sun direction step** | 0: shadows follow the sun every frame. Above 0: the shadows' sun moves in steps (degrees), so edges stand still under a slow day cycle and move together at each step. | none |
| **Contact shadows** | a short ray from every pixel towards the sun through the depth buffer: small, sharp shadows where an object touches the ground or where the cascades are too coarse. Steps per quality level (*Quality → Contact shadow steps*: Low 6, Medium 8, High 12, Ultra 16, 0 = off). Turns on the depth prepass. | about 0.1-0.3 ms of GPU time at 1080p (+ the prepass if nothing else turned it on) |

Players can change them in the game from C#: `GraphicsSettings.ContactShadows`, `GraphicsSettings.CascadeUpdate`, `GraphicsSettings.FitShadowsToDepth`, `GraphicsSettings.SunDirectionStep` (null = the project's setting) and the quality level `GraphicsSettings.QualityLevel`.

```csharp
// the game's graphics menu: cheaper shadows on a weaker computer
GraphicsSettings.CascadeUpdate = ShadowCascadeUpdate.Staggered;
GraphicsSettings.ContactShadows = false;
```

### A moving sun (day cycle)

- The cost of shadows does not change: cascades are drawn every frame anyway (with *Staggered*: the nearest every frame, the farther ones every 2-3 frames).
- With *Staggered* each cascade uses the sun direction of the frame it was drawn in; with a day in 60 s the cascades differ by a fraction of a degree (not visible).
- Under a very slow sun shadow edges may "crawl" a little (the texel grid turns with the light). A *Sun direction step* of 0.1-0.25° stops that.

### After a teleport

The depth measurement comes back from the GPU two frames later. After a camera cut (`SceneView.cut`, a map change, a teleport) the first two frames have unfitted cascades (as without the option), then shadows get sharper. When the camera turns towards something much farther than before, the cascades widen with the same two-frame delay.

## Local lights

Point, spot and area lights with `castShadows` get tiles of one atlas (a spot light 1, point and area lights 6). A tile is drawn again only when what it shows changed (*Cache static shadows*). **A moving character within a lamp's range redraws its tiles every frame**: in a scene with 200 characters and 12 lamps that is ~0.5 ms of GPU time. If that is too much: fewer shadowed lamps (*Max shadowed lights*), a smaller lamp range, or characters without lamp shadows (`Model` → *Cast shadows*).

## Debug views (editor)

Scene view → the **Draw mode** button (light icon) on the toolbar:

- **Shadow cascades**: the color of the cascade a pixel takes its shadow from (green, blue, yellow, red; gray: no shadow).
- **Shadow texel density**: a checker, one square per shadow texel. Big squares near the camera = blurry shadows: lower the *Shadow distance*, raise the *Cascade resolution* or turn on fitting to the depth.
- **Shadow updates this frame**: cascades drawn this frame bright, kept ones dark; in magenta the surfaces lit by a lamp whose tile was drawn this frame (look for lamps that redraw all the time).
- **Contact shadows**: the contact shadow mask.

The Game view always draws normally.

## Common problems

| Symptom | Cause | What to do |
|---|---|---|
| Shadow stripes / dots on lit surfaces (**acne**) | the surface shadows itself in the shadow map | raise *Depth bias* (0.5 → 1.5) or *Normal bias*; on steep slopes mostly *Normal bias* |
| A shadow "detached" from its object, a gap at the base (**peter-panning**) | too much bias | lower *Depth bias*; turn on **contact shadows** (they close the shadow at the base whatever the bias) |
| Blurry, stair-stepped shadows near the camera | the near cascade's texel is too big | the **Shadow texel density** view; turn on *Fit cascades to the visible depth*, lower the *Shadow distance*, raise the resolution |
| Long false shadows behind leaves, fences, grates | contact shadows take thin objects for thick ones | lower the contact shadows' *Thickness* (e.g. 0.05 m) |
| Contact shadows break up under thick objects | the thickness is too small | raise *Thickness* |
| Shadows of far moving objects lag slightly | *Staggered* draws farther cascades every 2-3 frames | *Every frame*, or accept it (usually invisible) |
| A brightness step at a cascade border | neighboring cascades have different texel densities | more cascades or a higher *Cascade split*; PCSS smooths the difference |
| Too sharp shadows with a big PCSS sun | the filter radius limit in texels (96) | a smaller *Sun size* or a lower cascade resolution |

## Graphics tiers

| Feature | Full | Compat (Vulkan 1.1+) | WebGPU |
|---|---|---|---|
| Cascades fitted to the depth, staggered updates, sun step | yes | yes (at most 2 cascades) | yes (at most 2 cascades) |
| Contact shadows | yes | yes (they turn on the prepass Compat otherwise skips) | yes |
| PCSS, local light atlas | yes | yes | yes |
