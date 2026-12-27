# Deferred rendering (a second render path, as a package)

Status: **done**, measured on an RTX 3070 ([deferred-rendering-benchmark.md](deferred-rendering-benchmark.md)). Affects: `me.render.universal` (the lighting path hook, G-buffer pipelines, the shader library), `me.rendering` (the `RenderPath::Deferred` setting, the G-buffer stages of compiled shaders), `me.shadergraph` (compiling `psGBuffer`), the editor (Project Settings → Rendering → Render path), the new package `me.render.deferred`. Roadmap item 10: "further render pipelines as separate packages (e.g. deferred)".

## 1. Decision

Deferred lighting is a **lighting path** that a package plugs into the existing Universal Render Pipeline, not a second renderer:

- `me.render.universal` gets a small hook, `me/render/LightingPath.h`: a registry of lighting path types (like `RendererExtensionRegistry`), keyed by the existing setting `RenderingSettings::renderPath`, which gains the value `Deferred` (`"deferred"`).
- When a view's render path names a registered lighting path, the renderer moves the opaque items that path can draw to the front of its opaque list and, where the opaque pass would begin, lets the path record its passes. Everything else stays forward and is drawn after it over the same color and depth.
- `me.render.deferred` is that path: a G-buffer pass and a full-screen lighting pass that reads **the same frame set** the forward materials read (light clusters, shadow maps, sky, clouds, screen-space effects) and calls **the same shading function**, `meShadeLit()`.
- Without the package, or on a device whose tier the path does not support, the renderer lights the view with clustered forward exactly as before. With the default setting (`clusteredForward`) none of the new code runs except one comparison per `render()`.

## 2. Approaches considered

| Approach | Why not / why |
|---|---|
| A second `SceneRenderer` (a "deferred pipeline") in a package | The editor and `runtime/client` link `render::SceneRenderer` directly; the class owns targets, shadows, sky, fog, clouds, screen effects, extensions, features, warm-up. A second one would duplicate ~11 000 lines or need a big abstract interface first. Rejected: too big, and the two would drift apart. |
| A new `RenderPath` value implemented inside `me.render.universal` (what the engine guide suggested so far) | Works, but puts a feature most projects do not use into the required package, against "the core stays small: new functionality goes into a package". Rejected in favour of a hook + package. |
| A renderer extension (`RendererExtension`) that draws a G-buffer | Extensions draw *their own* geometry (terrains, water, particles); they cannot take the scene's items away from the forward pass, and they get no say in how the scene's materials are drawn. Rejected; the lighting path is a sibling of the extension registry instead. |
| A renderer feature at `BeforeOpaque` | Features see only `DrawRenderers` (forward pipelines of the materials) and full-screen materials; same problem as extensions, plus the forward pass would light every item again. Rejected. |
| **A lighting path hook + package** (chosen) | The renderer keeps the frame (shadows, environment, screen effects, sky, fog, transparents, post); the package owns only what differs: the G-buffer and the lighting pass. |

### 2.1. Where the G-buffer stage of a material comes from

A G-buffer pass needs each material's surface (its graph's `sgSurface()`), so it needs a per-material fragment stage. Considered:

- **Multiple render targets from `psMain` itself** (writing G-buffer outputs next to the color, selected by a frame flag): every forward pipeline would declare extra outputs, WebGPU validates outputs against targets, and every graph would pay for it. Rejected.
- **A second entry point in the same SPIR-V module** (`slangc -entry psMain -entry psGBuffer` into one file): no file format change, but depends on how slangc packs several entry points per target (SPIR-V and WGSL), and old files would need an entry point scan. Rejected as fragile.
- **A separate stage, like `psShadow`** (chosen): `psGBuffer` in `me_graph_main.slang`, compiled for lit opaque graphs and stored in `CompiledShader::gbufferSpirv` (+ Compat and WGSL variants) in a new tagged section (`GBUF`) of the compiled shader file. Old files load unchanged and have no G-buffer stage (their materials stay forward until reimported; a change of the shader library reimports every graph anyway).

`psMain` and `psGBuffer` share one function, `meLitSurface()`, that turns the graph's outputs into the `MESurface` the lighting sees (normal mapping in tangent / object / world space, two-sided normals). So the surface the deferred path lights is by construction the one the forward path would have lit.

## 3. Design

### 3.1. The hook (me.render.universal)

`me/render/LightingPath.h`:

- `LightingPathType { id, path (RenderPath), create, tier }`, `LightingPathRegistry::add / remove / find / forPath(path, tier) / version()`. `forPath(ClusteredForward)` is always null: the built-in path.
- `LightingPath`: `init`, `shutdown`, `gbufferFormats()`, `acceptsView(LightingPathView)` (samples, orthographic, color format, quality), `recordGBuffer(LightingPathFrame)`, `recordLighting(LightingPathFrame)`, `prewarm`, `dropTarget`.
- `LightingPathFrame` carries what the opaque pass would have had: the graph, the camera color and depth with their load ops (features before the opaque pass, the depth prepass), the clear color, pointers to the camera's frame set and offset (filled later in `render()`, like `ExtensionFrame`), a `reads` callback that declares the shadow maps, sky, clouds and screen-space effect textures to a pass, and `drawGBuffer`, which draws the path's items with their G-buffer pipelines inside the caller's raster pass.
- `gbufferEligible(CompiledShader)`: has `gbufferSpirv`, opaque, meshes (not particles, not full screen), depth write on, depth test `Less`/`LessEqual`, material type standard or leaves. Cull mode and alpha clip do not matter (the G-buffer pass culls and clips like the forward pass).

`SceneRenderer`:

1. `syncLightingPath()` (start of `renderView`): creates the path of `renderPath_` from the registry, again when the setting or the registry changes; logs once and stays forward when none can be made.
2. After sorting, if a path exists and `acceptsView()` agrees, `std::stable_partition` moves eligible opaque items to the front (`build_.gbufferCount`). This happens before instances are uploaded, skinning is planned and motion vectors are found, so every index-based structure sees the final order. The order inside each group is unchanged (queue, shader, material, mesh), so instancing is unchanged.
3. `recordGBuffer()` where the screen-space effects need depth and normals, else at the start of the "Opaque" group (section 3.4); then, after the effects, `recordLighting()`. The prepass and the forward opaque pass draw only `[gbufferCount, opaqueCount)`.
4. `drawGBuffer()` mirrors `drawRange()` (instancing, skinned vertices, SkipUntilReady materials, frame capture tags) with `PipelineCache::gbufferPipelineFor(shader, formats)`, a per-shader pipeline made on first use from `vertexSpirv` + `gbufferSpirv` with several color targets (`PipelineDesc::colors`), kept with the shader and destroyed with it.
5. Warm-up: `prewarmEngine` prewarms the path's own pipelines; `prewarmShader` makes each eligible shader's G-buffer pipeline; `pipelineSettingsHash` includes the render path.

The default material (`default.slang`) is compiled with `psGBuffer` too (`default.psGBuffer`), loaded optionally at init.

### 3.2. The G-buffer (shader library contract)

`shaders/lib/me_gbuffer.slang` (included by `me_graph_main.slang`), mirrored on the CPU by `me/render/deferred/GBuffer.h`:

| Target | Format | Contents |
|---|---|---|
| 0 | RGBA8 unorm | base color sRGB-encoded (0..1), occlusion |
| 1 | RGBA16F | world-space normal × 0.5 + 0.5, `1 + smoothness`; alpha 0 = no normal (the clear value) |
| 2 | RGBA16F | emission (linear, clamped to ±65000), `1 + metallic + 2 × highlight` (highlight in 15 steps); 0 = no surface (the clear value). Leaves: section 3.5 |
| depth | D32F | the camera depth; positions rebuilt with `meWorldPositionFromDepth` (jittered inverse view-projection, as the forward pass rasterized) |

20 bytes per pixel. The editor's selection highlight is applied in the lighting pass like `psMain` does it. The coverage flag in target 2 lets the lighting pass discard pixels that the path did not write (background, and forward surfaces that won the depth test against the path's surfaces when the prepass drew all of them first).

Precision (CPU mirror, `deferred_tests`): normals ≤ 0.05° error over the sphere, base color within half an 8-bit sRGB step, smoothness / metallic within 1/2048, emission the relative precision of a half float.

### 3.3. The package (me.render.deferred)

- `DeferredPackage` registers / unregisters the lighting path type (counted, one per `PackageSet`, like water's extension).
- `DeferredLighting::recordGBuffer` adds, in a "Deferred" group, **G-Buffer** (three transient targets cleared to 0, depth and normals loaded or cleared as the renderer says, `drawGBuffer`); `recordLighting` adds **Deferred Lighting** (a full-screen triangle into the camera color, cleared with the background color unless something drew before; reads the three targets, the depth and everything `reads` declares).
- `shaders/deferred.slang`: `vsDeferred`, `psDeferredLighting`: `meDecodeGBuffer` → `meShadeLit(surface, position, meViewDirection(position))` → highlight. Set 0 is the renderer's frame set (layout from `LightingPathInit`), set 1 its own (4 combined image samplers, point clamp), per-frame-slot pools reset when the slot comes around again.
- The path runs on every tier (three color targets and a full-screen pass are within Vulkan 1.1 and WebGPU limits); it takes views with and without MSAA.

### 3.4. The G-buffer in place of the prepass

GTAO, SSR, contact shadows and SSGI run before the opaque objects are lit and read a depth buffer and a texture of world-space normals. In forward the depth prepass draws both. With a lighting path the frame is:

1. **Depth Prepass** of the forward opaque items and the extensions (terrains), into the camera depth and the G-buffer's target 1. Skipped when there are none.
2. **G-Buffer** over it (target 1 and depth loaded). The forward items come first so that where one of them is in front, target 2 stays empty and the lighting pass skips the pixel.
3. Occlusion culling's second step, when on: the pyramid from the depth of 1 and 2, then the disoccluded items of both.
4. The effects, reading target 1 and the depth.
5. **Deferred Lighting**, then the forward opaque pass.

So every deferred item is drawn once instead of twice. For this target 1 has the prepass's format and layout. Considered: keeping the octahedral normals and converting them in a pass of its own (a full-screen pass more, and the prepass of the forward items would need another target), or a switch in every effect shader (two encodings to keep in step, in three files). Moving smoothness and metallic into the alpha channels, where they share a half float with the coverage flags, costs nothing: both keep 1/2048.

What changes in the picture: the effects see normal-mapped normals, which the prepass does not have (nor had it alpha-clipped surfaces, until [ssgi.md](ssgi.md), section 22). This is the better input, and what other engines feed their effects, but it makes those surfaces differ slightly from forward.

The effects now tell a pixel without a normal by alpha 0. Before, they looked at the length of the decoded normal, which is never short for the clear value (0 decodes to -1, -1, -1), so alpha-clipped surfaces, in the prepass only with SSGI, got that direction as their normal instead of one rebuilt from the depth. This also corrects forward.

### 3.5. MSAA

| Approach | Why not / why |
|---|---|
| Light every sample (`SV_SampleIndex`) | 4 times the lighting on every pixel for edges that are a few percent of them. |
| Mark edge pixels in the stencil, light them per sample and the rest per pixel | The camera depth has no stencil, and a pixel with two surfaces would still be lit 4 times. |
| A compute pass that sorts pixels into tiles | More passes and buffers, storage textures cannot be multisampled everywhere (WebGPU). |
| **A triangle per sample, each surface lit once** (chosen) | One pipeline and one draw call with as many instances as samples; only needs a sample mask output, which every tier and WebGPU have. |

Instance `k` of the lighting triangle looks at sample `k`. If an earlier sample sees the same surface, it discards. Otherwise it lights the surface once and writes the result, through `SV_Coverage`, to all samples that see it. Two samples see the same surface when their G-buffer values agree within small tolerances (triangles of one smooth mesh meet inside pixels) and their positions are no farther apart than a surface tilted like this one can span in a pixel. That last test separates equal walls at different depths.

The lit point is the middle of the samples that share the surface, which is the pixel's center when all do. The first version lit the first sample's position: that moved the whole picture by up to 0.4 pixels and showed at shadow edges.

The rest is the forward path's MSAA: multisampled color and depth, forward items drawn over the lit result, sample 0 resolved for the effects, the same final resolve.

### 3.6. Leaves

Leaves, curtains and other thin things (material type *Leaves*) were lit forward until they turned out to be most of the opaque pass in a detailed scene. In Intel's Sponza (ivy, a tree, curtains) at 2560 x 1440 on an RTX 3070 the forward pass took 5.3 of 6.3 ms in *Deferred* with everything else off, and 11 ms at night with screen-space GI: thousands of triangles of a few pixels, each lighting its pixels again.

**What they need**: one color more, the light that comes through (translucency x its color). It takes the place of the emission in target 2, because leaves hardly ever glow. A minus in target 2's alpha says so, and the metallic value and the editor's highlight stay in its amount. Leaves that do glow have both in the three numbers: 11 bits of emission and 15 steps of translucency for each color, as one half float below 0 (emission within 0.5 %, translucency within 0.06).

**Who lights them**: a second full-screen triangle in the same pass, with `deferredleaves.slang`: `deferred.slang` compiled for the type. Each of the two skips the surfaces of the other, so a standard surface pays nothing for the light behind leaves, and a view without leaves does not draw the second one (`LightingPathFrame::surfaceTypes`). With MSAA the surfaces of a pixel are told apart as before; a pixel with a leaf and a wall is lit by both.

| Considered | Why not |
|---|---|
| A fourth target for the types | costs memory and bandwidth in every pixel of every scene |
| One lighting shader that branches | standard surfaces would carry the leaves' code: more registers and a second shadow lookup to skip |
| Leaves that glow stay forward | the graph says only that an emission is connected, not that it is black: every material of the ready-made graph would stay forward |

**What changes in the picture**: contact shadows on a leaf ask for the side that the light falls on. The forward shader takes the model's normal for that, the G-buffer has only the one with the normal map. The effects now see the leaves' normal maps, like those of other materials (section 3.4).

## 4. Stages

1. **Hook** in `me.render.universal`: `LightingPath.h`, registry, item partition, `recordOpaque` call site, `drawGBuffer`, `gbufferPipelineFor`, warm-up. Default behaviour unchanged (no path → nothing runs). ✔
2. **G-buffer stages**: `me_gbuffer.slang`, `psGBuffer` + `meLitSurface` in `me_graph_main.slang`, `CompiledShader::gbufferSpirv` + file section, shader graph compiler, `default.psGBuffer`, `shadergraph_tests` compiling `psGBuffer` of every lit graph on every target. ✔
3. **Package**: lighting pass, registration, setting `RenderPath::Deferred`, Project Settings entry with a warning when the package is off. ✔
4. **Docs and CPU tests**: package page, this note, engine guide, `deferred_tests` (setting, registry and fallback, eligibility, file format, packing). ✔
5. **GPU verification and measurements**: `render_tests --gpu` renders one scene with both paths in seven setups and compares the images (`deferred_test.inl`), `frame_capture_tests` and `pipeline_cache_tests` cover the new passes, `render_bench --render-path deferred` and the scene `layers` (high overdraw, many lights) → [deferred-rendering-benchmark.md](deferred-rendering-benchmark.md). ✔
6. **The G-buffer for the screen-space effects** (section 3.4): the hook in two steps, target 1 in the prepass's layout, the prepass only for forward items. ✔
7. **MSAA** (section 3.5): multisampled G-buffer, `psDeferredLightingMsaa`, G-buffer pipelines per sample count. `deferred_test.inl` holds both paths against a 16 × supersampled picture. ✔

## 5. What changed during implementation

- The suggested separate setting (`lightingPath = forward | deferred`) was not added: `RenderingSettings::renderPath` already existed for exactly this ("further ones … would be added as a new value of that choice"), is saved in `Rendering.json` and already passed to every renderer by the editor and the game client. It gained `Deferred` (`"deferred"`) and a real parser (before, `read()` forced `ClusteredForward`); unknown names still fall back to clustered forward.
- The G-buffer layout lives in the **shader library of me.render.universal**, not in the package: every shader graph is compiled against that library only, so `psGBuffer` must be there. The package owns the lighting pass and the C++ mirror of the packing.
- Normals were octahedral at first (smoothness and metallic in the same target). They now have the depth prepass's layout, so that the effects read either (section 3.4).
- The deferred items are drawn **before** the forward opaque items (a partition, not interleaved). Opaque queues therefore order items only within each group; materials that depend on an order relative to others usually also change the depth state, which makes them forward anyway.
- MSAA views went forward entirely at first; stage 7 gave the G-buffer several samples.
- `recordOpaque()` was one call at first. The effects have to run between the G-buffer and the lighting, so it became two (stage 6).
- The G-buffer pass first drew the whole CPU list even when the GPU had culled the scene. The culled draws are batches in the order of the opaque list, so a pass can draw the batches of a part of it: the G-buffer pass draws those of its items, the forward opaque pass the rest (stage 5).

## 6. Known limitations and open issues

- Measured on one card only (NVIDIA RTX 3070): no AMD, Intel or mobile GPU yet.
- Base colors above 1 (HDR albedo) are clamped in the G-buffer.
- A material whose G-buffer pipeline cannot be created is missing for one frame (the log says so); from the next frame on its shader is lit forward. Pipelines compiled in the background with *SkipUntilReady* are skipped until ready, as in the forward pass.
- Of the [material types](material-types.md) only standard and leaves are in the G-buffer. Skin, clear coat, cloth and glass are lit forward: what they add does not fit.
- MSAA and the G-buffer in place of the prepass were compared as pictures on Mesa's CPU driver (Full and Compat tier). Their time on a graphics card is in the [benchmark](deferred-rendering-benchmark.md#msaa-time): with MSAA, deferred is slower than forward unless many surfaces are lit on top of each other.
- SSR reads the smoothness beside the G-buffer's normals: where none of the pixels that would show a reflection reaches *Min Smoothness*, no ray is marched. In forward the prepass does not know the smoothness, so there every surface gets a ray.
- The G-buffer's normals have the normal map in them. For rough surfaces (smoothness below 0.8, fully below 0.55) SSR turns the ray from that normal to the surface's own (the mean around the pixel): single rays along the normals of a stone's grain found a bright wall at one pixel and nothing at the next, bright grains on dark walls. Since then the rays of rough surfaces are spread over the cone they reflect and averaged before they are lit: [reflections](reflections.md).
- No tiled / compute light culling of its own: the path reads the same clustered light lists as forward (built on the CPU or by the light assignment compute pass), which keeps the two paths identical.
