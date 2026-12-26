# Sharp sun shadows (and the withdrawn probe GI)

Status: **stage 1 done, stage 2 withdrawn** (stage 0: investigation, baseline, design; stage 1: sharper sun shadows, §3 and §3.6; stage 2: probe GI, done and then removed after the user test, §4 and §9). Indirect lighting: [ssgi.md](ssgi.md). Concerns: `me.render.universal` (shadow planner, renderer, shader library), `me.rendering` (settings), `me.graphics` (RHI: optional ray query), the editor (debug views). Measurements: [shadows-gi-benchmark.md](shadows-gi-benchmark.md).

The engine has to work in many scenarios at once: a moving sun (a day cycle, also a fast one), a static sun, hundreds of moving characters (MMO), open terrain, interiors, dense vegetation. So every cache described below has its behaviour with a rotating sun and with moving objects written down.

## 1. Current state (checked in the code)

| Area | What exists | Where |
|---|---|---|
| Rendering path | clustered forward; a depth + normals prepass **only when GTAO or SSR** need it; MSAA (a multisampled prepass, sample 0 for the effects: `ScreenEffects::recordMsaaPrepassResolve`); TAA with jitter and motion vectors | `SceneRenderer::renderView`, `ScreenEffects.*`, `PostProcess.*` |
| Sun cascades | 1–4 layers of a `Texture2DArray`; each cascade is a sphere circumscribed around the view slice `[split_i, split_i+1]` with a mixed split (uniform / logarithmic, `cascadeSplit`), the radius rounded up to 1/16 m, the center snapped to texels in light space; depth clamp (pancaking). **All cascades are cleared and drawn every frame**, the split range always `[near, min(far, distance)]` | `Shadows.cpp` (`planCascades`), `SceneRenderer::planShadows / recordShadows` |
| Cascade choice in the shader | the first cascade whose `splitFar` ≥ the point's view depth; no transition between cascades; a fade at the end of `distance` | `me_shadows.slang` (`meCascadeIndex`, `meMainLightShadow`) |
| Local lights | one atlas, tiles from a buddy allocator (size from screen coverage), a per-tile cache by a hash of the casters. **A skinned caster or one with vertex displacement adds the frame number to the hash: every tile with a character in its range is redrawn in full every frame** (static casters too) | `Shadows.cpp` (`planLocal`, `resolveCache`), `SceneRenderer::planShadows` |
| Filtering | PCF 1 / 4 / 9 / 16 samples (Castaño), PCSS for the sun (16 + 16 Poisson samples, rotated by IGN noise), bias in shadow-map texels (depth bias when drawing, normal bias when reading, receiver-plane with wide filters) | `me_shadows.slang` |
| Shadow maps and targets | **one set of shadow maps per renderer**, shared by all targets (`Target`): in the editor the scene view and the game view draw into the same cascades one after another | `SceneRenderer::ShadowMaps` |
| Compat | at most 2 cascades; GTAO / SSR off, so no prepass | `SceneRenderer::tierLimits` |
| Ambient | the sky (L2 harmonics from the sky cubemap, `ambientFromSky`) or an `AmbientLight` gradient; reflections: the sky cubemap (+ clouds), SSR; GTAO attenuates ambient (and optionally direct light). **Interiors get the full sky light** (see the image of the `interior` scene in the benchmark: the floor of a closed room glows blue) | `me_lighting.slang` (`meAmbient`, `meReflection`, `meShadeLit`) |
| Set 0 bindings | 0–19 taken (frame data, material, lights, clusters, shadows, sky, fog, clouds, AO, SSR, particle lights); `FrameData` 1296 B, `MEFrame` in `me_core.slang` | `SceneRenderer.cpp`, `me_core.slang` |
| Camera-relative rendering | positions on the GPU = world − `renderOrigin` (1000 m steps in XZ) | `SceneRenderer::render` |
| GPU → CPU readback | the pattern: a `Readback` buffer per frame in flight, read when the frame comes back (exposure) | `PostProcess.cpp` ("Exposure Readback") |
| Extensions | `RendererExtension` (terrain, water, VFX): `prepare`, `record`, `drawPrepass`, `drawOpaque`, `drawShadows` (cascades only), `recordAfterSky`; no point through which an extension could contribute to set 0 or to GI | `RendererExtension.h` |

The baseline measurement (stage 0) confirmed bottlenecks relevant to this task:

- **crowd** (200 skinned characters, 12 lamps with shadows): 44 of 52 atlas tiles drawn every frame (8 stay cached), about 1200 shadow draw calls per frame (0.6 ms GPU in the shadow pass, of which the characters ~0.47 ms). Each character is a separate draw (skinned items are not merged into instances) in every cube face of every lamp in range.
- **forest**: all 4 cascades every frame, ~4 million shadow triangles per frame (1.5 ms GPU); cascade 0 is ~60% of the shadow cost.
- **interior**: terrain up to ~150 m is visible through the window, so fitting by the min / max depth range alone gains nothing (checked in stage 1: the image was even worse because of radius quantization); the pixel distribution is needed (a histogram, §3.1).

## 2. Stage plan

| Stage | Scope | Behaviour change with default settings |
|---|---|---|
| 0 | this document, the `interior` / `forest` / `crowd` scenes and moving-sun variants in `render_bench`, the baseline | none |
| 1 | cascades fitted to the visible depth, cascade scheduling, sun direction step, contact shadows, (atlas: static + dynamic, if the measurement shows a gain), debug views | depth fitting: on (sharper shadows, the same cost); the rest off by default or depending on the quality level |
| 2 | probe GI with software tracing in a distance field: **done and withdrawn** (§4); indirect lighting: SSGI ([ssgi.md](ssgi.md)) | none (code removed) |
| 3 | ray query (Full + an RT card): RT sun shadows | off; a player setting |
| 4 | full measurements, image tests of all combinations, documentation, showcase | none |
| 5 | notes only: virtual shadow maps as a future option | none |

## 3. Stage 1: sharper sun shadows

### 3.1. Cascades fitted to the visible depth

**Measuring the range.** A compute pass "Depth Range" over the camera's final depth (after the opaque pass; with MSAA after `recordMsaaResolve`, which leaves the nearest sample in `build_.depth`) reduces depth to `min/max`, skipping the background (depth 1). A 16×16 thread group, each thread reads 2×2 pixels, a reduction in group memory, then `atomicMin / atomicMax` on a buffer of two `uint`s (positive floats compare like `uint`s). The buffer is cleared in the same pass (`fillBuffer`) and copied into the frame slot's `Readback` buffer (the exposure pattern). Works on every tier (plain compute + buffer atomics; WebGPU: `Atomic<uint>`). Linear depth is computed on the CPU from the projection matrix of the frame the result comes from (stored with the slot).

- Without a prepass: the pass runs after opaque, so the result concerns this frame, and the planner uses it `kFramesInFlight` frames later. With a prepass it could run earlier, but this frame's shadows are already planned anyway (planning happens on the CPU before recording), so the order changes nothing.
- Reading: when the frame slot comes back (the fence has already been waited on), without waiting for the GPU. A latency of 2 frames (2 frames in flight).
- Per target (`Target`): each view has its own range.

**Use in the planner.** `planCascades` gets `DepthRange{near, far, valid}`. The range `[n', f']`:

1. `n' = max(near, min·(1 − m))`, `f' = min(distance, max·(1 + m) + d)`, margin `m = 0.15` and a constant `d = 2 m` (camera movement during the 2 frames of latency).
2. Smoothing with hysteresis: widening the range immediately (nothing may drop out of the shadows), narrowing exponentially (half the difference in ~0.25 s), so the cascade boundaries do not jump with every mouse move.
3. When there is no result (the first frames, `cut`, a target resize, an invalid readback): today's split `[near, min(far, distance)]`.
4. The split into cascades (mixed uniform / logarithmic) computed within `[n', f']`. The shadow fade stays at `distance` (a project setting), but the last cascade ends at `f'`, so when the whole scene is closer than `distance`, the resolution goes where the pixels are.

**Reconciling with stabilization.** Today edge stability comes from the cascade sphere's radius being constant (it depends only on the split and the field of view) and the center being snapped to texels. With a variable `[n', f']` the radius would change every frame and the texel would "swim" (edge shimmering). Therefore:

- the cascade radius is **quantized up to geometric steps** `r_q = 2^(k/4)` (~19% steps); a step down only once the needed radius drops below `0.8 · r_q(k−1)` (hysteresis, no oscillation at a step boundary),
- center snapping to texels stays unchanged (for the quantized radius),
- a step change is a one-off change of texel density (the shadow edge "jumps" by a fraction of a texel in one frame, it does not shimmer); during camera rotation the radius does not change, during movement only when the visible depth changes by a dozen or so percent.

The gain depends on the scene: in an interior and in a dense forest (`max` ≪ `distance`) the texel density in the near cascade grows several times; on open terrain with a horizon `max` ≥ `distance`, so today's split stays (no loss). Cost: one compute pass (~0.02 ms at 1080p) and an 8 B copy.

### 3.2. Cascade update scheduling

The setting `ShadowSettings::cascadeUpdate`: `EveryFrame` or `Staggered` (**the default since stage 1**: together with depth fitting it gives sharper shadows more cheaply than before, see the benchmark).

- `Staggered`: cascade 0 every frame; cascades 1..N−1 in turn, **at most one farther cascade per frame** (round robin; with 4 cascades each farther one every 3 frames, with 2 cascades the second every 2). The frame cost is constant (no spikes), and the average sun shadow cost drops to `c0 + mean(c1..cN−1)`.
- A cascade not drawn in this frame stays in the map together with the **matrix from the moment it was rendered** (`ShadowPlanner` keeps it per cascade), and the shader uses that matrix. The result is consistent under camera and sun movement: the cascade shows the world at the moment it was drawn, and camera movement only shifts which pixels fall into it.
- Because the camera has moved, a point from slice `i` can fall outside the area of the old map `i`. So the shader checks whether the point's uv fits in the map (with a filter margin); if not, it takes the next cascade (today only by depth). The last cascade out of range = no shadow (as today beyond `distance`).
- A `renderOrigin` shift (1000 m steps), a `cut`, or the sun jumping by more than 2° since the cascade was drawn (a script set the time of day; a day cycle moves the sun much less between cascade draws): all cascades in this frame.
- **The shadow maps are shared between targets** (§1). Scheduling works only when consecutive `render()` calls draw the same target; when the target has changed since the cascades were last drawn (scene view + game view in the editor), all cascades are drawn (as today). Per-target cascades are an open issue (§9).
- Moving objects in farther cascades (characters 40 m away) have a shadow delayed by 1–2 frames. At 60 FPS that is up to ~5 cm while running; farther cascades have 10–50 cm texels, so it is not visible. That is why the setting applies only to cascades ≥ 1.

**Moving sun.** The setting `ShadowSettings::sunDirectionStep` (degrees, 0 = every frame, default 0): the sun direction used for shadows changes only once the real sun has moved away from it by a step. Between steps the texel grid in light space stands still (zero shimmering when the light rotates, which today with a slow day cycle gives a slight "crawling" of edges), and at a step all shadows move by the step angle at once. Lighting (N·L) always uses the real direction. With `Staggered` each cascade has its own direction from the moment it was rendered; at a cascade boundary the direction difference is at most (frames of delay × the sun's angular speed): with a 60 s day and a cascade every 3 frames 0.3°, i.e. an edge shift of 5 mm per metre of caster height. A smooth transition between the old and new direction would need a second set of maps (double the memory and cost), so there is none; steps ≤ 0.5° are invisible in practice.

The behaviour with a fast day cycle is measured by the benchmark (the `*_sun` scenes: a full sun rotation in 60 s).

**Fix (moving characters and cascades drawn less often):** with staggered updates a cascade farther than the first shows the world from 1–2 frames ago. A character in such a cascade (common with a third-person camera and a split by on-screen depth) was in the shadow map where it had been earlier; running with its back to the sun, it had a black shadow on its back from its own earlier body. Now `planShadows` redraws in this frame every kept cascade that contains a moving caster (a skinned mesh or an entity whose transform changed) covering at least ~5% of the screen height, with the matrix the cascade was drawn with (`ShadowPlanner::redrawCascade`). Distant, small moving objects stay with the less frequent drawing (their delay is a pixel or two). Cost: with the player's character in cascade 1, that cascade is drawn every frame.

### 3.3. Contact shadows (screen-space sun shadows)

A short ray march over the depth buffer towards the sun, in compute, at full resolution (half resolution gave stair-stepped edges with MSAA and thin objects in trials, and full resolution fits the budget: a choice confirmed by the stage 1 measurement).

- Input: the camera depth from the prepass (with MSAA: sample 0). **Contact shadows need the prepass**: when they are on, the prepass runs even without GTAO / SSR (also on Compat, where it does not exist today); its cost is part of the feature's cost.
- The march: `steps` steps (default 12) over a length `length` (default 0.4 m) in view space, each step projected onto the screen, the ray depth compared with the buffer depth. A hit when the ray is behind the surface by less than `thickness`. The start is offset by IGN noise (with TAA changed every frame and averaged over time; without TAA a fixed 4×4 pattern).
- **Thickness heuristic** (vegetation, thin objects): the depth buffer does not know how thick objects are, so a 2 cm leaf card would look like an infinitely thick wall and cast a long false shadow. We assume an object's thickness to be `thickness · (1 + view_depth / 20 m)` (farther away a screen texel covers more of the world), default `thickness = 0.15 m`; a hit deeper than that thickness is ignored. In addition the contact shadow fades linearly with the ray's on-screen length (the last 25% of the steps), so even a misjudged thin object gives a short, soft shadow, not a band.
- Range: only pixels closer than `distance` (default 30 m, fading over the last 20%), only when N·L > 0.
- Result: an R8 texture (format `RGBA8Unorm`: WebGPU has no `r8unorm` storage writes) in set 0, binding 20 ("screen shadows"); `meShadeLit` multiplies the sun shadow by `min(cascade shadow, contact)`. Opaque materials only (like AO). Volumetric fog and water do not use it.
- Local lights: not in this stage (the stage 1 measurement will decide; recorded in the open issues).
- Tiers: Full / Compat / WebGPU: the same shader (plain compute); the quality level sets the number of steps (Low 6, Medium 8, High 12, Ultra 16).

**Fix (after the test with a character and crates):** two bugs in `csContactShadows`. (1) A convex, animated surface lit at a grazing angle (the back of a character facing away from the sun) shadowed itself: the ray towards the sun ended up "behind" the surface's own neighbouring pixels, closer to the camera: a flickering shadow changing with the animation. Now the pass reads the prepass normals: the ray starts offset along the normal (`0.005 + 0.002 · depth` m), a surface facing away from the sun is not computed (N·L and the cascades handle it), and the ray can only be occluded by a depth-buffer point **above the surface's tangent plane** (a ray towards the sun leaves it upwards; nothing below it stands in its way). (2) A hit required the step itself (with a random offset) to land in the thickness band behind an object: neighbouring pixels hit and missed, giving grainy and "cut-off" shadows at the bases of objects that changed with the camera. Now a hit is the ray crossing from in front of to behind the depth buffer, refined by bisection (4 steps) and accepted when at that point the ray is behind the surface by at most the thickness. Without normals (alpha-clipped surfaces) the old behaviour without the plane test remains.

### 3.4. Local lights and moving characters

The stage 0 measurement (the `crowd` scene): moving casters invalidate whole tiles. The solution, if the measurement shows a gain: a tile with moving casters keeps, in a second ("static") atlas, the depth of the static casters alone (redrawn only when their hash changes), and every frame copies it into the main atlas with a full-screen triangle that writes depth (a depth region copy `copyTexture` does not work in WebGPU for part of a depth resource) and draws only the moving casters on top. Cost: a second atlas texture (at 4096² D32: +64 MB) and one triangle per tile. Gain: drawing the static casters in tiles with characters. In the `crowd` scene the static casters within lamp range are mainly the ground and building walls (few triangles), and the CPU cost goes into hundreds of character draw calls (each character separately in each cube face), so the gain may be small; the decision in stage 1 is based on a measurement (a `crowd` variant with the cache off and without characters gives the cost of the static casters).

**Decision (stage 1 measurement, `shadows-gi-benchmark.md`):** the static casters in all 52 tiles of the `crowd` scene cost 0.10 ms GPU and 0.035 ms CPU, the characters 0.47 ms GPU. Splitting would save at most ~0.09 ms at +64 MB and a depth copy per tile (a cost of the order of the saving), so **it is not done**. What would pay off: instanced drawing of skinned characters and a limit on the characters casting lamp shadows (open issues).

### 3.5. Debug views (Scene view → draw mode)

- **Cascades**: the color of the cascade the pixel takes its shadow from (green, blue, yellow, red; gray = outside the shadows).
- **Shadow texel density**: the cascade's texel grid on the surface (a checkerboard per texel), with brightness from the texel's size on screen.
- **Shadow updates**: cascades and atlas tiles drawn in this frame (color) and taken from the cache (gray).
- **Contact shadow mask**.

All as one full-screen debug pass (`ShadowDebug`) after opaque, chosen with `SceneRenderer::setDebugView()` (the editor); unavailable in the game, zero cost when off.

### 3.6. What came up during stage 1 (changes against the design)

- **The min / max range alone is not enough.** The first version of the fitting took only the min / max depth; in the `interior` scene terrain up to ~150 m is visible through the window, so the range did not shrink, and the radius quantization (up to +19%) and a higher `nearZ` with the mixed split (the uniform component grows with the near bound) gave an image **worse** than before the change. Hence a histogram (64 log-depth bins, the same pass, plain buffer atomics; on WebGPU straight into the buffer, on SPIR-V through group memory) and a split by dynamic programming: for each cascade the cost = the radius of the slice's sphere R(a, b) = √(b²·k + ¼(b − a)²) (k = tan²(fov/2)·(1 + aspect²)) × the sum of (pixel share / depth) over the range; O(cascades × bins²) = 16 thousand operations per frame. The result in a unit test (a room with a window, 95% of pixels at 1–10 m): splits 3.1 / 6.1 / 10.8 / 150 m instead of 9.9 / 21.7 / 46.2 / 150 m, a cascade 0 texel of 3.9 mm instead of 12.4 mm.
- **Smoothing**: the range and the histogram converge exponentially (0.25 s / 0.15 s), widening the range is immediate; with `deltaTime = 0` (pause, tests) as at 60 FPS, so that the fitting does not freeze.
- **PCSS**: the search / filter radius limits in texels raised from 24 / 32 to 64 / 96: with the denser texels of a fitted cascade the same penumbra in metres covers more texels (the sample count is unchanged: 16 + 16).
- **After a camera cut** the first two frames have unfitted cascades (the measurement comes back from the GPU after 2 frames); documented in the manual. The "scene 50 km from the world center" test compares images after the measurement settles.
- **Scheduling with 2 cascades** (Compat): the cycle has at least 2 slots, so the second cascade every other frame.
- **Along the way**: `PostProcess::uploadParams` reserves at least `sizeof(PostParams)`: callers that uploaded a smaller block without `uniformSize` got a binding running past the end of the 64 KB buffer near its end (15 validation errors in `render_tests --tier=compat` at the baseline; now 0).
- **Contact shadows at full resolution** (a choice after the measurement, §3.3 and the benchmark).

### 3.7. Cascade seams (fix)

The cascade boundaries were clearly visible for two reasons (`me_shadows.slang: meMainLightShadow`):

1. **No transition.** A pixel took its shadow from one cascade; at the boundary there was a hard jump in resolution and offsets (bias in texels). Now in the last 15% of a cascade's slice the shadow is blended (smoothstep) with the shadow of the next cascade: two reads only in that band (`meCascadeShadow` for both).
2. **A filter of constant width in texels.** A 3×3 PCF in a cascade with a 2–3× larger texel is 2–3× wider in the world: the shadow edge suddenly thickens behind every seam. Now the PCF kernel is chosen per cascade so that its width in the world is close to the kernel from the settings in cascade 0 (`kernel · texel₀ / texel_c`, rounded down to 7 / 5 / 3 / 1, no more than in the settings). PCSS has its penumbra in world units, so it is unchanged.

**A transition only between cascades of similar detail (a fix to point 1).** On Compat (2 cascades) the transition broke shadows: in the first, unfitted frame cascade 0 reaches 21.7 m (a 27 mm texel), and cascade 1 up to 150 m (a 184 mm texel, **6.8×** coarser). The 15% band of the slice is then ~3 m of the nearest ground, in which the shadow came almost entirely from a map so coarse that small objects lose their shadow in it (normal and depth bias grow with the texel): blocky shadows, lit-up contact points with the ground, `render_tests --tier=compat` / `--rhi=webgpu` (RenderTests.cpp:581, "pcss 8 deg": PCF shadow end 0.669 instead of 0.504; the foot in the contact shadow test 0.669 instead of 0.272). The measurement settled the cause: the PCF kernel alone (point 2) is not to blame: a minimum of 3×3 in coarser cascades improves the shadow end only to 0.638, while turning the transition off with kernel 1 gives 0.513 / 0.272. Now the transition weight is multiplied by `saturate(3 − texel_{c+1} / texel_c / 2)`: a full transition when the next cascade has a texel up to 4× larger, none from 6× (a hard seam as before the fix: better than sharp shadows replaced by blocky ones across the whole band). On Full the ratio of neighbouring cascades is 1.2–1.7× after fitting and up to 3.3× without it, so the image is unchanged (Full `render_tests` images bit-identical); on Compat after fitting (21.5 / 43.2 m, 2×) the transition works too. Beyond the Compat seam the coarse cascade 1 with kernel 1 remains (its world width is larger than 3×3 in cascade 0 anyway): a blocky edge on small objects far from the camera is the price of 2 cascades.

**Shadows detached from objects** (peter-panning) come from biases in texels (`depthBias` moves casters away from the light, `normalBias` moves receivers along the normal): with a low sun the gap on the floor grows like the cotangent of the sun angle, in farther cascades in proportion to the texel. I am not changing the default biases blindly (too small ones give "acne" on surfaces at a grazing angle to the sun); the gap at the contact with the ground is closed by **contact shadows** (§3.3), off by default; enabling them is recommended in games with characters. A better solution for the future: a bias depending on the caster's slope in the shadow pass (constant today), in the open issues.

### 3.8. The sun through a thin door (fix)

Bright lines, a pixel or a few wide, stood on the frames of closed doors with the sun behind the wall. The sides of a frame take the sun at a grazing angle, and only a thin door 0.1–0.7 m along the ray keeps it out. The filter's allowance for the surface's own tilt let it in: every tap compared with a depth nearer to the light by `length(o) · tan` (`o` the tap's offset, tan up to 20), whichever way the tap lay. At n·l = 0.12 that skips every caster within 8 filter radii in front of the surface.

**Now each tap allows for the surface itself** (`MEShadowPlane`, `me_shadows.slang`). The surface's plane gives its depth at a tap: `depth + dot(o, slope)`, with `slope` from the normal and the cascade's matrix. A tap where the surface is nearer to the light than the point compares with the surface; any other compares with the point's own depth, so half of the taps see what is right in front of it. Two corrections:

- The normal bias has raised the point off the surface already, by `raised / n·l` along the light. That much needs no allowance; one texel is kept back for what a tap blends.
- A quarter of the old allowance stays whichever way the tap lies, because round things, hills and normal maps are not their plane. Without it, hills under a sun at 8° had 2.7 times the wrong shadow with a wide filter.

**The arithmetic.** Written out per tap (two lengths and a dot product) it cost 0.3 ms of a 13.4 ms frame on an RTX 3070. The length of the slope is known (`sin · width / n·l`), PCSS turns the plane against the pattern once in place of every tap and keeps each tap's distance in the pattern's table, so a tap costs one dot product and a minimum, less than the length it took before; the PCF kernels take the spare quarter at half their width. With PCSS the opaque pass is now 0.2–0.4 ms shorter than before the fix (demo, 2560×1440, noon: 7.71 → 7.32 ms and 5.72 → 5.50 ms at two places).

What was considered: turning the allowance down for every tap (the surface then shades itself in bands on floors at sunset), and the geometry's normal in place of the shading normal (not in the G-buffer of the deferred path; the quarter covers it).

**Measured** by `render_tests --gpu <dir> --sun-shadows-only` (`sun_shadow_test.inl`): nine scenes, each pixel's sunlight against rays through the same triangles. The numbers are shares in 1/10000: of the light the shadows should keep out, how much comes through (leak); of the light that is there, how much is missing (acne). Edges up to 2 pixels off do not count.

| Scene | Filter | Leak before | after | Acne before | after |
|---|---|---|---|---|---|
| thin doors, near | PCSS, sun of 2° | 89 | 0 | 0 | 0 |
| thin doors, a map of 512 | PCF 3×3 | 71 | 5 | 0 | 0 |
| | PCSS | 119 | 9 | 0 | 0 |
| | PCSS, sun of 2° | 145 | 9 | 0 | 0 |
| flat ground, sun at 4° | PCSS, sun of 2° | 9 | 0 | 60 | 60 |
| hills, sun at 8° | PCSS, sun of 2° | 155 | 153 | 6 | 7 |
| leaves | PCF 3×3 | 10 | 9 | 2 | 2 |

In all other cases (ground at 15°, bumps in normals, hills at 25°, balls with few sides) both numbers changed by at most 1. The Compat tier behaves the same (doors at 512 with PCSS: 163 → 18). What is left at a door is within about a texel of it: a finer map makes it narrower.

**On an RTX 3070** (the photorealistic demo, 2560×1440, High): the frame of the far door by day reads 66 of 255 in place of 94, with 64 on the wall beside it; a spot of a few pixels is left. In six places, at noon and in the golden hour, no new stripes or dots on floors, pillars, curtains, ivy or the tree: at most 63 of 57,600 blocks of 8×8 pixels changed beyond noise, nearly all of them to darker, where the sun had leaked.

## 4. Stage 2: probe GI (done and withdrawn)

Stage 2 added global illumination on probes with software ray tracing in a distance field (voxels in clipmaps from mesh triangles and terrain heightmaps, cascades of 16 × 12 × 16 probe grids around the camera, octahedral irradiance with a Chebyshev visibility test). **It was removed entirely** (code, shaders, settings, tests): in the first user test it gave a poor image at high complexity. What remains as knowledge: §9 ("Probe GI: withdrawn"). Indirect lighting is now done by screen-space SSGI: [ssgi.md](ssgi.md); a future world-space GI plugs in as the SSGI fallback.

## 5. Stage 3: ray query (Full, optional)

**Status: not done in this task**; the execution plan is in §9 (open issues). Without ray query the engine behaves as after stage 1 on all hardware. Hardware tracing for GI (originally part of this stage) was dropped together with probe GI. The original design follows.

- **RHI**: `Caps::rayQuery`; the types `rhi::AccelerationStructure` (BLAS / TLAS), the commands `buildBlas`, `buildTlas` (with an instance buffer), `compactBlas`; a new resource type `AccelerationStructure` in sets. Vulkan: `VK_KHR_acceleration_structure` + `VK_KHR_ray_query` (+ `bufferDeviceAddress`, already required on Full). WebGPU and Compat: `rayQuery = false`. The result in `client.log` and on the F3 overlay.
- **RT shaders** have only a Full SPIR-V variant (`me_add_shaders` with an option without Compat / WGSL), loaded only with `rayQuery`.
- **Structures**: a BLAS per mesh at load time (compacted), terrain in pieces matching its patches, skinned characters through refit with a per-frame limit (the rest outside RT), a TLAS every frame from the items in range (the shadow `distance`). Alpha clip (vegetation): non-opaque candidates in the ray query loop with an alpha test (the material texture by index: on Full a bindless array of material textures).
- **RT sun shadows**: compute after the prepass: a ray towards the sun with jitter in a cone of the sun's size (`sunAngle`), temporal denoising (motion vectors, history rejection by depth) + spatial (5×5 with depth / normal weights). The result goes into the same "screen shadows" texture as contact shadows (min). Beyond `rtDistance` (default 60 m) or when the ray budget is exceeded: cascades, with a transition over the last 10 m. A player setting: `Cascades` / `Ray tracing` (the latter only available with `rayQuery`).
- Without support: everything as after stage 1.

## 6. Configuration (summary)

| Where | What |
|---|---|
| Project Settings → Rendering → Shadows (`ShadowSettings`) | the existing ones + `fitToDepth` (default yes), `cascadeUpdate`, `sunDirectionStep`, `contactShadows` (length, steps, thickness, range), `rayTracedShadows` (stage 3) |
| Quality levels (`QualityLevel`) | `contactShadows` (on / steps), `rayTracing` (stage 3) |
| C# | `GraphicsSettings.QualityLevel`, volume fields; `Graphics.RayQuery` (read-only) |

## 7. Performance and rules

- The rules from `rhi.md` apply: no virtual calls and no `if (backend)` per draw; no allocations in frame recording after warm-up (the planner's vectors keep their capacity); path choices at startup / on settings changes. The Full path is not simplified for Compat.
- With no new features enabled: depth fitting (on by default) costs one small compute; the rest zero passes. Verification: `scripts/render-bench-ab.ps1` against `build\sgi-baseline`.
- Budgets ("High", RTX 3070, an upper-mid-range card from 2020; for a mid-range card with fewer units the cost is ~1.5–2×, to be adjusted in stage 4): contact shadows ≤ 0.3 ms, RT shadows with denoising ≤ 1.5 ms.
- Server: none of this concerns the server (the renderer is client-side only), no new dependencies.
- Opaque casters are drawn without a fragment stage, by the material's own vertex shader with the specialization constant `meDepthOnly` set (`me_graph_main.slang`): only the position is left, a graph's displacement and the wind included. Without it NVIDIA's driver reads every vertex input although nothing uses it: the lightmaps' second UV alone cost 0.3 ms of 3.0 ms in `render_bench`'s `many` (RTX 3070). WebGPU does without the constant.

## 8. Tests

- `render_bench`: all static and moving-sun scenes, A/B against `build\sgi-baseline`, reference images (`--compare`).
- `render_tests --gpu <dir> --sun-shadows-only`: the sun's shadows against rays (§3.8). Run it after every change to a bias or a filter.
- `render_tests --gpu`: new image tests per feature and tier: cascades fitted to depth (shadow edge sharpness in an interior compared with no fitting), scheduling (the image of a static scene the same as with `EveryFrame`), contact shadows (a shadow under a small object, no shadow behind a thin card farther than the thickness), Compat (`--tier=compat`), WebGPU (`webgpu_tests`).

## 9. Open issues

- **Update:** steps 1 and 2 of the plan below (ray queries in the RHI, Full-only shaders) are done with the path tracer: [ray-tracing.md](ray-tracing.md). Ray traced sun shadows are not.
- **Ray query (stage 3): not done in this task.** The scope turned out comparable to stages 1 and 2 (probe GI) together, and a shortcut version (e.g. without BLAS compaction, without denoising, without alpha clip) would give worse shadows than the cascades after stage 1. The plan, ready for a separate task:
  1. **RHI** (`me.graphics`): `Caps::rayQuery`; `rhi::AccelerationStructure` handles; `Device::createBlas(BlasDesc: vertex / index buffers, ranges, compact / update flags)`, `createTlas(maxInstances)`, `blasCompactedSize`; list commands `buildBlas`, `refitBlas`, `buildTlas(instance buffer)`, `compactBlas`; a resource type `ResourceType::AccelerationStructure` in sets. Vulkan: `VK_KHR_acceleration_structure` + `VK_KHR_deferred_host_operations` + `VK_KHR_ray_query` (+ the existing BDA), the features `accelerationStructure`, `rayQuery`; compaction size queries. WebGPU and Compat: `rayQuery = false`, the commands do not exist in their lists (the backend rejects them in debug). Logged in `client.log` and F3: "ray query: yes / no (reason)".
  2. **Full-only shaders**: `me_add_shaders` with a `FULL_ONLY` option (no `.compat.spv` and `.wgsl`), loaded only with `rayQuery`; Slang `RayQuery<RAY_FLAG_...>` → SPIR-V `SPV_KHR_ray_query`.
  3. **Structures** (`src/RayTracing.*`, a module like `Fog` or `Clouds`): a BLAS per mesh at upload (build + compaction in the background over the following frames, a ms budget), terrain per patch following CDLOD (refit on a level change), skinned characters through refit from the skinning buffer with a per-frame limit (the rest outside RT: shadow from the cascades); a TLAS every frame from `sorted_` within range (`rtDistance`), instances from `SceneInstance` transforms (a 3×4 matrix), mask: casters.
  4. **Alpha clip**: non-opaque candidates in the `Proceed()` loop; the base texture by an index in the instance data (an array of material textures on Full).
  5. **RT sun shadows**: compute after the prepass, 1 ray / pixel with jitter in the `sunAngle` cone (blue noise, TAA rotation), temporal denoising (motion vectors, rejection by depth and normal, history per target) + 2 spatial passes (à-trous 5×5 with depth / normal / variance weights). The result into the "screen shadows" texture (binding 20, min with contact shadows); `meShadeLit` takes it instead of the cascades up to `rtDistance`, with a transition to the cascades over the last 10 m. A player setting: `GraphicsSettings.SunShadows = Cascades / RayTraced` (only with `rayQuery`).
  6. **Measurement** in the benchmark: Full, Full + RT; a 1.5 ms budget for RT shadows with denoising.
- **Virtual shadow maps (stage 5, notes only).** One 16k² virtual sun map (128² pages, a physical page buffer of e.g. 4096²) with a clipmap of levels instead of cascades: a page is drawn only when some pixel needs it and it is not in the cache. **Conditions under which it is worth coming back:**
  1. *GPU-driven rendering*: instance / cluster culling in compute and multi-draw-indirect. Without it every page to redraw is a separate CPU pass over the casters: with hundreds of pages per frame the recording CPU time would be many times larger than today (the `forest` scene: 5.6 ms of CPU with 4 cascades, of which culling ~0.2–0.3 ms per cascade).
  2. *A moving sun*: the page cache is invalidated on every direction change; with a 60 s day (0.1°/frame) all pages every few frames. Solution: the sun direction for VSM in steps (`sunDirectionStep` already exists) and redrawing spread over time (a page budget per frame, near the camera first), temporarily using the previous step's pages.
  3. *Many moving characters (MMO)*: every character dirties the pages its shadow passes through; with 200 characters (`crowd`) in practice all pages near the camera every frame. A split into static pages (cached) and dynamic ones (every frame, moving casters only) is needed: like today's atlas, if splitting made sense.
  4. *Memory*: a 4096² D32 page pool = 64 MB + the page table; comparable with 4 × 2048² cascades (64 MB).

  **Scope of work** (estimate): GPU culling + MDI for all passes (condition 1): 3–4 weeks; the VSM itself (page table, marking needed pages from depth, allocation, drawing pages, sampling with filtering across pages, a cache with invalidation): 3–4 weeks; testing and tuning with a moving sun: 1–2 weeks.

  **The gain over the state after stage 1**: cascades fitted to depth give a 3.9 mm texel in the near cascade in the room with a window (VSM: ~1 mm with the same memory) and cost less than before the changes (forest −35% GPU). VSM pays off only in open worlds with a large shadow range (many kilometres) and with a static sun or a slow day cycle; with a fast cycle and a crowd of characters the gain disappears (conditions 2–3). Decision: come back once GPU-driven rendering exists and a game has a shadow range > 500 m.
- **Per-target cascades.** The shadow maps are shared between the renderer's targets, so cascade scheduling works only when consecutive frames draw the same target (a game; the editor with one view). Per-target cascades double the cascade memory (at 4 × 2048² D32: +64 MB per view). Proposal: per-target cascades only for targets with `Staggered`, when the editor has both views open.
- **The CPU cost of skinned characters in shadows.** Each skinned character is a separate draw in every cube face of every lamp (the `crowd` scene: ~1200 shadow draw calls). Proposal: one instanced draw per skinned mesh (the vertices of all characters in one frame buffer, offset through `firstInstance` + an offset buffer); independent of shadows, it also improves opaque and the prepass.
- **Contact shadows for local lights.** Not done: each light is a separate ray march per pixel in its range (the cost grows with the number of lights in a cluster), and typical lamps have high-density atlas tiles close to the source. Proposal: only for the N shadowed lights nearest the camera (N ≤ 4), in the same pass as the sun (the G/B/A channels of the texture), with the light index in `MELight`.
- **Fitting cascades to depth and revealing distant objects.** The measurement comes back after 2 frames, so when the camera quickly turns towards something much farther than before, for 2 frames the last cascade ends closer (no shadow beyond it). Proposal, if it becomes visible: a lower bound on `farZ` = the distance to the farthest scene item in the frustum (from the CPU, without latency).
- **Probe GI: withdrawn (stage 2).** What was done: scene voxels in 4 clipmaps of 64³ built in compute from mesh triangles (one level per frame, dense meshes on farther levels as boxes from bounds) and terrain heightmaps, an exact distance transform in 3 passes; cascades of 16 × 12 × 16 probe grids (spacing 1 / 3 / 9 / 27 m, toroidal addressing), 32–64 rays per probe through the distance field (the sun from the cascades, beyond them a shadow ray in the field, further bounces from the probes, the sky on a miss), 6×6 octahedral irradiance and 14×14 visibility with a Chebyshev test; materials blended 8 probes instead of the sky ambient. Cost 0.5–1.2 ms GPU on High (RTX 3070), about 2200 lines of code, a new extension point for terrain and storage access in the buffers of all meshes.
  **Why it was removed:** in the user test the image was poor (light jumps and blotches during movement, the small range of the first version, visibility noise at 32–64 rays, blurred color bleeding because of the voxel size and the lack of material textures), and every fix added complexity (cascades, hysteresis, the entry of new probes, exceptions for dense meshes) whose maintenance was not worth the result.
  **Lessons (from §4.8 of stage 2):** (1) cascade fading must be computed from the continuous camera position, not from a grid that jumps by a cell; (2) new probes must enter gradually, otherwise the first noisy update pops onto the screen; (3) with a few dozen rays per probe, the rule "faster on a large change" amplifies flicker instead of reacting; fast reaction to lighting needs clamping the history to the neighbourhood, not hysteresis alone; (4) probe visibility with few rays leaks through walls thinner than ½ voxel and needs shadow rays in the field outside the cascades too; (5) shifting the sampling towards the camera gives "floating" lighting; (6) voxelizing triangles in compute works on all tiers (Full / Compat / WebGPU), but its cost depends on triangle sizes and mesh density, so it needs a per-tier budget.
  **Next:** indirect lighting is done by SSGI ([ssgi.md](ssgi.md)): directions that leave the screen or hit the unknown take a fallback from one function (`meBaseRadiance`, [base-light.md](base-light.md): today the object's own light, else the sky / `AmbientLight`). A future world-space GI (e.g. radiance cascades) plugs into that fallback without changes to SSGI. The hardware GI from stage 3 was dropped together with the probes.
