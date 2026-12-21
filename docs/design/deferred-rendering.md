# Deferred rendering (a second render path, as a package)

Status: **stages 1–4 done (the hook, the G-buffer stages, the package, docs and CPU tests); stage 5 (GPU verification and measurements) open**. Affects: `me.render.universal` (the lighting path hook, G-buffer pipelines, the shader library), `me.rendering` (the `RenderPath::Deferred` setting, the G-buffer stages of compiled shaders), `me.shadergraph` (compiling `psGBuffer`), the editor (Project Settings → Rendering → Render path), the new package `me.render.deferred`. Roadmap item 10: "further render pipelines as separate packages (e.g. deferred)".

## 1. Decision

Deferred lighting is a **lighting path** that a package plugs into the existing Universal Render Pipeline, not a second renderer:

- `me.render.universal` gets a small hook, `me/render/LightingPath.h`: a registry of lighting path types (like `RendererExtensionRegistry`), keyed by the existing setting `RenderingSettings::renderPath`, which gains the value `Deferred` (`"deferred"`).
- When a view's render path names a registered lighting path, the renderer moves the opaque items that path can draw to the front of its opaque list and, where the opaque pass would begin, lets the path record its passes. Everything else stays forward and is drawn after it over the same color and depth.
- `me.render.deferred` is that path: a G-buffer pass and a full-screen lighting pass that reads **the same frame set** the forward materials read (light clusters, shadow maps, sky, clouds, screen-space effects) and calls **the same shading function**, `meShadeLit()`.
- Without the package, or with MSAA, or on a device whose tier the path does not support, the renderer lights the view with clustered forward exactly as before. With the default setting (`clusteredForward`) none of the new code runs except one comparison per `render()`.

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
- `LightingPath`: `init`, `shutdown`, `gbufferFormats()`, `acceptsView(LightingPathView)` (samples, orthographic, quality), `recordOpaque(LightingPathFrame)`, `prewarm`, `dropTarget`.
- `LightingPathFrame` carries what the opaque pass would have had: the graph, the camera color and depth with their load ops (features before the opaque pass, the depth prepass), the clear color, pointers to the camera's frame set and offset (filled later in `render()`, like `ExtensionFrame`), a `reads` callback that declares the shadow maps, sky, clouds and screen-space effect textures to a pass, and `drawGBuffer`, which draws the path's items with their G-buffer pipelines inside the caller's raster pass.
- `gbufferEligible(CompiledShader)`: has `gbufferSpirv`, opaque, meshes (not particles, not full screen), depth write on, depth test `Less`/`LessEqual`. Cull mode and alpha clip do not matter (the G-buffer pass culls and clips like the forward pass).

`SceneRenderer`:

1. `syncLightingPath()` (start of `renderView`): creates the path of `renderPath_` from the registry, again when the setting or the registry changes; logs once and stays forward when none can be made.
2. After sorting, if a path exists, MSAA is off and `acceptsView()` agrees, `std::stable_partition` moves eligible opaque items to the front (`build_.gbufferCount`). This happens before instances are uploaded, skinning is planned and motion vectors are found, so every index-based structure sees the final order. The order inside each group is unchanged (queue, shader, material, mesh), so instancing is unchanged.
3. At the start of the "Opaque" group (after the depth prepass and the screen-space effects, which read the prepass and are read by the lighting): `recordOpaque()`. If it returns true, the forward opaque pass draws only `[gbufferCount, opaqueCount)`, loading color and depth.
4. `drawGBuffer()` mirrors `drawRange()` (instancing, skinned vertices, SkipUntilReady materials, frame capture tags) with `PipelineCache::gbufferPipelineFor(shader, formats)`, a per-shader pipeline made on first use from `vertexSpirv` + `gbufferSpirv` with several color targets (`PipelineDesc::colors`), kept with the shader and destroyed with it.
5. Warm-up: `prewarmEngine` prewarms the path's own pipelines; `prewarmShader` makes each eligible shader's G-buffer pipeline; `pipelineSettingsHash` includes the render path.

The default material (`default.slang`) is compiled with `psGBuffer` too (`default.psGBuffer`), loaded optionally at init.

### 3.2. The G-buffer (shader library contract)

`shaders/lib/me_gbuffer.slang` (included by `me_graph_main.slang`), mirrored on the CPU by `me/render/deferred/GBuffer.h`:

| Target | Format | Contents |
|---|---|---|
| 0 | RGBA8 unorm | base color sRGB-encoded (0..1), occlusion |
| 1 | RGBA16F | normal octahedral (0..1, `meOctEncode` of `me_screen.slang`), smoothness, metallic |
| 2 | RGBA16F | emission (linear, clamped to ±65000), `1 + highlight`; 0 = no surface (the clear value) |
| depth | D32F | the camera depth; positions rebuilt with `meWorldPositionFromDepth` (jittered inverse view-projection, as the forward pass rasterized) |

20 bytes per pixel. The editor's selection highlight is applied in the lighting pass like `psMain` does it. The coverage flag in target 2 lets the lighting pass discard pixels that the path did not write (background, and forward surfaces that won the depth test against the path's surfaces when the prepass drew all of them first).

Precision (CPU mirror, `deferred_tests`): normals ≤ 0.1° error over the sphere, base color within half an 8-bit sRGB step, smoothness / metallic within 1/2048, emission the relative precision of a half float.

### 3.3. The package (me.render.deferred)

- `DeferredPackage` registers / unregisters the lighting path type (counted, one per `PackageSet`, like water's extension).
- `DeferredLighting::recordOpaque` adds, in a "Deferred" group: **G-Buffer** (three transient targets cleared to 0, depth loaded or cleared as the renderer says, `drawGBuffer`) and **Deferred Lighting** (a full-screen triangle into the camera color, cleared with the background color unless something drew before; reads the three targets, the depth and everything `reads` declares).
- `shaders/deferred.slang`: `vsDeferred`, `psDeferredLighting`: `meDecodeGBuffer` → `meShadeLit(surface, position, meViewDirection(position))` → highlight. Set 0 is the renderer's frame set (layout from `LightingPathInit`), set 1 its own (4 combined image samplers, point clamp), per-frame-slot pools reset when the slot comes around again.
- The path runs on every tier (three color targets and a full-screen pass are within Vulkan 1.1 and WebGPU limits); it refuses views with MSAA.

## 4. Stages

1. **Hook** in `me.render.universal`: `LightingPath.h`, registry, item partition, `recordOpaque` call site, `drawGBuffer`, `gbufferPipelineFor`, warm-up. Default behaviour unchanged (no path → nothing runs). ✔
2. **G-buffer stages**: `me_gbuffer.slang`, `psGBuffer` + `meLitSurface` in `me_graph_main.slang`, `CompiledShader::gbufferSpirv` + file section, shader graph compiler, `default.psGBuffer`, `shadergraph_tests` compiling `psGBuffer` of every lit graph on every target. ✔
3. **Package**: lighting pass, registration, setting `RenderPath::Deferred`, Project Settings entry with a warning when the package is off. ✔
4. **Docs and CPU tests**: package page, this note, engine guide, `deferred_tests` (setting, registry and fallback, eligibility, file format, packing). ✔
5. **GPU verification and measurements** (open): a `render_tests --gpu` case that renders one scene with both paths and compares the images (they should differ only by G-buffer quantization), frame capture coverage of the new passes, `render_bench` scenes with high overdraw and many lights in both paths → `deferred-rendering-benchmark.md`.

## 5. What changed during implementation

- The suggested separate setting (`lightingPath = forward | deferred`) was not added: `RenderingSettings::renderPath` already existed for exactly this ("further ones … would be added as a new value of that choice"), is saved in `Rendering.json` and already passed to every renderer by the editor and the game client. It gained `Deferred` (`"deferred"`) and a real parser (before, `read()` forced `ClusteredForward`); unknown names still fall back to clustered forward.
- The G-buffer layout lives in the **shader library of me.render.universal**, not in the package: every shader graph is compiled against that library only, so `psGBuffer` must be there. The package owns the lighting pass and the C++ mirror of the packing.
- The octahedral encoding already existed in `me_screen.slang` (0..1 range, used by SSGI); the G-buffer reuses it instead of a second copy.
- The deferred items are drawn **before** the forward opaque items (a partition, not interleaved). Opaque queues therefore order items only within each group; materials that depend on an order relative to others usually also change the depth state, which makes them forward anyway.
- MSAA views go forward entirely rather than using a multisampled G-buffer with per-sample lighting: simpler, and TAA is the engine's default anti-aliasing.

## 6. Known limitations and open issues

- Not run on a GPU yet (stage 5): the C++ was syntax-checked and the shaders compiled for SPIR-V (Full), SPIR-V 1.3 (Compat) and WGSL, but no frame has been rendered with the path.
- Base colors above 1 (HDR albedo) are clamped in the G-buffer.
- A material whose G-buffer pipeline cannot be created is missing for one frame (the log says so); from the next frame on its shader is lit forward. Pipelines compiled in the background with *SkipUntilReady* are skipped until ready, as in the forward pass.
- No per-material shading models (subsurface, clear coat, anisotropy): there are none in the forward path either; a shading model ID would take a channel of target 0 or 1.
- The G-buffer is not shared with screen-space effects yet: the depth prepass still draws normals for GTAO / SSR / SSGI. Reusing target 1 there (and skipping the prepass's normals) is a later optimisation.
- No tiled / compute light culling of its own: the path reads the same clustered light lists as forward (built on the CPU or by the light assignment compute pass), which keeps the two paths identical.
- GPU culling ([gpu-driven.md](gpu-driven.md)) covers only the whole opaque range: with the deferred path the G-buffer items and the forward rest are drawn from the CPU list (the depth prepass and shadows are still culled on the GPU). Culling the G-buffer range with its own indirect batches is a later step.
