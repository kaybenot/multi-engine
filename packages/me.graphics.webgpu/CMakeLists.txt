# Package me.graphics.webgpu: the WebGPU backend of the RHI through Dawn (webgpu_dawn.dll, the C API; in the web build
# emdawnwebgpu on the browser's WebGPU) and the Dear ImGui renderer for it. Built with ME_WITH_WEBGPU (cmake/Dependencies.cmake
# fetches Dawn, cmake/DependenciesWeb.cmake emdawnwebgpu).
if(NOT ME_BUILD_GRAPHICS OR NOT ME_WITH_WEBGPU OR NOT TARGET me_dawn)
    return()
endif()

me_add_package(
    TARGET me_graphics_webgpu
    SOURCES
        src/WebGpuDevice.cpp
        src/WebGpuPipelineCache.cpp
        src/WebGpuCommands.cpp
        src/WebGpuWindow.cpp
        src/WgslFixup.cpp
        src/WebGpuPackage.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_wgpu.cpp
    RUNTIME_FACTORY createWebGpuPackage
    PRIVATE_LINK me_dawn me_imgui SDL3::SDL3)
target_compile_definitions(me_graphics_webgpu PRIVATE IMGUI_IMPL_WEBGPU_BACKEND_DAWN)
if(ME_PLATFORM_WEB)
    # the port's flags (webgpu.h, its JavaScript library) reach whatever links the package
    target_link_libraries(me_graphics_webgpu PUBLIC me_dawn)
    # the renderer's probe in the browser (web/): the full renderer, no C#, networking or game
    add_subdirectory(web)
    return()
endif()
if(WIN32)
    target_link_libraries(me_graphics_webgpu PRIVATE dxgi)
endif()

if(ME_BUILD_TESTS)
    # adapters (D3D12, D3D11, Vulkan, WARP) and every engine shader through the WGSL fixes into Dawn
    add_executable(webgpu_tests tests/WebGpuTests.cpp)
    target_link_libraries(webgpu_tests PRIVATE me_graphics_webgpu me_graphics me_rendering me_dawn SDL3::SDL3)
    if(WIN32)
        target_link_libraries(webgpu_tests PRIVATE dxgi)
    endif()
    target_include_directories(webgpu_tests PRIVATE src)
    target_compile_definitions(webgpu_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    set_target_properties(webgpu_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${ME_BIN_DIR})
    if(COMMAND me_warnings)
        me_warnings(webgpu_tests)
    endif()
    add_test(NAME webgpu_tests COMMAND webgpu_tests)
endif()
