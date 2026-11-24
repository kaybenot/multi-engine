# Graphics (RHI, Vulkan)

The GPU layer that render pipelines are built on. It contains:

- **RHI** (`me/rhi/Rhi.h`, `me/rhi/CommandList.h`): the renderer's interface to the GPU, independent of the graphics API. `rhi::Device` creates buffers, textures, samplers, pipelines and resource sets; `rhi::CommandList` records what a frame does. The semantics are Vulkan's (explicit barriers, pipelines made up front, resource sets with dynamic offsets, explicit load / store of render targets), so the Vulkan backend maps every call 1:1. A command list is not a set of virtual calls: it records plain commands into memory reused from frame to frame, and the backend translates a whole list in one call, so recording a draw costs no virtual call and no branch on the backend. The design, the tiers (Full / Compat) and the WebGPU backend are in `docs/design/rhi.md`; the hardware a game needs, the choice of API and testing the tiers are in the manual: [Supported hardware and graphics tiers](../../manual/graphics-hardware.html).
- **Vulkan backend** (`me/render/VulkanContext.h`): a Vulkan device, swapchain and frames in flight; the implementation of `rhi::Device`. Vulkan is loaded at run time (volk), so building needs no Vulkan SDK and running needs only a driver. The Full tier needs Vulkan 1.3, or Vulkan 1.2 with the extensions `VK_KHR_dynamic_rendering` and `VK_KHR_synchronization2` and buffer device addresses (VFX); older graphics cards (Vulkan 1.1+) get the Compat tier (below). On a 1.2 device the same functions come from the extensions under their KHR names (`aliasVulkanFunctions()` puts them under the core names). When no graphics card fits, the message (and the log) lists what each card lacks. The environment variable `ME_VULKAN_MAX_API=1.2` tests the 1.2 path on a newer driver.
- **RenderGraph** (`me/render/RenderGraph.h`): a frame described as passes and the textures and buffers they use. The graph culls passes whose results nobody reads, allocates temporary textures from a pool (two textures whose lifetimes don't overlap share memory), inserts every barrier and layout transition, begins and ends rendering for raster passes, and times each pass on the GPU.
- **AppWindow** (`me/render/AppWindow.h`): the window, keyboard, mouse and gamepad (SDL3) and the Dear ImGui interface, shared by the editor and the game client. The graphics API sits behind the `WindowBackend` interface (`me/render/WindowBackend.h`: the device, the swapchain, the ImGui renderer): Vulkan is built in, WebGPU comes with the package [Graphics (WebGPU)](package:me.graphics.webgpu). `uiAddTexture()` / `uiRemoveTexture()` turn a texture view into an ImGui texture.

Game code (C#) does not use this package directly: it changes [components](package:me.rendering), and [renderer features](package:me.render.universal) describe passes in C#. This page is for C++ code - native packages and pipelines.

## Example: a pass in the render graph

A pass declares in its setup function what it reads and writes, and returns the function that records its commands. Nothing else is needed: no barriers, image allocation or render pass objects.

```cpp
#include "me/render/RenderGraph.h"
using namespace me;
using namespace me::render;

// a copy of the camera image, read later by another pass
void addCameraCopy(RenderGraph& graph, RGTexture cameraColor) {
    graph.addPass("Camera Copy", RGPassType::Transfer, [&](RGBuilder& b) {
        const RGTextureDesc desc = b.desc(cameraColor);
        RGTexture copy = b.create("Camera Copy", desc);
        b.read(cameraColor, RGUsage::TransferSrc);
        b.write(copy, RGUsage::TransferDst);
        graph.setTexture("CameraCopy", copy);   // a blackboard: later passes find it by name
        return [=](RGContext& ctx) {
            rhi::TextureCopy region;
            region.src.width = region.dst.width = desc.width;
            region.src.height = region.dst.height = desc.height;
            ctx.cmd.copyTexture(ctx.image(cameraColor), rhi::Layout::TransferSrc, ctx.image(copy), rhi::Layout::TransferDst,
                                std::span<const rhi::TextureCopy>(&region, 1));
        };
    });
}
```

If no later pass reads `CameraCopy`, the graph skips this pass and never creates the texture. In a [renderer feature](package:me.render.universal) the graph is `ctx.graph()` and the camera image is `ctx.cameraColor()`.

| Pass type | The graph does |
|---|---|
| `Raster` | begins rendering into the targets set with `setColor` / `setDepth` (load: Load, Clear or DontCare), sets viewport and scissor, ends rendering after the pass |
| `Compute` | barriers for storage images and buffers; the pass dispatches |
| `Transfer` | barriers for copies |
| `Custom` | barriers only; the pass records everything else (e.g. several render passes into array layers) |

The Frame Debugger (Window → Analysis → Frame Debugger) lists the graph of the last frame: passes in order, culled ones, the textures each one uses and its GPU time.

## Tiers: Full and Compat

A device has one of two tiers (`device.caps().tier`), chosen at start:

| | Full | Compat |
|---|---|---|
| Device | Vulkan 1.3, or 1.2 with `VK_KHR_dynamic_rendering`, `VK_KHR_synchronization2` and buffer device addresses | Vulkan 1.1+ |
| Rendering to targets | dynamic rendering | dynamic rendering when the device has it; otherwise `VkRenderPass` + `VkFramebuffer`, which the backend makes from a pass's description and caches |
| Barriers | synchronization2 | synchronization2 when present; otherwise classic `vkCmdPipelineBarrier` |
| Shaders | `<file>.<entry>.spv` | `<file>.<entry>.compat.spv` (SPIR-V 1.3, `ME_TIER_COMPAT=1`) |
| Buffer device addresses | yes | no (`caps().bufferDeviceAddress == false`; the `DeviceAddress` usage is ignored) |

Code above the RHI sees no difference in commands: the same command list works on both tiers. The tier changes what the renderer draws (limits on expensive effects: [Universal Render Pipeline](package:me.render.universal)) and which shader file it loads: `rhi::shaderFileSuffix(device.caps())` returns `".spv"` or `".compat.spv"`.

Choosing it: `ContextSettings::tier` (`TierChoice::Auto` / `Full` / `Compat`), and on the command line of the game client and the editor `--tier=auto|full|compat` (`render::parseGraphicsFlag`). `ContextSettings::backend` / `--rhi=vulkan|webgpu|webgpu-d3d11|...` picks the API; WebGPU is always the Compat tier. When that API cannot run, `AppWindow` tries the other one (`backendFallback`: Vulkan → WebGPU D3D12 → D3D11 → Vulkan through Dawn), and when none runs it shows one message: what each API reported and what the game needs. An API named by `--rhi` does not fall back (for testing). The log: `graphics: <API> on <card>, tier <tier> (<why>); chosen by: <why this API>`. The order of the settings in the game client and the editor: `docs/design/rhi.md` §7. Auto takes Full when the card has it. The log says what was chosen and why: `Vulkan: <card> (Vulkan 1.1.0, tier Compat: missing for the Full tier: Vulkan 1.2; render passes, classic barriers)`. For testing: `ME_VULKAN_MAX_API=1.1` or `1.2` (the card is seen as an older one) and `ME_VULKAN_LEGACY=1` (render passes and classic barriers on any card); the real limits of older cards are simulated by the Khronos Profiles layer from the Vulkan SDK (e.g. the profile `VP_LUNARG_desktop_baseline_2022`).

## Creating GPU objects

Everything goes through `rhi::Device` (`SceneRenderer::device()`, `AppWindow::device()`): `createBuffer`, `createTexture` / `createView`, `createSampler`, `createShader`, `createSetLayout`, `createPipelineLayout`, `createGraphicsPipeline` / `createComputePipeline`, `createSetPool` / `allocateSet` / `updateSet`. Objects that a frame in flight may still use are destroyed later (`destroyBuffer`, `destroyTexture`, `destroyView`, `destroyPipeline` wait for the GPU on their own). `Memory::Upload` buffers stay mapped (`device.mapped(buffer)`); one-off uploads go through `device.immediate([&](rhi::CommandList& cmd) { ... })`.

## Pipelines: background compiles, the cache, statistics

The driver turns SPIR-V into GPU code only in `createGraphicsPipeline` / `createComputePipeline`: on a cold cache that is a few to tens of milliseconds per pipeline. The RHI gives three things (design: `docs/design/pipeline-cache.md`):

- **A persistent cache.** The Vulkan backend uses one `VkPipelineCache`, read at start from `ContextSettings::pipelineCache.directory` (one file per graphics card and tier) and written atomically after a warm-up, in the background at most every 30 s when pipelines were added, and at exit. Another card, driver, game version (`contentVersion`) or a damaged file is simply an empty cache (`device.pipelineCacheInfo().firstLaunch`), never an error. `device.savePipelineCache()`, `clearPipelineCache()`, `setPipelineCacheDirectory()` (the editor after opening a project: `Library/ShaderCache`).
- **Background compiles.** `desc.mode = rhi::PipelineMode::Background`, or an `rhi::AsyncPipelines` scope (every pipeline made inside it with the `Default` mode): the handle is valid at once, the compile runs on the pipeline threads (`setPipelineThreads`), `rhi::pipelineReady(p)` says when it is done. A frame that binds it earlier waits at submit. `pendingPipelines()`, `waitPipelines()`.
- **Keys and statistics.** `pipelineKey(desc)`: a hash of everything that decides a pipeline (shader code, entry points, layout, state), stable between runs. `setPipelinePhase(Loading | Gameplay | Editing)`: a pipeline compiled on the frame's thread in the `Gameplay` phase is counted (`pipelineStats().duringGameplay`), listed by `recentPipelines(true)` (name, key, time, the code that asked) and logged as a warning (`setPipelineWarnings`). Profiler: the zone "Pipeline compile" with the name, the threads "Pipelines N", the counter "Pipelines created", the metrics "Pipelines created", "Pipeline compile time", "Pipelines compiling".

```cpp
{
    rhi::AsyncPipelines async(device);  // everything below compiles side by side
    renderer.prewarmEngine();
    for (uint64_t material : materials) renderer.prewarmMaterial(material);
}
while (device.pendingPipelines() > 0) drawLoadingScreen();
device.setPipelinePhase(rhi::PipelinePhase::Gameplay);
```

**WebGPU (Dawn).** A native pipeline also depends on what is bound (unfilterable textures, non-filtering samplers), so the backend makes variants when they are first drawn; they are counted the same way (`noteLatePipeline`). There the warm-up frames warm them up: they compile the variants of what they draw and, for each, the "predicted" variant (nothing special bound) that later frames usually use. WebGPU has no background compiles (`Caps::backgroundPipelines` = false): `wgpuDeviceCreateRenderPipelineAsync` of this Dawn version compiles several times slower than the synchronous call (measured in `docs/design/pipeline-cache.md` §12). The persistent cache: Dawn hands what it compiled (shaders translated and compiled for D3D / Vulkan) to the engine, which keeps it in one `webgpu-….pcache` file per graphics card and API next to the Vulkan file (the same header, atomic writes, the same first-launch and size-limit rules: over the limit, data not used in this run goes first). On D3D12 the second start of the `pipeline_cache_tests` test takes ~0.1 s instead of ~5 s. In a browser the browser manages the shader cache.

## Vulkan-only code

Code that needs Vulkan itself (a future ray tracing feature, an external library) includes `me/render/VulkanContext.h`, gets the native handles from the backend (`VulkanContext::device()`, `nativeImage()`, `nativeBuffer()`) and records native commands in order with `cmd.native(fn, user)`, which calls `fn` with the `VkCommandBuffer` at that point of the list. Such code works only on the Vulkan backend; mark it as Vulkan-only. Vulkan functions are loaded per library (volk): a library that calls `vk*` itself calls `me::render::bindVulkan(context)` once before its first Vulkan call.
