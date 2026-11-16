# Graphics (Vulkan)

The GPU layer that render pipelines are built on. It contains:

- **VulkanContext** (`me/render/VulkanContext.h`): a Vulkan device, swapchain and frames in flight. Vulkan is loaded at run time (volk), so building needs no Vulkan SDK and running needs only a driver. It needs Vulkan 1.3, or Vulkan 1.2 with the extensions `VK_KHR_dynamic_rendering` and `VK_KHR_synchronization2` and buffer device addresses (VFX). The engine uses dynamic rendering and synchronization2, which map directly to D3D12 and Metal; on a 1.2 device the same functions come from the extensions under their KHR names (`aliasVulkanFunctions()` in `bindVulkan()` puts them under the core names). When no graphics card fits, the message (and the log) lists what each card lacks. The environment variable `ME_VULKAN_MAX_API=1.2` tests the 1.2 path on a newer driver.
- **RenderGraph** (`me/render/RenderGraph.h`): a frame described as passes and the textures and buffers they use. The graph culls passes whose results nobody reads, allocates temporary textures from a pool (two textures whose lifetimes don't overlap share memory), inserts every barrier and layout transition, begins and ends rendering for raster passes, and times each pass on the GPU.
- **AppWindow** (`me/render/AppWindow.h`): the window, keyboard, mouse and gamepad (SDL3) and the Dear ImGui interface, shared by the editor and the game client.

Game code (C#) does not use this package directly: it changes [components](package:me.rendering), and [renderer features](package:me.render.universal) describe passes in C#. This page is for C++ code - native packages and pipelines.

## Usage example: a pass in the render graph

A pass declares what it reads and writes in its setup function and returns the function that records the commands. Nothing else is needed: no barriers, no image allocation, no render pass objects.

```cpp
#include "me/render/RenderGraph.h"
using namespace me::render;

// half-resolution copy of the camera image, then sampled by a later pass
void addDownsample(RenderGraph& graph, RGTexture cameraColor, uint32_t width, uint32_t height) {
    graph.addPass("Downsample", RGPassType::Transfer, [&](RGBuilder& b) {
        RGTexture half = b.create("Half", {width / 2, height / 2, VK_FORMAT_R8G8B8A8_UNORM});
        b.read(cameraColor, RGUsage::TransferSrc);
        b.write(half, RGUsage::TransferDst);
        graph.setTexture("HalfColor", half);   // the blackboard: later passes find it by name
        return [=](RGContext& ctx) {
            VkImageBlit2 region{VK_STRUCTURE_TYPE_IMAGE_BLIT_2};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.srcOffsets[1] = {int32_t(width), int32_t(height), 1};
            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstOffsets[1] = {int32_t(width / 2), int32_t(height / 2), 1};
            VkBlitImageInfo2 blit{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2};
            blit.srcImage = ctx.image(cameraColor);
            blit.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            blit.dstImage = ctx.image(half);
            blit.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            blit.regionCount = 1;
            blit.pRegions = &region;
            blit.filter = VK_FILTER_LINEAR;
            vkCmdBlitImage2(ctx.cmd, &blit);
        };
    });
}
```

If no later pass reads `HalfColor`, the graph drops the pass and never allocates the texture. Inside a [renderer feature](package:me.render.universal) the graph is `ctx.graph()` and the camera image is `ctx.cameraColor()`.

| Pass type | The graph does |
|---|---|
| `Raster` | begins rendering into the targets set with `setColor` / `setDepth` (load: Load, Clear or DontCare), sets viewport and scissor, ends rendering after the pass |
| `Compute` | barriers for storage images and buffers; the pass dispatches |
| `Transfer` | barriers for copies and blits |
| `Custom` | barriers only; the pass records everything else (e.g. several render passes into array layers) |

The Frame Debugger (Window → Analysis → Frame Debugger) lists the graph of the last frame: passes in order, culled ones, the textures each one uses and its GPU time.

## Calling Vulkan from another library

Vulkan functions are loaded per library (volk). A package that calls `vk*` itself calls `me::render::bindVulkan(context)` once before its first Vulkan call, e.g. when its feature or renderer is created.
