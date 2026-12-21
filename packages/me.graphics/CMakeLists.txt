# Package me.graphics: Vulkan device + swapchain, memory (VMA), window and input (SDL3), the
# Dear ImGui backends. Only the game client and the editor have it.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

# The Vulkan backend: everywhere but the web build, where WebGPU (me.graphics.webgpu) is the only API.
set(_vulkan_sources
    src/VulkanPipelineCache.cpp
    src/VulkanContext.cpp
    src/VulkanDevice.cpp
    src/VulkanWindow.cpp
    src/VmaImpl.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
set(_vulkan_link me_volk)
if(ME_PLATFORM_WEB)
    set(_vulkan_sources "")
    set(_vulkan_link "")
endif()

me_add_package(
    TARGET me_graphics
    SOURCES
        src/Rhi.cpp
        src/RhiDebug.cpp
        src/PipelineLibrary.cpp
        src/PipelineCacheFile.cpp
        src/ExternalCapture.cpp
        src/CaptureTree.cpp
        src/FrameCapture.cpp
        src/FrameCaptureReplay.cpp
        src/AppWindow.cpp
        src/InputCollector.cpp
        src/RenderGraph.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
        ${_vulkan_sources}
    LINK ${_vulkan_link} me_imgui SDL3::SDL3)
if(ME_PLATFORM_WEB)
    target_compile_definitions(me_graphics PUBLIC ME_NO_VULKAN=1)
else()
    target_include_directories(me_graphics SYSTEM PUBLIC ${vma_SOURCE_DIR}/include)  # third-party: no warnings from it
    target_compile_definitions(me_graphics PRIVATE IMGUI_IMPL_VULKAN_USE_VOLK)
    add_library(MultiEngine::volk ALIAS me_volk)
endif()
