# Universal Render Pipeline

The engine's default render pipeline, used by game clients and the editor:

- **clustered forward lighting**: thousands of point, spot and area lights, each pixel shaded only by the lights of its cluster; with the [Deferred Rendering](package:me.render.deferred) package, the render path *Deferred* lights the lit opaque materials from a G-buffer instead (same clusters, same shadows, same look);
- **shadows**: cascaded shadow maps for the sun, an atlas for local lights, hardware PCF or PCSS soft shadows, caching of static shadows;
- **materials and shader graphs** ([Shader Graph](package:me.shadergraph)), instanced drawing, transparent objects sorted back to front;
- **GPU skinning**: skinned models posed by the [Animation](package:me.animation) package are deformed once per frame by the *Skinning* compute pass; shadows and renderer features draw the result like any mesh; [blend shapes](package:me.rendering) are added in the same pass, only those with a weight and only where they move the mesh;
- a **render graph** ([Graphics](package:me.graphics)) built every frame, and **renderer features** that add passes to it.

## The frame and its injection points

Every frame the pipeline describes its passes to a render graph. Between them are **injection points** where renderer features add their own passes:

```text
BeforeRendering
BeforeShadows        | Shadows      (cascades of the sun, atlas of local lights)
AfterShadows         | Sky        (lookup tables, cubemap, harmonics, aerial perspective)
                     | Cloud Shadows, Cloud Ambient, Clouds
                     | Water Spectrum, Water Waves, Water Slopes
BeforeOpaque         | Depth Prepass, GTAO, SSR, SSGI (when on; with the render path Deferred the G-Buffer comes before GTAO)
                     | Deferred: G-Buffer (unless drawn above), Deferred Lighting  (package me.render.deferred)
                     | Opaque       (clears the camera targets unless a feature drew first)
                     | MSAA: Far Depth, Sky + Clouds into the background, Resolve
                     | Sky, Clouds (apply), Water, GI Volume, Fog Inject + Integrate (volumetric fog)
                     | Aerial Perspective (apply), Fog / Underwater
AfterOpaque          | Grid         (editor only)
BeforeTransparent    | Transparent  (back to front)
AfterTransparent
BeforePostProcessing | Light Shafts, TAA, Depth Of Field, Motion Blur, Lens Flares
                     | Exposure, Bloom, Color Grading LUT, Uber Post (HDR -> the screen)
AfterPostProcessing
AfterRendering       | Encode sRGB  (when features ran after post-processing)
```

The graph then does the Vulkan work: barriers, temporary textures (sharing memory when their lifetimes don't overlap) and culling of passes whose output nobody uses. Window → Analysis → Frame Debugger shows the result: every pass, its textures and GPU time.

## HDR and post-processing

The scene is drawn into a **half-float, linear, pre-exposed** camera color: every light is multiplied by the exposure the frame is expected to have, so the sun's 100000 lux fit in 16-bit floats and precision is where the image is. **Post-processing** then runs as a few passes of the render graph, between the *BeforePostProcessing* and *AfterPostProcessing* injection points:

| Pass | What it does |
|---|---|
| Exposure Histogram, Exposure | Automatic exposure: a histogram of the image's EV100 (center weighted or average), the average between two percentiles, eased towards from the last frame. Read back by the CPU a couple of frames later for the next frames' pre-exposure. Fixed modes skip the histogram. |
| Bloom Prefilter / Down / Up | A chain of textures from half (or quarter) resolution down to a few pixels and back up: soft threshold, 13-tap filtering, tent upsampling. Close to the edge of the picture (a fifth of its height) things far brighter than white glow less and less, so that the glow of a sign one walks past goes slowly and not in the few frames it needs to leave the picture; a bright sky glows the same everywhere. |
| Color Grading LUT | White balance, contrast, lift / gamma / gain, shadows / midtones / highlights, split toning, hue and saturation and the tonemapper, baked into a lookup table (16³, 32³ or 64³, in ARRI LogC). Only when a value changed. |
| Uber Post | One full-screen pass: lens distortion, chromatic aberration, exposure, bloom and lens dirt, vignette, the LUT, film grain, sRGB encoding with dithering. |

What they do comes from the camera's **volumes** ([Volumes](package:me.rendering/volumes)); what they may cost from the **quality level** (Project Settings → Quality). Without volumes the image is neutral: a fixed exposure that shows the default sun as before, no tonemapping.

Renderer features before post-processing see the HDR image (values above 1, pre-exposed); after it, the graded image, linear 0..1. In shaders, `meFrame.exposure.x` is the pre-exposure and `meExposed(nits)` turns a physical luminance into the image's scale; emission and unlit colors are not exposed (an emission of 1 shows as white at any exposure).

## Reflection probes

**Entity → Reflection Probe** adds a box in which shiny surfaces reflect what is around it: a room indoors, a yard, a cave. Setting one up, baking and the modes: the manual's *Shadows and global illumination*.

| Pass | What it does |
|---|---|
| Reflection Probe Side | One side of one probe, drawn as a small view of the scene (as many per frame as *Quality → Probe sides per frame*), into a cube of its own. |
| Reflection Probe Filter | After the sixth side: the cube filtered for every roughness (GGX) into the array of all probes. |

The probes of a pixel come from the light clusters, so there can be many in sight, and they work in forward, deferred, on transparent materials, terrain and water. For tools: `SceneRenderer::bakeReflectionProbe`, `reflectionProbeStats`. For AI assistants: `reflection_probes_bake`. Design: `docs/design/reflection-probes.md` in the engine's repository.

## Decals

A [Decal](api:Decal) changes the surfaces in its box before they are lit, so it works in forward, deferred, with MSAA, on terrain and on transparent materials, and costs no extra draw calls. How to use them: the manual's [Decals](decals.md).

The shader finds the decals of a pixel through the light clusters. The maps of their materials are copied into one texture array (pass-free: a few compute dispatches when a material comes into sight), so any number of materials needs one texture. *Quality → Decals* and *Decal resolution* set how many are shown and how sharp they are. A shader of a package that lights its own surfaces calls `meApplyDecals` (`lib/me_decals.slang`) between filling `MESurface` and lighting it. For tools: `SceneRenderer::decalStats`. Design: `docs/design/decals.md` in the engine's repository.

## Sky, ambient light and reflections

The **Visual Environment** volume effect picks the sky: *None* (the camera's background color), *Gradient* (three colors), *Cubemap* (an equirectangular panorama texture; its intensity in nits) or *Physically Based* (an Earth-like atmosphere after Hillaire 2020). Every frame, before the opaque pass:

| Pass | What it does |
|---|---|
| Sky Transmittance, Sky Multiple Scattering | Lookup tables of the atmosphere (256x64, 32x32). Only when its parameters change. |
| Sky View | The sky's light around the camera (192x108), from the sun's direction and the camera's altitude (world y = 0 is sea level). |
| Sky Cubemap | The sky as a 128² cubemap, a few faces per frame (Quality → sky update frames), prefiltered for rough reflections (GGX, one roughness per mip). |
| Sky Harmonics | The ambient light: the cubemap as L2 spherical harmonics. |
| Aerial Perspective | The air in front of things: in-scattering and transmittance in 32 slices of the view up to 32 km. It does not know what is in the shade, so it leaves out the first 100 m, gradually: rooms get no veil. For air that lamps and shadows shape, use volumetric fog. |

After the opaque pass, **Sky** draws it where nothing was drawn and **Aerial Perspective (apply)** hazes what was; transparent materials apply the air themselves. With *Ambient From Sky* on, materials get their ambient light (`meAmbient`) and reflections (`meReflection`) from the sky instead of the AmbientLight component, and the physically based sky colors the sun's light by how much atmosphere it crosses (redder and dimmer at sunset; `Sky::sunTransmittance` on the CPU). Materials see the sky through set 0, bindings 10–13 (`me_lighting.slang`).

Cubemap skies take HDR panoramas (`.hdr`, equirectangular: twice as wide as high) and ordinary pictures; *Intensity* is the brightness of a texel of value 1 in nits. Ambient light and reflections average the panorama, so a small sun or lamp in it counts with all of its light (up to 60 million nits). Shadows still come from lights: add a Directional Light where the panorama has its sun.

## Light shafts and lens flares

Two effects of volumes ([what they show](package:me.rendering/volumes)) that work on the linear, pre-exposed picture:

| Pass | What it does |
|---|---|
| Light Shafts: Sky, Blur | A quarter of the size in each direction: what shows the sky (times what the clouds let through), then three passes of 8 taps towards the sun, 512 taps in effect. Skipped where the volumetric fog is drawn, with the sun behind the camera and for orthographic cameras. |
| Light Shafts | Adds the sunlight the air in front of a pixel scatters, before temporal anti-aliasing. |
| Lens Flare: Visibility | How much of every light is seen: 48 depth taps over its disk, times the clouds for the sun. No history and no reading back to the CPU, so a cut shows the right flare in its first frame. |
| Lens Flares, Apply | The elements of the looks as rectangles into a texture of half the size, one draw per texture, then added to the picture: after everything that blurs it, before exposure and bloom. |

Nothing is kept from frame to frame, so render textures and split screens have their own. A camera without post-processing (*Camera → Quality*) has neither. Design: `docs/design/lens-flares.md` in the engine repository.

## Patterns of lights

A texture used as the [cookie of a light](package:me.rendering) in a view becomes a layer of the array the maps of decals are in (set 0, binding 30), so a pixel reads the pattern of any light without a texture more: a browser's shader has room for 16. Its size is *Quality → Decal resolution*. Layers are filled before the view is drawn, when a light first uses a texture and when the texture is imported anew; render textures work too (a projector showing what a camera sees) and are copied for every view.

`meSampleLight` applies a light's pattern, `meMainLightPattern(positionWS)` is the main light's (`me_lightpatterns.slang`). Design: `docs/design/light-patterns.md` in the engine repository.

## Glass

What shows through [glass materials](package:me.shadergraph) is a copy of the picture, taken before the glass is drawn, with blurred mips for frosted glass.

| Pass | What it does |
|---|---|
| Scene Behind Glass | Color and depth so far, and their mips. Before the nearest glass objects, at most *Quality → Glass layers* times a frame; none without glass in sight. |

With 0 layers and in pictures of reflection probes glass shows the sky and the probes. Types of materials (skin, leaves, clear coat, cloth, glass) are drawn with the forward shader in both lighting paths. Design: `docs/design/material-types.md` in the engine repository.

## Clouds

**Volumetric Clouds** (physically based sky only; quality level *clouds* 1–3) are a layer between two spheres around the planet (*Bottom Altitude*, *Thickness*). Their shape comes from tileable 3D noise generated at startup (Perlin-Worley and Worley, 64³ and 32³) and a weather map - a texture (r = coverage, g = type: stratus .. cumulus) or procedural noise thresholded by *Coverage* - moved by the wind. The passes:

| Pass | What it does |
|---|---|
| Cloud Shadows | A 256² map around the camera (8 km): how much sunlight gets through the clouds. Materials and the volumetric fog read it (`meCloudShadow`). |
| Cloud Ambient | 64 directions through the clouds: the sky's ambient light and reflections are dimmed by them and get their light (an overcast day is grey, not blue). |
| Clouds | Ray-marched at a quarter (quality 1) or half resolution, 32–64 steps, a different start offset every frame blended with the reprojected last frames. Lit by the sun (a short march towards it, Beer + powder, two-lobe phase) and the sky; hazed by the aerial perspective. |
| Clouds (apply) | On the sky (after its background, before the aerial perspective and the fog), with the **Cloud Layer** behind them. |

The **Cloud Layer** is a cheap 2D layer at an altitude (procedural or from a texture), for any sky; on quality level 0 it is the only cloud drawn. Clouds move with `SceneView.time`: give every client the same time and they see the same sky.

## Water

Water surfaces of package [me.water](package:me.water) (oceans, lakes, rivers) are drawn after the sky and the clouds:

| Pass | What it does |
|---|---|
| Water Spectrum, Water Waves, Water Slopes | For every wave spectrum in view: the amplitudes of the CPU simulation evolved to this time (phases computed in double precision) and transformed (two separable 64-term sums per band) into displacement maps and their slopes. |
| Water Background | A copy of the camera color and depth (what refraction shows). |
| Water | The surfaces: an ocean grid denser near the camera, a grid over each lake / river; reflections, the sun, refraction with absorption and scattering, foam, caustics. Writes depth: aerial perspective, fog and transparent objects come after. |
| Underwater | With the camera under water (checked on the CPU against the same waves): the water in front of everything, instead of the aerial perspective and the fog. |

## Fog

The **Fog** volume effect is an exponential height fog: full density (*Mean Free Path*: the distance that hides ~63%) below *Base Height*, thinning above it, nothing beyond *Max Distance*. Its color is the blurred sky in each direction (times *Tint*) or a constant color in nits. It is computed analytically along every view ray, so it costs one full-screen pass (**Fog**, after the sky and the aerial perspective); transparent materials apply it themselves (`meApplyFog`).

The fog takes the light of the place it is in (`meAirLight`): from light probes, else from what a live GI method found on the surfaces near it (**GI Volume**), else from the sky. Rooms and arcades stay clear, while the air outside glows. Without probes and GI nothing knows that a room is one (`docs/design/fog.md`).

With **Volumetric** on (and the quality level allowing it) the first *Volumetric Distance* meters are a grid of froxels - screen tiles of 8 or 16 pixels x 32–128 depth slices, more of them near the camera:

| Pass | What it does |
|---|---|
| Fog Inject | Every froxel: the fog's density (height fog, *Noise* drifting with the wind, **LocalFogVolume** boxes) and the light it scatters towards the camera - the sun with its shadow map (light shafts), the light of the surroundings, the clustered point / spot / area lights with their shadows - with a Henyey-Greenstein phase (*Anisotropy*). Blended with last frame's froxels (reprojected; *Temporal Blend*), each frame at other places in the cells. Only places in front of what the camera sees give light, so the sun outside does not get through walls. |
| Fog Integrate | Every column of froxels from the camera: in-scattered light and transmittance (energy-conserving integration). |

Beyond the grid the analytic fog continues. The passes use the scene's frame set (set 0, compute too) and a set of their own (set 1); the integrated volume is frame set binding 14 (`me_fog.slang`). **LocalFogVolume** (Entity → Volume → Local Fog Volume) adds a box of fog with its own color, density, soft edges and noise; it needs the global fog on and volumetric.

## Screen-space effects

| Effect (volume) | How |
|---|---|
| Ambient Occlusion | **Depth Prepass** (opaque objects with their own vertex stage, writing depth and normals), then **GTAO** at half resolution (two slices, six steps per side) and a depth-aware blur. Materials multiply their ambient light by it (and their direct light by *Direct Lighting Strength*). Not beside SSGI; beside the light of an extension (surface cache, live light) only up to the size it knows by itself (`ExtensionTracing::detail`). Design: `docs/design/ambient-occlusion.md`. |
| Screen Space Reflections | The same prepass; rays at half resolution (Low a quarter, Ultra all of it: `ssrQuality`), clipped to the screen, marched against the depth (a hit: the ray crossing behind a surface, bisection, a thickness test); the result is where the ray hit in last frame's image and how wide a cone is there. Materials from *Min Smoothness* on (0.2 by default) read last frame's image (the color history with mips, binding 24) at the mip of their roughness — sharp on smooth surfaces, blurred on rough ones. Surfaces rougher than that get no rays, so a higher *Min Smoothness* also costs less, and the rays of rough surfaces are spread over everything they reflect and averaged over the surface and over frames (the passes *Reflected Light* and *Reflected Light Filter*): soft reflections of the right strength (design: `docs/design/reflections.md`). Deferred reads the roughness from the G-buffer. In Clustered Forward the opaque surfaces write it into the alpha of the HDR color, and the next frame's reflections use it (the passes *Surface Smoothness* and *Normals and Smoothness*): a surface that just came into view has none for a frame. A shader of your own that writes 1 there gets a mirror's rays, which fade out between smoothness 0.5 and 0.3; `meOpaqueAlpha(smoothness)` gives it the rest. Water traces its own reflections against the image behind it. |
| Depth Of Field | After TAA: *Gaussian* (near / far ranges, a soft blur, the cheaper one: glints become a faint haze) or *Bokeh* (a thin lens: focus distance, aperture, focal length; glints become even discs). At half resolution, what is blurred in front of the focus and behind it apart from each other, so that sharp things keep their edges; tiles of the picture without blur are skipped. *Max Blur* is the radius in pixels of a picture 1080 pixels high. *Focus: Middle Of The Picture* keeps what is there sharp, like a camera's autofocus; both modes then blur by aperture and focal length. |
| Motion Blur | After depth of field, with every anti-aliasing: the camera's movement and that of objects over the time a film camera's shutter is open (*Intensity* of a frame of *Made For (FPS)*), so it looks the same at every frame rate. What moves is smeared over what is behind it. Design: `docs/design/motion-blur.md`. |

Opaque materials read the occlusion and reflections through frame set bindings 16 and 17; transparent ones do not. Each effect can be switched off per quality level. Below a render scale of 1, TAA upscales; DLSS, FSR and XeSS are packages ([upscaling](upscaling.md)).

## Sun shadows

Before the camera every frame draws the sun's cascades and the tiles of the local light atlas (`ShadowPlanner`, `src/Shadows.cpp`); materials sample them in `me_shadows.slang`. Project Settings → Rendering → Shadows adds (design: `docs/design/shadows-gi.md`, for game developers: the manual's "Shadows and global illumination"):

| Feature | How |
|---|---|
| Cascades fitted to the depth (*Fit cascades to the visible depth*, on by default) | a **Depth Range** pass after the opaque objects: min / max depth and a 64-bin histogram of log depth (`shadowfx.slang`), copied for the CPU and read when the frame slot comes around (2 frames later). The planner splits the cascades by dynamic programming so that the sum of (cascade radius / pixel depth) over the pixels is smallest; sphere radii go in steps of 2^(1/4) with hysteresis and the centers still snap to texels (no shimmering). Without a measurement (first frames, camera cuts): the usual splits. |
| *Cascade updates: Staggered* | cascade 0 every frame, the farther ones in turn; a kept cascade keeps the matrix it was drawn with, and the shader takes the next cascade when a point falls outside the old map. The shadow maps are shared by the renderer's targets: when the target changed, all cascades are drawn. |
| *Sun direction step* | the shadows' sun direction moves in steps (lighting uses the real one) |
| *Contact shadows* | a **Contact Shadows** pass after the prepass (turns it on): a ray marched towards the sun through the depth, the result in binding 20 of the frame set (`meScreenShadow` in `me_lighting.slang`); the sun shadow of opaque materials = min(cascades, contact) |
| Debug views | `SceneRenderer::setShadowDebugView` (editor: Scene view → *Draw mode*): cascades, texel density, this frame's updates, the contact shadow mask |

C#: `GraphicsSettings.ContactShadows`, `CascadeUpdate`, `FitShadowsToDepth`, `SunDirectionStep` (the player's overrides), the quality level's `contactShadowSteps`.

## Screen-space global illumination (SSGI)

The `ScreenSpaceGI` module (`src/ScreenSpaceGI.*`, `shaders/ssgi.slang`; shared screen-space resources in `ScreenEffects`: `shaders/screenpyramid.slang`, `shaders/screenhistory.slang`, `shaders/lib/me_screen.slang`; design: `docs/design/ssgi.md`). The map's environment turns it on (the **Screen Space GI** effect of volumes), quality: `QualityLevel::ssgiQuality` (0 off, 1 Low, 2 Medium, 3 High), the player: `GraphicsSettings.ScreenSpaceGI`. Off, it adds no pass (bindings 21-23 hold placeholders); on, GTAO does not run.

| Pass | What it does |
|---|---|
| Depth Prepass | depth and normals of every opaque object, alpha-clipped ones with their graph's `psShadow` |
| Camera Motion, Object Motion | motion vectors right after the prepass (TAA uses the same ones) |
| Depth Pyramid | linear view depth, mips 0-7 (a texel of mip k = the depth of pixel texel · 2^k), two dispatches |
| SSGI Surfaces | ½ resolution, mips 0-3: what the trace asks about the surface a sample found (its normal, its place in last frame's color and whether that is still valid, whether it moves), worked out once and packed into 8 bytes |
| SSGI Trace | ¼ resolution (½ on Ultra): per pixel 1-2 slices, per side `steps` samples within the radius + 2 far ones (stratified in the logarithm of the distance up to the screen's edge, a new place every frame, evenly spread over neighbors and frames); a 32-sector visibility mask with a thickness, and a sample on the same surface as the previous one, or on one that meets it in a corner, also covers the angles between them (walls and ceilings without gaps); light of the covered sectors from last frame's color history (filtered, mip by distance; holes in the history checked against mip 0's depth), the surface's base light (`meBaseRadiance`: the sky, or what the object brings along) in directions that end in the sky on screen, the average light found in those that end behind something, the base light times the openness past the screen's edge; luminance as spherical harmonics L1 + chroma L0 (YCoCg) |
| SSGI Temporal | reprojection with the motion vectors (a low-resolution texel holds the top-left pixel of its block), rejection by depth and normal, history length per pixel, the luminance's second moment (temporal variance); a 6-frame average of the samples around the pixel notices changes of the light: the history is then scaled to it and counts as shorter; pixels without a history start with the light of the surface around them |
| SSGI Filter | joint bilateral à-trous 3×3 (plane distance, normal, luminance against its noise: 4 σ from the temporal variance or, for a young history, from the filter's taps; at least the taps' average), 4 steps (Low: 3) |
| SSGI Stabilize | the filtered light kept within its noise of last frame's (up to 32 frames): no flicker without temporal anti-aliasing |
| Color History | after the opaque objects and the sky (before water, air, fog, transparent surfaces): the next frame's light source, with mips and the depth in alpha |
| GI Volume | when there is fog or something transparent, for every live method: the light of the surfaces spread over 40 × 24 × 32 cells in front of the camera, which transparent materials, lit particles and the fog take like light probes (Full tier) |

Materials read it through `meIndirectDiffuse(positionWS, normalWS)` (`me_lighting.slang`): a bilateral upsampling of 4 low-resolution texels (depth and normal) and the harmonics evaluated for the material's normal; `meShadeLit` uses it instead of `meAmbient × AO`, with specular occlusion from its visibility. The Shader Graph / VFX Graph node **Indirect Light**. Debug views: `SceneRenderer::setShadowDebugView(SsgiLight | SsgiAccumulated | SsgiRaw | SsgiVisibility | SsgiHistory)`.

## Anti-aliasing and render scale

Chosen per quality level (Project Settings → Quality → Anti-aliasing), and by the player while the game runs with `GraphicsSettings.AntiAliasing` (null: the quality level's):

- **TAA** (temporal): every frame the projection moves by a sub-pixel offset (Halton sequence); motion vectors come from the depth (camera) and from a small pass that draws only the entities that moved since the last frame (`DrawItem::entity`). The resolve blends the frame with the reprojected history (Catmull-Rom fetch, variance clipping in YCoCg, depth-dilated motion, anti-flicker weighting, optional sharpening). Where nothing moves the picture repeats with the offsets, every 8 frames: such pixels keep their history whole, so details thinner than a pixel stand still (design: `docs/design/taa.md`). With a **render scale** below 1 the scene is drawn smaller and TAA reconstructs the full resolution (temporal upscaling). The motion vectors are in the graph as `MotionVectors` for features (motion blur, your own effects).
- **SMAA** (morphological, orthogonal patterns) and **FXAA**: after tonemapping, no history: no ghosting, a little more shimmer.
- **MSAA 2x / 4x / 8x** (multisampling): the opaque objects (and the depth + normals prepass) are rasterized into multisampled color and depth: lighting runs once per pixel, coverage and depth per sample, so geometry edges are smooth and stable from the first frame, without history or ghosting — the natural choice for a forward renderer. Then, before the sky: **MSAA Far Depth** (the farthest sample: wherever any sample sees the sky) → the sky and clouds are drawn into a *Background* image → **MSAA Resolve** averages the samples weighted by 1 / (1 + luminance) (a tonemapped average: a bright highlight doesn't eat the edge), samples that saw nothing take the background, and writes the nearest sample's depth. Everything after (water, aerial perspective, fog, transparents, post-processing) works on one sample per pixel. GTAO and SSR get sample 0 of the prepass (**MSAA Resolve (prepass)**). What MSAA doesn't smooth: shading aliasing (specular highlights, textures), alpha-clipped edges and transparents. The count is clamped to what the GPU supports (largest ≤ the asked one). If a feature at *BeforeOpaque* already drew into the camera targets, that frame goes without MSAA. Costs: memory (×samples for color and depth) and bandwidth; at 1080p 4x is usually cheaper than TAA's quality per millisecond on forward, 8x rarely worth it.
- **None**.

An **upscaler** of a graphics card maker (NVIDIA DLSS, AMD FSR, Intel XeSS: packages, see [upscaling and frame generation](upscaling.md)) takes the place of all of these. Your own: derive from `me::render::Upscaler` (`me/render/Upscaler.h`) and add it to `Upscalers::instance()` from a package; `prepare` makes what the sizes need, `record` turns the jittered color, depth and motion into the full picture.

Renderers that are never given a quality level (thumbnails, previews) use no temporal AA.

## The Compat tier

On older graphics cards (Vulkan 1.1, the Compat tier of [Graphics](package:me.graphics)) the pipeline draws the same scenes and materials and simplifies the expensive effects. The limits are in one place, `SceneRenderer::tierLimits`, and apply whatever the quality level:

| Feature | Compat |
|---|---|
| Sun shadow cascades | at most 2 (fitting to the depth, staggered updates and contact shadows work; contact shadows turn on the prepass) |
| Volumetric clouds | quality at most 1 (low) |
| Volumetric fog | tiles of at least 16 px, at most 32 slices |
| GTAO, SSR | off |
| Screen-space GI | at most High |
| Water | quality at most 1 (low) |
| VFX Position: Mesh | works: the mesh's buffers are bound instead of addresses |
| The rest (TAA, MSAA, post-processing, DOF, motion blur, terrain, Shader Graph, renderer features) | unchanged |

`SceneRenderer::quality()` and `shadowSettings()` return what the renderer really draws. A game checks the tier in C# with `Graphics.Tier` ([rendering data](package:me.rendering)). In the editor: Preferences → Graphics → **Compat tier preview** (after a restart the editor draws like a Compat device).

Extensions (terrain, water, VFX) and renderer feature types say from which tier they work: `ExtensionType::tier` / `FeatureType::tier` (`rhi::Tier::Compat`: everywhere; `rhi::Tier::Full`: skipped on Compat, with a message). All built-in ones work on Compat; so do renderer features written in C#.

## Shader warm-up

Pipelines (a shader compiled by the driver for some targets and state) are made before they are first used: at the first launch, under a map's loading screen or in the background, on several threads, and the result stays on the player's disk. Settings: Project Settings → Rendering → **Shader Warmup**; C#: `ShaderWarmup`, `Graphics.MissingPipelinePolicy`. The details, a tutorial for a "preparing shaders" screen and why new hardware stutters: [Shader warm-up](shader-warmup.md).

## Renderer features

Project Settings → Rendering → **Renderer Features** is the pipeline's list of extra passes: add a feature, place it at an injection point, set its fields, reorder or switch it off. Two are built in:

| Feature | Does |
|---|---|
| **Full Screen Pass** | draws a material over the whole image: a built-in effect (Grayscale, Invert, Sepia, Vignette) or a Shader Graph of the *Full Screen* type, which reads the image so far (*Blit Source*) and the depth (*Scene Depth*) |
| **Render Objects** | draws objects of a queue and rendering layers again, optionally with another material and depth test: outlines, objects seen through walls, a layer always on top |

The camera depth is reversed: 1 at the near plane, 0 at the far plane and where nothing was drawn. That keeps surfaces kilometers away in order, so a far clip of 50 km works. *Scene Depth* in Shader Graph gives meters (*Eye*); only code that reads the raw value has to know. Depth tests keep their meaning (*Less Equal*: nearer or the same).

Your own features are C# classes in the game's scripts (or C++ in a package). They appear in the same list.

## Usage example

A post-processing effect in C#, without C++ or shaders - `Scripts/Client/DamageFlash.cs`:

```csharp
using MultiEngine.Rendering;

[RendererFeature("Damage Flash", InjectionPoint.BeforePostProcessing, Description = "Tints the screen when hurt.")]
public sealed class DamageFlash : RendererFeature
{
    [Range(0, 1)] public float Strength = 0.5f;   // public fields = settings in Project Settings

    Material? _effect;

    protected override void Create(Renderer renderer) => _effect = renderer.CreateEffect(BuiltinEffect.Sepia);

    public override void Record(RenderContext ctx)
    {
        _effect!.SetFloat("_Intensity", Strength);
        ctx.FullScreen("Damage Flash", _effect, ctx.CameraColor, ctx.CameraColor);
    }
}
```

Build the scripts, then Project Settings → Rendering → Renderer Features → **Add Renderer Feature** → *Damage Flash*. For your own look, make a Full Screen shader graph (Project → Create → Full Screen Shader Graph) and use `renderer.CreateMaterial(asset)` instead of a built-in effect.

The **Renderer Features (C#)** sample has three complete features: one pass, two passes chained through a temporary texture, and drawing chosen objects again through walls. [Writing renderer features](renderer-features.md) explains the whole API, the C++ side and the performance.
