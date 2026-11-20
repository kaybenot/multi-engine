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


## Global illumination (GI)

Without GI the ambient light comes from the sky (or the `AmbientLight`) the same everywhere: a room's inside glows blue like the yard, and a red wall does not tint the floor. With GI bounced light comes from **probes** around the camera, every frame, without baking, so it works with a moving sun, lamps and a changing scene.

**How to turn it on:** the map's environment (a Volume, an environment profile) → **Global Illumination → Enabled**. *Intensity* multiplies the bounced light, *Sky Occlusion* says how much the sky in reflections is dimmed where the probes see little of it (indoors). Quality per quality level: *Quality → Global illumination* (0 off, 1 low, 2 medium, 3 high).

**How it works:**

1. Around the camera there are 2-4 grids of probes (16 × 12 × 16 each, 1 / 3 / 9 / 27 m apart — reaching about 430 m; 1.5 / 4.5 m on low quality). They follow the camera in steps of whole cells; new probes at the edge fade in (for their first updates the next, coarser grid lights the place), so nothing jumps while moving.
2. The scene becomes voxels (color + occupancy) in matching layers around the camera — from the meshes' triangles (vertex colors × the model's color) and the terrains' height maps, one layer per frame in turn — and a field of the distance to the nearest obstacle.
3. Every frame a few hundred probes send rays (32 / 32 / 64 per probe) through the distance field. A hit: the surface's color × (the sun with its shadow + the probes' light there, i.e. more bounces over time). A miss: the sky.
4. A probe remembers the light from every direction and how far it sees; a material blends the 8 nearest probes with weights (the normal's direction, visibility — which keeps light from passing through walls). A probe inside a wall moves to a free spot or switches off.
5. GTAO still darkens creases, SSR still reflects what is on screen.

It works with every material (Shader Graph, terrain, water, lit effects) without changes to projects.

**Cost** (RTX 3070, 1080p, high quality): 0.5-1.2 ms of GPU time per frame including the voxelization and the probe updates (measurements: `docs/design/shadows-gi-benchmark.md`); about 30 MB of memory. Medium and low quality: fewer layers, rays and probes per frame. Big dense meshes become their bounding box on the farther layers.

**Limitations:**

- Skinned characters do not bounce light (their shape changes every frame), but they receive it.
- The bounced color comes from vertex colors and the model's color, not from material textures; emission does not light through GI.
- Point, spot and area lights do not enter GI (only the sun and the sky).
- Objects thinner than half a voxel of the nearest layer (12 cm on high quality) may let probe light through; make building walls thicker.
- A moving object shows up in GI after a few frames (the layers are rebuilt in turn); after a map change GI settles within ~0.2 s.

**Common problems:**

| Symptom | What to do |
|---|---|
| Light leaks into a closed room | thicker walls (≥ 0.3 m), check that a wall is one solid piece without gaps |
| Blotches / "bubbles" of light on walls | higher GI quality (more rays); a very bright material in very dark surroundings is noisier |
| Too dark indoors | *Intensity* above 1, extra lamps (lamps do not enter GI), brighter walls |
| Too bright sky reflections in a room | *Sky Occlusion* = 1 |
| Bounced color "lags" under a fast day cycle | GI catches up with changes in ~0.3-1 s; with a very fast sun it shows — the price of not baking |

| Graphics tier | GI |
|---|---|
| Full | as the quality level says |
| Compat (Vulkan 1.1+) | at most low quality (2 probe layers 1.5 m apart, 32 rays, 256 probes per frame) |
| WebGPU | like Compat |

## Graphics tiers

| Feature | Full | Compat (Vulkan 1.1+) | WebGPU |
|---|---|---|---|
| Cascades fitted to the depth, staggered updates, sun step | yes | yes (at most 2 cascades) | yes (at most 2 cascades) |
| Contact shadows | yes | yes (they turn on the prepass Compat otherwise skips) | yes |
| PCSS, local light atlas | yes | yes | yes |
