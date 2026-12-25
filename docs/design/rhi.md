# A multi-platform renderer: the RHI layer, the Full and Compat tiers, a WebGPU backend

Status: **stage 2 done** (stage 0: investigation and design; stage 1: Vulkan 1.2 with extensions; stage 2: the RHI layer with a Vulkan backend, the whole renderer on the RHI). Affects: `me.graphics`, `me.render.universal`, `me.terrain`, `me.water`, `me.vfx`, `me.shadergraph`, `me.ui`, the editor and `runtime/client`. Measurements: [rhi-benchmark.md](rhi-benchmark.md).

## 1. Goal and two axes

The renderer should run on a wide range of hardware, and where it runs today (Vulkan 1.3), it must not get slower.

1. **Backend** (who executes the commands): `Vulkan` or `WebGPU` (Dawn: D3D12, D3D11, Metal, Vulkan, OpenGL ES; later the browser).
2. **Tier** (how the renderer binds resources and which effects are available): `Full` (Vulkan only) and `Compat` (Vulkan 1.1+ and WebGPU).

Allowed combinations: Vulkan + Full, Vulkan + Compat, WebGPU + Compat. The backend and tier are chosen once, at startup.

## 2. Current state (checked in the code)

### 2.1. What the renderer really uses from Vulkan 1.2 / 1.3

`VulkanContext` requires Vulkan 1.3 and enables: `dynamicRendering`, `synchronization2`, `timelineSemaphore`, `bufferDeviceAddress`, `descriptorIndexing`, optionally `depthClamp` and `shaderInt64`. Use in the code (a grep over functions, flags and shaders):

| Feature | Used? | Where |
|---|---|---|
| dynamic rendering (`vkCmdBeginRendering`) | yes | `RenderGraph.cpp` (Raster passes), `SceneRenderer.cpp` (shadows: atlas tiles and cascades), `AppWindow.cpp` (UI on the swapchain), pipelines created with `VkPipelineRenderingCreateInfo` |
| synchronization2 (`vkCmdPipelineBarrier2`, `vkQueueSubmit2`, `vkCmdWriteTimestamp2`) | yes | `RenderGraph.cpp`, `VulkanContext.cpp`, manual barriers in `SceneRenderer`, `Sky`, `PostProcess`, `Vfx`, `TerrainRenderer` |
| buffer device address | **VFX only** | `me.vfx/render/Vfx.cpp`: a pointer to mesh vertices for the "Position: Mesh" block (`me_vfx.slang`: `float*` from `uint64_t`), also requires `shaderInt64` |
| descriptor indexing (bindless) | **no** | no layout has `UPDATE_AFTER_BIND` / `PARTIALLY_BOUND`, no shader has unsized texture arrays |
| timeline semaphores | **no** | enabled, but never created; frame synchronization is fences (`VkFence`) and binary semaphores |
| `depthClamp` | optional | cascade shadows (when missing: no clamp) |

The engine's shaders (75 `.spv` files, Slang → SPIR-V 1.5) need only the `Shader` and `ImageQuery` capabilities and `SPV_KHR_storage_buffer_storage_class`. SPIR-V 1.5 works on Vulkan 1.2; 1.1 needs SPIR-V 1.3 (`-profile spirv_1_3` in Slang). VFX Graph shaders with the "Position: Mesh" block need `Int64` and `PhysicalStorageBufferAddresses`.

### 2.2. The resource binding model today

What the task describes as "Compat" (binding per material / per pass, objects through an offset / instancing) **is today's model**:

- set 0: frame data (`MEFrame`, a dynamic UBO with an offset into the frame ring), lights and clusters (storage buffers), shadow maps, sky, fog, AO, SSR (fixed slots 0..19),
- set 1: the material (a dynamic UBO with values + textures as combined image samplers in fixed slots from Shader Graph),
- object data (`SceneInstance`, 64 B): vertex attributes with a per-instance step (locations 4..7), the offset through `firstInstance` in `vkCmdDrawIndexed`; the frame ring is one persistently mapped buffer per frame in flight,
- push constants: VFX, skinning, sky, post-processing (small pass parameters),
- descriptor pools per frame, reset at the start of the frame (without freeing individual sets).

This model maps almost 1:1 onto WebGPU (bind groups with dynamic offsets, vertex buffers with `stepMode: instance`, `firstInstance` in draws). The differences are: combined image samplers (WGSL has a texture and a sampler separately), push constants (WebGPU has none) and BDA in VFX.

**Conclusion for the design:** the Full tier has no separate data model today. Full = today's model + the features Compat lacks (BDA in VFX, depth clamp, full effects). I do not add bindless just so that Full is "different": nothing needs it, and it would be a new feature with a performance risk, not a port. Bindless / GPU-driven rendering as a future Full-only feature is in "Open issues" (§12).

### 2.3. An inventory of Vulkan outside `me.graphics`

The numbers are lines with a given kind of use (a grep, the state before stage 2):

| File | pipeline | descriptors | barriers | copies / clear | compute | draw | resources (VMA, images, sampler) | queries | dynamic rendering | ImGui |
|---|---|---|---|---|---|---|---|---|---|---|
| `me.render.universal/src/SceneRenderer.cpp` | 8 | 101 | 9 | 7 | 1 | 7 | 10 | 12 | 4 | |
| `me.vfx/render/Vfx.cpp` (at the time of measuring `me.render.universal/src/Vfx.cpp`) | 3 | 45 | 5 | 14 | 7 | 2 | 1 | | | |
| `me.render.universal/src/PostProcess.cpp` | 6 | 30 | 4 | 6 | 7 | 3 | 5 | | | |
| `me.render.universal/src/Clouds.cpp` | 4 | 41 | 4 | 1 | 4 | 1 | 3 | | | |
| `me.render.universal/src/Fog.cpp` | 3 | 27 | 2 | 1 | 2 | 1 | 3 | | | |
| `me.render.universal/src/ScreenEffects.cpp` | | 14 | 2 | 2 | 2 | 5 | 4 | | | |
| `me.render.universal/src/Sky.cpp` | 2 | 6 | 3 | 2 | 1 | 2 | 8 | | | |
| `me.terrain/render/TerrainRenderer.cpp` | 2 | 24 | 19 | 5 | | 2 | 4 | | | |
| `me.water/render/WaterRenderer.cpp` | 4 | 31 | | 2 | 3 | 2 | 4 | | | |
| `editor/src/Thumbnails.cpp` | | | 8 | 3 | | | 3 | | | 2 |
| `editor/src/Screenshot.cpp` | | | 2 | 1 | | | 1 | | | |
| `editor/src/EditorApp.cpp` | | 1 | | | | | | | | 3 |
| `me.shadergraph/editor/Preview.cpp`, `ShaderGraphModule.cpp` | | 4 | | | | | | | | 5 |
| `me.vfx/editor/VfxPreview.cpp` | | 2 | | | | | | | | 3 |
| `me.ui/src/UiRender.cpp` | | 1 | | | | | | | | 1 |
| `me.render.universal/tests/RenderTests.cpp`, `RenderBench.cpp` | | | 4 | 2 | | | 2 | | | |

Native Vulkan types in the public C++ API:

- `me/render/VulkanContext.h`, `RenderGraph.h`: `VkFormat` in `RGTextureDesc`, `VkCommandBuffer`, `VkImage`, `VkImageView`, `VkBuffer`, `VkDeviceSize` in `RGContext`, `RGImportedTexture` / `RGImportedBuffer` / `RGTextureState` (layout, stage, access),
- `me/render/AppWindow.h`: `endFrame(function<void(VkCommandBuffer, uint32_t)>)`, `sceneTexture(VkImageView) -> VkDescriptorSet`,
- `me/render/SceneRenderer.h`: `render(VkCommandBuffer, ...)`, `kColorFormat` / `kHdrFormat` / `kDepthFormat` (`VkFormat`), `pipelineLayout()`, `pipelineFor() -> VkPipeline`, `colorView()`, `colorImage()`, `textureView() -> VkImageView`,
- `me/render/RendererExtension.h`: `ExtensionInit::frameSetLayout`, `ExtensionDraw::frameSet`, `ExtensionShadowDraw::cmd / casterSet / depthFormat`,
- `me/render/RendererFeature.h`: `RenderContext::createTexture(..., VkFormat)`,
- `me/editor/EditorPackage.h`: `renderOffscreen(VkCommandBuffer, uint32_t)`,
- `me/ui/UiRender.h` (privately: a `VkImageView -> VkDescriptorSet` map for ImGui).

The C# renderer features API (`DrawRenderers`, `Blit`, `FullScreen`, ...) has no Vulkan types and stays unchanged.

## 3. The RHI interface

The `me::rhi` namespace, headers in `me.graphics/include/me/rhi/`. Vulkan semantics: explicit barriers (the RenderGraph computes them), prebuilt pipelines, resource sets, explicit load / store. The Vulkan backend maps 1:1, the WebGPU backend ignores or emulates what it lacks.

### 3.1. Objects

| RHI type | Vulkan | WebGPU |
|---|---|---|
| `Device` (factory, queue, `defer`, `immediate`) | `VkDevice` + VMA + queue | `WGPUDevice` + `WGPUQueue` |
| `Swapchain` (in `Device`) | `VkSwapchainKHR` | `WGPUSurface` (configure) |
| `Buffer` (+ persistent mapping for `HostVisible`) | `VkBuffer` + `VmaAllocation` | `WGPUBuffer` + a CPU copy written with `wgpuQueueWriteBuffer` on submit |
| `Texture`, `TextureView` | `VkImage`, `VkImageView` | `WGPUTexture`, `WGPUTextureView` |
| `Sampler` | `VkSampler` | `WGPUSampler` |
| `ShaderModule` | `VkShaderModule` (SPIR-V) | `WGPUShaderModule` (WGSL) |
| `ResourceSetLayout`, `PipelineLayout` | `VkDescriptorSetLayout`, `VkPipelineLayout` (+ push constant ranges) | `WGPUBindGroupLayout` (layout from Slang reflection), `WGPUPipelineLayout` |
| `ResourceSet` (from a `ResourceSetPool`: persistent or per frame) | `VkDescriptorSet` | `WGPUBindGroup` (created on first use after a change) |
| `GraphicsPipeline`, `ComputePipeline` | `VkPipeline` | `WGPURenderPipeline`, `WGPUComputePipeline` |
| `QueryPool` (GPU timestamps) | `VkQueryPool` | `WGPUQuerySet` (when the adapter has `timestamp-query`) |
| `CommandList` | a command stream translated into a `VkCommandBuffer` | a stream translated into a `WGPUCommandEncoder` |

Handles (`rhi::Buffer`, `rhi::Texture`, ...) are 32-bit indices with a generation into backend arrays: POD, the same size on every backend, copying and comparing at no cost. Formats (`rhi::Format`), usages (`rhi::TextureUsage`, `rhi::BufferUsage`) and states (`rhi::ResourceState`: layout + stages + access, bits equal to Vulkan's bits) are our own types; for Vulkan the translation is a cast or a table.

### 3.2. The command list and no per-draw overhead

**The chosen method: the command list as a POD stream, translated by the backend in one call.**

- `rhi::CommandList` is a concrete class (no virtual methods). Each method (`bindPipeline`, `bindSets`, `bindVertexBuffers`, `bindIndexBuffer`, `pushConstants`, `drawIndexed`, `dispatch`, `copy*`, `barriers`, `beginRendering` / `endRendering`, `writeTimestamp`) appends a few dozen bytes to a reusable buffer (the memory stays between frames: no allocations while recording a frame after warm-up).
- The backend translates the list with one virtual call per pass (`Device::record(CommandList&, NativeCommands)`), in a tight `switch` loop over the command type. The loop has no virtual calls and no `if (backend)`; for Vulkan each command is exactly one `vkCmd*` call (the same ones as today).
- Hot loops (opaque, prepass, shadows, VFX) do not change shape: they keep doing what they do today (sorting, merging instances, skipping repeated bindings), only they write to the list instead of calling `vkCmd*`.
- Cost per command: writing and reading ~32–64 B in the CPU cache. For comparison: today's recording of the "many" scene (6000 objects, 49 draw calls) is ~3 ms of CPU, of which the `vkCmd*` calls are a fraction; the rest is preparation (culling, sorting, the shadow plan), which the change does not touch.
- A Vulkan-only escape hatch: `CommandList::native(fn, user)` records a function call with the native `VkCommandBuffer` in stream order. Only places explicitly marked as Vulkan-only use it (the list in §9).

Rejected: (a) virtual methods on the command list (overhead on every draw, forbidden), (b) per-backend templates of hot loops (the WebGPU backend is in a separate, optional library, and templates would need its headers in the renderer), (c) `if (backend)` in methods (a branch on every draw).

### 3.3. Upload and readback

- The frame ring (`rhi::FrameRing`): reserving `ptr + offset` in a buffer per frame in flight. Vulkan: persistently mapped memory as today (zero extra copies). WebGPU: a CPU copy written once per frame (`wgpuQueueWriteBuffer` of the used range) before submitting.
- Readbacks (exposure, VFX statistics): `Readback` buffers read with a delay of a few frames (as today). WebGPU: `wgpuBufferMapAsync` with the same delay; nothing waits synchronously.
- `Device::immediate()` (one-off uploads when creating resources) stays; WebGPU: `wgpuQueueWriteTexture` / `WriteBuffer` without waiting.

## 4. The RenderGraph on the RHI

Logically the graph does not change: it still computes barriers itself, aliases transient textures, begins and ends raster passes with declared targets, and measures pass times.

- `RGTextureDesc::format` is an `rhi::Format`, `RGContext::cmd` is an `rhi::CommandList&`, `RGContext::view()` returns an `rhi::TextureView`.
- Barriers: the graph records an `rhi::Barrier` (the state before and after: layout, stages, access). Vulkan with sync2 → `vkCmdPipelineBarrier2` (as today); Vulkan without sync2 → `vkCmdPipelineBarrier` with stages reduced to 1.0 flags (in the backend, not the graph); WebGPU → skipped (WebGPU synchronizes itself).
- Raster passes: the graph records `beginRendering(target description)`. Vulkan with dynamic rendering → `vkCmdBeginRendering`; without it → a `VkRenderPass` + `VkFramebuffer` from a cache keyed by the pass description (formats, sample count, load / store, views); WebGPU → `beginRenderPass`.
- `Custom` passes with their own drawing into layers (shadows) use the same `beginRendering` in the list instead of their own `vkCmdBeginRendering`.
- GPU timing: `writeTimestamp` in the list; Vulkan as today, WebGPU through `timestamp-query` (when missing: no pass times).

## 5. The Full and Compat tiers

| | Full | Compat |
|---|---|---|
| Backend | Vulkan 1.3 or 1.2 with `VK_KHR_dynamic_rendering` + `VK_KHR_synchronization2` + `bufferDeviceAddress` | Vulkan 1.1+ or WebGPU |
| Binding model | today's (§2.2) | the same set layout; push constants emulated in WebGPU with a dynamic UBO; texture + sampler separately in WGSL |
| Object data | per-instance attributes + `firstInstance` | the same (WebGPU supports `firstInstance` in direct draws) |
| VFX "Position: Mesh" | a BDA pointer to vertices | mesh buffers bound as storage buffers (set 3, bindings 16 / 17), a shader variant |
| Synchronization | sync2, dynamic rendering | Vulkan: classic barriers and a `VkRenderPass` in the backend; WebGPU: no barriers |
| Effects | all | simplifications of expensive effects (§5.1) |

The Full path is a separate variant where it differs (VFX), and is not simplified to share code with Compat.

**Tier choice** (`VulkanContext::init`): Full when the device has Vulkan 1.3 or 1.2 with `VK_KHR_dynamic_rendering`, `VK_KHR_synchronization2` and `bufferDeviceAddress`; otherwise Compat (Vulkan 1.1+). `--tier=compat` (or `ContextSettings::tier`) forces Compat on any device, `--tier=full` rejects devices without Full. Compat on a device that has dynamic rendering and synchronization2 uses them (the same commands as Full); without them the backend makes a `VkRenderPass` + `VkFramebuffer` from a cache and classic barriers. For tests: `ME_VULKAN_MAX_API=1.1|1.2` (the device seen as older) and `ME_VULKAN_LEGACY=1` (the 1.1 paths on any device). The tier, the reason and the paths go to the log (`client.log`): `Vulkan: <card> (Vulkan 1.1.0, tier Compat: missing for the Full tier: Vulkan 1.2; render passes, classic barriers)`.

### 5.1. What each feature does on Compat

The limits are in one place, `SceneRenderer::tierLimits` (for `QualityLevel` and `ShadowSettings`), applied in `setQuality` / `setShadowSettings` and to the defaults in `init` (since stage 6); `quality()` returns what the renderer really draws.

| Feature | Full | Compat | Reason |
|---|---|---|---|
| Clustered forward lighting, PCF / PCSS shadows | full | full, at most 2 sun cascades | the cost of cascades grows with the number of objects; weaker GPUs |
| Volumetric clouds | as in the settings | quality ≤ 1 (fewer steps, lower resolution) | the most expensive pass of the "outdoor" scene |
| Volumetric fog | as in the settings | tiles ≥ 16 px, ≤ 32 slices | as above |
| GTAO, SSR | as in the settings | disabled (no depth and normals prepass when nothing needs it) | full-resolution compute |
| Water | as in the settings | quality ≤ 1 | FFT |
| VFX | full | full; "Position: Mesh" through bound mesh buffers | BDA |
| TAA, MSAA, post-processing, DOF, motion blur, UI, terrain, Shader Graph, renderer features | full | full | cheap or required for a correct image |

**Tier declaration.** Each renderer extension type (`ExtensionType::tier`: terrain, water, VFX) and each renderer feature type (`FeatureType::tier`: Full Screen Pass, Render Objects, features from C#) says from which tier it works: `rhi::Tier::Compat` (any device) or `rhi::Tier::Full` (skipped on Compat: an extension with a log entry, a feature with an error in Project Settings > Rendering). All of today's types work on Compat.

**C#**: `Graphics.Backend` (`None` / `Vulkan` / `WebGPU`), `Graphics.Tier` (`Full` / `Compat`), `Graphics.TierReason`, `Graphics.BackendReason` (stage 5), `Graphics.Adapter`, `Graphics.ApiVersion` (read-only; `me.rendering`, set by `me.graphics` after creating the device, `GraphicsInfo` in C++).

**Editor**: Preferences > Graphics > "Compat tier preview" (`EditorSettings::compatPreview`, after a restart) creates the editor's device as Compat: the scene view, the game view and previews draw with Compat limits. `--tier=…` on the editor's command line takes precedence.

## 6. Shader variants

- One Slang source, variants through the macros `ME_TIER_COMPAT` and `ME_BACKEND_WEBGPU` (0 / 1, `shaders/lib/me_tier.slang`, included by `me_core.slang`). No copied code.
- Build outputs (`me_add_shaders` in `cmake/Packages.cmake`): `<file>.<entry>.spv` (Full, as before) and `<file>.<entry>.compat.spv` (Compat on Vulkan: `-profile spirv_1_3 -D ME_TIER_COMPAT=1`) for **every** shader (75 + 75). With `ME_WITH_WEBGPU` a third variant is added, `<file>.<entry>.wgsl` (`-target wgsl -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1`). The renderer loads the file through `rhi::shaderFileSuffix(caps)` (`.spv`, `.compat.spv` or `.wgsl`). WGSL text travels in the same `std::vector<uint32_t>` as SPIR-V, padded with zeros (`rhi::ShaderCode`).
- Shader Graph and VFX Graph compile both variants in the editor (in parallel) and save them in one file: `CompiledShader::compatVertexSpirv / compatFragmentSpirv / compatShadowSpirv` (a marked `CMPT` section at the end of `.shader`, old files still load) and `EffectSystem::initSpirvCompat / updateSpirvCompat` (the `initCompat` / `updateCompat` keys in `.vfxc`). Stage 4 added a third variant: `CompiledShader::wgslVertex / wgslFragment / wgslShadow` (a `WGSL` section) and `EffectSystem::initWgsl / updateWgsl` (the `initWgsl` / `updateWgsl` keys). On a Compat device the renderer takes the Compat variants (`useCompatStages`), on WebGPU the WGSL variants (`useWebGpuStages`); an asset without them is not drawn, and the log says to reimport it (the editor does that itself, because the shader library is newer than the compiled assets). Terrain and water are engine shaders (`me_add_shaders`).
- **Derivatives in Slang.** Slang 2026.21 raises the SPIR-V version of a fragment shader that uses `ddx` / `ddy` / `fwidth` (and has no `discard`) to 1.4, which Vulkan 1.1 will not load, despite `-profile spirv_1_3`. On Compat `me_tier.slang` replaces them with macros over `OpDPdx` / `OpDPdy` / `OpFwidth` (SPIR-V 1.0, `spirv_asm`). Tests guard the version: `render_tests` (every engine `.compat.spv` ≤ 1.3 and every shader has a variant), `shadergraph_tests` (every node in both variants), `vfx_graph_tests` (every block and template in both variants).
- **VFX "Position: Mesh" without BDA.** On Compat `vfxSampleMesh` reads `StructuredBuffer<float> vfxMeshVertices` (set 3, binding 16) and `StructuredBuffer<uint> vfxMeshIndices` (17); `vfxMeshInfo[4].x / .z` is the start of the mesh in those buffers (in floats / in indices) instead of addresses. A system with "Position: Mesh" has one copy of its set per frame in flight, with that frame's mesh buffers (an entity's mesh, including one skinned in this frame, can change). Mesh vertex and index buffers get the `Storage` usage on Compat.
- **WGSL from Slang (stage 4).** Changes in the sources, all under `ME_BACKEND_WEBGPU` or without effect on SPIR-V:
  - write-only storage textures: `ME_WRITE_TEXTURE(Texture2D)<float4>` + `.Store()` (WGSL has `read_write` only for a few 32-bit formats; nine declarations in post, sky, skycube, clouds, fog, taa, screenfx, cloudnoise, waterfft),
  - reading a texel from a combined `Sampler2D`: `ME_LOAD` (Slang's output for `.Load` on a combined sampler is wrong: the coordinates are taken from the sampler); WebGPU samples the centre of the texel at the given mip, which gives the same value. The sampling itself is at the call site (only the coordinate comes from a function): Dawn's validation pairs each texture with every sampler a function samples it with, across all its calls, so a shared sampling function (the former `meLoad`) paired depth with a filtering sampler of another pair and the pipeline was rejected (`csContactShadows`: depth in `tex0`, normals in `tex1`),
  - 16 textures per shader stage, the frame set's and the material's together (a browser's limit; the layout may declare more): `ME_MATERIAL_TEXTURES` says how many are the material's, and `me_tier.slang` leaves out the renderer's that are missed least, from 15 down to 10. Ambient occlusion and SSR, off on Compat, are not in the WGSL at all. A new texture in the frame set changes the numbers there; `render_tests` counts the engine's shaders, `shadergraph_tests` those of graphs,
  - multisampled textures: `ME_MS_TEXTURE` (`Texture2DMS`), shadow maps: `ME_DEPTH_TEXTURE` (`texture_depth_*`, required by comparison), reading depth in PCSS through `Load` (WGSL wants an integer mip),
  - atomics: `RWStructuredBuffer<Atomic<uint>>` for VFX counters (`VFX_COUNTER*`), VFX light bins and the exposure histogram; on WebGPU the histogram adds straight into the buffer (FXC rejects atomics on a `groupshared` array coming from WGSL),
  - the 32 KB group memory limit: sky harmonics in 28 floats per thread (a `float3` in a WGSL array takes 16 B),
  - derivatives: `me_tier.slang` does not replace them on WebGPU; vector functions on scalars in Shader Graph nodes (`dot`, `normalize`, `reflect`, `refract`, `faceforward`) have overloads; `refract` normalizes its input without dividing by a constant zero.
- **WGSL fixes in the backend** (`packages/me.graphics.webgpu/src/WgslFixup.h`, at module creation, shared by engine shaders, graphs and effects): RHI binding *b* → WGSL *2b*, the sampler of a combined pair → *2b + 1* (Slang gives it *b + 1*, which collides with the next resource); `var<immediate>` → a uniform block in group 0, binding 999; flipping the Y axis of the position returned by every `@vertex` (in Vulkan clip-space Y grows downwards, in WebGPU upwards: after the flip the framebuffer sees the same as in Vulkan, including the winding direction); `@interpolate` only with `@location`; `textureSample` → `textureSampleLevel(..., 0)` in modules without a fragment stage; the `diagnostic(off, derivative_uniformity)` directive (SPIR-V allows derivatives in non-uniform control flow). From the same declarations the backend reads which resources each module uses.

## 7. Backend choice

At client startup: Vulkan Full → Vulkan Compat → WebGPU (D3D12 → D3D11 → Vulkan through Dawn) → a clear message about what the game needs. The choice is made once by `AppWindow::init` (`packages/me.graphics/src/AppWindow.cpp`); after that the renderer sees only an `rhi::Device`.

- **Order.** `ContextSettings::backend` says which API to try first (Auto and Vulkan: Vulkan; WebGPU: WebGPU), and `backendFallback` whether to try the other one after a failure. Each attempt gets a new, hidden window: a Vulkan window needs `SDL_WINDOW_VULKAN`, which SDL will not create without a Vulkan driver (`vulkan-1.dll`), and a failed attempt can leave its surface on the window. Within Vulkan the tier is chosen by `VulkanContext` (Full when the device has everything, otherwise Compat; §5). Within WebGPU `WebGpuDevice` tries D3D12, D3D11 and Vulkan through Dawn, only with a graphics card: a software adapter (WARP, Microsoft Basic Render Driver) is chosen only by `--rhi=webgpu-warp`, because a game drawn by the CPU is not playable and a clear message is better.
- **Where the choice comes from** (the last one wins): Project Settings → Rendering → Graphics API and Full tier (`RenderingSettings::graphicsApi`, `fullTier`; game builds only), the player's choice (`"graphics.api"` in the player's `prefs.json`, C# `GraphicsSettings.SetApi` and `Session.Restart`), `--rhi` / `--tier`. Project and player settings are a preference: when the chosen API does not work, the client takes the other one. An API given in `--rhi` works or ends with a message (for tests). `--tier=full` excludes WebGPU (it has only Compat). The client reads `prefs.json` itself, before the window exists (`playerPrefsFile` in `runtime/client/main.cpp` computes the same location as `PrefsLocation` in C#).
- **What you see.** `client.log`: every API that did not start, and why (`graphics: Vulkan cannot run here: ...`), then `graphics: <API> on <card>, tier <tier> (<tier reason>); chosen by: <API reason>`. The F3 overlay in the client shows the same (API, card, tier reason, API reason, GPU time). C#: `Graphics.Backend`, `Graphics.Tier`, `Graphics.TierReason`, `Graphics.BackendReason`, `GraphicsSettings.IsApiAvailable` (whether the build has WebGPU, so the game's menu shows that option only then).
- **Neither API available.** One message (an SDL window and `client.log`): what each API reported and what the game needs (a card with Vulkan 1.1+, and with the WebGPU package also a card with Direct3D 12 or Direct3D 11 at feature level 11).
- **The editor** always draws with Vulkan (any tier, no fallback to WebGPU): its window is created before the project's packages are loaded. Compat preview: Preferences → Graphics → Compat tier preview (§5). Game clients with another API: Build Settings → Client graphics (each Build And Run client with its own `--rhi` / `--tier`, e.g. one on Vulkan Full, another on WebGPU D3D11, on one server).
- **A game build** includes `webgpu_dawn.dll` (10.8 MB), `me.graphics.webgpu.dll` and the `.wgsl` files only with the package enabled (the package's library list in `package.json`). No build file imports `vulkan-1.dll` (volk and SDL load it at runtime), so a game with the package starts on Windows without the Vulkan Runtime; checked with `dumpbin /dependents` on all 236 .exe / .dll files of the build and by running the client with `SDL_VULKAN_LIBRARY` pointing to a nonexistent file (the same thing SDL sees without `vulkan-1.dll`).
- **Tests:** `webgpu_tests` (part 4): without Vulkan the automatic choice gives WebGPU D3D12 with a reason; `--rhi=vulkan` without Vulkan ends with a message without trying WebGPU; `--tier=full` without Vulkan gives both reasons; WebGPU as the first choice; `--rhi=webgpu-d3d11`; invalid flags.

### 7.1. The WebGPU backend (stage 4)

The `me.graphics.webgpu` package (optional; `ME_WITH_WEBGPU`, Windows). `AppWindow` talks to the API through `WindowBackend` (`me/render/WindowBackend.h`): the device, the swapchain and the ImGui renderer. Vulkan is built into `me.graphics`, WebGPU is registered by the package when it loads (`registerWebGpuBackend`).

- **Dawn**: the official google/dawn release `v20261113.214538` (a static Release library, `/MD`). `cmake/Dependencies.cmake` turns it into `webgpu_dawn.dll` with only the C API (exports from a `.def` file generated from `webgpu.h`), so the Release library works with Debug builds of the engine: only C functions cross the DLL boundary.
- **Adapters**: D3D12 (default), D3D11, Vulkan, WARP (`webgpu-warp`: the WARP adapter from `IDXGIFactory4::EnumWarpAdapter`, selected by LUID, because Dawn does not return it as a fallback adapter). DLL search paths (`d3dcompiler_47.dll`, `vulkan-1.dll`) and the LUID are passed in a C struct with the layout of `dawn::native::DawnInstanceDescriptor` / `RequestAdapterOptionsLUID` (those types are in Dawn's C++ API). D3D shaders are compiled by FXC (the `use_dxc` toggle is off: Windows does not ship DXC).
- **Buffers**: Upload: a CPU copy with `MEM_WRITE_WATCH`; before a submit the pages written since the previous one are sent (`GetWriteWatch`). Readback: a `MapRead | CopyDst` buffer (filled by copies), mapped and copied after the submit completes; texture → buffer copies with rows not aligned to 256 B go through an intermediate buffer and are scattered on the CPU.
- **Resource sets** are mutable records. Group layouts and pipelines are created at the first draw from WGSL reflection and from what is bound: the texture sample type (depth, non-filterable 32-bit float), the sampler kind; a filtering sampler with a non-filterable texture gets a non-filtering copy. Bind groups are cached in the set record until its next change. Modules and pipeline layout data are held by the pipeline (the renderer destroys modules right after creating a pipeline).
- **Push constants**: `maxImmediateSize` is 64 B, and the engine sends up to 128 B, so the push block is a uniform in group 0 with a dynamic offset into a ring (3 segments: 2 frames in flight + immediate lists, 4 MB each).
- **WebGPU usage rules that Vulkan does not have** are handled by the backend: indirect arguments from a buffer written as storage are copied (before `dispatchIndirect`, and for `drawIndirect` before the pass begins); a read-only binding of a buffer that the same pipeline writes gets a module variant with `read_write`; overlapping writable storage bindings in one group get separate dummy buffers. Two things changed in the renderer: the sky prefilter reads a view of mip 0 only (not a view of the mips it writes), and the clouds read the harmonics they write through their own binding.
- **Commands**: barriers and image layouts do nothing; `updateBuffer` and `fillBuffer` with a value ≠ 0 go through an intermediate buffer and a copy (in list order); clears outside a pass are passes with `loadOp = clear` (3D textures through `depthSlice`); `clearAttachments` (shadow atlas tiles) is a triangle with depth in an internal pipeline. The graph's timestamps go to the `timestampWrites` of the neighbouring pass (the list is indexed before translation), so they cover its work; D3D11 has no timestamp queries.
- **Limitations**: MSAA only 1 and 4 samples (`Caps::msaaSampleCounts`), no sampler border colour (`ClampToBorder` → `ClampToEdge`), `mipLodBias` ignored; the timestamp pool has at most 4096 queries (the `GPUQuerySet` limit, `Caps::maxTimestampQueries` = 4095 with a spare): the render graph does not grow the pool beyond that, and passes beyond it have no times (previously a pool of 11965 queries was invalid and invalidated every command buffer with its timestamps).

## 8. Changes in the public C++ API

For renderer features and extensions written in C++ with raw Vulkan:

| Was | Is |
|---|---|
| `VkCommandBuffer` in `RGContext::cmd`, `ExtensionShadowDraw::cmd`, `SceneRenderer::render`, `AppWindow::endFrame`, `EditorPackage::renderOffscreen` | `rhi::CommandList&` |
| `VkFormat` in `RGTextureDesc`, `RenderContext::createTexture`, the `SceneRenderer` format constants | `rhi::Format` |
| `VkImage` / `VkImageView` / `VkBuffer` from `RGContext` | `rhi::Texture` / `rhi::TextureView` / `rhi::Buffer` |
| `VkDescriptorSetLayout` / `VkDescriptorSet` in `ExtensionInit` / `ExtensionDraw` | `rhi::ResourceSetLayout` / `rhi::ResourceSet` |
| `VkPipeline` / `VkPipelineLayout` from `SceneRenderer` | `rhi::GraphicsPipeline` / `rhi::PipelineLayout` |
| `AppWindow::sceneTexture(VkImageView) -> VkDescriptorSet` | `AppWindow::uiTexture(rhi::TextureView) -> ImTextureID` |
| `VulkanContext` | `rhi::Device` (native handles: `rhi::vulkan::native(device)`, only in Vulkan-only places) |

Code with raw Vulkan ports mechanically (the command names are the same). The examples in `Samples~/RendererFeatures` and the package page get a new version.

## 9. Vulkan-only places

The state after stage 2: `grep -rE "vk[A-Z]|Vk[A-Z]|VK_[A-Z]"` over `packages`, `editor`, `runtime`, `core`, `tests` returns only:

| File | Why |
|---|---|
| `me.graphics/include/me/render/VulkanContext.h`, `src/VulkanContext.cpp`, `src/VulkanDevice.cpp`, `src/VmaImpl.cpp` | the Vulkan backend (device, swapchain, VMA, command list translation) |
| `me.graphics/src/AppWindow.cpp`, `include/me/render/AppWindow.h` (a private swapchain format field) | the only place integrating Dear ImGui with the backend (`imgui_impl_vulkan`; UI recorded through `CommandList::native`, UI textures through `uiAddTexture` / `uiRemoveTexture`) |
| `me.graphics/include/me/rhi/CommandList.h` | only a comment at `native()` |

The renderer (`me.render.universal`), terrain, water, VFX, Shader Graph, game UI, the editor (previews, thumbnails, screenshots), the client and the tests do not call Vulkan. Today there is no code marked as Vulkan-only outside the backend; the escape hatch for such code is `CommandList::native()` + `VulkanContext`'s native handles (the `me.graphics` package page).

## 10. Migration plan

| Stage | Scope | Behaviour change |
|---|---|---|
| 0 | this document, the inventory, `render_bench`, a baseline | none |
| 1 | `VulkanContext` accepts 1.2 with KHR extensions; KHR function aliases; an exact message about what is missing; does not enable unused features | the client runs on Vulkan 1.2 |
| 2 | RHI + the Vulkan backend; all modules on the RHI; image tests | none (the same image, the same times) |
| 3 | Compat in the Vulkan backend (`VkRenderPass`, classic barriers, SPIR-V 1.3) and in the renderer (§5.1); `--tier`; the Khronos profile | a new tier |
| 4 | the `me.graphics.webgpu` package (Dawn), Slang → WGSL, ImGui through `imgui_impl_wgpu`; tests on D3D12 / D3D11 / Vulkan / WARP | a new backend |
| 5 | the choice chain (§7), project and player settings, the F3 overlay, Build And Run clients with a chosen API, a game build with Dawn only with the package | the client switches to WebGPU when Vulkan does not work |
| 6 | an Emscripten probe: the C++ renderer in the browser (§13.1), an investigation of web and mobile (§13.2, §13.3) | the renderer applies Compat limits to defaults too |
| 7 | full measurements, image tests of all combinations, two clients on different APIs on one server, the manual page "Supported hardware and graphics tiers" | none |

## 11. Measurement

The `render_bench` program (`packages/me.render.universal/tests/RenderBench.cpp`): four fixed scenes at 1920×1080 (simple; 6000 objects, 49 meshes + 400 lights, 24 of them with shadows; a 1025² terrain + ocean + volumetric clouds + volumetric fog + GTAO + SSR; VFX effects from the MultiShowcase project), the CPU time of recording a frame (`SceneRenderer::render`) and the GPU time of each pass. It also saves the last frame of each scene (reference images for image tests). `--tier=compat` measures the Compat tier on the same card (the 1.1 path: `ME_VULKAN_MAX_API=1.1`). Method and results: [rhi-benchmark.md](rhi-benchmark.md).

## 12. Open issues

- **Stable GPU measurement on this machine.** The card changes its clock with load (P0 1725 MHz ↔ P3 855 MHz on light scenes), so GPU times of the same scene differ between runs by up to 2×. Without locking the clock (`nvidia-smi -lgc`, needs administrator rights; a system setting I do not change), the ±2% GPU goal can only be checked by alternating A/B comparisons in one session, with many runs. Proposal: lock the clock for the measurement before stage 7.
- **Bindless / GPU-driven rendering as a Full feature.** It does not exist today (§2.2). If it is ever needed (very large scenes), it will come as a separate data model for Full only, with its own shader variant.
- **Validation layers and Profiles** (solved in stage 3): the Vulkan SDK is installed (`%VULKAN_SDK%`, `VK_LAYER_PATH` pointing to `Bin`). Stage 3 checked with validation on: Vulkan 1.3 (Full), `ME_VULKAN_MAX_API=1.1` and the Khronos Profiles layer with the `VP_LUNARG_desktop_baseline_2022` profile (Vulkan 1.1.139, without dynamic rendering, synchronization2 and BDA). Commands in [rhi-benchmark.md](rhi-benchmark.md).
- **An existing `render_tests --gpu` failure (Full):** the GTAO test at a solid's edge (today `RenderTests.cpp:1167`; contact 0.176 vs 0.175 without AO) also fails on the unchanged baseline (commit bc946cb), so it is not caused by this work. On Compat this test checks that GTAO is off. `build.bat test` does not run GPU tests.
- **Resource sets: no distinction between "pool full" and another error.** `Device::allocateSet` returns an empty handle in both cases. Code with per-frame pools creates at most one new pool per allocation attempt, and when allocating from the new pool also fails, it reports an error (no loop). That is enough; if a reason were needed, `allocateSet` could return an error code.
- **`AppWindow` held the Vulkan backend by value** (solved in stage 4): the API is now behind `WindowBackend` (§7.1), chosen at startup.
- **Compat checked without a real Vulkan 1.1 card.** Tests run on an RTX 3070 seen as 1.1 (`ME_VULKAN_MAX_API`, the Profiles layer). Drivers of old cards may have their own bugs (e.g. in a `VkRenderPass` with `initialLayout == finalLayout`). Proposal: run `render_tests --gpu --validation` on a computer with an older card (Intel HD 4000–5000, GeForce 600–700) before a release.
- **Games built before stage 3** have only Full variants in `shaders/` and compiled graphs without a Compat section: on a Compat device they will not start (no `.compat.spv`) or will not draw materials. Rebuilding the game is enough. Projects in the editor refresh themselves (the shader library is newer than the compiled graphs and effects, so the editor recompiles them).
- **Renderer features from C# do not declare a tier.** Always `Compat` (they draw with materials and meshes, so they work everywhere). If a C# feature ever needs something Full-only, an attribute on the class will be added.
- **Validation warnings about unused outputs** (`Output ... Location 12 / 7 / 8 ... no corresponding Input`) concern vertex/fragment pairs in which the fragment does not read all outputs (materials, effects). They have been there on Full and on Compat from the start; they are performance warnings, not errors.
- **The driver name on Vulkan 1.1.** `Caps::driver` comes from `VkPhysicalDeviceDriverProperties` (core 1.2), so it is empty on a 1.1 device (the log and `render_bench` show only the API number). It could be read from `VK_KHR_driver_properties` when the device has that extension; informational only.
- **WebGPU: the CPU cost of translation with VFX.** The `vfx` scene costs about 1.5 ms of CPU on WebGPU versus 0.44 ms on Vulkan Compat (the simulation is hundreds of small dispatches: each `dispatchIndirect` ends the compute pass, because the arguments have to be copied, and bind groups are looked up on every set change). To do when WebGPU becomes a path a game runs on for long: indirect arguments copied in bulk before the pass where they do not depend on dispatches in it, a bind group table instead of a linear lookup.
- **WebGPU: compatibility with Dawn's field layout.** `DawnInstanceDescriptor` and `RequestAdapterOptionsLUID` are Dawn C++ structs, and the backend passes them as C structs with the same layout. When changing the Dawn version, check `dawn/native/DawnNative.h` and `D3DBackend.h` (test: `webgpu_tests` must find D3D11, Vulkan and WARP).
- **WebGPU: Upload without `MEM_WRITE_WATCH`** (outside Windows, e.g. Emscripten) (solved): the renderer flushes everything it writes to mapped memory (`Device::flush`), and the backend sends just that. A buffer that is never flushed is still sent as a whole before every submit.
- **WebGPU: the editor** (settled in stage 5): the editor draws with Vulkan, and the Compat preview and Build And Run clients with a chosen API are enough to check the game on WebGPU (§7). WebGPU as a fallback for the editor itself (a developer's computer without Vulkan) would need the backend registered before the window, i.e. loading the package before opening the project, plus WGSL for the editor's previews (thumbnails, Shader Graph, VFX). Proposal, if needed: build the WebGPU backend registration into the editor (the editor always has Dawn), not into a project package.
- **The player's choice read from `prefs.json` in C++.** The client computes the file location the same way as `PrefsLocation` in C# (`runtime/client/main.cpp`, `playerPrefsFile`), because the window is created before the scripts. Changing the Prefs location in C# needs the same change in the client. Proposal for later: one place (C++ passes the path to C# at startup).
- **The login screen and the two-client test** (solved in stage 7): the test passed on a copy of MultiShowcase without me.auth (rhi-benchmark.md, stage 7). An automated test of this scenario on a project with a login would need a `dev` mode in the test build (`--allow-dev` on the server and a silent `dev` login on the client side, which does not exist today).
- **Full: CPU of the vfx scene at the edge of the tolerance.** Recording a scene with hundreds of small particle simulation dispatches costs +2.5% to +4.2% of CPU versus the baseline (0.40 → 0.41–0.42 ms; the other scenes and the GPU within tolerance). Source: writing commands to the RHI list and translating it (stage 2) instead of direct Vulkan calls. Proposal: a batched RHI command for a series of one effect's simulation dispatches (one command with an array of arguments instead of separate Bind + Push + Dispatch), checked by a measurement with the card's clock locked.
- ~~**Browser: waiting for the GPU through Asyncify.**~~ Done: in a browser the backend never waits (the device is prepared before the client starts, readbacks are answered later); see [web-builds.md](web-builds.md) §3.2.
- **Browser: an emdawnwebgpu workaround for `timestampWrites`.** The query pool has one extra query, and a missing pass index goes to it (`completeTimestamps` in `WebGpuCommands.cpp`), because emdawnwebgpu passes "undefined" as a number. To be removed when emdawnwebgpu skips such a field.
- **GTAO and WebGPU in the browser.** `csGTAO` samples a texture that the group layout marks as non-filterable with a filtering sampler from another pair; desktop Dawn has `float32-filterable`, and the browser rejected the pipeline in the probe. GTAO is off on Compat, so this has no effect today. If GTAO were to work on WebGPU, the shader should read depth through `ME_LOAD` (without a sampler). The likely cause is the same as in `csContactShadows` (the shared sampling function `meLoad`, §6), removed in `ME_LOAD`; not rechecked in the browser.

## 13. Platforms

### 13.1. The browser probe (stage 6)

> Games now run in a browser (C#, the whole engine, WebSocket): [web-builds.md](web-builds.md). The probe below is how it started; it no longer uses Asyncify.

`packages/me.graphics.webgpu/web` (build: `build.bat web`, needs emsdk and the `.wgsl` shaders from an earlier build). The C++ renderer built with Emscripten 7.0.0 with emdawnwebgpu from the same Dawn release as the desktop backend (`cmake/DependenciesWeb.cmake`). The probe contains: the core (13 files), `me.rendering`, the VFX effect format, the RHI (with `RhiDebug` object checking, the pipeline library and Frame Debugger frame capture, without its replays and without pipeline cache files) and the render graph, the whole `SceneRenderer` at the Compat tier and the WebGPU backend with no changes to the architecture. The file list in `web/CMakeLists.txt` is separate from the desktop build, so a new file that the renderer or the RHI uses has to be added there (`build.bat web` then ends with a linker error). There is no C#, networking, package system, `WorldView` or `AppWindow` window. The window and input come from Emscripten's SDL3 port, and the scene image goes through ImGui (`ImGui::Image`), as in the game client. The `simple` and `many` scenes from `render_bench`; `?bench` in the address draws frames without waiting for the display refresh, `?scene=many` picks the scene, and `window.meProbe` gives the times to the page.

Results (Chromium 156, RTX 3070, a 1280×720 canvas, `?bench`, an average of 30 frames, 0 WebGPU errors):

| scene | frame | CPU: `SceneRenderer::render` | CPU: translation to WebGPU | GPU (timestamps) |
|---|---|---|---|---|
| simple | 1.93 ms | 0.09 ms | 0.26 ms | 0.67 ms |
| many (6000 objects, 400 lights) | 6.98 ms | 3.95 ms | 0.38 ms | 4.50 ms |

Size: `me_web_probe.wasm` 3.0 MB (1.05 MB after gzip), `.js` 232 KB, `.data` with 75 WGSL shaders 0.5 MB (without `--closure`).

What had to change (done, the desktop without behaviour changes):

- the surface from the `#canvas` element, one browser adapter instead of the D3D12 / D3D11 / Vulkan chain, no Dawn toggles (`DawnTogglesDescriptor`), no `wgpuSurfacePresent` (the browser shows the canvas after the frame task ends);
- the canvas texture taken in `endFrame`, after recording and translating the frame, not in `beginFrame`: it lives only until the end of the task in which it was taken, and every backend wait (Asyncify) ends the task. View targets created in the frame are cleared through `immediate()`, so the texture from `beginFrame` was destroyed, and the browser rejected the whole first frame together with the sky tables computed once (a black image, 1 WebGPU error);
- `depthClearValue` always finite: the browser rejects the NaN with which `webgpu.h` marks "no value" (native Dawn ignores it when depth is not cleared);
- `timestampWrites` with both indices: emdawnwebgpu passes "undefined" (`0xFFFFFFFF`) as a number, so the missing side goes to a spare query of the pool that nobody reads;
- the card name: the browser does not give it (privacy), so `Caps::adapterName` is the vendor and architecture (e.g. `nvidia ampere`);
- a general bug found by the probe: `SceneRenderer` applied the Compat tier limits only in `setQuality()` / `setShadowSettings()`, so code that did not call them got the default quality with GTAO on Compat. Now `init()` also limits the defaults. The browser detected it because it rejected the `csGTAO` pipeline (an open issue above).

RHI and Compat assumptions checked with the browser in mind:

- **Threads.** The renderer and the backend create no threads; the probe runs without `-pthread` (without `SharedArrayBuffer` and COOP / COEP headers). The pipeline threads of the RHI library (`PipelineLibrary.cpp`) are not created in a build without pthreads: a job runs where it is submitted (the WebGPU backend in the browser submits none anyway). Nothing blocks.
- **Waiting for the GPU.** The backend waits synchronously (`wgpuInstanceWaitAny`): for the adapter and device, in `beginFrame` for the frame from two frames ago, for readbacks (Readback buffers, timestamps), in `immediate()` and `waitIdle()`. In the browser this only works with `-sASYNCIFY` (the probe uses it), which costs size and overhead on every wait. This is the only assumption that has to change before a game in the browser: `beginFrame` checks frame completion without waiting (WebGPU futures with an `AllowProcessEvents` callback, and when the frame is not ready, the loop yields to the browser), readbacks and timestamps are ready when their callback arrives (the renderer already takes them with a 2-frame delay today), and `immediate()` stays for loading. An alternative without a rebuild: JSPI instead of Asyncify, once it is in the browsers the game targets. Estimate: a few days in the backend, no changes in the renderer.
- **Buffer mapping.** The RHI gives persistently mapped Upload buffers; the backend keeps their copy in wasm memory. Without `MEM_WRITE_WATCH` (Windows only) it sends what `Device::flush` names, and as a whole only the buffers that are never flushed: code that writes to an Upload buffer it has flushed once has to flush every later write too.
- **Loading files.** The renderer reads shaders through `std::ifstream`; in the probe they are in Emscripten's file system (`--preload-file`). A game needs asynchronous asset fetching: `AssetDatabase` reads synchronously from disk today, so in the browser a map's assets have to be downloaded (fetch, a cache in OPFS or IndexedDB) before the map loads.
- **Size.** 1 MB of compressed wasm for the whole renderer; not a blocker.

### 13.2. What else a game in the browser needs

> Done since: waiting, the C# client, networking (WebSocket), window and input: [web-builds.md](web-builds.md). Assets (per-map downloads, texture formats) and audio remain.

| Part | What | Estimate |
|---|---|---|
| Backend: waiting | as above, without Asyncify | days |
| C# client | C# gameplay is hosted today by `me.scripting.dotnet` (hostfxr, CoreCLR). In the browser .NET runs as WebAssembly (Mono, `browser-wasm`); the C++ engine has to be linked into the same module (.NET native libraries for wasm), and the `NativeApi` interface moved from CoreCLR function pointers to calls within the module. No JIT, so game code is compiled AOT. | weeks to months, the largest part |
| Networking | ENet / UDP does not exist in the browser. A client transport through WebTransport (datagrams, closest to the current model of reliable and unreliable channels; the server needs HTTP/3) or WebSocket (TCP, simpler, latency spikes with packet loss). `me.net` has the transport behind an interface (`EnetTransport`), so it is a new implementation on both sides. | weeks |
| Assets | download over HTTP, a cache, device-dependent texture compression (BC on desktop; ASTC / ETC2 in mobile browsers) | weeks |
| Window, input | the SDL3 port works (the probe) | days (full screen, cursor lock, gamepad) |
| Audio | `me.audio` through Web Audio (depending on the audio library) | to be checked |

### 13.3. Mobile

- **Android, Vulkan.** Most devices have Vulkan 1.1, so the Compat tier is the main path. Full on devices with Vulkan 1.3 and buffer device address (newer, higher-end). The Vulkan backend handles both tiers without changes. Missing: the build (NDK, Gradle, SDL3 on Android), screen rotation (the swapchain's `preTransform`), the application lifecycle (losing the surface in the background) and the C# host (.NET on Android through Mono with AOT). Estimate: weeks for the renderer alone, more with C# and networking.
- **Tiled GPUs** (practically all mobile ones). The RenderGraph already has explicit `load` / `store` for every attachment, and that is the most important part: a pass that does not need the previous contents has `Clear` / `DontCare`, and depth that nobody reads afterwards has `store = None`. To do: a review of passes from this angle (today some store depth "just in case"), transient attachments (`VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT`, a "transient" texture flag in the RHI), merging neighbouring passes of the same size into one render pass with subpasses or `VK_KHR_dynamic_rendering_local_read` (e.g. opaque + transparent + MSAA resolve). Fewer full-screen effects on Compat (already the case) also means less bandwidth.
- **iOS.** There is no native Vulkan; the routes: WebGPU through Dawn with the Metal backend (the same WebGPU backend of the engine, the Compat tier; Dawn builds on iOS) or MoltenVK (Vulkan on Metal; Full would need features MoltenVK does not fully have). Recommendation: Dawn, because it is the same code as the browser and Windows without Vulkan. C# on iOS is AOT only (no JIT and no hostfxr), i.e. the same problem as in the browser.
