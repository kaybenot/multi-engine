# The web probe of the renderer (docs/design/rhi.md, "Platformy"): the C++ renderer (RHI, render
# graph, SceneRenderer at the Compat tier, the WebGPU backend) built with Emscripten and drawing with
# the browser's WebGPU, without C#, networking or the package system. Not part of the desktop build:
#
#   build.bat web            (emsdk in D:\Apps\emsdk or EMSDK set; the desktop build first, for the .wgsl)
#
# or by hand:
#
#   emcmake cmake -S packages/me.graphics.webgpu/web -B build/web -G Ninja -DCMAKE_BUILD_TYPE=Release
#                 -DME_SHADER_DIR=<desktop build>/shaders
#   cmake --build build/web
#
# Output: build/web/me_web_probe.html (+ .js, .wasm, .data with the shaders). Serve the folder over
# http (e.g. python -m http.server) and open it in a browser with WebGPU.
cmake_minimum_required(VERSION 3.25)
project(me_web_probe C CXX)
if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "The web probe is built with Emscripten (emcmake cmake ...)")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(ME_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
include(${ME_ROOT}/cmake/DependenciesWeb.cmake)
include(${ME_ROOT}/cmake/DependenciesZstd.cmake)

set(ME_SHADER_DIR "${ME_ROOT}/build/Release/shaders" CACHE PATH "Compiled shaders of a desktop build (the .wgsl files are used)")
file(GLOB _wgsl ${ME_SHADER_DIR}/*.wgsl)
if(NOT _wgsl)
    message(FATAL_ERROR "No .wgsl in ${ME_SHADER_DIR}: build the engine first (build.bat release), or pass -DME_SHADER_DIR=")
endif()
file(REMOVE_RECURSE ${CMAKE_BINARY_DIR}/shaders)
file(COPY ${_wgsl} DESTINATION ${CMAKE_BINARY_DIR}/shaders)

set(P ${ME_ROOT}/packages)
add_executable(me_web_probe
    WebProbe.cpp
    # core
    ${ME_ROOT}/core/src/core/Log.cpp
    ${ME_ROOT}/core/src/core/InputControls.cpp
    ${ME_ROOT}/core/src/core/Profiler.cpp
    ${ME_ROOT}/core/src/core/Performance.cpp
    ${ME_ROOT}/core/src/core/JobSystem.cpp
    ${ME_ROOT}/core/src/core/ContentPackage.cpp
    ${ME_ROOT}/core/src/core/VirtualFiles.cpp
    ${ME_ROOT}/core/src/world/ComponentRegistry.cpp
    ${ME_ROOT}/core/src/world/World.cpp
    ${ME_ROOT}/core/src/world/EventBus.cpp
    ${ME_ROOT}/core/src/world/Builtins.cpp
    ${ME_ROOT}/core/src/runtime/Project.cpp
    ${ME_ROOT}/core/src/runtime/ProjectSettings.cpp
    ${ME_ROOT}/core/src/runtime/WorldHost.cpp
    ${ME_ROOT}/core/src/packages/Package.cpp
    ${ME_ROOT}/core/src/assets/AssetDatabase.cpp
    ${ME_ROOT}/core/src/assets/AssetManager.cpp
    ${ME_ROOT}/core/src/assets/Scene.cpp
    # rendering data, the effect format of VFX
    ${P}/me.rendering/src/Mesh.cpp
    ${P}/me.rendering/src/Foliage.cpp
    ${P}/me.rendering/src/Material.cpp
    ${P}/me.rendering/src/RenderComponents.cpp
    ${P}/me.rendering/src/SkinnedPose.cpp
    ${P}/me.rendering/src/RenderingSettings.cpp
    ${P}/me.rendering/src/Environment.cpp
    ${P}/me.rendering/src/RenderingAssets.cpp
    ${P}/me.rendering/src/VfxEffect.cpp
    # RHI (its object checks and names, the pipeline library), render graph and the Frame Debugger's
    # capture (not the Vulkan backend, not the pipeline cache files, not the replays of FrameCaptureReplay)
    ${P}/me.graphics/src/Rhi.cpp
    ${P}/me.graphics/src/RhiDebug.cpp
    ${P}/me.graphics/src/PipelineLibrary.cpp
    ${P}/me.graphics/src/RenderGraph.cpp
    ${P}/me.graphics/src/FrameCapture.cpp
    # the renderer (not WorldView: worlds and replication, not ManagedFeatures: C#, not the shader warm-up:
    # SceneRendererWarmup / ShaderWarmup / GameWarmup, which the probe does not call; no renderer extensions:
    # terrains, water and particles are their packages' and the probe has no package system)
    ${P}/me.render.universal/src/SceneRenderer.cpp
    ${P}/me.render.universal/src/SceneRendererInit.cpp
    ${P}/me.render.universal/src/SceneRendererPipelines.cpp
    ${P}/me.render.universal/src/SceneRendererAssets.cpp
    ${P}/me.render.universal/src/SceneRendererTargets.cpp
    ${P}/me.render.universal/src/SceneRendererDraw.cpp
    ${P}/me.render.universal/src/SceneRendererShadows.cpp
    ${P}/me.render.universal/src/ClusteredForward.cpp
    ${P}/me.render.universal/src/Shadows.cpp
    ${P}/me.render.universal/src/RendererFeatures.cpp
    ${P}/me.render.universal/src/PostProcess.cpp
    ${P}/me.render.universal/src/Sky.cpp
    ${P}/me.render.universal/src/Fog.cpp
    ${P}/me.render.universal/src/Clouds.cpp
    ${P}/me.render.universal/src/ScreenEffects.cpp
    ${P}/me.render.universal/src/ScreenSpaceGI.cpp
    ${P}/me.render.universal/src/RendererExtension.cpp
    # the WebGPU backend
    ${P}/me.graphics.webgpu/src/WebGpuDevice.cpp
    ${P}/me.graphics.webgpu/src/WebGpuCommands.cpp
    ${P}/me.graphics.webgpu/src/WgslFixup.cpp
    # Dear ImGui: the scene image and an overlay, as in the game client
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_wgpu.cpp)
target_include_directories(me_web_probe PRIVATE
    ${ME_ROOT}/core/include
    ${P}/me.rendering/include
    ${P}/me.graphics/include
    ${P}/me.render.universal/include
    ${P}/me.render.universal/src
    ${P}/me.graphics.webgpu/include
    ${P}/me.graphics.webgpu/src
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends)
target_link_libraries(me_web_probe PRIVATE nlohmann_json::nlohmann_json me_zstd)
target_compile_definitions(me_web_probe PRIVATE IMGUI_IMPL_WEBGPU_BACKEND_DAWN IMGUI_DISABLE_OBSOLETE_FUNCTIONS "IMGUI_IMPL_API=" "IMGUI_API=")
set(_ports --use-port=${emdawnwebgpu_SOURCE_DIR}/emdawnwebgpu.port.py --use-port=sdl3)
target_compile_options(me_web_probe PRIVATE ${_ports})
# ASYNCIFY: the backend waits for WebGPU futures (adapter, device, the frame two back, readbacks) with
# wgpuInstanceWaitAny, which in a browser needs the stack to be unwound to the event loop.
target_link_options(me_web_probe PRIVATE ${_ports}
    -sASYNCIFY=1 -sASYNCIFY_STACK_SIZE=65536
    -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576
    -sEXIT_RUNTIME=0
    --preload-file ${CMAKE_BINARY_DIR}/shaders@/shaders)
set_target_properties(me_web_probe PROPERTIES SUFFIX ".html")
