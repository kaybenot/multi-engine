# Screen-space indirect lighting (SSGI)

Status: **stages 0–6 done, fixes after the atrium in MultiShowcase (§15), checked against a path tracer and corrected (§20)** (0: removing probe GI, investigation, design; 1: shared screen-space infrastructure, §3.7; 2–3: tracing, denoising, §4.7; 4: applying it in lighting, §6.1; 5–6: settings, levels, measurements, §14). Open issues: §13. Affects: `me.render.universal` (screen effects, the new `ScreenSpaceGI` module, the shader library), `me.rendering` (settings, environment), `me.shadergraph` / `me.vfx` (the "Indirect Light" node), the editor (debug views), C# (`Engine.Managed`). Measurements: [ssgi-benchmark.md](ssgi-benchmark.md). The previous approach (probe GI, withdrawn): [shadows-gi.md](shadows-gi.md) §4 and §9.

Goal: diffuse light bounced off what is visible on screen, computed every frame at low resolution, denoised in time and space, stored as spherical harmonics (SH), so that a material evaluates it for **its own** normal (with a normal map). It works with a moving sun and without baking, on Full, Compat and WebGPU. Shared screen-space infrastructure with SSR (a depth pyramid, colour history with mipmaps, reprojection, denoising, upsampling), without merging SSR and SSGI into one shader.

## 1. Current state (checked in the code, after removing GI)

| Area | What exists | Where |
|---|---|---|
| Prepass | depth + normals (`kNormalFormat` = RGBA16F, the vertex normal in `xyz·0.5+0.5`, alpha = 1), only when GTAO, SSR or contact shadows need it. **Not included**: transparent shaders, full-screen ones, ones with alpha clip (vegetation!) and with `vertexSource != 0` (particles); terrain is (`drawExtensionsPrepass`) | `SceneRenderer::prepassPipelineFor`, `shaders/prepass.slang` |
| MSAA | a multisampled prepass; effects get sample 0 of depth and normal (`recordMsaaPrepassResolve`); opaque draws to MSAA targets, then `recordMsaaFarDepth` + sky to the background + `recordMsaaResolve` | `ScreenEffects.cpp` |
| GTAO | half resolution, 2 slices × 2 sides × 6 steps, a 5×5 depth-aware blur; materials read it (binding 16) and multiply ambient (diffuse and specular), optionally direct light (`ao.y`) | `screenfx.slang` (`csGTAO`, `csAOBlur`) |
| SSR | half resolution, a linear march of 40 steps over full-resolution depth + 4 bisection steps, colour from the previous frame reprojected through `prevViewProj` (binding 17); confidence from the screen edge and ray length | `screenfx.slang` (`csSSR`) |
| Colour history | `recordHistory`: **a copy of the whole HDR image before TAA** (after the sky, clouds, water, air, fog, transparents and VFX), full resolution, one mip, only when SSR is on; the remembered exposure (`historyExposure`), converted on read | `SceneRenderer::renderView` ("this frame's image for next frame's screen-space reflections") |
| Motion vectors | `recordCameraMotion` (from depth and matrices) + "Object Motion" (moving items), **after the opaque pass**, only with TAA (or with motion blur) | `PostProcess::recordCameraMotion`, `SceneRenderer::renderView` |
| Ambient in the material | `meShadeLit`: `meAmbient(n)` (sky: L2 irradiance harmonics / π, or the `AmbientLight` gradient) × AO; reflections: `meReflection` + SSR | `me_lighting.slang` |
| Set 0 bindings | 0–20 used (21–23 freed after GI) | `SceneRenderer.cpp` (`kFrameBindings`), `me_core.slang` |
| Screen effect layout | the `PostProcess` set layout (1 UBO, 4 textures with a sampler, **1** RGBA16F storage image, 2 buffers): too little for SSGI (several outputs per pass) | `PostProcess::SetBindings` |
| Mips in the graph | the graph tracks a texture as a whole (no mip views); the mip pattern: our own texture with per-mip views, one pass with `readWrite` and barriers inside (the sky prefilter) | `Sky.cpp`, `RenderGraph.h` |

## 2. Investigation (stage 0)

### 2.1. The colour history: where and what is in it

Today the history is the image just before post-processing: it contains volumetric and analytic fog, aerial perspective, clouds, water (drawn after the sky by an extension), transparents and VFX. For SSGI this is a bad light source:

- **fog and air "glow"**: a pixel far behind fog has the fog's colour in the history (dependent on the path from the camera, not on the surface), so a "surface" bounced from it would light nearby walls with the fog's colour, one that changes as the camera moves;
- **transparents and VFX** are not in the depth (the prepass does not have them), so their colour would sit on the depth of what is behind them: smoke would light up the wall behind it.

**Decision:** a history copy in a new place: **after the opaque pass, sky and clouds (with MSAA after `recordMsaaResolve`), before the post-sky extensions (water), aerial perspective, fog and transparents**. The sky stays in the history: a ray that hits a sky pixel occludes nothing (depth 1), so it takes the fallback in its direction anyway; the sky colour in the history is useful for SSR.

**SSR gains from this too**: **one copy for both**:
- Today SSR reflects the colour of transparents / VFX placed on the depth of the surface behind them (smoke "stuck" to a wall in the floor's reflection) and fog computed along the path from the camera, not along the reflected ray (the reflecting surface then gets its own fog again in `fogApply`: twice). Without them the reflection is more correct; the loss: transparents and particles disappear from SSR reflections (the sky cubemap remains). Water has its own reflections.
- The history is created when SSR **or** SSGI is on; mips (§3.2) only when someone reads them (SSGI or blurred SSR reflections).

### 2.2. Objects outside the prepass

| What is not in the prepass | Effect on SSGI | Decision |
|---|---|---|
| **alpha clip** (leaves, grass, fences) | they do not occlude or bounce light in SSGI (nor in GTAO / SSR today); they themselves get no SSGI where they stand in front of something else: they would get the result of the surface behind them | **a prepass with alpha clip**: a pipeline with the graph's `psShadow` fragment (already compiled for shadows at every tier), which clips and writes the normal; always, whichever effect asked for the prepass (section 22). No change to the compiled shader format. The cost measured in stage 1 in a forest scene with alpha-clipped leaves (`render_bench`, the `forest` variant with alpha-clipped leaf cards) |
| transparents, VFX, full-screen | outside SSGI by definition | they take the light in the air around them (section 24); full-screen shaders stay with `meAmbient` / `meAmbientAverage` (§6.3) |
| `vertexSource != 0` (particles from meshes) | like transparents | unchanged |
| water (drawn after the sky) | its surface is not in the prepass depth; the bottom is seen through the water | unchanged: water does not use SSGI (§6.3) |

Without alpha clip in the prepass, a forest would look wrong: crowns of leaf cards would not shade the ground under them (apart from the sun's shadow), and a trunk behind leaves would get light as if there were no leaves.

### 2.3. MSAA

- Screen effects read **sample 0** of depth and normal (unchanged). A material in the opaque pass shades once per pixel (not per sample) at the pixel centre / centroid; reading AO and SSR is a simple bilinear sample at the pixel's `uv` today.
- The bilateral upsampling when reading in the material (§3.6) compares **the depth of the fragment being shaded** (from `positionWS`) with the depths of 4 low-resolution samples: at an edge an MSAA pixel is shaded separately for each triangle covering it, and each picks samples from its side of the edge. **MSAA samples are not needed in the upsampling.** A separate upsampling pass to full resolution (a variant to measure in stage 3) would instead have to pick one value per pixel: on MSAA edges it would give a halo; that is an argument for reading in the material.

### 2.4. Motion vectors before opaque

SSGI's temporal accumulation runs **before** the opaque pass (materials read the result), and motion vectors are created after it today. When SSGI is on, the camera + moving objects are drawn into motion vectors **right after the prepass** (the same passes, the same texture; TAA and motion blur use it later). Condition: the prepass contains everything opaque, which is why alpha clip too (§2.2). Without TAA (and without motion blur) SSGI still needs motion vectors: then they are created for it alone (cost: one full-screen pass + moving objects, ~0.03–0.1 ms).

## 3. Shared screen-space infrastructure (stage 1)

Everything in `ScreenEffects` (per render target), shader functions in `shaders/lib/me_screen.slang` (shared by `screenfx.slang`, `ssgi.slang` and materials).

### 3.1. The depth pyramid

- **Linear view depth** (metres, positive), R32F, mip 0 at full resolution, mips 1–7 (down to 1/128). **After stage 2: the texel of mip k = the depth of the pixel (texel · 2^k)**, not the minimum of 2×2 (§4.7: a minimum read at the texel centre gave false occlusion of surfaces seen at a grazing angle).
- (The original design, changed in stage 2:) Why only min: SSGI with a visibility mask treats a sample as a front horizon + a constant thickness: the nearest surface in an area far from the pixel is a conservative (more occluding) and stable value; SSR marches linearly with a thickness and would also need min for Hi-Z. Max (the back of objects) would not replace a constant thickness (the pyramid does not know object thickness), so there is none.
- Linear depth speeds up tracing: a sample's distance without multiplying by the inverse matrix (view position = the pixel direction × depth).
- Building: a compute pass after the prepass (with MSAA after resolving sample 0), once per frame: dispatch 1 computes mips 0–3 (an 8×8 thread group, each thread 2×2 pixels, a reduction in group memory), dispatch 2 mips 4–6 from mip 3. **Two dispatches at every tier**: WebGPU allows 4 storage textures per stage, and one dispatch for all mips on Full does not give a gain worth a separate path (the pass is ~0.03 ms: to be checked by measurement).
- Our own texture (`ScreenEffects`) with per-mip views, imported into the graph (the pattern from `Sky.cpp`).

### 3.2. The colour history with mipmaps

- RGBA16F, full resolution, mips down to ~1/64. **rgb** = the HDR colour (before fog, §2.1, multiplied by the frame's exposure: `historyExposure`, converted on read), **a** = this frame's linear depth (from the pyramid): so that SSGI can detect holes in the history (§4.4) without a separate previous-frame depth texture.
- Creation: a compute pass instead of a copy (`copyTexture` cannot add depth): mip 0 from the colour and the pyramid, then the mips: colour as a 2×2 box (prefilter), depth in alpha: the same as in the pyramid (pixel texel · 2^k), in the same pass (two dispatches as for the pyramid). Mips only with SSGI (SSR without SSGI: only mip 0 as today, unless a measurement shows a gain from blurred reflections: stage 1).
- With SSGI, far samples read from higher mips: mip ≈ log2(the sample's distance in full-resolution pixels / the sample spacing): less noise, better cache use.

### 3.3. Reprojection and history rejection (library)

`me_screen.slang`:
- `meScreenReproject(uv, motion)` → the previous frame's uv (from the motion vector: `uv − motion`),
- `meScreenPrevUv(positionWS)` → uv through `prevViewProj` (a static point; for SSGI and SSR samples: the motion of the object in the sample is not known anyway),
- `meHistoryWeight(depthNow, depthPrev, normalNow, normalPrev)` → a weight 0..1 (rejection by a relative depth difference > ~5% and by the normal),
- `meBilinearWeights(uv, size)` → 4 weights + the texel, from which accumulation takes a (depth-)weighted average of 4 history samples: bilinearly weighted without smearing edges.

### 3.4. Bilateral upsampling (library)

`meBilateralUpsample(uvFull, depthFull, normalFull, …)` → the weights of 4 low-resolution texels: bilinear × `exp(−|Δz| / (σ·z))` × `max(0, n·n_i)^k`; when the sum of weights ≈ 0 (a thin object visible only at full resolution): the texel with the nearest depth. Used when reading in the material (§3.6) and in a possible separate upsampling pass.

### 3.5. The normal reconstructed from depth

Pixels without a prepass normal get a normal from depth differences in the effects (the smaller of the left / right and up / down differences: no jumps at edges). One function in `me_screen.slang`, used by GTAO, SSR and SSGI.

### 3.6. Reading in the material or a separate pass to full resolution

Two variants to measure in stage 3:
- **A. Reading in the material** (the default design): the material reads 4 low-resolution texels (SH + depth + normal) and does the bilateral upsampling; zero full-resolution memory, correct MSAA edges (§2.3); the cost is in the opaque pass (12 texture reads per pixel).
- **B. A separate pass**: 2 full-resolution RGBA16F textures (33 MB at 1080p), the material reads 2 texels; upsampling once per pixel (not once per overlapping fragment), but MSAA edges and objects in front of objects (opaque overdraw with a different `z`) get the value of sample 0.

### 3.7. What came out of stage 1 (changes against the design)

- **SSR without SSGI stays with a copy** of mip 0 (`copyTexture`), without the pyramid and mips: a compute pass with depth in alpha and mips cost +0.073 ms at 1080p (`outdoor`: +3.5…4.3% GPU), and SSR reads neither the pyramid nor the mips (a linear march over full-resolution depth). What is shared is the texture and its **new place in the frame** (before water, air, fog and transparents: §2.1); the SSR image in the test (`render_tests`) is unchanged (an average change of 0.101 as before). The pyramid and the history with mips are created only with SSGI (then the history has a "with depth and mips" flag; SSGI does not read a history made by a plain copy).
- **Blurred SSR reflections from mips**: done in §18. The description before the change: not done: SSR today has one ray per pixel without roughness (the smoothness threshold `minSmoothness`), so a roughness-dependent mip would have nothing to blur without changing SSR itself (open issues).
- **The screen pass layout**: `ScreenEffects::screenSet` / `screenPipeline`: our own layout (a UBO, 8 textures without a sampler, a linear and a point sampler with mips, 4 storage images), per-frame set pools; SSGI uses it as set 1 next to the frame set (like fog).
- **The prepass with alpha clip**: a pipeline with the graph's `psShadow`, colour mask 0 (`PipelineDesc::writeColor`), only with SSGI (both changed later: section 22); the cost in a forest scene with alpha-clipped leaves +0.19 ms GPU (benchmark). A test material `shaders/defaultclip.slang` (the default with a leaf mask) for `render_bench --clip-leaves` and tests.
- The pyramid: mips 0–7 (down to 1/128) in two dispatches; the linear depth of the sky = 65000 (fits in the history's half floats).

## 4. Tracing (stage 2): the visibility mask

Technique: horizons with a visibility mask (Therrien, Levesque, Gilet, "Screen Space Indirect Lighting with Visibility Bitmask", 2023). The rationale for the choice (task): a cost on the order of GTAO, little noise with a few directions per pixel, and a mask with a constant thickness lets light through behind thin objects (poles, trunks, characters), which a classic horizon (HBIL) darkens entirely. AO comes from the same mask, so with SSGI on **the GTAO pass does not run**.

### 4.1. The `SSGI Trace` pass (compute, low resolution)

| Level | Resolution | Slices (directions) per pixel | Samples per slice side | Filter iterations |
|---|---|---|---|---|
| Low | ¼ on each axis (1/16 of the pixels) | 1 | 6 + 2 far | 3 (history 30 frames) |
| Medium | ¼ on each axis | 1 | 8 + 2 far | 4 (history 30 frames) |
| High | ¼ on each axis | 2 | 8 + 2 far | 4 (history 30 frames) |
| Ultra | ½ on each axis (1/4 of the pixels) | 2 | 8 + 2 far | 4 (history 30 frames) |

(Filter iterations as of §20, histories as of §23, resolutions as of §25: before it Medium and High worked at ½. To be adjusted by measurement in stages 2–3; budgets: High ≤ 1.0 ms, Medium ≤ 0.6 ms, Low ≤ 0.35 ms including the pyramid, history mips, denoising.)

For a low-resolution pixel (depth from the pyramid at the tracing resolution's mip, the normal from the prepass at the texel centre):

1. The slice direction φ: interleaved gradient noise (IGN) with a per-frame offset (an R2 sequence from the frame number: in sync with the TAA jitter with a different base, so the pattern does not resonate), plus a rotation by π/slices for consecutive slices.
2. On each side of the slice N samples at distances distributed exponentially (`t²`) up to the radius `radius` (metres, converted to screen pixels with a limit of `maxRadiusPx`), offset by noise.
3. A sample: the view position from the pyramid (the mip by distance in pixels), the front horizon θ_f = the angle to the sample, the back one θ_b = the angle to the sample moved by the **thickness** away from the camera. Angles relative to the normal projected onto the slice (n), sectors = 32 equal angle intervals in [n − π/2, n + π/2]; the bits between θ_f and θ_b are occluded.
4. Light: for bits newly occluded by the sample (`sample_mask & ~occluded`) the radiance from the colour history at the previous frame's uv (`meScreenPrevUv`, mip by distance), if the sample's surface faces the pixel (the sample's normal) and the history is valid (§4.4); otherwise the fallback in the sample's direction. Added to the SH with the sectors' solid angle weight (`|sin θ| Δθ Δφ`, slices parametrized relative to the view as in GTAO).
5. At the end of the slice: unoccluded bits (off screen, beyond the radius, nothing occluded) → **the fallback** in the sector's direction (8 groups of 4 bits), added to the SH; the same loop gives cosine-weighted visibility (AO).

**The fallback = one function**, `meBaseRadiance(light, positionWS, dirWS)` in `me_baselight.slang` (`meIndirectFallback` until the base light was made one place, [base-light.md](base-light.md)): the light the surface brings along, else the sky radiance from L2 harmonics (the cosine convolution inverted) or the `AmbientLight` gradient, × the fallback intensity from the settings. This is the hook point for baked light and world-space GI: SSGI does not know where the fallback takes its light from. On surfaces whose base light already holds the still surroundings, SSGI leaves out the samples that are in it (base-light.md, section 5).

### 4.2. The result: L1 SH in YCoCg

- Incoming radiance (screen + fallback) as SH: **luminance Y: L1 (4 coefficients)**, chrominance Co, Cg: L0 (the average). 6 values per pixel.
- Textures (RGBA16F, because WebGPU does not write `rg16float` in storage): **A** = Y (L0, L1x, L1y, L1z), **B** = (Co, Cg, visibility, the pixel's linear depth: for upsampling). A third, **C** = RGBA8: the normal (octahedral, rg), the history length (b): from accumulation (§5).
- Full L1 RGB (12 values) only if a measurement shows a clearly better image (stage 3).
- In the material: Y(n) from the non-linear L1 reconstruction (Hazel, "Geomerics": non-negative, more accurate for lights close to the hemisphere than the linear one), chrominance as a fraction of the L0 luminance (`Co/Y0`, `Cg/Y0`) multiplied by Y(n): no colour shifts in dark directions.

### 4.3. Multiple bounces

The colour history contains the previous frame's SSGI light, so further bounces come by themselves (one frame per bounce). The **Bounce** setting (0..1, default 1) multiplies the radiance of screen samples in tracing: 1 = physical (in a closed white room the brightness grows convergently to a limit of ~1 / (1 − albedo × coverage), as in reality), less = weaker multiple bounces (the first one too, because they cannot be separated in the history: described in the manual). The feedback is stable (each bounce multiplied by an albedo < 1); a test in stage 2: a closed room with white walls does not grow without bound.

### 4.4. Screen edges and holes in the history

- A sample whose previous frame uv is off screen or near the edge: its light contribution smoothly turns into the fallback (the last ~5% of the screen), the occlusion stays.
- A hole in the history (a freshly revealed place): the depth from the history's **a** channel at the previous frame's uv differs from the expected one (the sample's distance from the previous frame's camera) by > ~10% → the fallback instead of the colour (not black, not the colour of something else).
- A sky pixel (depth 1) does not occlude; a ray there takes the fallback.

### 4.5. Emission

Glowing materials are in the colour history like everything else, so they light their surroundings with no extra work (a test in stage 2: a glowing panel next to a wall).

### 4.6. AO

The visibility from the mask (the cosine-weighted part of unoccluded sectors) goes to **B.z**, filtered together with the SH. With SSGI on: GTAO does not run, binding 16 gets a white dummy (`meFrame.ao.x = 0`), and the material takes the visibility from SSGI (specular occlusion, optional darkening of direct light like today's `ao.y`). With SSGI off, GTAO works as today. (Since then it also runs beside the surface cache and live light: [ambient occlusion](ambient-occlusion.md).)

### 4.7. What came out of stage 2 (changes against the design, after image tests)

The first version of the tracing from §4.1 gave a good image in the open, but in a room seen from the inside the sky light came in almost as without SSGI (the floor of a closed room 0.46 versus 0.46 without SSGI in the `render_tests` test). Changes, each checked by a test (`tests/ssgi_test.inl`, debug views):

- **A depth pyramid without the minimum.** The texel of mip *k* is the depth of one full-resolution pixel (the top-left one in the 2^k block), and the sample point is reconstructed exactly at that pixel. A minimum read at the texel centre raised points above a surface seen at a grazing angle: flat ground occluded itself (visibility ~0.5 instead of ~1). The colour history keeps the depth of the same pixel in alpha, and SSGI reads it from the same mip and texel (without filtering), so the history hole test compares the same place. **The texel from uv computed as `pixel >> k`, not `uv · floor(size / 2^k)`**: with sizes that are not a power of two (360 px) the latter hit another texel, the history looked invalid and occluders got the sky (the main leak in the closed room).
- **Far samples.** After `steps` samples within the radius, two further ones: at 2–3× the radius and **at the screen edge** (the last thing the screen shows in that direction: a wall, a ceiling, the sky). Samples further than the radius (in pixels or in metres) occlude like a classic horizon (everything from itself to the tangent plane), because far away the screen shows large surfaces, and a few samples with a constant thickness left gaps between them through which the sky came in. Near samples keep the thickness (light behind thin objects: the post test −2…−10% of the brightness of the wall behind it). The thickness grows with the distance from the pixel (`max(thickness, 0.3 · distance)`).
- **Directions the screen does not show.** In a slice, rays between the direction to the camera and the direction to the last visible point leave the frame *before* what the screen shows (e.g. the ceiling above the camera). They are neither occluded nor open: they get **the average light of what is known** (open sky + the light of occluders from the history, weighted by solid angle). In a closed room those are dark walls, in the open a mix of sky and lit ground (a try with "sky × openness" darkened a shaded wall in the open by 40%, because the bright ground in front of it counted as "occluded"). For visibility (AO) these directions enter with the openness of the known part.
- **An occluder without a valid history** (a hole, the screen edge) gets the same average and counts in it as dark: the sky in that place was the second leak in the room. **The exception: the first frame after a cut** (no colour history at all): occluders get the fallback, so the frame looks as without SSGI, and then SSGI converges to its result (in a closed room in ~20–40 frames; without this exception the first frame of an interior was almost black).
- **Test results** (Full, 640×360): a room with a window: the floor corner 0.32 (sky 0.46), at the sun patch 1.0, the floor by a red wall r/g 2.05 (sky 0.81); a closed room 0.04 (sky 0.46); a glowing box lights the floor next to it (0.99 versus 0.03 switched off), the brightness after 60 and 120 frames is the same; the open: ground 0.93 (sky 0.89), a shaded wall 0.80 (0.66: the bounce from the lit ground), a post in front of a wall −9%; a camera rotation: the largest change between frames 0.004 (without SSGI 0.004).
- **Small, very bright emission** (a glowing 0.6 m box in a dark room) gives blotches and circular streaks: a few samples per pixel hit it rarely, and denoising smears the noise into low frequencies. This is a limitation of the screen-space method: small light sources should have a point light (the manual, open issues).

## 5. Denoising and upsampling (stage 3)

### 5.1. Temporal accumulation (`SSGI Temporal`, low resolution)

- An SH history separate from the colour history: sets A / B / C in two copies (ping-pong), persistent per target.
- Reprojection from motion vectors (full resolution, at the pixel that the low-resolution texel holds: the top-left of the block: `meScreenBilinearLow`, §15), 4 history texels with bilinear weights × `meHistoryWeight` (depth from B.w, the normal from C). A sum of weights ~0 → rejection (history length 0).
- The per-pixel history length (C.b, up to `maxHistory`: 30 frames since §23): `α = max(1 / (length + 1), 1 / maxHistory)`: freshly revealed places converge quickly.
- Anti-lag: §23; variance: §16 (replaces the fast history and the history fix described below). ~~Clamping the history to the range of the raw result's neighbourhood~~: withdrawn after the atrium (§15: crawling blotches, darkening). Instead of it (until §16) a **fast history** of luminance (C.a, 2 frames, input: the raw luminance averaged on the pixel's plane, 4 samples from a circle of ~3 texels): when the long history deviates from the fast one by more than `k ·` the fast one's noise + 5%, the long one is counted as shorter (without clamping). A young history (< 8 frames) gets, instead of its own sample, a wide gather of raw samples from the same surface (*history fix*). The history is converted by the change of pre-exposure.
- A camera cut, a map / instance change, a resolution change, enabling SSGI: history length 0 in the whole image (the first frame = the raw result after the spatial filter, with the fallback where there is no colour history yet: no black frame).

### 5.2. The spatial filter (`SSGI Filter`)

A joint bilateral à-trous 3×3 (step 1, then 2 with two iterations): weights from the **plane** (the sample's distance from the pixel's plane: normal + depth, not just the depth difference: a floor at a grazing angle does not fall apart), the normal (`dot^8`) and luminance (σ from the accumulation's variance); the strength (the range of the luminance weight) depends on the history length: little history → stronger. 3 iterations (Low) or 4 (§20; at first 1 and 2); separable vs. à-trous chosen after measuring.

### 5.3. Upsampling

Variant A (§3.6) in the material, unless a measurement shows a clear advantage of B. Transparents do not read SSGI (section 24: they take a grid made from it).

### 5.4. Debug views

Scene view → draw mode (like the shadow views): raw SSGI, after accumulation, after the filter (indirect light without albedo), AO from the mask, history length, rejected pixels.

## 6. Applying it in lighting (stage 4)

### 6.1. One entry point

`me_lighting.slang`: `float3 meIndirectDiffuse(float3 positionWS, float3 normalWS)`: returns what multiplies `diffuseColor` (irradiance / π):
- SSGI on (`meFrame.ssgi.x`) and an opaque material: bilateral upsampling of 4 texels, evaluating the SH for `normalWS` (with a normal map), × intensity. **No multiplication by AO** (the visibility is in the SH),
- otherwise: `meAmbient(n) × AO` as today.

`meShadeLit` uses only this function. Test: the open with SSGI ≈ without SSGI (double darkening would be visible at once).

**Done (stage 4):** `meIndirectDiffuseVisibility(positionWS, normalWS, out visibility)` (visibility −1 when the light came from the sky: then the caller applies AO as before) and `meIndirectDiffuse(positionWS, normalWS)` (with AO in the sky branch). Luminance from the linear L1 evaluation (`0.282 · L0 + ⅔ · 0.489 · L1·n`, clamped to ≥ 0); for a uniform sky over the hemisphere it gives exactly the sky radiance, and the open space test comes out at 0.93 versus 0.89 without SSGI (ground): the non-linear reconstruction (Hazel) was not needed. Chrominance as a fraction of the L0 luminance. Specular occlusion: Lagarde's formula from the SSGI visibility; the optional darkening of direct light (`AmbientOcclusion.directLightingStrength`) from it too. The Shader Graph and VFX Graph node "Indirect Light" (`input.indirectlight`: Color, Visibility) and the engine input `ambient.indirect`.

### 6.2. Specular reflections

Specular occlusion from the SSGI visibility (Lagarde's formula from AO and roughness) instead of multiplying by GTAO. Optionally (a measurement in an interior): for very rough surfaces, when SSR misses, the SH in the reflection direction instead of the sky.

### 6.3. Who uses it

- Automatically, without changes in projects: lit Shader Graph materials (the "Lit" master → `meShadeLit`), the default material, terrain (it is in the prepass), alpha-clipped objects (the prepass with clip, §2.2).
- Transparent materials and lit particles: the grid of section 24.
- Not used: the water surface, volumetric fog, clouds, underwater scattering: `meAmbient` / `meAmbientAverage`.
- The Shader Graph / VFX Graph node **"Indirect Light"** (position, normal → colour): the same light in opaque materials; in transparent ones that of the grid (section 24). Renderer features in C++: the same functions from the shader library.

## 7. Frame order

```
Shadows → Sky / Clouds / Fog (compute) → extensions record
→ Depth Prepass (+ alpha clip: depth only)          [MSAA: + Resolve (prepass), sample 0]
→ Camera Motion + Object Motion                      (only with SSGI here; otherwise after Opaque as today)
→ Depth Pyramid (2 dispatches)                       (SSR or SSGI)
→ Contact Shadows
→ GTAO (+ Blur)                                      (only without SSGI)
→ SSR                                                (history of the previous frame)
→ SSGI Surfaces → SSGI Trace → SSGI Temporal → SSGI Filter ×3–4 → SSGI Stabilize      (history of the previous frame)
→ Opaque (materials: meIndirectDiffuse, SSR, contact shadows)
→ [MSAA: Far Depth + sky/clouds into the background + Resolve]   or   Sky + Clouds
→ Color History (+ mips)                             (SSR or SSGI; for the next frame)
→ extensions after sky (water) → Aerial Perspective → Fog Apply → Transparent / VFX
→ TAA → DoF / Motion Blur → Post
```

## 8. Formats and memory (1920×1080, per render target)

| Resource | Format | Resolution | Memory | Persistent |
|---|---|---|---|---|
| Depth pyramid (mips 0–6) | R32F | full + mips | 11.1 MB | yes (own mip views); SSR or SSGI |
| Colour history (mips 0–6) | RGBA16F | full + mips | 22.1 MB (today 16.6 MB without mips) | yes; SSR or SSGI |
| SSGI raw A, B | RGBA16F | ½ (Ultra; the others ¼) | 8.3 MB | from the graph's pool |
| SSGI history A, B, C × 2 | RGBA16F (C: normal, history length, the second moment of luminance: §16; twice as wide: §23) | ½ | 33.2 MB | yes |
| SSGI result A, B × 2 (§23) | RGBA16F | ½ | 16.6 MB | yes (read by materials) |
| Motion vectors (without TAA) | RG16F | full | 8.3 MB | from the graph's pool |

Ultra in total ≈ 91 MB (of which 16.6 MB, the SSR history, existed already); the other levels (¼) ≈ 50 MB (the pyramid and colour history stay at full resolution).

## 9. Where the code lives

**In `me.render.universal`, as a separate class `ScreenSpaceGI`** (`src/ScreenSpaceGI.*`, `shaders/ssgi.slang`, `shaders/lib/me_ssgi.slang`) next to `ScreenEffects` (the shared infrastructure), not in `ScreenEffects` and not in a separate package:
- a separate class, because SSGI has its own state per target (the SH history), its own set layout (several storage outputs per pass, §1) and can be disabled without a trace in the frame (zero passes when off): `ScreenEffects` stays with the infrastructure and the existing effects;
- not a separate package / `RendererFeature`, because (1) the result is read by the shader library (`me_lighting.slang`), which projects' materials compile with: a package cannot inject code into `meShadeLit` without recompiling materials, (2) it needs set 0 bindings and `MEFrame` fields, (3) it has to sit in the middle of the frame (between the prepass and opaque, with motion vectors moved before opaque), which `RendererFeature` injection points (`BeforeOpaque` is before the prepass) do not give. This is the same reason probe GI was in the renderer package.
- Extension points are enough for light **sources**: an extension that draws in the prepass and opaque (terrain) is in SSGI automatically; baked light and future world-space GI plug into the base light ([base-light.md](base-light.md)).

## 10. Renderer tiers

| | Full | Compat (Vulkan 1.1+) | WebGPU |
|---|---|---|---|
| Depth pyramid, history with mips | full | full | full (a sampled view of the previous mip, storage write-only) |
| SSGI | as in the settings | at most High (`tierLimits`: `ssgiQuality ≤ 3`; Medium before §25; measured in the benchmark) | as Compat (the Compat tier; RGBA16F and RGBA8 storage in WebGPU core, 3 storage images per pass) |

All of this is compute with RGBA16F / R32F / RGBA8 storage images (WebGPU core), at most 4 storage images and ≤ 12 sampled textures per pass (WebGPU limits: 4 / 16). The shader entry point is the same at every tier. Limits in `SceneRenderer::tierLimits`. Today Compat disables GTAO and SSR (the prepass was too expensive there); SSGI on Compat has the prepass anyway (contact shadows already enable it there).

## 11. Behaviour on changes

| Event | What happens |
|---|---|
| a camera cut (`SceneView::cut`), a map / instance change | the SH history: length 0 (no black frame: the raw result + the fallback); the colour history stays, but is invalid (§4.4 detects the mismatched depth) |
| a target resolution change | textures recreated, the history invalid (like a cut) |
| enabling / disabling SSGI, a quality level change | like a cut; disabled SSGI frees the SH history memory after kFramesInFlight frames |
| `renderOrigin` jumped (1000 m steps) | the history in relative positions: motion vectors and `prevViewProj` are in this frame's render space, so reprojection works unchanged (like TAA) |

## 12. Configuration (stage 5)

| Where | What |
|---|---|
| Map environment (`EnvironmentSettings::ssgi`, volumes, the "Screen Space GI" effect) | `enabled`, `intensity`, `radius` (m), `thickness` (m), `bounce` (0..1), `fallbackIntensity` (sky / `AmbientLight` in unoccluded directions) |
| Quality levels (`QualityLevel::ssgiQuality`) | 0 off, 1 Low, 2 Medium, 3 High, 4 Ultra (§4.1) |
| C# | volume fields (like other effects), `GraphicsSettings.QualityLevel`; the player override `GraphicsSettings.ScreenSpaceGI` (like contact shadows) |

## 13. Open issues

- **Object motion vectors in SSGI / SSR samples.** Done in both: a sample's colour is read where its motion vector says it was, not where a still point would have been ([reflections](reflections.md), section 5).
- **Upsampling variant B (a separate pass to full resolution) was not measured.** Variant A (reading in the material: 4 texels × 3 textures) costs as much in the opaque pass as the difference in `Opaque` time with and without SSGI (benchmark); variant B would need 33 MB of full-resolution textures and would give wrong values on MSAA edges and with overdraw (§2.3, §3.6). Proposal: measure it when there is a scene with heavy opaque overdraw, in which reading in the material would happen many times.
- **Full L1 RGB (12 values) was not compared** with the L1 luminance + L0 chrominance variant. Coloured bounce (a red wall → the floor r/g 2.05) works with L0 chrominance; the difference would be visible only with two strongly differently coloured sources from different sides of one surface. Proposal: an extra RGBA16F texture (Co, Cg L1) behind a quality flag, an image comparison.
- ~~**SH in the reflection direction for rough surfaces**~~: done in §18 (for all roughness values, by visibility). The description before the change: not done; today environment reflections are the sky cubemap darkened by visibility (specular occlusion). Proposal: for roughness > 0.6, mix the sky with `meSsgiIrradiance(sh, chroma, r)`.
- ~~**Small, very bright light sources on screen**~~ Mostly done in §20. The description before: (a glowing 0.6 m object in a dark room): the circular streaks were largely gaps in the sample distances (§15, item 1, fixed); more noise near such sources remains. Proposal: weighted sampling (more directions towards bright history pixels: e.g. a list of the brightest texels of mip 5) or limiting a single sample's luminance relative to the neighbourhood average before accumulation.
- **Directions the screen does not show** get the fallback × the openness of known directions (§16; previously the average light of what the screen shows, §4.7). This is an approximation: a camera looking from a dark interior at a bright cave mouth gets too much light in the depth. The proper solution: world-space GI plugged into the base light ([base-light.md](base-light.md); e.g. radiance cascades) and used for these directions too.
- **Blurred SSR reflections from history mips**: not done (SSR has one ray without roughness, §3.7).
- ~~**The anti-lag threshold (§5.1, §15).**~~ Done in §16 (temporal variance from the second moment). The description before the change: with `k = 1` (the fast history's noise + 5%) the difference of two noisy histories exceeds the threshold from noise alone in some pixels: the long history is then shorter than it could be, and the history fix works more often (the cost of `SSGI Temporal` ~0.14–0.24 ms instead of ~0.07 before the atrium). A threshold from the noise of both histories × 2–3 removed false alarms, but a room took 3× longer to reach equilibrium after an object passed (the bounce loop). Proposal: a per-pixel temporal variance (a second moment in the history, a separate channel) instead of a spatial one, then the threshold can be tight and rarely false.
- ~~**The GTAO test in `render_tests`**~~ that had been failing: replaced, and GTAO repaired ([ambient occlusion](ambient-occlusion.md)).

## 14. What came out of stages 5–6

- **Settings:** the `ssgi` environment effect (*Screen Space GI*: enabled, intensity, radius 3 m, thickness 0.5 m, bounce 1, fallbackIntensity 1), `QualityLevel::ssgiQuality` (default levels: Low 1, Medium 2, High / Ultra 3), the player override `GraphicsSettings.ScreenSpaceGI` (C#, `withQualityOverrides` in the client and the editor's game view). C# volumes change parameters by text (`"ssgi.intensity"`) like any effect.
- **Renderer tiers:** Compat and WebGPU at most Medium (`tierLimits`), measured in the benchmark: the SSGI passes alone ~0.4–0.5 ms on both; on Compat the prepass is added (which does not exist there without SSGI). All passes are compute with RGBA16F / RGBA8 / R32F, at most 3 storage images per pass: WebGPU core.
- **Budgets:** in stage 6 met on an RTX 3070 (High +0.56…0.93 ms, Medium +0.40…0.53, Low +0.08…0.27, net of GTAO); after the fixes from §15 High +0.63…1.09, Medium +0.47…0.70, Low +0.12…0.31: the Medium and High budgets adjusted to 0.7 and 1.1 ms (rationale: [ssgi-benchmark.md](ssgi-benchmark.md), "Fixes after the atrium"). Without SSGI the frame cost is within noise of the state after removing GI.
- **`MEFrame::reserved0`:** always 0, in place of the former `gi0`: shaders compiled with the library from the probe GI days (e.g. VFX effects compiled that day) read a "GI on" flag there and sampled probes from SSGI textures (+0.31 ms in the transparent pass in the `vfx` scene).
- **A scene in MultiShowcase:** the Atrium map (a portal from the Laboratory) with a day cycle and SSGI on / off and quality switches: added later; it showed the bugs described in §15. **Not done in this task:** a play mode test with two clients on different backends (done: `build.bat test` with the editor self-test, `render_tests` / `webgpu_tests` on Full, Compat and WebGPU, `render_bench` on three backends).

## 15. Fixes after the atrium (MultiShowcase)

The atrium scene in MultiShowcase (a room with a red and a green wall, windows, a skylight, a day cycle, a character with a third-person camera) showed what the image tests did not catch: **swirls and circles on the floor, flicker while walking, "smoke" blotches, streaks when turning the camera, a dark halo on the wall behind the character**. The tests from stages 2–6 had a static camera, evenly lit rooms and nothing that moves. The bugs were in the tracing and accumulation themselves, not in the scene. New tests (`testScreenSpaceGIStability` in `tests/ssgi_test.inl`, `render_tests --ssgi-only` runs only the SSGI tests) recreate game conditions: TAA, automatic exposure, a room lit by small sun patches, moving objects (with and without motion vectors, like an animated character), a camera circling the room, and the atrium itself with the game camera.

**Causes (from the most important):**

1. **Gaps in sample distances → circles.** Near samples covered the screen up to the radius (≤ 128 px at 1080p at half resolution), the first far sample always lay at 2–3 radii, the second at the screen edge. What lay between the radius and 2 radii, or further than 3, no point saw. A bright sun patch or a dark object at exactly that distance from a floor point gave it light or shadow, closer and further not: **rings around every bright patch and every object**, moving and flickering when something moves. Now the first far sample lies anywhere between the radius and the screen edge (uniformly in the logarithm of distance, somewhere else every frame); accumulation averages the whole range.
2. **A far sample as a horizon → halos and circles around objects.** Every sample further than the radius (in metres) and every far sample closed the whole hemisphere below itself like a classic horizon, also when it hit a character standing a few metres in front of a wall (a big dark blotch on the wall behind the character). Now only a far sample that hit a **large surface** is a horizon: the screen next to it (across the direction, at a third of its distance) has a similar depth. A character or a post occludes only as much as follows from the thickness.
3. **Clamping the history to the raw result's neighbourhood → crawling blotches.** With a few samples per pixel the neighbourhood range jumps from pixel to pixel; a history clamped to it (and shortened on a large clamp) became "smoke" that crawled with movement. On top of that, clamping to a noisy, skewed distribution (rare bright samples from sun patches) darkened the result. Now (§5.1) nothing clamps the history: next to the long luminance history there is a **fast history** (2 frames) of the spatially averaged raw result (4 samples from a small circle on the same plane); when the long one deviates from the fast one by more than its noise (+5%), the long one is counted as shorter (it takes in new samples faster). A young history (a revealed fragment, after a cut, after a light change) shows a **wide gather** of raw samples from the same surface (8 samples on a circle with a radius of 2% of the height, a random rotation per 4×4 texel tile: coherent reads), fading out by 8 frames of history.
4. **The low-resolution texel in the wrong place → drift and streaks.** The low-resolution texel `t` holds pixel `t·2` (the top-left of the block), and accumulation and reading in the material treated it as the block centre. Each reprojection shifted the history by a quarter of a texel; with a slightly moving third-person camera, repeated every frame, this gave streaks. `meScreenBilinearLow` (the `me_screen` library) computes the weights for the right positions.
5. **Sky light in directions beyond the screen edge.** Points near the top edge (walls under the ceiling) and the floor near the bottom corners saw only "nothing" in some directions: they got the sky: a blue band moving with the camera and a blue haze in the corners. Now beyond the last seen surface (when it was not the sky) directions are unknown and take the average light of the known ones; when almost nothing is known: the light of what the screen shows around (the coarsest mip of the colour history, filtered), not the sky.
6. **The bounce loop and responsiveness.** Bounced light goes through the previous frame's image, so with a long history (24 frames) and white walls (a loop gain of ~0.7) a room took seconds to reach new light. The fast history (item 3) shortens this to ~30 frames (closing a window: 27–30 frames to within 2/255 of the final result, previously over 60).
7. **Minor:** the SSGI history is in the pre-exposure units of its frame: it is now converted on an exposure change; a target not drawn for longer than 0.5 s (e.g. the editor's Game view behind another tab) counts as a camera cut (TAA, motion and SSGI histories too old to reproject); Medium has two filter passes (like High): on Compat / WebGPU (at most Medium) the noise with a static camera dropped from 0.37% to 0.12–0.17% of pixels changing by > 4/255 (Full 0.09%).

**Test results (Full, RTX 3070, old code → new):** the image change 20 frames after two crates pass 0.060 → 0.015; closing a window: > 60 → 27 frames; noise with a static camera 0.18% → 0.09% of pixels; the atrium floor's structure (a 9×9 average versus 61×61) 0.017 → 0.010 (without SSGI 0.002; the rest is a fine grain of light). Rooms after convergence are darker than in the tests of stages 2–6 (the corner of the room with a window 0.32 → 0.17, the closed room 0.044 → 0.008): the old numbers were measured after 40 frames, when the result was still coming down from the bright first frame (without the fast history the closed room after 40 frames: 0.23).

## 16. Rebuilding the tracing and denoising (noise in dark places, dirt, black areas in motion)

After §15 SSGI still gave **strong noise in dark places**, a "dirty" image with **irregular blotches** and **black areas when moving the camera**. The causes were in the algorithm's foundations, not in its parameters; successive heuristics from §4.7 and §15 masked them. Changes (all in `shaders/ssgi.slang`, `me_lighting.slang`, `ScreenSpaceGI.cpp`):

1. **Black areas in motion: history validation on a coarse mip.** The history hole test compared the sample's depth with the colour history's alpha *at the same mip as the sample*, and a mip's alpha is the depth of one (top-left) pixel of the 2^k block. With a static camera the block matched the sample's pixel exactly (perfect agreement), but after a camera move the reprojection hit another pixel of the block, and on uneven and sloped surfaces almost every far sample looked like a "hole". Holes counted as **dark** in the average known light (§4.7), so everything darkened in motion, in blotches following the block grid. Now the history depth is always read from **mip 0 at the exact pixel** of the reprojection (valid regardless of motion), and holes get the average light of valid occluders (they do not count as dark); without any, the fallback towards the normal × openness.
2. **Blotches crawling with the camera: a point read of a coarse light mip.** A sample's light was taken with `Load` from a mip up to 6 (a 64×64 px block): a jump in value when the image shifts by a block. Now `SampleLevel` (filtered, trilinear) from mip `log2(distance) − 4`.
3. **Noise in dark places: the filter's luminance weight relative to the pixel's value.** The luminance tolerance in à-trous was proportional to the centre's luminance, so in dark places (where noise is largest relative to the signal) it was almost zero and the filter smoothed nothing. Now, as in SVGF, the tolerance is `4 · σ` of luminance: σ from the **temporal variance** (the second moment of luminance in the history, channel C.a) or, with a young history (< 4 frames), from the spread of the filter's 9 samples.
4. **"Dirt" and irregular shapes: anti-lag and the history fix.** The 2-frame fast history and a threshold from the noise of 4 spatial samples (§15 item 3) in dark rooms (rare bright samples from sun patches) triggered anti-lag from noise alone: the long history was constantly shortened to ~2 frames, and a young history got a wide gather of 8 samples from a circle rotated **per 4×4 tile**: hence blotches shaped like tiles and circles. Now anti-lag compares the history with the average raw luminance of 3×3 samples (every 2 texels, on the pixel's plane), and the threshold is `3 · σ_temporal / √weights + 10%`: σ from the history includes the rare bright samples, so their absence in the neighbourhood is not a "light change". It works from 4 frames of history. The history fix was removed: a young history is smoothed by the filter (spatial variance, item 3).
5. **Gaps between samples: the sky through walls.** With a constant thickness, a few samples on a large surface (a wall, a ceiling) occluded only narrow angle intervals, and the sky came in through the gaps between them: randomly every frame, i.e. noise. The heuristic "a far sample on a large surface = a horizon" (§15 item 2) closed this only for 2 samples. Now: a sample lying **on the same surface as the previous one** (a depth difference < thickness + 5% of depth) also occludes all angles between them (the surface between them). Large surfaces close the hemisphere without gaps, thin objects in front of a background still let light through behind them. Far samples (2 per side) are stratified in the logarithm of distance between the radius and `max(2 × radius, ½ screen height)` and treated like near ones (no special horizon and no neighbour check: −2 depth reads per sample).
6. **Off-frame directions.** Instead of "the average known light" (dependent on whether the last sample at the screen edge hit the sky: a jump with a small camera move), directions in which the march left the screen before its reach take **the fallback × openness** of the known directions. An interior stays dark at the edges (openness ≈ 0), terrain gets the sky, and the result changes smoothly.
7. **Negative SH → black dots.** L1 luminance evaluated for a normal facing away from the light gave negative values, clamped to zero (upsampling edges, normal maps, noisy dark corners). `meSsgiIrradiance` shortens L1 to `0.866 · L0`: then the cosine convolution is non-negative for every normal.
8. **Correlated noise.** The slice angle and the sample offset took IGN noise from two offsets of the same pattern: practically the same number (an offset IGN is a shifted copy), so the direction and the distances changed together and imprinted one pattern. Distances now have separate noise (a PCG hash).

Parameters: anti-lag `k = 3`, the filter's luminance tolerance `4 σ`, the far sample reach ½ of the screen height (`ScreenSpaceGI.cpp`); Low now has 2 filter steps (like Medium and High). The history's channel C.a: the second moment of luminance instead of the fast history. The image tests from §15 (`render_tests --ssgi-only`) and the measurements in `ssgi-benchmark.md` need to be repeated on this version: the numbers in §4.7 and §15 concern the previous code.

### 16.1. Moving objects (a trail behind a character)

A dark trail stayed on the ground behind a walking character (best visible in its shadow, where only indirect light lights the ground). The character occludes part of the hemisphere of ground points around it, and the ground does not move, so nothing rejected its history: the occlusion from where the character was faded over the whole history length (16–24 frames). Anti-lag does not catch it, because the change is on the order of the noise.

- **Tracing** reads the motion vector at the pixel of every sample that occludes new sectors. When it differs from the camera's own motion (`meScreenPrevUv` of a static point) by > 1 px, the sample lies on a moving object: it takes the light from where the object was in the previous frame (from the motion vector: previously from the static point's place, i.e. from the background behind the object), without the depth hole test. When moving objects occlude > 1% of the hemisphere, the pixel is marked (a negative depth in raw B).
- **Accumulation:** a marked pixel has a history of at most 4 frames; after the last marking the limit returns to the full length linearly over 8 frames. The frame counter is in C.b above the history length (`length + 64 · frames`, read with `meSsgiHistoryFrames`). Points the character stopped occluding regain brightness in a few frames.
- The anti-lag threshold: 5% (was 10%) beyond 3 σ.
- Object motion vectors are created only for entities whose transform changed (skinned meshes are drawn from the current pose, limb movement in place gives no vectors). A character animated in place is therefore not "moving" for SSGI: its arm waving fades as before, over the history length.

### 16.2. Single bright pixels (the sun partly covered)

When the sun is partly covered, automatic exposure brightens the image, and the few sun patches in the colour history become very bright, rarely hit samples. Anti-lag (§16 item 4) counted such a sample in the 3×3 neighbour average as a light change: it shortened their histories, so the bright sample was shown almost entirely: single bright pixels and specks around them.

- The average of raw samples in anti-lag takes each sample at most up to `history average + 8 σ + 50%` (σ: the temporal deviation from the second moment). A real light change raises all samples, so it still exceeds the threshold; one bright sample no longer does.
- When anti-lag sees no change, the pixel's raw sample itself is clamped to the same threshold (SH luminance and chrominance proportionally; the second moment from the clamped one). The threshold is wide, because rare bright samples belong to the real distribution: clamping too tightly darkened rooms lit by sun patches (§15 item 3). It works from 4 frames of history; a younger one is smoothed by the filter.

## 17. SSR: a screen-space march (a fix)

SSR (`screenfx.slang: csSSR`, half resolution) gave reflections almost only when looking from above. Two bugs:

1. **An inverted fade sign.** Confidence was multiplied by `saturate(-dot(v, r) · 4 + 1)`, which faded rays going *away from* the camera (every reflection of a floor seen from the side), and kept those going *towards* the camera (looking from above). Now rays returning towards the camera are faded (`dot(v, r) < −0.17`, zero at −0.5): they show what is behind the camera, off screen.
2. **The march.** 40 steps were spread over the whole ray in the world (60 m), mostly off screen, and a hit required the step itself to land within 0.4 m behind a surface: long rays skipped everything. Now the ray is clipped to the near plane and to the screen, the steps (8–48, roughly every 4 px) lie only on the visible segment, a hit is the ray passing behind a surface (in front → behind), refined by bisection (5 steps) and accepted when at that place the ray is behind the surface by at most the thickness (+2% of depth); otherwise it passed behind an object and goes on. Hits on the back of surfaces (the normal in the ray's direction) are rejected, the fade at the screen edge is computed at the hit point, and the fade with distance from the travelled path.

Limitations in this version: one specular ray, no blur by roughness, the material mixed SSR with the sky reflection from the smoothness `minSmoothness` (default 0.6; the default material has 0.25, so SSR did not affect it): changed in §18.

## 18. Environment reflections: SSGI in the reflection direction and SSR by roughness

Every surface reflects its environment (Fresnel: ~4% head-on for non-metals, up to 100% at a grazing angle), roughness only blurs it. Until now the only source of that reflection apart from SSR was the sky (a cubemap), so interiors reflected the sky, darkened by SSGI visibility, and SSR worked from smoothness 0.6 as a sharp mirror.

**1. The environment from SSGI (`me_lighting.slang: meShadeLit`).** With SSGI on, the material takes the SSGI harmonics once (`meSsgiSample`) and computes from them both the diffuse light (as before) and the environment light in the reflection direction `r`: `meSsgiReflection(sh, chroma, r, α)`: evaluating the SH through a lobe with a band factor of 1 from 1 (a mirror: the radiance itself) to 2/3 (a cosine lobe) along with the roughness α (`meSsgiEvaluate`, L1 shortened so the result is ≥ 0 in every direction). The environment reflection: `environment_SSGI · (1 − visibility) + sky · specularOcclusion(N·V, visibility, roughness)`: a closed environment (a room) reflects the room's light, an open one (terrain) the sharp sky cubemap. The former multiplication of reflections by specular occlusion at the end is gone (it would be double). It works like a cheap "live" reflection probe from what is on screen; without detail (L1).

**2. SSR by roughness.** The SSR pass does not know roughness (the prepass has no material), so it no longer writes a colour, only **the hit location** in the previous frame's image (uv), **the cone footprint** (`distance · focal_px / (receiver_depth + distance)`: how many pixels a cone with a half-angle tangent of 1 has in the mirror image) and the confidence. The material (`meReflectionsResolve`) takes 4 SSR texels around the pixel and for each reads the colour history (with mips; **the new binding 24** of the frame set, `MEFrame::ssr.z` = the exposure ratio, `.w` = the last mip) from mip `log2(footprint · α)` (the cone tangent ≈ GGX α), weighted bilinearly × confidence. Smooth surfaces get a sharp reflection, rough ones a blurred one; the transition from `minSmoothness` (default now **0.2**, was 0.6) over an interval of 0.15.

- The colour history now has mips also with SSR alone (previously a copy of mip 0; ~0.07 ms more at 1080p, `ssgi-benchmark.md`, stage 1), and the depth pyramid is built when SSR or SSGI is on. SSR starts working from the frame in which the history has mips.
- The exposure ratio is remembered in the SSR pass (`ScreenEffects::reflectionsExposureRatio`), because the frame data is filled after the new history is recorded.
- The Opaque pass reads the colour history in the graph (`reflectionHistoryTexture`), so writing the new history after it waits for the read.
- Limitations: blur from mips is an approximation of a cone (mips also average across object edges); there is one ray, in the specular direction, so a rough surface whose specular ray missed has no SSR (it takes layer 1). Reflection probes: a separate task.

### 18.1. Stretched thin objects in reflections

A sword's reflection stretched under it in streaks: a hit was accepted when the ray passed behind an object by at most the thickness (0.4 m), so rays from the floor passing the sword from behind "hit" it. Now after bisection SSR checks whether the depth jumps between the last point in front of and the first point behind the depth buffer (the edge of a closer object: the point in front sees something much further away). At an edge a hit requires the ray to reach the object's depth in the last bisection interval (+ up to 5 cm and 1% of depth); the thickness applies only on one surface without a jump (the surface's depth changing from pixel to pixel at a grazing angle). A ray that passed an object from behind goes on. Thin objects can have holes in the reflection where the ray enters their invisible side: a lesser evil than streaks.

## 19. The sky inside a closed room (a fix)

After §16 a sealed room was as bright with SSGI as without it (floor 0.48, the sky alone 0.46), and the check for it in `ssgi_test.inl` failed on every backend. Two causes in the trace:

1. **The wrong directions were taken as unknown.** Rays between the direction to the camera and the last thing a side of the slice saw leave the screen before they hit anything (§4.7). §16 item 6 marked the directions on the other side of that point (toward the horizon) instead, so the real unknown ones counted as open sky: the ceiling above the camera let the sky through. Now they are the unknown ones, on every side.
2. **The far samples ended at half the screen height**, also in the middle of the screen: the floor in the foreground never saw a wall. Now they reach the screen's edge in their direction: one anywhere up to near it, one always near it.

The unknown directions take the fallback times the pixel's openness, which now includes a guess for each side: closed when the side ended on a surface that rises above the pixel's plane (it probably goes on), open when it ended on the ground or the sky. Without that guess a character on open ground seen from above would close the whole hemisphere.

| `render_tests --ssgi-only` (display values) | before | Full | Compat, WebGPU | sky only |
|---|---|---|---|---|
| sealed room: floor | 0.481 | 0.366 | 0.398 | 0.463 |
| room with a window: corner | 0.484 | 0.369 | 0.403 | 0.463 |
| floor at the red wall, r/g | 1.20 | 1.31 | 1.38 | 0.81 |
| open ground | 0.897 | 0.895 | 0.894 | 0.894 |
| shaded wall in the open | 0.618 | 0.577 | 0.579 | 0.664 |
| still camera: pixels changing by > 4/255 | 0.02% | 0.04% | 0.04% | 0.05% |
| after two boxes pass: change after 4 / 20 frames | 0.0033 / 0.0022 | 0.0076 / 0.0040 | 0.0068 / 0.0037 | 0.0015 / 0.0015 |

(Before and sky only: Full; the sky alone gives 0.467 in the rooms on Compat.) Cost at 1080p, High, RTX 3070: trace +0.06 ms in `interior`, within the noise in `outdoor` and `forest`.

**What is left** (done in §20). Some sky still comes in through the gap between two far samples on different surfaces (one on the floor, the next on a wall). Closing it, when each of the two lies in front of the other's plane, was tried in two ways: as an occluder, and as an unknown direction. The sealed room then drops to 0.19-0.20, but the image gets blotches and grain where objects move, the change after two boxes pass grows to 0.040-0.048, and in the first way new light takes more than 40 frames to settle. It needs more far samples or a stronger filter first. The check in the test therefore asks for less than 0.9 of the sky's brightness, not 0.75 as before §16.

## 20. Compared with a path tracer: blotches, light in dark rooms, rings around lamps

The pictures showed uneven blotches, and nobody could say how far SSGI was from the truth: the tests so far compared SSGI with no SSGI. The program `ssgi_quality` (`packages/me.render.universal/tests/SsgiQuality.cpp`) now draws five hard scenes and compares them with the path tracer of `me.raytracing`:

| scene | what is hard about it |
|---|---|
| `window` | a room the sun shines into through a window: a small bright patch gives most of the light |
| `dark` | the room behind it: light only through a doorway, bounced at least once |
| `lamp` | a small, bright lamp shade in a closed room, nothing else |
| `thin` | railings, posts, a table and a chair in front of a wall, in the sun |
| `street` | a narrow street under an even sky, no sun |

It prints, in % of the true light, the bias and error of the settled picture, `pattern` (unevenness that stays: the picture over the truth, structures of 9 to 60 pixels), `blotch` (unevenness that comes and goes with a still camera), `grain` (the same, pixel by pixel), in motion `crawl` and `trail`, and how fast the light settles after a cut and after the window is shut. Options: `--quality 1|2|3|all`, `--deferred`, `--scene`, `--motion off`, `--live` (light found with rays). It is a measuring tool, not a test in CI.

### 20.1. What was wrong

1. **The sky leaked in between two samples.** A direction no sample covered counted as open. With ten samples per side that is much of a room's ceiling, so a dark room got a large share of the sky: 20 times too much light in `dark`, 3.7 times in `window`. That light followed the noise of the samples and the shapes on screen, not the room: **these were the blotches**. Now a direction only gets the sky if the sky is there. A ray that never ends goes to one point of the screen, whatever the pixel (its vanishing point). If the picture shows the sky there, it is the sky; if it shows a surface, the ray ends behind something, and gets the average light of what was found. If the point is off the screen, the slice's own end decides (it leaves the picture in the sky), then the plane of the last surface seen, and only then the guess of §19, now with how open the view was in the last frame.
2. **Light from one side was read too dark.** `meSsgiIrradiance` limited the result to what a source filling half the sphere could give. A lamp or a window fills far less: its light came out at up to half. The harmonics L0 and L1 give the irradiance of a surface **exactly** if all light comes from its own side, as it does here: E / π = 0.6515 · (L1 · n) with n the surface's normal. That is what is used now; a normal map scales it by the ratio of the old formula's shapes. The light of `me.livelight` (live light and the surface cache) is read by the same function, so it changes too.
3. **Distances no sample ever reached.** The two far samples covered 0-80 % and 90-100 % of the way to the screen's edge (in the logarithm). Whatever stood in between was missed: a dark ring around every lamp. Each now covers half, without a gap.
4. **Joined surfaces were only recognized by similar depth.** A floor running to a wall was two things with a hole between them. Two samples now also belong together when they lie in one plane or meet in a concave corner, and the angles between them get the light of both.
5. **Rare bright samples were cut to half the mean above it**, so a dark place next to a lamp could not get brighter. The limit is now four times the mean (plus the 8 σ, as before).
6. **Specks.** A pixel whose samples all missed the lamp believed it had no noise, and the filter left it alone. It now uses at least the noise of its neighbors. The samples of neighboring pixels and frames follow one even sequence (R2 along a Hilbert curve) in place of white noise.

What was plain **noise and filtering**: the rest of the grain. The filter takes 4 steps (Low: 3) in place of 2, the light samples read is a little blurrier, and a history grows by half a frame per frame after the fourth. High keeps 16 frames, not 24: with the changes above 24 gave no less noise, only slower changes.

### 20.2. Numbers

In % of the true light, 640×360, still camera, before → after (Vulkan on a CPU driver; the picture does not depend on the card). The deferred path gives the same numbers (grain and blotch within 0.02): measured in every scene at High, in `window` and `dark` at Medium, in `street` at Low.

| scene | level | bias | error | pattern | blotch | grain |
|---|---|---|---|---|---|---|
| `window` | High | +266.9 → −7.9 | 266.9 → 35.4 | 34.8 → 6.5 | 0.21 → 0.35 | 0.72 → 1.35 |
| `window` | Medium | +275.7 → +2.2 | 275.7 → 33.4 | 34.1 → 6.8 | 0.33 → 0.58 | 0.71 → 1.28 |
| `window` | Low | +294.4 → +7.9 | 294.4 → 34.7 | 33.0 → 7.2 | 0.57 → 1.30 | 0.71 → 1.27 |
| `dark` | High | +1894.0 → +136.4 | 1899.0 → 197.2 | 1623.3 → 391.0 | 0.15 → 0.52 | 0.34 → 1.24 |
| `dark` | Medium | +1922.6 → +184.0 | 1927.6 → 227.8 | 1674.3 → 431.5 | 0.23 → 0.61 | 0.34 → 1.10 |
| `dark` | Low | +1936.6 → +197.8 | 1941.5 → 237.5 | 1692.5 → 440.5 | 0.36 → 1.37 | 0.33 → 1.10 |
| `lamp` | High | −93.3 → −39.7 | 93.4 → 43.5 | 5.1 → 7.1 | 4.74 → 1.92 | 12.56 → 3.58 |
| `lamp` | Medium | −95.0 → −38.7 | 95.0 → 43.6 | 2.6 → 7.6 | 4.80 → 2.75 | 14.38 → 3.65 |
| `lamp` | Low | −95.5 → −35.6 | 95.5 → 41.3 | 2.0 → 7.8 | 10.53 → 6.33 | 16.35 → 3.55 |
| `thin` | High | −58.8 → −39.7 | 58.9 → 40.4 | 5.7 → 4.5 | 0.36 → 0.30 | 1.26 → 1.14 |
| `thin` | Medium | −54.6 → −38.7 | 54.7 → 39.2 | 5.3 → 4.3 | 0.63 → 0.45 | 1.22 → 1.13 |
| `thin` | Low | −51.9 → −36.3 | 52.0 → 37.6 | 4.9 → 4.3 | 1.08 → 0.99 | 1.21 → 1.13 |
| `street` | High | +48.2 → −23.9 | 57.4 → 25.3 | 9.5 → 3.8 | 0.24 → 0.22 | 1.17 → 1.45 |
| `street` | Medium | +56.5 → −17.4 | 64.4 → 19.5 | 9.4 → 3.9 | 0.35 → 0.32 | 1.14 → 1.40 |
| `street` | Low | +60.6 → −14.8 | 67.5 → 17.4 | 9.6 → 4.1 | 0.58 → 0.78 | 1.12 → 1.39 |

How to read it. `dark` is still 2.4 times too bright: the true light there is 0.6 % of a white surface's, and the few directions the screen cannot answer still get some of the sky. `lamp` misses 40 %: the side of the lamp the camera does not see lights that part of the room. The pattern in `dark` is one of brightness (which wall gets the rest of the sky), not of blotches. The blotches in `window` and at Low in `dark` are a little larger than before in relation to the true light, on a picture that is several times darker and close to the truth; at Low `lamp` still shows them.

In motion (High, forward, measured with a history of 24 frames): around the lamp `crawl` fell from 21.5 to 5.0 and `trail` from 10.0 to 3.1.

### 20.3. What got slower

- **A light that goes out.** Without the leaked sky a room is lit by its bounces, and each bounce waits for the last. The change is also hidden by the noise of a small bright patch. The anti-lag looks at 5 × 5 samples now (3 × 3 before) and reacts at 2 σ (3 σ before). After the window of `window` is shut, 37 % of the light is left after half a second and 22 % after a second. In the test's room, on a picture exposed for the dark, it takes 91 frames until nothing changes by more than 2 / 255 (27 before; most of the picture was then lit by the sky that leaked, which does not go out). Reacting at 1 σ would halve that and more than double the blotches.
- **After two boxes slide past**, the picture differs from the settled one by 0.017 after 4 frames and 0.005 after 20 (0.008 and 0.004 before).
- **Cost.** A normal per sample, eight looks at the depth per slice, two more filter steps, 16 more samples in the anti-lag: 2.2 ms more a frame on High (RTX 3070, `interior`, 2560×1440). §21 makes the trace cheaper.

### 20.4. What SSGI cannot do

It knows only what the screen shows. In `thin` a third of the light comes from sunlit ground behind the camera: missing, whatever the quality. The far side of a lamp is unknown. A camera that sees nothing but a floor cannot know if there is a roof. A light that comes into view needs a few frames. For these: light probes or lightmaps (§3 of [base-light.md](base-light.md): SSGI takes them for the directions it does not see), the surface cache or live light.

## 21. The same picture for less

An RTX 3070 showed what §20 costs ([ssgi-benchmark.md](ssgi-benchmark.md)): at 2560×1440 High went from 5.6 to 7.8 ms a frame in `interior`, 1.5 ms of it in the trace, 0.3 in the filter, 0.3 in the accumulation. Nothing in §20 is a mistake that could be dropped, so the trace, the largest part, had to do the same work for less. Measured afterwards: the search got 15 % cheaper on High, 0.5 ms of the frame at 2560×1440; the rest of the extra cost is still there. No graphics card was at hand for the work itself; three things stood in for it: Mesa's compiler for a pretended Radeon (`RADV_FORCE_FAMILY=navi21`: code size, registers), a model of a card's texture cache that is fed with the trace's own sample positions, and `ssgi_quality` for the picture.

**Where the time went.** The compiled trace had grown from 12.6 to 28 KB (its loops are unrolled, the longer end of a slice eight times per slice) and from 128 to 168 registers. That does not fit into a GPU's instruction cache next to anything else, and fewer pixels are in flight at once. And every sample that covers something new read four full-resolution images (its normal, its motion, the history's depth, the history) at a place no neighboring pixel reads: 18 reads per pixel that miss the first cache on High, 14 on Medium.

**What changed.**

- **`csSsgiSurfaces`, a new pass before the trace.** What a sample asks about its surface does not depend on the pixel that asks: the normal, where it was last frame, whether the history still knows it, whether it moves, whether its base light is complete. It is worked out once per 2×2 pixels and packed into 8 bytes (RGBA16Uint, four mips that hold the same pixels as the depth pyramid's mips 1-4). A sample reads one texel, near its neighbors' in memory. The model counts 4 misses per pixel in place of 18 on High, 3 in place of 14 on Medium. The near samples still take their depth from mip 0: with mip 1 the window room got 6 % darker.
- **Loops that stay loops** (`[loop]` on the slices, the samples and the sectors at the end; the two sides are still written out, a loop over them needed more registers) and the base light worked out for pairs of sector groups, at most four times per slice: 12 KB, 136 registers.

**Not changed:** the accumulation and the filter, which live light shares. Their share of the extra cost, about 0.6 ms on High, stays.

**Tried and left out.**

- 13 taps in the anti-lag in place of 25: a room whose window is shut keeps half of its light after half a second in place of 37 %.
- 5 taps in the filter's wider passes in place of 9 (72 reads per pixel in place of 108). The blotches measured the same or weaker, but the picture showed a lattice on the wall around a lamp and lines beside the edges of boxes, in any order of the passes. `ssgi_quality` does not count those: look at its pictures too.

**The picture** (`ssgi_quality`, 640×360, against the path tracer; before → after, in % of the true light) is the same:

| scene | level | error | fixed pattern | blotches | grain |
|---|---|---|---|---|---|
| `window` | High | 35.4 → 35.4 | 6.5 → 6.5 | 0.35 → 0.36 | 1.35 → 1.35 |
| `dark` | High | 197 → 197 | 391 → 391 | 0.52 → 0.53 | 1.24 → 1.24 |
| `lamp` | High | 43.5 → 43.7 | 7.1 → 7.1 | 1.92 → 1.93 | 3.58 → 3.59 |
| `thin` | High | 40.4 → 40.4 | 4.5 → 4.5 | 0.30 → 0.30 | 1.14 → 1.15 |
| `street` | High | 25.3 → 25.3 | 3.8 → 3.8 | 0.22 → 0.22 | 1.45 → 1.45 |
| `window` | Medium | 33.4 → 33.4 | 6.8 → 6.8 | 0.58 → 0.58 | 1.28 → 1.28 |
| `dark` | Medium | 228 → 227 | 432 → 431 | 0.61 → 0.61 | 1.10 → 1.10 |
| `lamp` | Medium | 43.6 → 43.9 | 7.6 → 7.6 | 2.75 → 2.76 | 3.65 → 3.67 |
| `window` | Low | 34.7 → 34.6 | 7.2 → 7.1 | 1.30 → 1.30 | 1.27 → 1.27 |
| `dark` | Low | 238 → 237 | 441 → 440 | 1.37 → 1.37 | 1.10 → 1.10 |
| `lamp` | Low | 41.3 → 41.6 | 7.8 → 7.7 | 6.33 → 6.37 | 3.55 → 3.58 |

## 22. Things behind a curtain showed on it

In the photorealistic demo the bars of a window and a curtain rod were drawn on the curtains in front of them, with every method of global illumination and with ambient occlusion alone. Curtains, leaves and fences are alpha-clipped, and the prepass treated those specially, in two ways that both let through what is behind:

- **With SSGI, surface cache or live light** they wrote their depth and no normal. "No normal" was meant to be the cleared value, but a wall drawn before the curtain had left its own normal in the pixel. The curtain was then lit, and shaded by its surroundings, in the direction of the bars behind it.
- **With only ambient occlusion, reflections or contact shadows** they were not in the prepass at all, to save the time. These effects then worked for the wall, and the curtain took the result.

Now `psShadow` returns the normal beside the clip, and alpha-clipped surfaces are in every prepass. The same stage draws the shadow maps, which have no color target: the driver drops the value there. The normal is the interpolated one of the mesh, which is also smoother on curtains and leaves than one rebuilt from the depth.

Considered and not done: drawing the clipped surfaces first, so that the pixel is still clear (works for one pass, but occlusion culling draws a second one over it), and a second draw with the plain prepass stage where the depth is equal (no change to the graphs' shaders, but every leaf's vertices twice).

Cost: a scene with alpha-clipped surfaces and without global illumination pays what SSGI always paid for them, +0.19 ms with 25,000 leaf cards on screen ([benchmark](ssgi-benchmark.md)). Compiled shader graphs are made again once, as after any change of the shader library.

`render_tests --hidden-only` draws a clipped sheet that fills the picture, with a fence behind it and without: the pictures must be equal.

## 23. A steady picture (squares and flicker on cloth)

In the photorealistic demo (deferred, MSAA 2×, no temporal anti-aliasing) the light flickered in squares, most of all on the curtains, and whole areas became brighter and darker. The numbers of §20 did not show it: they compare a settled picture with the path tracer, with temporal anti-aliasing on, and none of the test scenes has a normal map.

**What was wrong.**

1. **One thread of the cloth stood for the surface.** After a deferred base pass the effects read the normals *after* the normal map. A low-resolution texel took the normal of one pixel, on woven cloth one thread. Every texel was then another surface: the accumulation dropped its history as soon as the camera moved, the filter mixed nothing, and the upsampling fell back to a single texel, a square of 4 × 4 pixels. Now a texel's normal is the mean of 4 × 4 pixels in the plane of its depth (`meScreenSurfaceNormal`). The upsampling still prefers texels that face the pixel's way, but no longer leaves the others out.
2. **The result changed every frame, and only TAA hid it.** With 12 to 16 frames of history one new frame is a twelfth of the light, and every frame the filter weighs its taps anew. The histories are 30 frames long now, and a new pass, **SSGI Stabilize**, keeps the filtered result within the noise of last frame's (up to 32 frames), as NVIDIA's ReBLUR does after its filter.
3. **A long history reacts late, and one frame is too noisy to notice a change.** The 5 × 5 samples around a texel are now followed as a short average (6 frames) beside the long one, with their variance over time. When the two are further apart than that noise, the history is scaled to the new brightness, keeps its pattern and counts for less. What was seen lately, halved every frame, bounds the short average: noon turned into night is thousands of times darker and would take a second. These numbers live in the right half of image C, which is twice as wide for it.
4. **New pixels started with one sample.** In motion every pixel that comes into view did, and a bright one shone as a spot. They start with the light of the surface around them now, which takes no light away. The limit for rare bright samples also looks at the surface around the pixel: a pixel that was not hit for a while used to cut the light of a small lamp.
5. **NaN at the edge of the picture.** `meScreenNormalFromPositions` took the pixel itself for a neighbor there and returned no direction. The value spread with the filter and stayed in the history: black areas growing from the edge in motion.
6. **Directions the picture cannot show were guessed badly.** They take the base light times the openness of the view. In a closed place that is nothing: at night, with lamps, everything near the camera was black. The closed part now gets 0.7 of the picture's mean light. In a nearly closed place it was too much: the openness is a guess, the sky is far brighter than an arcade, and 5 to 10 % of it where none can be seen outshone everything else and tinted the shade blue. Below a third the openness now counts for less and less. Against the path tracer (`ssgi_quality`, Low), error without and with this point: a dim back room 284 → 93 %, a room with a lamp 35 → 23 %, a thin wall 33 → 29 %, a room with a window 35 → 34 %, a street 18 → 21 %. The demo's hall at night: 0.80 → 0.71 stops from the path tracer on average, a third too dark. By day: the shade's red to blue 1.21 → 1.31 (path tracer 1.38), its brightness right on average.
7. **A light that grew by itself.** What brings the history to a new brightness divided by the average so far. The surface cache takes light away that the screen already gave, so its noise can dip below zero; an average at or below zero made the history four times brighter every frame: nearly white squares of 8 pixels on a curtain after two seconds. Averages are never negative now, and a pixel is not raised above four times what its surroundings show.

**Results.** `render_tests --woven-only`, a room of woven cloth at Low with MSAA 2×, blocks of 16 × 16 pixels, change from one frame to the next, median and 90th percentile: **1.61 / 3.22 % → 0.12 / 0.25 %** with the camera still, 2.80 / 6.12 % → 0.27 / 1.34 % with the camera moving by 1 cm a frame. The test fails above 0.5 / 1.5 %. The first view of the demo (640 × 360, camera still) at Low: 2.03 / 5.09 % → 0.20 / 0.41 %. On an RTX 3070 at 2560 × 1440, before point 6: 9.8 % of the pixels changed by more than 8 / 255 from one frame to the next, now 0.4 to 0.8 % at Low, 0.2 % at Medium and 0.1 % at High.

**What it costs.** One pass at low resolution with about 13 reads per texel, 16 more reads for a normal in the trace and in the accumulation, and 4 more RGBA16F images of low resolution (High at 1440p: 29 MB). Times on a card: [benchmark](ssgi-benchmark.md).

**Light that changes.** A calm picture and a quick one pull in opposite directions. A change is followed quickly only where most of eight places around a texel see it too (`ssgiRingAgrees`, since §26 the condition for following it at all); every other way to be faster brought the flicker back. A window that is shut keeps 28 % of its light after half a second (27 % before all this), 12 % after a second (20 %) and 6 % after two (17 %). While the camera turns towards a sunlit patch the room is 43 % darker than once it has settled (14 %).

## 24. Transparent surfaces in the shade glowed

Glass, lanterns and smoke are not in the depth prepass, so no live method (screen space, surface cache, live light) has light for them, and they took the open sky's. In the arcades of the photorealistic demo a window pane reflected the whole sky from a place that sees almost none of it: seen through the holes of its shutters, white dots on a dark wall. Nearly all of the light of those pixels (228 of 255) was that reflection.

**What others do.** A coarse volume in front of the camera that holds the GI's light, looked up once per transparent pixel: Unreal's translucency lighting volume (Lumen fills it as well), Frostbite's and Unity's probe volumes, irradiance fields of ray traced methods. Reading the surface cache's patches at the pixel was considered: its table is not bound in the forward pass, there need not be a patch where a pane is, and the other methods would need something of their own.

**What was built.** (The lookups of single places and their weights are replaced since: section 32.) One compute pass, *GI Volume* (`shaders/ssgivolume.slang`), for views that draw something transparent, after the opaque objects. All live methods leave their result in the same screen images (light, chroma and depth, normals), and that is what it reads, so there is one solution for all of them and no ray:

- a grid of 40 × 24 columns over the screen and 32 slices, from 0.25 m to about 540 m, 2.8 slices per doubling of the distance;
- a column looks up 32 places of the screen around it, in a spiral that is denser in the middle and reaches half the picture's height. Each tells what its surface receives (the harmonics, one hemisphere) and what it gives back into the other one (its color in this frame's picture, direct light included: smoke over a sunlit floor is lit from below);
- a cell averages them by distance, and places whose surface it is behind hardly count: a wall keeps the light of its sides apart. Cells behind everything seen near their column take the place of the farthest thing seen there, because cells are blended and what stands close to a wall must not get the light behind it;
- how much is known falls off with the distance to the nearest surface (8 m, more farther away). The rest is what the place had before.

Transparent materials take the cell as if light probes stood there (`meAddGiVolume` in `me_lighting.slang` adds it to `MEBasePlace`), so everything that knows how to use probes works: diffuse light, reflections (the sky shows only as far as it is what lights the place), the brightness of reflection probes. Order: an object's own record (a lightmap), light probes, this grid, the sky. Baked light goes first because it has the light of Baked lamps in it, which transparent surfaces do not get otherwise.

**Limits.** A cell is about 1/40 of the screen wide, and knows only what is on the screen: smoke between two rooms, or a pane whose room is hidden, takes the light of what is near it in the picture. Compat tier and WebGPU keep the sky (their fragment shaders have no texture to spare). Clouds and water are as before. The grid has no history: its input is steady already.

**The fog** asks the same grid since 2026-12-27, so the pass also runs in views with fog ([fog](fog.md)). For it a cell holds one more number: how much of the open sky's light the surfaces near it receive.

**Test**: `render_tests --gi-transparent-only`. In a room with a window a matte card reads 0.063 as an opaque surface and 0.056 as a transparent one (0.548 with the sky's light), a smooth pane 0.017 and 0.011 (0.237). In the open 0.184 and 0.187. The camera moving past changes the transparent card by no more a frame than the opaque one.

**Cost.** The pass does not depend on the resolution: 31 thousand lookups of places (4 texels each) and a million weights a frame, 960 groups of 32 threads, and 0.5 MB of memory. A transparent pixel makes two more lookups in a small texture. On an RTX 3070 (the demo at 2560×1440, High, day and night, two places) the pass takes 0.017–0.018 ms with every method, and drawing the transparent surfaces costs the same as without it (0.40–0.43 ms, nearly all of it the picture behind the glass).


## 25. Medium and High at a quarter of each axis

After §23 Medium added 3.3 and High 4.7 ms to a frame at 2560 × 1440 (RTX 3070), against 0.8 for Low. The trace is most of it, and its time follows the number of pixels. The light it finds changes slowly over a surface; what is sharp in it comes from the surface's normal and its edges, which the material and the upsampling add in full resolution. So the levels now differ in how many samples a pixel takes, not in how many pixels there are, and the search at half of each axis became a level of its own, **Ultra** (the Ultra preset uses it).

Against the path tracer (`ssgi_quality --motion off`, 640 × 360), mean error / blotches in %:

| level | room with a lamp | room with a window | time for the window's light to fall to a tenth |
|---|---|---|---|
| Low | 22.8 / 1.70 | 33.8 / 0.87 | about 1.1 s |
| Medium | 21.9 / 1.02 | 31.8 / 0.71 | about 1.1 s |
| High | 20.9 / 0.69 | 33.1 / 0.57 | about 0.8 s |
| Ultra (High before) | 20.8 / 0.60 | 33.1 / 0.52 | about 0.8 s |

Flicker in the first view of the demo, camera still, change of a block of 16 × 16 pixels a frame, median / 90th percentile: High 0.20 / 0.41 % by day and 0.15 / 0.35 % at night, Ultra 0.19 / 0.39 and 0.15 / 0.34 %.

What is lost: light in gaps narrower than four pixels, and a little more softness where two surfaces of very different light meet far away. On an RTX 3070 at 2560 × 1440 High adds 1.3 ms to a frame instead of 4.8, Medium 1.0 instead of 3.3 ([benchmark](ssgi-benchmark.md)).

## 26. Light that is not in the picture

In the photorealistic demo (Intel Sponza) an arcade went dark when the sunlit court left the picture, and lit up for a moment in every gap between two columns. The trace knows only the last picture; for a direction that leaves it, it guessed: the sky as far as the place seemed open, and else a part of the picture's mean light. A guess that is right in one room is 46 % too bright in the next ([§20](#20-compared-with-a-path-tracer-blotches-light-in-dark-rooms-rings-around-lamps)). Leaves and cloth had another fault, worse in motion: one texel of the light at a quarter of the resolution stands for many leaves, and takes its light from another one in every frame.

**What others do.** Unreal's Lumen traces the screen first and continues in a world representation with a radiance cache of probes around the camera; HDRP falls back from the screen to rays or to probe volumes; DDGI keeps irradiance probes with distances that say what a probe can see. All of them have something in the world behind the screen.

**What was built.** Where rays can be traced (package `me.livelight` in the project, [live light](live-light.md): ray tracing units, or its own tree in compute), a grid of probes follows the camera: 16³ probes in each of three levels, 1, 2 and 4 m apart (`shaders/lib/me_lightmemory.slang`, `ScreenSpaceGI::placeMemory`). A cell keeps its texel while the grid moves.

- *Light Memory Rays* (`me.livelight/shaders/lib/me_livememory.slang`): an eighth of the probes a frame and every new one (§29), 64 rays each, the mean of the last 32 turns. The directions change from turn to turn and repeat after 32: a probe keeps what each turn found, so in a scene at rest its light does not change at all. (With new directions every time the light of a dark hall wandered for as long as one looked, with the few rays that hit a small sunlit place; with 64 fixed ones it came out 2 stops too dark, as most probes missed it.) When two turns in a row find more light than the same rays did a cycle ago, or less (a lamp, a door), the probe has a turn in every frame for a cycle (§29). A hit is lit by the sun and one lamp, each with a shadow ray, by what it emits, and by one of the probes around it that it can see: the bounces. Kept in nits, as harmonics of the first order.
- Each probe also keeps how far it sees, in a map of 8 × 8 directions (mean and mean of the square, as DDGI does). A place it cannot see does not take its light. Without that the light above a roof came through into the hall under it. A probe far brighter than the usual one of the eight is held back, the more the less it sees of the place: to twice the usual light behind something, to twelve times in the open (usual is the mean of their fourth roots, weighted by what they see). Otherwise a hundredth of the sunlit yard is a white stain in the corner of a dark hall. Where hardly any of the eight can be seen, the guess at the sky is not asked either. The limit is set for each probe: while it was set for their sum, the feet of walls more than 16 m away glowed on the graphics card, because one probe of the 4 m level stood in the sun (end wall of the aisle 10.9 cd/m², now 1.5; the path tracer 1.1).
- A coarser level fills in only where the finer one has no probe that sees the place: one good probe at the far end of its cell is enough. And it may never be more than four times brighter than what the finer level says. (On the graphics card the corner beside a door still had a white stain: a probe of the second level under the floor, 150 times brighter than all the others, filled in what the one good probe of the first level left open.)
- The trace asks the picture first. A direction the picture cannot answer takes its light from the eight probes around the pixel, and so do directions that end on a surface without a valid history.
- **Leaves** (the material type, cloth as well) take the light around them from this grid at full resolution, instead of from the image at a quarter of it. Here too a probe counts as far as it can see the place. Light probes a map has go first. What shines through them comes from the probes on their other side, with the surface cache and ray traced light as well ([why](surface-cache-gi.md#19-light-through-curtains-and-leaves)).
- When the sun is suddenly more than 8 times brighter or darker (a menu that turns noon into night), the grid and the accumulated light begin anew. Without that the old light was handed on from bounce to bounce and stayed. Every probe has a turn in each of the first eight frames.

Without rays (no `me.livelight` in the project, Compat tier, WebGPU) and until the ray scene is complete, all is as it was before.

**Tried and dropped**: a grid of voxels that remembers what the camera saw, filled also from the sun's shadow map and a cube of depth around the camera. It needed no rays, but what nobody had seen still had to be guessed: it was 1.7 to 4 stops too bright in the same places, and its light changed with where one had looked. Filters of the image alone took the flicker of leaves from 17 to 10 % and no further.

**Measured** against the path tracer in five places of the demo at noon (320 × 180, blocks of 8 × 8 pixels in the shade; stops, 0 is right; lavapipe):

| place | middle | darkest tenth | brightest tenth |
|---|---|---|---|
| arcade | +0.02 | −0.51 | +1.02 |
| aisle | −0.09 | −0.85 | +1.53 |
| gallery | +0.27 | −0.24 | +0.86 |
| tree | +0.32 | −0.83 | +1.66 |
| dark hall behind the door | +0.32 | −1.96 | +1.53 |

Leaves with a moving camera: the worst tenth changes by 2.7 % a frame, 2.6 % without any GI (16.8 % before).

With the camera at rest and automatic exposure, blocks of 8 × 8 pixels in the dark hall and in the aisle swing by 0.01 stops (typical) in 160 frames, once about 600 frames have passed; until then the bounces are still being added up.

**Limits.** A niche a few meters deep beside a sunlit wall is about one stop too bright: the probes are as far apart as it is wide. Harmonics of the first order do not know a small bright opening from a broad one. Behind a thin wall, where a level's probes are 4 m apart, some light still leaks. The arcade's far wall is so lit in a stripe at its foot (38 cd/m², the path tracer 7). A lamp that is switched takes half a second to be noticed in the grid. Traps: the first turn of a probe must be written, not blended (the new texture held anything, and one NaN stayed for good); a picture read at a high exposure has a floor of its own, which looked like a hall that is too bright.

In a car or a train the camera rides in, a level of its own moves along: [moving-light.md](moving-light.md).

## 27. A rare bright sample is not a change of the light

In the photorealistic demo all three live methods wavered in dark places with the camera at rest: soft stains, squares and single dots that came and went, worst where a small sunlit spot lights a shaded wall. The three find their light in different ways, but share what follows (`ssgi.slang`: accumulation, filter, stabilization), so the shared part was fed with light of a known kind instead of a method's own:

| input to the shared part | swing of a block of 8 × 8 pixels in a second, stops: typical / a tenth / one in 100 |
|---|---|
| the same light everywhere, every frame | 0.01 / 0.03 / 1.16 (a tree against a sunlit wall) |
| rare bright samples, their mean always the same | 0.51 / 1.27 / 2.21 |
| the same without the reaction to changes | 0.01 / 0.06 / 0.41 |

So the filter, the stabilization and the upsampling add nothing, and the reaction to changes (§23, point 3) made the stains. It asks whether the short average is further from the long one than the noise allows, and the noise is what was *seen*. A ray that finds the sunlit spot once in a thousand comes to a place that has not seen it yet: its noise is small, the difference is large, and it counted as a lamp switched on. The history was scaled up to four times, counted for less, and the sample came in without the limit for rare bright ones.

**Now** a change counts only as far as the ring of eight places around the texel sees it too (`ssgiRingAgrees`, before only a help for the speed). What the ring does not confirm is no change: the history stays, and the limit for bright samples holds in every case (for a ray per pixel it is twice as wide, see [live light](live-light.md#dark-halls)). Where the light did change the limit rises with the history. One change needs no ring: light eight times brighter than all that was seen lately is gone (noon turned into night, which the ring sees unevenly while the surface cache follows; without this 26 times the night's light were left after 15 frames, now 5).

Red door of the demo, Ray traced Medium, camera at rest, fixed exposure: 0.15 / 0.41 / 1.22 stops before, **0.04 / 0.14 / 0.33** after. In the picture the squares and dots are gone. Screen space Low in the hall: 0.10 / 0.42 / 1.06 before, 0.05 / 0.21 / 0.84 after. Measured on a software renderer.

**What it costs.** Nothing to compute. A light that changes only a small part of the picture, less than the ring is wide, is followed as fast as the history is long: of a carried lamp that is switched off, 17 % is left after a second (13 % before), of a window that is shut 0.0034 instead of 0.0028.

**Not from here.** The surface cache has the same mistake once more in its own patches, whose light the shared part takes for true ([surface cache](surface-cache-gi.md)).

**Test**: `livelight_tests --only spot`, a dark room with a 25 cm hole in its roof. A typical block goes up and down by 3.0 % in a second (7.8 % before), a tenth of them by more than 6.5 % (22.7 %).

## 28. What comes into view does not take the light of the fold beside it

With Ray traced, a strip of the blue curtain in `gi_motion --path columns` was black when it came out from behind a column, and stayed so for a second after the camera stopped. The rays were right from the first frame. The strip was drawn along by the history: a texel that was behind the column a frame ago still touches the curtain with one or two of its four taps, those of the fold beside it, whose light comes from the side and is dark. Their weights were scaled up to a whole, and their 60 frames counted as its own. In the next frame the texel next to it did the same.

**Now** a history found with less than about half of its weight counts for few frames, and the mean of the light around the pixel, which is on the same surface, takes its place. Only where there is enough around it (`taps`, the sum of the weights of the 25 places looked at): a leaf always touches its own history with a part of the taps and has nothing around it that could stand in, so it keeps the history. Without that condition leaves flickered by 17.1 % instead of 13.2 while the camera turned (before §26).

`gi_motion --gi rays`, quality 3, on top of §26, before / after:

| | before | after |
|---|---|---|
| columns: cloth, lowest | -1.8 stops | -0.95 |
| columns: cloth up and down with the camera at rest, a tenth over | 0.49 stops | 0.12 |
| columns: walls the same | 0.28 stops | 0.15 |
| turn: flicker of walls / cloth / leaves | 0.27 / 2.5 / 11.3 % | 0.39 / 2.9 / 11.9 % |

Screen space while turning: flicker of cloth 7.5 -> 6.5 %, leaves 10.4 -> 10.3 %, walls the same.

## 29. A probe that starts again is seen

**The fault.** After a quick turn the picture stood still for most of a second, and then a wall lit up at once; in the demo's aisle the vault grew dim and flared up nearly white, the camera standing. The checks until then compared single pictures or slow movements and did not see it; one that saves consecutive frames did (1.2 to 2.4 % of the picture jumped after the stop, right only after 1.8 s).

**The cause.** A probe of the light grid (§26) compared the last four turns with what the same rays had found a cycle ago, and threw its mean of 32 turns away when they differed by a fifth. In a dark hall one ray in hundreds brings most of the light. It can find another value when a leaf moves in its way, or when the probe that lights the place it hits has changed, and that alone can move the average of four turns by more than a fifth. The probe then showed the mean of the few turns after it, a poor guess, and every wall around it jumped. It happened with a camera that never moved as well, and at the same moment. Without any starting again the jumps were gone, and a lamp took a whole cycle to arrive.

**What it does now.**

- The mean is never thrown away, and nothing a turn has found is ever altered. A probe whose turns find more light than a cycle ago twice in a row, or less, has a turn in every frame until its whole cycle has seen the light as it is: half a second. (Where many want that at once, they share: section 34.) A false alarm costs a few rays and changes nothing in the picture.
- (Tried first: what the older turns had found was scaled by the change. The next turns were then compared with the scaled values, which was a change again, and with a still camera the light of the arcade pulsed for ever, once in the 256 frames of a cycle. The cloud did not show it, a picture every second on the card did.)
- How far a probe sees is averaged as before, it only follows faster for a while.
- A new probe has a turn in every frame, not in every eighth, until its 32 turns are whole. It then knows after half a second, not after four, all the light it will ever find. Before, a ray that met a sunlit place for the first time in a late turn lit a wall up long after the camera had stopped, and with a young grid that was the larger fault of the two. Probes that are not due leave at once.
- From the mean of the first turns to that of a whole cycle a probe goes a fifth of the way each turn, not at once.

**Measured** in the cloud, the turn to the demo's red door with woven materials, frames after the stop, the share of blocks that step by more than 1.5 L* between pictures three frames apart: a wall that jumped from 39 to 54 L* in one step now stands still, and from the 12th frame on no step is above 0.4 % of the picture (6.4 % at the jump before). The same turn begun 29 frames after the scene came up, when the grid is still young: 0.2 % at most (3.4 % before new probes were quicker).

## 30. Far light is the grid's, near light the picture's

**The fault.** While the camera turned, walls grew brighter and darker, and after the stop they went to another light once more. Not a lag alone: with the camera at rest, two directions 4.5 degrees apart gave the same wall 1 to 1.5 L* of difference, because the picture showed another part of its surroundings. As long as the picture is asked first for everything it holds, every turn is a change of the light.

**What it does now.** Where the light grid (§26) knows a place, a surface found nearer than one step of the grid gives the light the picture has of it, one farther than two and a half steps only covers its directions, and their light is the grid's; between the two it goes over smoothly. The step grows with the distance from the camera (1, 2, 4 m), as the grid does. A surface whose light is not known yet, because it came into view with this frame, takes the grid's as well. Without a grid (no me.livelight, Compat, WebGPU), and over baked light, all is as before.

**Measured** in the cloud with woven materials, each picture of a turn (1.5 degrees a frame) against the same view at rest:

| | before | now |
|---|---|---|
| light of walls, two views at rest 4.5 degrees apart, aisle / tree, L* | -1.5 / +1.1 | -0.4 / +0.05 |
| moving against at rest, the middle of the picture, aisle / tree, L* | +3.0 / -2.0 | +1.4 / +0.4 |
| at rest against the path tracer, mean error, aisle / tree, stops | 0.59 / 0.85 | 0.59 / 0.66 |

Handing over nearer (0.3 to 1 step) made neither better. What is left comes from the near light and the 30 frames of history. The aisle is 0.2 stops brighter than before in the middle.

**Thin and folded things, of any material.** Leaves, folds of cloth or a grille fill one texel of the light's low resolution with many surfaces, and in motion each frame it shows another of them. Where six of the eight texels around one lie off its plane (three do beyond a straight edge or the corner of a wall, and do not count), light goes over to the grid between a tenth and four tenths of a step already: every fold then has the light of the place, and what is right beside it still darkens it. In the test's hall with leaves of an ordinary material their flicker falls from 7.8 to 5.8 % (a tenth of the places over it); against the path tracer nothing changes (0.60 and 0.67 stops in the aisle and by the tree). Asking the grid from the start brings 4.8 %, but makes them 0.1 stops brighter for want of contact shadows. Letting every pixel of the full picture choose instead brought less (6.5 %), at a cost in every material. Materials of the type Leaves are lit from the grid alone, as before (§26).

## 31. Probes under the floor

**The fault.** A hard white strip along the foot of the far wall in the arcade, on the card up to thirty times brighter than the door above it.

**The cause**, found by coloring the light by where its probe is: probes of the coarse levels under the floor. Below a building that is only its visible surfaces there is nothing, so they see the open sky beneath them and count as probes in the open. The depth they see towards the foot of a wall is blurred over the edge of the floor, and of the few probes that reach such a corner they were the brightest.

**What it does now.** A probe whose rays leave the world downwards (more than a fifth to a half of those that point below the horizon) counts for a five hundredth. Where no other probe is near, as on an island in the sky, all are weighed alike and nothing changes. In the cloud the strip falls from 0.5 to 0.01 cd/m2 with 0.005 by the path tracer; the mean error of the arcade, the aisle and the tree stays (0.43, 0.60, 0.65 stops).

## 32. Patches of light in the air and on windscreens

**The fault** (The Road, a game at night). Soft square patches hung in the haze around two lanterns, and green and red ones on the windscreen of a car, with every GI method. They jumped when the camera moved.

**The cause**: the grid of section 24. A column looked up 32 single places of the picture, spread over half its height, and each counted as if the surface there filled half of all that is around the cell. A lantern's glass is a few hundred times brighter than the night and takes up a thousandth of the picture: the columns one of whose places fell on it were lit as by a glowing wall, their neighbors not at all. A patch is two columns wide, a blended cell of the grid. On the windscreen it was the road signs in the headlights and the lamps of the dashboard.

**What it does now.** Nothing in the picture is left out, and everything counts as much as it is large:

- *GI Volume Tiles* sums the whole picture up in 40 × 24 tiles, then in tiles of twice, four and eight times the size. A tile keeps two layers, what is near in it and what is far, with a smooth division between them: a post and the hill behind it do not become something halfway. A layer holds its average place, normal, received light and light given back, the average of the *logarithm* of the latter, and how much of the tile it takes up.
- A column asks the picture once and without a gap: the 16 small tiles around it, then larger ones farther out (51 tiles of two layers).
- What a cell gets from the surfaces' received light, and from what they *usually* give back (that average of the logarithm, which a lamp hardly moves), is weighted by the surfaces' area and nearness: the nearest decide.
- What is brighter than usual, a lamp or a patch of sunlight, adds by its solid angle, exactly as much as it takes up of what is around the cell.
- How much is known grows with the solid angle of what is seen, not with the distance to the nearest thing: a lamp post before the night sky says little about the air a few meters beside it.

All of this changes evenly when something moves through the picture, so the grid needs no history.

**Considered**: only reading a blurred picture (coarser mips for the places farther out). The light would spread, but the place it is counted at stays one texel of the depth buffer, now the lantern, now the sky behind it, and it would flicker on.

**Test**: `render_tests --lanterns-only` ([fog.md](fog.md#lanterns)). A pane before the lanterns: the brightest spot falls from 0.174 to 0.0004. `--gi-transparent-only`: in a room a matte card reads 0.078 as a transparent surface (0.085 with the grid of section 24), 0.093 as an opaque one; in the open 0.185 (0.187) and 0.189.

**Cost**: independent of the resolution as before, about four times the lookups and three times the weights of section 24 (0.018 ms on an RTX 3070 then; not measured yet).

## 33. Light carried around a corner

What a texel knows of its light is a brightness and a direction (harmonics of the first order), and a surface takes from it what comes from in front. Every pass mixes texels: the accumulation with last frame's, the filter with those around, the full picture with the four nearest. Where one side of a pillar is in the light of the courtyard and the other in the shade, the light of the first comes from *behind* the second. A little of it, mixed in, adds twenty times the brightness and turns the direction away from the surface: what comes from in front is nothing, and the shaded side is black, not brighter. In motion that went on from texel to texel, one further with every frame.

- **The normal of a texel** beside an edge came out halfway between the two sides, because pixels just past the edge still lie close to the plane of the first. They count only as far as they face the same way (`meScreenSurfaceNormal`).
- **The average around a new texel and the last pass** (`ssgiRawMean`, `csSsgiStabilize`) looked at the distance from the plane and at the depth. They look at the normal as well.
- **In the full picture** a texel that faces elsewhere counted a twentieth, now next to nothing as long as there is another.
- **Light turns with the surface** (`meScreenCarryLight`). On a round column no weight helps: its texels do face nearly the same way, and light goes around it in small steps. A texel that takes over light of another turns its direction from the other's normal to its own, as far as it would come from too low otherwise; light from well in front stays as it is, so shading over a curve does not become flat. Leaves, which face all ways, are left out.
- **What a texel remembers never comes from behind on average.** A young one that began with a few samples that take light away stayed black, and passed it on.

`gi_motion`, the camera turning in the arcade, surface cache at an eighth of 640x360: walls at the end of the turn 0.08 stops too dark (before 0.44), at worst 0.15 (0.44), a tenth of the places swing by more than 0.5 stops (1.3), the light of a tenth changes by more than 9 % from frame to frame (18 %). On an RTX 3070 at 2560x1440 the walls end 0.12 to 0.20 stops too dark (before 0.20 to 0.40); it costs 0.05 to 0.2 ms.

## 34. Extra turns are shared

A probe that is new or saw its light change has a turn in every frame for a cycle (section 29). A car that drives at night past the lamps of a town changes the light of nearly all 12 thousand: the rays took 10 ms instead of 1 for a dozen frames, and a frame 20 ms (a game on the RTX 3070). Now a quarter of all probes may have such an extra turn in a frame, and where more want one they have it one after another. How many want one each group finds out by itself, from 64 probes picked at random: nothing is counted or read back. A probe that knows nothing at all does not wait.

The same drive with it, twice 8 s at 1440p: the longest rays 1.8 to 2.5 ms (4.1 to 8.9), the longest frame of the card 13.6 to 16.2 ms (15.7 to 19.6), 4 of 940 frames over 14 ms (22 of 934). The first numbers include the rays of the patches, which run beside them now.

## 35. A texel at an edge takes one of its sides

Driving slowly past houses at night, dark spots and streaks trailed over the pavement as soon as the headlights had left it; at rest the same edges had jagged black lines. All three methods showed it (the ray traced light and the surface cache go through the same passes), the most at an eighth of the resolution, where the texels are largest.

A texel of the light stands for one surface, and its normal says which (`meScreenSurfaceNormal`). At an edge that normal lay halfway between the two sides:

- **The plane came from both sides.** It is made of the pixel's neighbors to the side and above or below, of each pair the one nearer in depth. A floor seen at a grazing angle goes away faster than the kerb below it: the nearer neighbor is the one around the corner. A neighbor whose drawn normal is another one now counts only when both do (`meScreenDrawnPlane`), and the plane is blended with the normal drawn at the pixel, as three depths side by side are too coarse to say more.
- **An edge was taken for leaves.** Where hardly anything lies in the plane, the texel gets the mean of all normals around it. Leaves face all ways; what is beside an edge faces one way, and then the texel keeps its own.

Light asked for a direction between a wall and the ground comes from behind both: a dark dot. In motion the history carried each dot along, a streak. The patches of the surface cache found theirs with a normal made the same way (`livePixelNormal`), without even leaving out what is around the corner.

What is narrower than a texel, like the lower side of a ledge or a window's frame, may have none that faces its way. The light of those around it, turned to its side, comes from behind as well, and every such edge had a black line. It gets as much light as they do now, from the front (`meSsgiSample`).

That alone made ledges dashed on a lit wall (seen on an RTX 3070, not in the tests before): where a texel happens to lie on the ledge it knows the ledge's own light, which was right against the path tracer, and between those the wall's light took over, 0.8 stops darker. So a pixel none of whose four texels faces its way first looks along both directions of the grid, up to four texels, for some that do, near in depth. Only those pixels pay for it. The lower side of such a ledge at the lowest quality of the surface cache, in stops against the path tracer (`livelight_tests --only ledge`; the darkest twentieth, the middle, the brightest twentieth): -0.87, -0.78, -0.68 before all this, evenly too dark; -0.88, -0.16, -0.02 dashed; -0.17, -0.08, 0.01 now. A ledge where no texel within reach lies on it stays as dark as it was, and the side of a window's frame turned away from the lamp gets about twice its light (a third of it before).

On an RTX 3070 at 2560x1440, driving through a town at night, the change without the search along ledges costs 0.0 to 0.2 ms, and the search 0.1 to 0.2 ms more (the lighting pass 0.90 to 1.02 ms in the street, 1.03 to 1.25 ms from the cabin). Cornices are even there with the surface cache; with ray traced light a dark line under them still has a few brighter gaps.

**The search in a pass of its own.** In The Road (2560x1440, High, by day, RTX 3070, three runs each) that search was all by which drawing the surfaces had got dearer: 2.42 against 2.05 ms in the cabin and 1.56 against 1.39 ms in the street, although only a few percent of the pixels searched. A pixel shader runs for groups of pixels, and all of a group wait for the one on a ledge. Half as many texture reads for the same search gained 0.05 ms at most.

So `csSsgiLedges` searches once for a texel. It looks at the pixels that read the texel first, takes the side that most of those face whose four texels all face elsewhere, and searches for the light of that side as the pixels did. It keeps the light, the depth and the normal in one image, three parts beside each other (`meSsgiLedges`, binding 41 of the frame). A pixel on a ledge reads the parts of its four texels instead of 32 places. The ledge of the test is within 3 of 255 of the picture with the search in the pixels. A second narrow side within the same texel is found only if a neighbor has it. Pixels vote by how much they need the answer, and it counts for less where they hardly do: with whole votes the answer of a texel came and went as its normals changed a little, and at a corner a dozen pixels jumped by 25 of 255 (6 now, as with the search in the pixels). The Compat tier and browsers, where the frame has no room for another texture, still search in the pixels.

What it brings, on the same card and places (means of three runs each, in turns with the build before; a first round to warm up is left out): surfaces 2.40 -> 2.08 ms in the cabin and 1.56 -> 1.40 ms in the street, the pass itself 0.14 and 0.12 ms. So about 0.2 ms are left in the cabin and hardly anything in the street. The whole frame (8.6 and 7.9 ms) differed by 0.06 and 0.11 ms, the cheaper bloom average of [TAA](taa.md) included, which is less than two runs of one build differ by. The pass reads every pixel's normal and depth to find the few on a ledge: that is where more could be saved. (Reading the texels around once for a group of 8 x 8, as TAA does, made it slower: 0.20 instead of 0.12 to 0.14 ms.)

In stops below the light around them, the darkest places along a kerb at the lowest quality of the surface cache (`livelight_tests --only headlights`): -0.39 to -0.16 at rest, -0.46 to -0.10 while driving.

Two leaves in a row can look like an edge, so leaves are a little less calm than before: along the path of leaves of `gi_motion` a tenth of them flicker by more than 10.2 % with SSGI at *Medium* (9.3 before) and 27 % with the surface cache at its lowest quality (24 before), at *Medium* by 7.0 % as before. Cloth did not change.

Two things stay, and are the price of averages, not faults. Walls that a beam has just left go dark over a second or two, and the light an object kept from a wall comes back over some seconds when it has gone: a change that is smaller than the noise of the rays is followed slowly, or every wall would flicker. And what is see-through, like rain, writes neither depth nor motion: TAA takes it for a part of what is behind it and smears it a little.

## 36. One pixel without a normal

**The fault** (The Road, by day, NVIDIA). From some places the windows of every car in the picture flashed pure white, with a huge glow around them: only the panes on the far side of a cabin, whose inner side faces the camera and a little down. Opaque surfaces and the fog looked right.

**The cause**: the grid of section 32. Every cell asks the whole picture, so a single place whose normal, or whose light's direction, is no number (NaN) is in the sums of all cells. The brightness of a cell is held to 0 and up, which hides it; its direction was clamped to ±60000, and a NaN comes out of that as -60000 on all three axes. A pane that reflects toward -x -y -z then shows a light of tens of thousands, one that reflects the other way shows none. Such a place needs only one pixel: a mesh made in code from a quad with two corners in one place has a normal of 0 / 0, and `normalize(0)` is a NaN on NVIDIA (Mesa returns 0, so the software renderer shows only the first kind). Which pixel it was in the game's picture is not known: with the direction of the grid set to -60000 by hand the software renderer draws the same panes white as on the card, and a card with such normals anywhere in the picture does the same in a test.

**What it does now**

- *GI Volume Tiles* leaves out a place whose normal or light is no number.
- A cell's direction is never stronger than all of its light coming from one side.
- A vertex or a G-buffer pixel without a normal gets one that points up (`meUnitNormal`), and so does a texel of the light (`ssgiSurfaceNormal`), whose history would otherwise keep it.

**Test**: `render_tests --gi-transparent-only` puts a small card with such normals beside a pane. The pane from behind went from 0.061 to 1.000, from the front from 0.066 to 0.008; now they stay at 0.061 and 0.065.
