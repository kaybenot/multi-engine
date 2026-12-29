# Shadows and global illumination

How the engine draws the shadows of the sun and of local lights and the indirect light (SSGI), how to set them up, what they cost and how to fix the usual problems. Technical details and measurements: `docs/design/shadows-gi.md` and `docs/design/shadows-gi-benchmark.md`, `docs/design/ssgi.md`, `docs/design/ssgi-benchmark.md` and `docs/design/surface-cache-gi.md` in the engine's repository.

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
- **Light sources**: where every surface takes the light of its surroundings from. Blue: the sky or the `AmbientLight`; green: light of its own that the object brings along; orange stripes: marked for baking, but not baked yet.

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

## Choosing a global illumination method

Light that bounces from surface to surface can be found in several ways, and none is the best everywhere. A map can use any of them, and other cards and players can get another one on the same map.

| Method | Strong at | Weak at | Runs on |
|---|---|---|---|
| **Baked** ([lightmaps](package:me.lightmaps), [light probes](package:me.lightprobes)) | costs almost nothing in the game, no noise, any number of bounces | nothing may move; baking takes time | every card, browsers |
| **Screen Space** ([SSGI](#indirect-light-ssgi)) | small shapes, contact; no preparation | knows only what is on screen, unless [Live Light](package:me.livelight) is in the project | every card, browsers |
| **Surface Cache** ([below](#surface-cache-gi)) | light from everywhere, calm picture, few rays | things smaller than a patch only from the screen; follows changes in about a second | desktop cards, faster with ray tracing |
| **Ray Traced**, experimental ([Live Light](#live-light-ray-tracing)) | small shapes, characters give light back, reflections | not finished: dark halls too dark, light that shifts slowly; needs ray tracing | cards with ray tracing |

Where to start:

- **Nothing moves, or phones and browsers matter**: bake, with SSGI for moving things.
- **Rooms, doors, a day cycle, generated or changing worlds**: Surface Cache.
- **Strong cards, many characters, polished surfaces**: Surface Cache as well. Ray Traced is made for this, but is still experimental.
- **Mostly open country**: SSGI is often enough.

**How to choose.** Turn on the effects you want on the map: with several of them on, the first of Ray Traced, Surface Cache and Screen Space that the player's card can do runs. Leave Live Light off if you do not want the experimental one. Or name one: the map's environment → **Global Illumination → Method**. Where the card or the quality level cannot do the named one, the next simpler one runs: Ray Traced, Surface Cache, Screen Space, bake.

A quality level can name another method (*Project Settings → Quality → Global illumination*), and so can the player:

```csharp
// the game's graphics menu; null: as the quality level and the map say
GraphicsSettings.GlobalIllumination = GlobalIlluminationMethod.SurfaceCache;
```

Both only change how a map is lit. A map without any global illumination stays without.

## Indirect light (SSGI)

Without SSGI the diffuse light of the surroundings comes from the sky (or the `AmbientLight`) the same everywhere, darkened only by ambient occlusion (GTAO): a room's inside glows blue like the yard, and a red wall does not tint the floor. **SSGI** (screen-space global illumination) works out every frame the light bounced off what **is on screen**: a sunlit patch on the floor lights the walls, a red wall tints the floor, an interior is darker than the yard, a glowing material lights its surroundings. No baking — it follows a moving sun, lamps and changes to the scene.

**How to turn it on:** the map's environment (a Volume, an environment profile) → **Screen Space GI → Enabled**. Quality per quality level: *Project Settings → Quality → Screen space GI* (Off / Low / Medium / High / Ultra). A player can change it while playing: `GraphicsSettings.ScreenSpaceGI = ScreenSpaceGIQuality.Medium` (null = the quality level's). While SSGI runs it **replaces Ambient Occlusion** (GTAO does not run — the occlusion comes from SSGI).

| Setting (Screen Space GI effect) | What it does |
|---|---|
| Intensity | multiplies the whole indirect light |
| Radius (m) | how far a pixel looks closely (thin objects, corners, creases); beyond it a few samples up to the screen's edge occlude like a horizon. Larger: farther bounces, more noise |
| Thickness (m) | how thick objects within the radius are assumed to be: light passes behind thinner ones (posts, trunks, characters) |
| Bounce | 0..1: the light from the screen (and every further bounce, as the frame's history holds SSGI already). 1 = physical; lower when closed bright rooms get too bright |
| Sky Intensity | the sky / `AmbientLight` in the directions where nothing is on screen |

**How it works (in short):** at ¼ resolution (½ on Ultra), 1-2 directions on the screen per pixel; along each a few depth samples. Every sample covers part of the hemisphere above the pixel (a mask of 32 sectors with a constant thickness) and gives it its light from the previous frame. Directions nothing covers get the sky only where the sky really is on screen in that direction (or at the edge of the screen on that side); what is hidden behind something gets the light of what the screen does show. Directions the screen cannot show (they leave the view — e.g. a ceiling above the camera) get the sky in the proportion in which the view is open: none in a closed room. The result is averaged over frames (with the history rejected on movement and freshly uncovered places), filtered in space and stored as spherical harmonics that a material evaluates for its own normal — normal maps included.

**What uses it:** lit Shader Graph materials, the default material, terrains and alpha-clipped objects — with no changes to projects. Transparent materials (glass, smoke) and lit particles get it more coarsely, from the lit surfaces around them, so a window pane in the shade does not reflect the open sky; the fog takes the same light, so dark rooms do not fill with a bright haze. This works with every live method, and costs nothing in views without them. **Not** (they keep the sky / `AmbientLight`): the water surface, clouds, and fog and transparent materials on the Compat tier and in browsers. The Shader Graph / VFX Graph node **Indirect Light** gives this light to custom lighting.

**Cost** (RTX 3070, 2560×1440; measurements in `docs/design/ssgi-benchmark.md`): Low +0.8 ms, Medium +1.0 ms, High +1.3 ms, Ultra +4.8 ms of GPU time per frame (net — GTAO does not run then); CPU +0.02-0.05 ms. About 80 MB of memory per view on Ultra, less on the other levels (the depth pyramid, the color history with mips, the SSGI history). In a forest with alpha-clipped leaves add ~0.2 ms (the leaves go into the prepass).

**Limitations (screen space by definition) and how to live with them:**

- **With the package [Live Light](package:me.livelight) in the project** SSGI asks rays for the light that is not on screen: a few of them every frame keep a grid of probes around the camera (up to 32 m away). Nothing has to be turned on for it (the *Live Light* effect stays off), and the light stays the same when you turn away from a bright court. It works on desktop cards, faster with ray tracing units. Leaves and cloth take their light from the same grid. So does the light that shines through them (material type *Leaves*, *Translucency*), also with the surface cache and ray traced light: a curtain in front of a sunlit yard glows. The next point is about projects and devices without it.
- SSGI knows only what is on screen (and was in the previous frame). Light from something outside the view (a sunlit wall behind the camera) does not arrive; turning the camera towards it adds it within a few frames. Directions outside the view get the sky in the proportion in which the view is open — dark in a closed room, the sky in the open. If a map needs light from behind the camera, bake it (light probes, lightmaps) or choose the surface cache or ray traced light.
- A cave: dark deep inside as long as its walls are on screen. When the camera looks only at the bright mouth from the dark inside, some sky light comes back (the screen shows mostly the bright mouth).
- The first frame after a camera cut / map change looks as without SSGI; the result settles within ~30 frames. When the light changes (a lamp, a window, something passing by) the bounced light follows within about half a second: it goes through the previous frame's image.
- A small, very bright glowing object lights a dark room about as strongly as it should, but its light comes in slowly (few samples hit it) and only from the side the camera sees — for a lamp that matters, add a point light and keep the emission for the look.
- A moving object bounces light with last frame's position; on fast camera turns freshly uncovered places have less bounced light for a few frames.

**Common problems:**

| Symptom | What to do |
|---|---|
| A closed bright room too bright | *Bounce* below 1 (e.g. 0.7) |
| Blotches / noise on walls | higher quality (High: two directions per pixel; Ultra: at twice the resolution in each axis) |
| Too dark behind thin posts / characters | a smaller *Thickness* |
| Light "leaks" behind thick walls | a larger *Thickness* |
| Too dark indoors | *Intensity* > 1, lamps (local lights work independently of SSGI) |

Debug views (Scene view → draw mode): *Screen-space GI: indirect light* (the indirect light alone), *accumulated, unfiltered*, *raw trace*, *visibility (AO)*, *history length* (red: freshly uncovered).

## Ambient occlusion

Ambient occlusion darkens the light of the surroundings where things are close to each other: under a chair, in the folds of a curtain, where a wall meets the floor. It does not touch the light of the sun and lamps.

**How to turn it on:** the map's environment → **Ambient Occlusion** (*Intensity*, *Radius*), and *Project Settings → Quality → Ambient occlusion* (off on Low). A player can change it while playing: `GraphicsSettings.AmbientOcclusion = true` (null = the quality level's).

| Light from the surroundings | What ambient occlusion does |
|---|---|
| sky, lightmaps, light probes | everything within *Radius* |
| surface cache, ray traced light | only what is smaller than they can tell apart: near the camera up to about 75 cm with the surface cache, a few tens of centimetres with ray traced light. This is where their fine shading comes from |
| screen space (SSGI) | nothing: SSGI works out its own occlusion, so the switch changes nothing |

## Surface cache GI

The surfaces in view are covered with patches, about 48 pixels wide on Medium. Each keeps the light that reaches it from all sides, and a few rays per patch and frame keep it up to date. Pixels only look at the patches around them. So light also comes from the wall behind the camera and through a door that just opened, and the picture stays calm, because a patch remembers many frames. It is part of the package [Live Light](package:me.livelight).

**How to turn it on:** the map's environment → **Surface Cache GI → Enabled**, or **Global Illumination → Method**. Quality per quality level: *Project Settings → Quality → Surface cache*. The levels *Low* and *Medium* start with *Very low* and *Low*, *High* and *Ultra* with *Medium*: the finer ones add little and take much longer. In the game: `GraphicsSettings.SurfaceCache`, and `GraphicsSettings.SurfaceCacheSupported` says whether the card can.

| Setting | What it does |
|---|---|
| Intensity | multiplies the light from the surroundings |
| Range (m) | how far rays reach, and how far around the camera objects count. Smaller: less work in big maps |
| Bounce | the light surfaces give back; below 1 when closed bright rooms get too bright |
| Patch Size (m) | the smallest patches, near the camera. Smaller: finer light and more to compute |
| Settle Frames | how many frames a patch averages at least; while its light stays the same it averages longer. Fewer: follows changes faster; more: calmer |
| Small Detail | how much things smaller than a patch shade what is next to them (looked up on the screen) |

**To make it cheaper (or finer),** every number of a quality can be set on its own, per quality level (*Project Settings → Quality*) or by the game for the player. 0 leaves it to the quality:

| Setting | In the game: `GraphicsSettings.` | Very low | Low | Medium | High | Very high |
|---|---|---|---|---|---|---|
| Surface cache new light (over how many frames it is worked out) | `SurfaceCacheFrames` | 2 | 1 | 1 | 1 | 1 |
| Surface cache resolution | `SurfaceCacheResolution` | an eighth | an eighth | a quarter | a quarter | half |
| Surface cache patch size (pixels of a 1080p picture) | `SurfaceCachePatchPixels` | 48 | 48 | 48 | 32 | 16 |
| Surface cache rays, of a patch per frame | `SurfaceCacheRays` | 8 | 8 | 8 | 12 | 24 |
| Surface cache rays per frame, at most | `SurfaceCacheFrameRays` | 32,000 | 32,000 | 32,000 | 64,000 | 160,000 |

The resolution saves the most, and new light over two frames: half of the work each, and light follows a lamp that is switched or a door that opens half as fast. Patches larger than those of Medium, or fewer rays, save next to nothing on a fast graphics card: it waits for the longest rays, however many there are. The rays per frame bound the cost while the camera turns.

Projects saved with 0.10 or older keep their look: what was called Very low is now Medium, Low is High, High is Very high.

Good to know:

- For the first moments on a map SSGI runs, until what the rays need is built. On cards without ray tracing the engine builds it itself, and animated characters do not give light back there.
- After a change most of the light follows within a second.
- Light through very small gaps (a keyhole, blinds) is blurred over a patch.

## Live light (ray tracing)

> **Experimental.** Ray traced light is not finished. Known faults: halls that get their light through a small opening come out up to about a stop too dark, their light shifts slowly in soft patches with the camera at rest, and leaves flicker while the camera turns. For a game choose the [surface cache](#surface-cache-gi); use ray traced light to try it out.

SSGI knows only what is on screen. On graphics cards with ray tracing the package [Live Light](package:me.livelight) finds the light with rays instead: from the sunlit wall behind the camera, through a door that just opened, from a lamp around the corner. Smooth surfaces also reflect what is not on screen.

**How to turn it on:** the map's environment → **Live Light → Enabled**. Quality per quality level: *Project Settings → Quality → Live light (experimental)* (off on Low). In the game: `GraphicsSettings.LiveLight`, and `GraphicsSettings.LiveLightSupported` says whether the card can.

It is an addition for strong cards. What each player sees:

| The player's card | Light from the surroundings | Reflections |
|---|---|---|
| with ray tracing, live light on | rays; the same, coarser, for glass, particles, fog | the screen, then rays, then probes |
| any other desktop card, surface cache on | patches with rays; the same, coarser, for glass, particles, fog | the screen, then reflection probes |
| any other | lightmaps and light probes where baked, SSGI for what is near | the screen, then reflection probes |
| weak (SSGI off) | lightmaps and light probes where baked, else the sky | reflection probes, the sky |

## Light modes and what gets baked

Lights and objects say what a bake of the scene's light does with them. [Lightmaps](package:me.lightmaps) (**Tools > Lightmaps**) hold the baked light of what stands still, [Light Probes](package:me.lightprobes) that of everything that moves and of still things without a lightmap. Until something is baked, every light works as *Live*.

Every light (`DirectionalLight`, `PointLight`, `SpotLight`, `AreaLight`) has a **Mode**:

| Mode | With baked light | For |
|---|---|---|
| **Live** (default) | drawn every frame, bounces through SSGI | lights that move, blink or are switched |
| **Mixed** | drawn every frame with its shadows; its bounced light is baked, and so are its shadows beyond the shadow distance | a sun or a main lamp that stands still |
| **Baked** | all of it is in the bake and it costs nothing in the game. Where no light probes stand, it lights nothing that moves | many small lamps that never change |

Worlds that are generated or changed while playing get theirs in the game: a [Light Probe Field](package:me.lightprobes) keeps probes around the cameras up to date.

What gets baked: every entity marked **Static** that has a model. To change that for one entity, add the component **Light Baking**:

- **Mode**: *Lightmap* (as without the component), *Light probes* (it shadows and bounces light, but gets no lightmap: small or finely shaped things), *Excluded* (the bake does not see it).
- **Resolution**: times the lightmap texels per meter. 2 is twice as fine each way, 0.5 half.

A model with *Cast shadows* off casts none in the bake either: the light of lamps and the sun goes through it, so a lamp may stand inside the glass of its lantern.

The **Light sources** view shows what is marked. How the sources work together: `docs/design/base-light.md` in the engine's repository.

## Reflections of the surroundings

Every surface reflects its surroundings: non-metals weakly when seen head-on (about 4%) and more and more at grazing angles, metals in the metal's color. Smoothness decides how sharp the reflection is. The engine builds it in layers:

1. **Screen Space Reflections** (map environment → *Screen Space Reflections*): what is on screen — sharp on smooth surfaces, more and more blurred on rough ones (from *Min Smoothness* on, 0.2 by default). It cannot show what is not in the view (e.g. things behind the camera, or a sign above the edge of the screen): that comes from the reflection probes below, so put one where a wet street has bright signs. Quality per quality level: *Project Settings → Quality → Screen space reflections* (Off / Low / Medium / High / Ultra), for the player `GraphicsSettings.ScreenSpaceReflections = ScreenSpaceReflectionsQuality.Low`. Low (a quarter of the resolution) makes the edges of mirrors and puddles coarser, Ultra (the full resolution) sharper; rough surfaces look alike on all of them. On an RTX 3070 at 1440p a wet street took about 0.6 ms on Low, 1 on High and 3.8 on Ultra.
2. **Reflection probes** (below): in the boxes you place, what is around them, wherever the camera looks.
3. **The surroundings from SSGI** (with *Screen Space GI* on): where the surroundings are closed (a room), the reflection has their light and color from the reflection direction (blurred, without detail), not the sky.
4. **The sky** (the sky's cubemap, blurred by roughness): where the surroundings are open, and without SSGI.

Each layer covers the ones after it, so no light is counted twice.

### Reflection probes

Without a probe, interiors reflect the sky (with SSGI on or where [light probes](package:me.lightprobes) stand, a blur in the light of the room). A **Reflection Probe** remembers what is around one place and shows it in everything shiny inside its box.

1. **Entity → Reflection Probe**, put it in the middle of the room.
2. Set **Size** to the size of the room, up to the walls: reflections are stretched to the box, so walls and windows appear where they are. For an L-shaped room use two probes.
3. If furniture stands in the middle, move **Capture Offset** to a free place.
4. Mark walls and furniture that never move as **Static** and press **Bake** (or **Bake All** for every probe of the scene). Without any Static entity everything in the scene is in the picture.

| Mode | When the picture is taken | Cost in the game |
|---|---|---|
| **Baked** (default) | in the editor, into `Assets/Lighting/<scene>` | only reading it |
| **On demand** | when the probe is first seen, when it moves, and when code asks | six small pictures of the scene, spread over frames |
| **Live** | again and again; animated models and effects are in it | a small picture of the scene every frame |

```csharp
// client: the power is back, the room looks different now
ref var probe = ref world.Get<ReflectionProbe>(room);
probe.RequestRefresh();
```

- **Blend Distance**: how far outside the box the probe fades into the next one or the sky. Make boxes meet at the door; the transition is then as long as this distance.
- **Priority**: where boxes overlap, the higher one wins; at the same priority the smaller box does (a mirror hall in a big hall needs no priority).
- **Brightness Adaptation**: a dark corner reflects less than the middle of the room. The engine needs to know the light of the place for that: [light probes](package:me.lightprobes) tell it, or SSGI, which can only darken.
- **Box Projection** off: outdoors, where there are no walls to stretch the picture to.
- The sky is not in the picture. Windows show the sky of now, also at another time of day than the bake.

*Project Settings → Quality* sets the sharpness (**Reflection probes**: 128 pixels a side by default, 1 MB of graphics memory per probe near the camera) and how much is drawn per frame (**Probe sides per frame**; 0: only baked probes).

**What the modes cost.** A baked probe is only a texture: nothing is drawn for it. *On demand* costs a few frames, then it is as cheap as a baked one. *Live* never stops: every frame one side is drawn (more with a higher *Probe sides per frame*), and that is a small view of the scene with its own shadows. In a room it is a fraction of a millisecond. In a city with tens of thousands of objects in sight it can be several milliseconds of the processor's time. The number of Live probes does not change that, they take turns; it only makes each one follow more slowly (8 probes at one side per frame: a new picture every 48 frames). So use *Live* for a room whose light keeps changing, and *On demand* with `RequestRefresh()` when something changes now and then. A Live picture leaves out things smaller than one of its pixels.

| Symptom | What to do |
|---|---|
| A wall is reflected in the wrong place | the box is not the size of the room: its sides belong on the walls |
| Something big and close fills the reflection | *Capture Offset*: the picture is taken inside or right next to furniture |
| A lamp was switched and the reflection did not change | mode *On demand* and `RequestRefresh()`, or *Live* |
| Mirrors are blurred | a higher *Reflection probes* quality, then bake again; SSR for what is on screen |

## Graphics tiers

| Feature | Full | Compat (Vulkan 1.1+) | WebGPU |
|---|---|---|---|
| Cascades fitted to the depth, staggered updates, sun step | yes | yes (at most 2 cascades) | yes (at most 2 cascades) |
| Contact shadows | yes | yes (they turn on the prepass Compat otherwise skips) | yes |
| PCSS, local light atlas | yes | yes | yes |
| Indirect light (SSGI) | yes (Low / Medium / High) | at most Medium | at most Medium |
| Surface cache GI | yes | no: SSGI | no: SSGI |
| Live light | with ray tracing | no: SSGI | no: SSGI |
