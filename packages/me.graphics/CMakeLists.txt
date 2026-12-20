# Package me.graphics: Vulkan device + swapchain, memory (VMA), window and input (SDL3), the
# Dear ImGui backends. Only the game client and the editor have it.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_graphics
    SOURCES
        src/Rhi.cpp
        src/RhiDebug.cpp
        src/PipelineLibrary.cpp
        src/PipelineCacheFile.cpp
        src/VulkanPipelineCache.cpp
        src/ExternalCapture.cpp
        src/CaptureTree.cpp
        src/FrameCapture.cpp
        src/FrameCaptureReplay.cpp
        src/VulkanContext.cpp
        src/VulkanDevice.cpp
        src/AppWindow.cpp
        src/VulkanWindow.cpp
        src/InputCollector.cpp
        src/VmaImpl.cpp
        src/RenderGraph.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp
    # volk is static: every library using Vulkan gets its own function pointers (bindVulkan()).
    LINK me_volk me_imgui SDL3::SDL3)
target_include_directories(me_graphics SYSTEM PUBLIC ${vma_SOURCE_DIR}/include)  # third-party: no warnings from it
target_compile_definitions(me_graphics PRIVATE IMGUI_IMPL_VULKAN_USE_VOLK)
add_library(MultiEngine::volk ALIAS me_volk)
