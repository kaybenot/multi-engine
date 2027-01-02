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
    src/VulkanAddon.cpp
    src/Direct3DPresenter.cpp
    src/VmaImpl.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
set(_vulkan_link me_volk)
if(ME_PLATFORM_WEB)
    set(_vulkan_sources "")
    set(_vulkan_link "")
endif()

# The UI fonts compiled in (src/Fonts.cpp)
set(_fonts "")
foreach(_font DejaVuSans DejaVuSansMono)
    set(_inc ${CMAKE_CURRENT_BINARY_DIR}/generated/${_font}.inc)
    add_custom_command(
        OUTPUT ${_inc}
        COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/fonts/${_font}.ttf -DOUTPUT=${_inc} -DNAME=k${_font}
                -P ${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/fonts/${_font}.ttf ${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake
        COMMENT "Embedding ${_font}.ttf"
        VERBATIM)
    list(APPEND _fonts ${_inc})
endforeach()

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
        src/Fonts.cpp
        ${_fonts}
        src/InputCollector.cpp
        src/RenderGraph.cpp
        src/Hdr.cpp
        src/FrameGeneration.cpp
        src/FrameGraphs.cpp
        src/GpuCosts.cpp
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
target_include_directories(me_graphics PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)

# HDR displays (src/Hdr.cpp): the finished frame in the display's encoding
if(NOT ME_PLATFORM_WEB)  # (a browser takes the frame as it is: extended sRGB)
    me_add_shaders(me_graphics_shaders ${CMAKE_CURRENT_SOURCE_DIR}/shaders display:vsDisplay:vertex display:psDisplay:fragment)
    add_dependencies(me_graphics me_graphics_shaders)
endif()

if(ME_BUILD_TESTS AND NOT ME_PLATFORM_WEB)
    add_executable(font_tests tests/FontTests.cpp)
    target_link_libraries(font_tests PRIVATE me_graphics)
    target_compile_definitions(font_tests PRIVATE ME_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    me_warnings(font_tests)
    add_test(NAME font_tests COMMAND font_tests)

    add_executable(indirect_draw_tests tests/IndirectDrawTests.cpp)
    target_link_libraries(indirect_draw_tests PRIVATE me_graphics)
    target_compile_definitions(indirect_draw_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    me_warnings(indirect_draw_tests)
    add_test(NAME indirect_draw_tests COMMAND indirect_draw_tests)

    add_executable(window_tests tests/WindowTests.cpp)
    target_link_libraries(window_tests PRIVATE me_graphics)
    target_compile_definitions(window_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    me_warnings(window_tests)
    add_test(NAME window_tests COMMAND window_tests)
endif()
