# Graphics (RHI, Vulkan)

The GPU layer that render pipelines are built on. It contains:

- **RHI** (`me/rhi/Rhi.h`, `me/rhi/CommandList.h`): the renderer's interface to the GPU, independent of the graphics API. `rhi::Device` creates buffers, textures, samplers, pipelines and resource sets; `rhi::CommandList` records what a frame does. The semantics are Vulkan's (explicit barriers, pipelines made up front, resource sets with dynamic offsets, explicit load / store of render targets), so the Vulkan backend maps every call 1:1. A command list is not a set of virtual calls: it records plain commands into memory reused from frame to frame, and the backend translates a whole list in one call, so recording a draw costs no virtual call and no branch on the backend. The design, the tiers (Full / Compat) and the plan for the WebGPU backend are in `docs/design/rhi.md`.
- **Vulkan backend** (`me/render/VulkanContext.h`): a Vulkan device, swapchain and frames in flight; the implementation of `rhi::Device`. Vulkan is loaded at run time (volk), so building needs no Vulkan SDK and running needs only a driver. It needs Vulkan 1.3, or Vulkan 1.2 with the extensions `VK_KHR_dynamic_rendering` and `VK_KHR_synchronization2` and buffer device addresses (VFX). On a 1.2 device the same functions come from the extensions under their KHR names (`aliasVulkanFunctions()` puts them under the core names). When no graphics card fits, the message (and the log) lists what each card lacks. The environment variable `ME_VULKAN_MAX_API=1.2` tests the 1.2 path on a newer driver.
- **RenderGraph** (`me/render/RenderGraph.h`): a frame described as passes and the textures and buffers they use. The graph culls passes whose results nobody reads, allocates temporary textures from a pool (two textures whose lifetimes don't overlap share memory), inserts every barrier and layout transition, begins and ends rendering for raster passes, and times each pass on the GPU.
- **AppWindow** (`me/render/AppWindow.h`): the window, keyboard, mouse and gamepad (SDL3) and the Dear ImGui interface, shared by the editor and the game client. It is the one place where Dear ImGui meets the graphics backend: `uiAddTexture()` / `uiRemoveTexture()` turn a texture view into an ImGui texture.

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

## Creating GPU objects

Everything goes through `rhi::Device` (`SceneRenderer::device()`, `AppWindow::device()`): `createBuffer`, `createTexture` / `createView`, `createSampler`, `createShader`, `createSetLayout`, `createPipelineLayout`, `createGraphicsPipeline` / `createComputePipeline`, `createSetPool` / `allocateSet` / `updateSet`. Objects that a frame in flight may still use are destroyed later (`destroyBuffer`, `destroyTexture`, `destroyView`, `destroyPipeline` wait for the GPU on their own). `Memory::Upload` buffers stay mapped (`device.mapped(buffer)`); one-off uploads go through `device.immediate([&](rhi::CommandList& cmd) { ... })`.

## Vulkan-only code

Code that needs Vulkan itself (a future ray tracing feature, an external library) includes `me/render/VulkanContext.h`, gets the native handles from the backend (`VulkanContext::device()`, `nativeImage()`, `nativeBuffer()`) and records native commands in order with `cmd.native(fn, user)`, which calls `fn` with the `VkCommandBuffer` at that point of the list. Such code works only on the Vulkan backend; mark it as Vulkan-only. Vulkan functions are loaded per library (volk): a library that calls `vk*` itself calls `me::render::bindVulkan(context)` once before its first Vulkan call.
